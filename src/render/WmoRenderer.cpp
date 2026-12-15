#include "render/WmoRenderer.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

#include "casc/CascStorage.hpp"
#include "render/Frustum.hpp"
#include "render/M2Renderer.hpp"
#include "render/TextureManager.hpp"
#include "world/CollisionWorld.hpp"

namespace wow {
namespace {

struct PushConstants {
    glm::mat4 viewProj;
    glm::mat4 model;
    glm::vec4 cameraPos;  // w = début du brouillard
    glm::vec4 sunDir;     // w = fin du brouillard
    glm::vec4 fogColor;
    glm::vec4 ambient;    // MOHD, linéaire
    glm::uvec4 params;    // x = 1 si texturé
    glm::vec4 sunColor;
    glm::vec4 lightAmbient;  // éclairage de la carte (extérieurs)
};
static_assert(sizeof(PushConstants) == 240);
constexpr uint32_t kInstanceOffset = offsetof(PushConstants, model);
constexpr uint32_t kInstanceSize = sizeof(glm::mat4);
constexpr uint32_t kAmbientOffset = offsetof(PushConstants, ambient);

constexpr unsigned kLoaderThreads = 2;

// Clés des doodads d'un bâtiment dans le M2Renderer (distinctes de celles des tuiles).
uint64_t doodadOwner(uint32_t wmoUniqueId) { return (uint64_t(1) << 62) | wmoUniqueId; }
uint64_t doodadKey(uint32_t wmoUniqueId, uint32_t index) {
    return (uint64_t(1) << 63) | (uint64_t(wmoUniqueId) << 20) | index;
}

} // namespace

WmoRenderer::WmoRenderer(VulkanContext& context, TextureManager& textures, const CascStorage& storage,
                         M2Renderer& doodads, VkDescriptorSetLayout shadowLayout, const std::string& shaderDir)
    : context_(context), textures_(textures), storage_(storage), doodads_(doodads) {
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkDescriptorSetLayout setLayouts[2] = {textures_.layout(), shadowLayout};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 2;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(context_.device(), &layoutInfo, nullptr, &layout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreatePipelineLayout (wmo) a échoué");

    VkShaderModule vert = context_.loadShader(shaderDir + "/wmo.vert.spv");
    VkShaderModule frag = context_.loadShader(shaderDir + "/wmo.frag.spv");
    VkShaderModule shadowFrag = context_.loadShader(shaderDir + "/wmo_shadow.frag.spv");
    pipelineFill_ = createPipeline(vert, frag, VK_POLYGON_MODE_FILL, false);
    if (context_.wireframeSupported()) pipelineWire_ = createPipeline(vert, frag, VK_POLYGON_MODE_LINE, false);
    pipelineShadow_ = createPipeline(vert, VK_NULL_HANDLE, VK_POLYGON_MODE_FILL, true);
    pipelineShadowAlpha_ = createPipeline(vert, shadowFrag, VK_POLYGON_MODE_FILL, true);
    vkDestroyShaderModule(context_.device(), vert, nullptr);
    vkDestroyShaderModule(context_.device(), frag, nullptr);
    vkDestroyShaderModule(context_.device(), shadowFrag, nullptr);

    for (unsigned i = 0; i < kLoaderThreads; ++i) workers_.emplace_back([this] { loaderLoop(); });
}

WmoRenderer::~WmoRenderer() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (auto& worker : workers_) worker.join();
    clear();
    VkDevice device = context_.device();
    if (pipelineFill_) vkDestroyPipeline(device, pipelineFill_, nullptr);
    if (pipelineWire_) vkDestroyPipeline(device, pipelineWire_, nullptr);
    if (pipelineShadow_) vkDestroyPipeline(device, pipelineShadow_, nullptr);
    if (pipelineShadowAlpha_) vkDestroyPipeline(device, pipelineShadowAlpha_, nullptr);
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
}

VkPipeline WmoRenderer::createPipeline(VkShaderModule vert, VkShaderModule frag, VkPolygonMode mode, bool shadow) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{0, sizeof(WmoVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(WmoVertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(WmoVertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(WmoVertex, uv)},
        {3, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(WmoVertex, color)},
        {4, 0, VK_FORMAT_R32_UINT, offsetof(WmoVertex, flags)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = uint32_t(std::size(attributes));
    vertexInput.pVertexAttributeDescriptions = attributes;

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = mode;
    raster.cullMode = VK_CULL_MODE_NONE;  // beaucoup de surfaces à deux faces (feuillages, grilles, toiles)
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;  // profondeur inversée
    if (shadow) {
        // Cartes d'ombres : profondeur classique, sans couleur ; les objets hors de la cascade côté
        // lumière sont ramenés sur son plan proche plutôt que coupés.
        depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        raster.depthClampEnable = context_.depthClampSupported() ? VK_TRUE : VK_FALSE;
        raster.depthBiasEnable = VK_TRUE;
        raster.depthBiasConstantFactor = 1.0f;
        raster.depthBiasSlopeFactor = 1.5f;
    }

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = shadow ? 0 : 1;
    blend.pAttachments = &blendAttachment;

    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    const VkFormat colorFormat = VulkanContext::kSceneFormat;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = shadow ? 0 : 1;
    rendering.pColorAttachmentFormats = &colorFormat;
    rendering.depthAttachmentFormat = VulkanContext::kDepthFormat;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = frag ? 2 : 1;
    info.pStages = stages;
    info.pVertexInputState = &vertexInput;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = layout_;

    VkPipeline pipeline;
    if (vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS)
        throw std::runtime_error("vkCreateGraphicsPipelines (wmo) a échoué");
    return pipeline;
}

void WmoRenderer::loaderLoop() {
    for (;;) {
        uint32_t id;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            id = queue_.front();
            queue_.pop_front();
            ++loading_;
        }
        Loaded result{id, loadWmo(id, [&](uint32_t f) { return storage_.read(f); })};
        std::lock_guard lock(mutex_);
        loaded_.push_back(std::move(result));
        --loading_;
    }
}

void WmoRenderer::acquireModel(uint32_t fileDataId) {
    auto [it, inserted] = models_.try_emplace(fileDataId);
    ++it->second.refs;
    if (!inserted) return;
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(fileDataId);
    }
    wake_.notify_one();
}

void WmoRenderer::releaseModel(uint32_t fileDataId) {
    auto it = models_.find(fileDataId);
    if (it == models_.end() || --it->second.refs > 0) return;
    if (it->second.loading) return;  // supprimé à l'arrivée du chargement (refs == 0)
    if (it->second.gpu) destroyModel(*it->second.gpu);
    models_.erase(it);
}

void WmoRenderer::destroyModel(GpuModel& model) {
    context_.destroyBufferDeferred(model.vertices);
    context_.destroyBufferDeferred(model.indices);
}

void WmoRenderer::addTile(int key, const std::vector<WmoPlacement>& placements) {
    removeTile(key);
    auto& ids = tiles_[key];
    for (const auto& p : placements) {
        auto [it, inserted] = instances_.try_emplace(p.uniqueId);
        Instance& instance = it->second;
        if (inserted) {
            instance.placement = p;
            instance.matrix = wmoPlacementMatrix(p);
            acquireModel(p.fileDataId);
        }
        ++instance.refs;
        ids.push_back(p.uniqueId);
    }
}

void WmoRenderer::removeTile(int key) {
    auto tile = tiles_.find(key);
    if (tile == tiles_.end()) return;
    for (uint32_t id : tile->second) {
        auto it = instances_.find(id);
        if (it == instances_.end() || --it->second.refs > 0) continue;
        if (it->second.doodadsAdded) doodads_.removeOwner(doodadOwner(id));
        if (it->second.collisionAdded && collision_) collision_->remove(CollisionWorld::kWmoKey | id);
        if (it->second.liquidAdded) {
            if (water_) water_->removeWater(CollisionWorld::kWmoKey | id);
            if (collision_) collision_->remove(CollisionWorld::kWmoWaterKey | id);
        }
        releaseModel(it->second.placement.fileDataId);
        instances_.erase(it);
    }
    tiles_.erase(tile);
}

void WmoRenderer::clear() {
    // Les chargements en cours se terminent et sont jetés à leur arrivée (refs == 0).
    while (!tiles_.empty()) removeTile(tiles_.begin()->first);
}

void WmoRenderer::update() {
    std::vector<Loaded> loaded;
    {
        std::lock_guard lock(mutex_);
        loaded = std::exchange(loaded_, {});
    }
    for (auto& result : loaded) {
        auto it = models_.find(result.fileDataId);
        if (it == models_.end()) continue;
        ModelEntry& entry = it->second;
        entry.loading = false;
        if (entry.refs <= 0) {
            models_.erase(it);
            continue;
        }
        if (result.model) {
            entry.doodads = std::move(result.model->doodads);
            entry.doodadSets = std::move(result.model->doodadSets);
            entry.lights = std::move(result.model->lights);
            entry.ambient = result.model->ambient;
            entry.lightenInteriors = (result.model->flags & 0x8) != 0;
            entry.doodadsKnown = true;
            entry.collision = std::make_shared<const CollisionMesh>(std::move(result.model->collision));
            entry.liquid = std::make_shared<const WaterMesh>(std::move(result.model->liquid));
            entry.liquidCollision = std::make_shared<const CollisionMesh>(std::move(result.model->liquidCollision));
        }
        if (result.model && !result.model->indices.empty()) entry.cpu = std::move(result.model);  // sinon illisible ou vide
    }

    // Décor des bâtiments dont le modèle vient d'arriver.
    for (auto& [uid, instance] : instances_) {
        if (instance.doodadsAdded) continue;
        auto modelIt = models_.find(instance.placement.fileDataId);
        if (modelIt != models_.end() && modelIt->second.doodadsKnown) addDoodads(uid, instance, modelIt->second);
    }

    // Liquides (MLIQ) des bâtiments dont le modèle est chargé : rendu dans le repère du viewer, et nage.
    for (auto& [uid, instance] : instances_) {
        if (instance.liquidAdded) continue;
        auto modelIt = models_.find(instance.placement.fileDataId);
        if (modelIt == models_.end() || !modelIt->second.doodadsKnown) continue;
        instance.liquidAdded = true;
        const ModelEntry& model = modelIt->second;
        if (!model.liquid || model.liquid->indices.empty()) continue;
        if (water_) {
            WaterMesh world = *model.liquid;
            for (auto& v : world.vertices) v.position = glm::vec3(instance.matrix * glm::vec4(v.position, 1.0f));
            water_->uploadWater(CollisionWorld::kWmoKey | uid, world);
        }
        if (collision_)
            collision_->add(CollisionWorld::kWmoWaterKey | uid, model.liquidCollision, instance.matrix, CollisionLayer::Water);
    }

    // Collisions des bâtiments dont le modèle est chargé.
    if (collision_)
        for (auto& [uid, instance] : instances_) {
            if (instance.collisionAdded) continue;
            auto modelIt = models_.find(instance.placement.fileDataId);
            if (modelIt == models_.end() || !modelIt->second.doodadsKnown) continue;
            collision_->add(CollisionWorld::kWmoKey | uid, modelIt->second.collision, instance.matrix,
                            CollisionLayer::Solid);
            instance.collisionAdded = true;
        }

    // Textures : le modèle n'est envoyé au GPU qu'une fois toutes ses textures prêtes, leurs slots
    // remplaçant alors les numéros de matériau dans les sommets.
    for (auto& [id, entry] : models_) {
        if (!entry.cpu) continue;
        WmoModel& m = *entry.cpu;
        std::vector<uint32_t> slots(m.materials.size(), TextureManager::kDefaultTexture);
        bool ready = true;
        for (const auto& batch : m.batches) {
            if (auto slot = textures_.diffuse(m.materials[batch.material].texture1))
                slots[batch.material] = *slot;
            else
                ready = false;
        }
        if (!ready) continue;

        for (auto& v : m.vertices) {
            const uint32_t material = v.flags >> kWmoVertexMaterialShift;
            const uint32_t slot = material < slots.size() ? slots[material] : TextureManager::kDefaultTexture;
            v.flags = (v.flags & 0xFFFFu) | (slot << kWmoVertexMaterialShift);
        }
        // Triangles opaques d'abord, puis ceux à test alpha : les cartes d'ombres dessinent les premiers
        // sans shader de fragments (le simple `discard` du second pipeline désactive le test de
        // profondeur anticipé, très coûteux sur une ville empilée comme Hurlevent).
        std::vector<uint32_t> ordered;
        ordered.reserve(m.indices.size());
        uint32_t opaqueCount = 0;
        for (bool alphaPass : {false, true}) {
            for (const auto& batch : m.batches) {
                if ((m.materials[batch.material].blendMode != 0) != alphaPass) continue;
                ordered.insert(ordered.end(), m.indices.begin() + batch.firstIndex,
                               m.indices.begin() + batch.firstIndex + batch.indexCount);
            }
            if (!alphaPass) opaqueCount = uint32_t(ordered.size());
        }
        GpuModel gpu;
        const VkDeviceSize vbSize = m.vertices.size() * sizeof(WmoVertex);
        const VkDeviceSize ibSize = ordered.size() * sizeof(uint32_t);
        gpu.vertices = context_.createStaticBuffer(m.vertices.data(), vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        gpu.indices = context_.createStaticBuffer(ordered.data(), ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        gpu.indexCount = uint32_t(ordered.size());
        gpu.opaqueCount = opaqueCount;
        gpu.boundsMin = m.boundsMin;
        gpu.boundsMax = m.boundsMax;
        gpu.ambient = m.ambient;
        entry.gpu = std::move(gpu);
        entry.cpu.reset();
    }
}

void WmoRenderer::addDoodads(uint32_t uniqueId, Instance& instance, const ModelEntry& model) {
    instance.doodadsAdded = true;
    std::vector<M2Instance> list;
    auto addSet = [&](size_t setIndex) {
        if (setIndex >= model.doodadSets.size()) return;
        const WmoDoodadSet& set = model.doodadSets[setIndex];
        for (uint32_t i = set.start; i < set.start + set.count && i < model.doodads.size(); ++i) {
            const WmoDoodad& d = model.doodads[i];
            if (d.fileDataId == 0) continue;
            M2Instance item{d.fileDataId, doodadKey(uniqueId, i), wmoDoodadMatrix(instance.matrix, d)};
            const glm::vec3 c(float((d.color >> 16) & 0xFF), float((d.color >> 8) & 0xFF), float(d.color & 0xFF));
            if (instance.placement.global || d.interior) item.light = interiorDoodadLight(model, d);
            list.push_back(item);
        }
    };
    addSet(0);  // jeu par défaut, toujours affiché
    if (instance.placement.doodadSet != 0) addSet(instance.placement.doodadSet);
    doodads_.addOwner(doodadOwner(uniqueId), list);
}

glm::vec4 WmoRenderer::interiorDoodadLight(const ModelEntry& model, const WmoDoodad& d) {
    // Intérieur (donjon, ou pièce d'un bâtiment) : comme ses murs, en espace gamma, couleur MODD x 2 (rôle
    // des couleurs de sommets MOCV) plus l'ambiance du bâtiment ; ni soleil ni ciel. Rendu en facteur
    // linéaire (le shader le repasse en gamma). Comme les couleurs de sommets, la couleur MODD n'est pas
    // doublée si le bâtiment les garde telles quelles (MOHD 0x8).
    const glm::vec3 c(float((d.color >> 16) & 0xFF), float((d.color >> 8) & 0xFF), float(d.color & 0xFF));
    const float scale = model.lightenInteriors ? 1.0f : 2.0f;
    const glm::vec3 g = glm::clamp(c / 255.0f * scale + glm::pow(model.ambient, glm::vec3(1.0f / 2.2f)), 0.0f, 1.5f);
    return glm::vec4(glm::pow(g, glm::vec3(2.2f)), 1.0f);
}

std::optional<glm::vec4> WmoRenderer::interiorLight(const glm::vec3& p) const {
    constexpr float kRadius = 8.0f;  // yards : au-delà, aucun doodad assez proche pour décider
    float best = kRadius * kRadius;
    std::optional<glm::vec4> light;
    for (const auto& [uid, instance] : instances_) {
        if (!instance.hasBounds || glm::any(glm::lessThan(p, instance.boundsMin - kRadius)) ||
            glm::any(glm::greaterThan(p, instance.boundsMax + kRadius)))
            continue;
        const auto it = models_.find(instance.placement.fileDataId);
        if (it == models_.end() || !it->second.doodadsKnown) continue;
        const ModelEntry& model = it->second;
        auto scan = [&](size_t setIndex) {
            if (setIndex >= model.doodadSets.size()) return;
            const WmoDoodadSet& set = model.doodadSets[setIndex];
            for (uint32_t i = set.start; i < set.start + set.count && i < model.doodads.size(); ++i) {
                const WmoDoodad& d = model.doodads[i];
                const glm::vec3 position(wmoDoodadMatrix(instance.matrix, d)[3]);
                const glm::vec3 delta = position - p;
                const float d2 = glm::dot(delta, delta);
                if (d2 >= best) continue;
                best = d2;
                if (instance.placement.global || d.interior) light = interiorDoodadLight(model, d);
                else light.reset();
            }
        };
        scan(0);
        if (instance.placement.doodadSet != 0) scan(instance.placement.doodadSet);
    }
    return light;
}

void WmoRenderer::collectLights(const glm::vec3& center, float radius, std::vector<PointLight>& out) const {
    for (const auto& [uid, instance] : instances_) {
        if (!instance.hasBounds) continue;
        // Bâtiment trop loin : sa boîte ne touche pas la sphère.
        const glm::vec3 nearest = glm::clamp(center, instance.boundsMin, instance.boundsMax);
        if (glm::distance(nearest, center) > radius) continue;
        auto it = models_.find(instance.placement.fileDataId);
        if (it == models_.end()) continue;
        const float scale = glm::length(glm::vec3(instance.matrix[0]));
        for (const WmoLight& l : it->second.lights) {
            // Lumières du jeu de doodads 0 (toujours affiché) et de celui du placement.
            if (l.doodadSet > 0 && uint32_t(l.doodadSet) != instance.placement.doodadSet) continue;
            const glm::vec3 p(instance.matrix * glm::vec4(l.position, 1.0f));
            if (glm::distance(p, center) > radius + l.attenEnd * scale) continue;
            out.push_back({p, l.attenStart * scale, l.color, l.attenEnd * scale});
        }
    }
}

size_t WmoRenderer::pendingCount() const {
    size_t count = 0;
    for (const auto& [id, entry] : models_) count += (entry.loading || entry.cpu) ? 1 : 0;
    return count;
}

bool WmoRenderer::collisionReady() const {
    {
        std::lock_guard lock(mutex_);
        if (!queue_.empty() || loading_ > 0 || !loaded_.empty()) return false;
    }
    for (const auto& [id, entry] : models_)
        if (entry.loading) return false;
    return true;
}

bool WmoRenderer::idle() const {
    {
        std::lock_guard lock(mutex_);
        if (!queue_.empty() || loading_ > 0 || !loaded_.empty()) return false;
    }
    for (const auto& [id, entry] : models_)
        if (entry.loading || entry.cpu) return false;
    return true;
}

void WmoRenderer::draw(VkCommandBuffer cmd, const TerrainDrawParams& params) {
    stats_ = {.shadowTriangles = stats_.shadowTriangles};  // compté par drawShadow(), plus tôt dans la frame
    stats_.instances = int(instances_.size());
    for (const auto& [id, entry] : models_) {
        stats_.models += entry.gpu ? 1 : 0;
        stats_.loadingModels += (entry.loading || entry.cpu) ? 1 : 0;
    }

    VkPipeline pipeline = (params.wireframe && pipelineWire_) ? pipelineWire_ : pipelineFill_;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    PushConstants push{};
    push.viewProj = params.viewProj;
    push.cameraPos = glm::vec4(params.cameraPos, params.fogStart);
    push.sunDir = glm::vec4(params.sunDirection, params.fogEnd);
    push.fogColor = glm::vec4(params.fogColor, params.fogPacked());
    push.params = glm::uvec4(params.textured ? 1u : 0u, 0, 0, 0);
    push.sunColor = glm::vec4(params.sunColor, 1.0f);
    push.lightAmbient = glm::vec4(params.ambientColor, 1.0f);
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    vkCmdPushConstants(cmd, layout_, stages, 0, sizeof(push), &push);
    VkDescriptorSet sets[2] = {textures_.descriptorSet(), params.shadowSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, params.shadowSet ? 2 : 1, sets, 0, nullptr);

    const auto planes = frustumSidePlanes(params.viewProj);
    for (auto& [uid, instance] : instances_) {
        auto modelIt = models_.find(instance.placement.fileDataId);
        if (modelIt == models_.end() || !modelIt->second.gpu) continue;
        const GpuModel& model = *modelIt->second.gpu;
        computeBounds(instance, model);
        if (!boxVisible(planes, instance.boundsMin, instance.boundsMax)) continue;
        // Au-delà du brouillard, le bâtiment est invisible.
        const glm::vec3 nearest = glm::clamp(params.cameraPos, instance.boundsMin, instance.boundsMax);
        if (glm::distance(nearest, params.cameraPos) > params.cullDistance) continue;

        vkCmdPushConstants(cmd, layout_, stages, kInstanceOffset, kInstanceSize, &instance.matrix);
        const glm::vec4 ambient(model.ambient, 1.0f);
        vkCmdPushConstants(cmd, layout_, stages, kAmbientOffset, sizeof(ambient), &ambient);
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &model.vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, model.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, model.indexCount, 1, 0, 0, 0);
        stats_.drawnTriangles += model.indexCount / 3;
        ++stats_.drawnInstances;
    }
}

void WmoRenderer::computeBounds(Instance& instance, const GpuModel& model) {
    if (instance.hasBounds) return;
    // Boîte du modèle transformée -> boîte englobante dans le repère du viewer.
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (int c = 0; c < 8; ++c) {
        const glm::vec3 corner((c & 1) ? model.boundsMax.x : model.boundsMin.x, (c & 2) ? model.boundsMax.y : model.boundsMin.y,
                               (c & 4) ? model.boundsMax.z : model.boundsMin.z);
        const glm::vec3 p = glm::vec3(instance.matrix * glm::vec4(corner, 1.0f));
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    instance.boundsMin = lo;
    instance.boundsMax = hi;
    instance.hasBounds = true;
}

void WmoRenderer::drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade, bool textured) {
    if (cascade.index == 0) stats_.shadowTriangles = 0;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineShadow_);
    PushConstants push{};
    push.viewProj = cascade.viewProj;
    push.params = glm::uvec4(textured ? 1u : 0u, 0, 0, 0);
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    vkCmdPushConstants(cmd, layout_, stages, 0, sizeof(push), &push);
    VkDescriptorSet set = textures_.descriptorSet();  // test alpha des grilles et feuillages
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);

    const auto planes = frustumSidePlanes(cascade.viewProj);
    shadowList_.clear();
    for (auto& [uid, instance] : instances_) {
        auto modelIt = models_.find(instance.placement.fileDataId);
        if (modelIt == models_.end() || !modelIt->second.gpu) continue;
        const GpuModel& model = *modelIt->second.gpu;
        computeBounds(instance, model);
        if (boxVisible(planes, instance.boundsMin, instance.boundsMax)) shadowList_.emplace_back(&instance, &model);
    }
    // Opaques sans shader de fragments, puis les surfaces à test alpha.
    for (bool alphaPass : {false, true}) {
        if (alphaPass) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineShadowAlpha_);
        for (const auto& [instance, model] : shadowList_) {
            const uint32_t first = alphaPass ? model->opaqueCount : 0;
            const uint32_t count = alphaPass ? model->indexCount - model->opaqueCount : model->opaqueCount;
            if (count == 0) continue;
            vkCmdPushConstants(cmd, layout_, stages, kInstanceOffset, kInstanceSize, &instance->matrix);
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &model->vertices.buffer, &offset);
            vkCmdBindIndexBuffer(cmd, model->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, count, 1, first, 0, 0);
            stats_.shadowTriangles += count / 3;
        }
    }
}

} // namespace wow
