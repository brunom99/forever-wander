#include "render/M2Renderer.hpp"

#include <bit>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "casc/CascStorage.hpp"
#include "render/Frustum.hpp"
#include "render/TextureManager.hpp"
#include "world/CollisionWorld.hpp"

namespace wow {
namespace {

struct PushConstants {
    glm::mat4 viewProj;
    glm::vec4 cameraPos;  // w = début du brouillard
    glm::vec4 sunDir;     // w = fin du brouillard
    glm::vec4 fogColor;
    glm::uvec4 params;    // x = 1 si texturé, y = mode de mélange de l'effet (0 : géométrie opaque)
    glm::vec4 sunColor;
    glm::vec4 ambient;
    glm::vec4 cameraRight;  // billboards
    glm::vec4 cameraUp;
    glm::vec4 batchColor;   // effets : couleur et transparence du batch
};
static_assert(sizeof(PushConstants) == 208);
constexpr uint32_t kBatchOffset = offsetof(PushConstants, params);

constexpr unsigned kLoaderThreads = 3;
// Particules : simulées pour les instances dessinées à moins de cette distance (yards).
constexpr float kParticleDistance = 120.0f;
constexpr size_t kMaxSprites = 32768;
// Un doodad plus petit que cette fraction de sa distance (environ 1 pixel sur 1600 à 75° de champ)
// n'est pas dessiné.
constexpr float kMinAngularSize = 0.004f;

} // namespace

M2Renderer::M2Renderer(VulkanContext& context, TextureManager& textures, const CascStorage& storage,
                       VkDescriptorSetLayout shadowLayout, VkDescriptorSetLayout sceneLayout,
                       const std::string& shaderDir)
    : context_(context), textures_(textures), storage_(storage) {
    VkDevice device = context_.device();
    // Set 2 : matrices des os (tampon en anneau, une frame par élément).
    VkDescriptorSetLayoutBinding boneBinding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo boneLayoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    boneLayoutInfo.bindingCount = 1;
    boneLayoutInfo.pBindings = &boneBinding;
    if (vkCreateDescriptorSetLayout(device, &boneLayoutInfo, nullptr, &boneLayout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreateDescriptorSetLayout (os des m2) a échoué");
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, uint32_t(boneSets_.size())};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = uint32_t(boneSets_.size());
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &bonePool_) != VK_SUCCESS)
        throw std::runtime_error("vkCreateDescriptorPool (os des m2) a échoué");
    std::array<VkDescriptorSetLayout, std::tuple_size_v<decltype(boneSets_)>> boneLayouts;
    boneLayouts.fill(boneLayout_);
    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = bonePool_;
    allocInfo.descriptorSetCount = uint32_t(boneSets_.size());
    allocInfo.pSetLayouts = boneLayouts.data();
    if (vkAllocateDescriptorSets(device, &allocInfo, boneSets_.data()) != VK_SUCCESS)
        throw std::runtime_error("vkAllocateDescriptorSets (os des m2) a échoué");
    for (size_t i = 0; i < boneSets_.size(); ++i) {
        boneBuffers_[i] = context_.createBuffer(VkDeviceSize(kMaxBones) * sizeof(glm::mat4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        VkDescriptorBufferInfo bufferInfo{boneBuffers_[i].buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = boneSets_[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfo;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    // Set 3 : copie de la profondeur de la scène (eau comprise), fondu des effets.
    VkDescriptorSetLayout setLayouts[4] = {textures_.layout(), shadowLayout, boneLayout_, sceneLayout};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 4;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(context_.device(), &layoutInfo, nullptr, &layout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreatePipelineLayout (m2) a échoué");

    VkShaderModule vert = context_.loadShader(shaderDir + "/m2.vert.spv");
    VkShaderModule frag = context_.loadShader(shaderDir + "/m2.frag.spv");
    VkShaderModule shadowFrag = context_.loadShader(shaderDir + "/m2_shadow.frag.spv");
    VkShaderModule effectFrag = context_.loadShader(shaderDir + "/m2_effect.frag.spv");
    pipelineFill_ = createPipeline(vert, frag, VK_POLYGON_MODE_FILL, 0);
    if (context_.wireframeSupported()) pipelineWire_ = createPipeline(vert, frag, VK_POLYGON_MODE_LINE, 0);
    for (uint32_t blend = 2; blend < effectPipelines_.size(); ++blend)
        effectPipelines_[blend] = createPipeline(vert, effectFrag, VK_POLYGON_MODE_FILL, blend);
    pipelineShadow_ = createPipeline(vert, VK_NULL_HANDLE, VK_POLYGON_MODE_FILL, 0, true);
    pipelineShadowAlpha_ = createPipeline(vert, shadowFrag, VK_POLYGON_MODE_FILL, 0, true);
    VkShaderModule grassVert = context_.loadShader(shaderDir + "/grass.vert.spv");
    pipelineGround_ = createPipeline(grassVert, frag, VK_POLYGON_MODE_FILL, 0, false, false, true);
    vkDestroyShaderModule(context_.device(), grassVert, nullptr);
    vkDestroyShaderModule(context_.device(), vert, nullptr);
    vkDestroyShaderModule(context_.device(), frag, nullptr);
    vkDestroyShaderModule(context_.device(), effectFrag, nullptr);
    vkDestroyShaderModule(context_.device(), shadowFrag, nullptr);
    VkShaderModule particleVert = context_.loadShader(shaderDir + "/particle.vert.spv");
    VkShaderModule particleFrag = context_.loadShader(shaderDir + "/particle.frag.spv");
    for (uint32_t blend = 2; blend < particlePipelines_.size(); ++blend)
        particlePipelines_[blend] = createPipeline(particleVert, particleFrag, VK_POLYGON_MODE_FILL, blend, false, true);
    vkDestroyShaderModule(context_.device(), particleVert, nullptr);
    vkDestroyShaderModule(context_.device(), particleFrag, nullptr);

    for (unsigned i = 0; i < kLoaderThreads; ++i) workers_.emplace_back([this] { loaderLoop(); });
}

M2Renderer::~M2Renderer() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (auto& worker : workers_) worker.join();
    clear();
    while (!ground_.empty()) removeGroundLayer(ground_.begin()->first);
    for (auto& [id, entry] : models_)
        if (entry.gpu) {
            context_.destroyBufferDeferred(entry.gpu->vertices);
            context_.destroyBufferDeferred(entry.gpu->indices);
        }
    for (auto& buffer : instanceBuffers_) context_.destroyBufferDeferred(buffer);
    for (auto& buffer : shadowBuffers_) context_.destroyBufferDeferred(buffer);
    for (auto& buffer : boneBuffers_) context_.destroyBufferDeferred(buffer);
    for (auto& buffer : particleBuffers_) context_.destroyBufferDeferred(buffer);
    VkDevice device = context_.device();
    for (VkPipeline p : particlePipelines_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    if (bonePool_) vkDestroyDescriptorPool(device, bonePool_, nullptr);
    if (boneLayout_) vkDestroyDescriptorSetLayout(device, boneLayout_, nullptr);
    if (pipelineFill_) vkDestroyPipeline(device, pipelineFill_, nullptr);
    if (pipelineGround_) vkDestroyPipeline(device, pipelineGround_, nullptr);
    if (pipelineWire_) vkDestroyPipeline(device, pipelineWire_, nullptr);
    if (pipelineShadow_) vkDestroyPipeline(device, pipelineShadow_, nullptr);
    if (pipelineShadowAlpha_) vkDestroyPipeline(device, pipelineShadowAlpha_, nullptr);
    for (VkPipeline p : effectPipelines_)
        if (p) vkDestroyPipeline(device, p, nullptr);
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
}

VkPipeline M2Renderer::createPipeline(VkShaderModule vert, VkShaderModule frag, VkPolygonMode mode, uint32_t blendMode,
                                      bool shadow, bool particles, bool ground) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkVertexInputBindingDescription bindings[] = {
        {0, sizeof(M2Vertex), VK_VERTEX_INPUT_RATE_VERTEX},
        {1, sizeof(InstanceData), VK_VERTEX_INPUT_RATE_INSTANCE},
    };
    VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(M2Vertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(M2Vertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(M2Vertex, uv)},
        {3, 0, VK_FORMAT_R32_UINT, offsetof(M2Vertex, flags)},
        {4, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
        {5, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 16},
        {6, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 32},
        {7, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 48},
        {8, 1, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(InstanceData, tint)},
        {9, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(M2Vertex, pivot)},
        {10, 0, VK_FORMAT_R8G8B8A8_UINT, offsetof(M2Vertex, bones)},
        {11, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(M2Vertex, weights)},
        {12, 1, VK_FORMAT_R32_UINT, offsetof(InstanceData, boneOffset)},
        {13, 1, VK_FORMAT_R32_UINT, offsetof(InstanceData, uvOffset)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = uint32_t(std::size(bindings));
    vertexInput.pVertexBindingDescriptions = bindings;
    vertexInput.vertexAttributeDescriptionCount = uint32_t(std::size(attributes));
    vertexInput.pVertexAttributeDescriptions = attributes;
    // Particules : un sprite par instance, 4 sommets générés par le shader.
    VkVertexInputBindingDescription particleBinding{0, sizeof(ParticleSprite), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription particleAttributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ParticleSprite, position)},
        {1, 0, VK_FORMAT_R32_SFLOAT, offsetof(ParticleSprite, rotation)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ParticleSprite, size)},
        {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ParticleSprite, color)},
        {4, 0, VK_FORMAT_R32_UINT, offsetof(ParticleSprite, slotFlags)},
        {5, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleSprite, uv)},
        {6, 0, VK_FORMAT_R32_UINT, offsetof(ParticleSprite, slots23)},
        {7, 0, VK_FORMAT_R32_SFLOAT, offsetof(ParticleSprite, alphaCutoff)},
        {8, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ParticleSprite, mult)},
        {9, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(ParticleSprite, texPos)},
        {10, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(ParticleSprite, texScale)},
        {11, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(ParticleSprite, axis)},
    };
    // Herbes : instances compactes (pied du brin, lacet et échelle).
    VkVertexInputBindingDescription groundBindings[] = {
        {0, sizeof(M2Vertex), VK_VERTEX_INPUT_RATE_VERTEX},
        {1, sizeof(GroundInstance), VK_VERTEX_INPUT_RATE_INSTANCE},
    };
    VkVertexInputAttributeDescription groundAttributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(M2Vertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(M2Vertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(M2Vertex, uv)},
        {3, 0, VK_FORMAT_R32_UINT, offsetof(M2Vertex, flags)},
        {4, 1, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {5, 1, VK_FORMAT_R32_UINT, offsetof(GroundInstance, packed)},
    };
    if (ground) {
        vertexInput.pVertexBindingDescriptions = groundBindings;
        vertexInput.vertexAttributeDescriptionCount = uint32_t(std::size(groundAttributes));
        vertexInput.pVertexAttributeDescriptions = groundAttributes;
    }
    if (particles) {
        vertexInput.vertexBindingDescriptionCount = 1;
        vertexInput.pVertexBindingDescriptions = &particleBinding;
        vertexInput.vertexAttributeDescriptionCount = uint32_t(std::size(particleAttributes));
        vertexInput.pVertexAttributeDescriptions = particleAttributes;
    }

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = particles ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = mode;
    raster.cullMode = VK_CULL_MODE_NONE;  // feuillages et herbes à deux faces
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = blendMode == 0 ? VK_TRUE : VK_FALSE;  // les effets ne masquent rien
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;  // profondeur inversée
    if (shadow) {
        // Cartes d'ombres : profondeur classique, sans couleur ; objets hors cascade ramenés sur son
        // plan proche.
        depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        raster.depthClampEnable = context_.depthClampSupported() ? VK_TRUE : VK_FALSE;
        raster.depthBiasEnable = VK_TRUE;
        raster.depthBiasConstantFactor = 1.0f;
        raster.depthBiasSlopeFactor = 1.5f;
    }

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    if (blendMode != 0) {
        // Modes de mélange des M2 (M2Blend) ; l'alpha de la cible n'est pas utilisé.
        VkBlendFactor src = VK_BLEND_FACTOR_SRC_ALPHA, dst = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        switch (blendMode) {
        case 3: src = VK_BLEND_FACTOR_ONE; dst = VK_BLEND_FACTOR_ONE; break;              // additif sans alpha
        case 4: src = VK_BLEND_FACTOR_SRC_ALPHA; dst = VK_BLEND_FACTOR_ONE; break;        // additif
        case 5: src = VK_BLEND_FACTOR_DST_COLOR; dst = VK_BLEND_FACTOR_ZERO; break;       // modulé
        case 6: src = VK_BLEND_FACTOR_DST_COLOR; dst = VK_BLEND_FACTOR_SRC_COLOR; break;  // modulé x2
        case 7: src = VK_BLEND_FACTOR_ONE; dst = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; break;
        default: break;                                                                   // 2 : alpha
        }
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = src;
        blendAttachment.dstColorBlendFactor = dst;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    } else {
        blendAttachment.colorWriteMask |= VK_COLOR_COMPONENT_A_BIT;
    }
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
        throw std::runtime_error("vkCreateGraphicsPipelines (m2) a échoué");
    return pipeline;
}

void M2Renderer::loaderLoop() {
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
        ModelVariant source{id, 0, 0, {}, {}, {}};
        {
            std::lock_guard lock(mutex_);
            if (auto it = variants_.find(id); it != variants_.end()) source = it->second;
        }
        Loaded result{id, loadM2(source.fileDataId, [&](uint32_t f) { return storage_.read(f); }, source.animationId,
                                 source.variation, source.skins, source.wings, source.look.get()),
                      (uint64_t(source.fileDataId) << 32) | (uint64_t(source.animationId) << 16) | source.variation};
        std::lock_guard lock(mutex_);
        loaded_.push_back(std::move(result));
        --loading_;
    }
}

void M2Renderer::addOwner(uint64_t owner, const std::vector<M2Instance>& list) {
    removeOwner(owner);
    auto& keys = owners_[owner];
    keys.reserve(list.size());
    for (const auto& item : list) {
        if (item.fileDataId == 0) continue;
        keys.push_back(item.key);
        if (auto it = instanceIndex_.find(item.key); it != instanceIndex_.end()) {
            ++instances_[it->second].refs;
            continue;
        }
        ModelEntry& model = acquireModel(item.fileDataId);
        Instance instance{item.key, &model, item.fileDataId, item.matrix, item.light,
                          glm::length(glm::vec3(item.matrix[0])), 1};
        instance.phase = uint32_t((item.key * 0x9E3779B97F4A7C15ull) >> 40);
        instance.collision = item.collision;
        if (item.parent) {
            instance.parent = item.parent;
            instance.attachment = item.attachment;
            instance.local = item.matrix;
            instance.detached = true;  // placé à la prochaine image
            instance.collision = false;
            ++attachedCount_;
        }
        instanceIndex_[item.key] = instances_.size();
        ++instancesVersion_;
        collisionPending_ = true;  // modèle déjà chargé : ajouté à la prochaine mise à jour
        instances_.push_back(instance);
    }
}

void M2Renderer::addModelVariant(uint32_t id, uint32_t fileDataId, uint16_t animationId, uint16_t variation,
                                 const CreatureSkins& skins, const CreatureWingSounds& wings,
                                 std::shared_ptr<const CharacterLook> look) {
    std::lock_guard lock(mutex_);
    variants_[id] = {fileDataId, animationId, variation, skins, wings, std::move(look)};
}

void M2Renderer::setInstanceHidden(uint64_t key, bool hidden) {
    if (auto it = instanceIndex_.find(key); it != instanceIndex_.end()) instances_[it->second].hidden = hidden;
}

void M2Renderer::setInstanceBlend(uint64_t key, uint32_t otherModel, float weight) {
    auto it = instanceIndex_.find(key);
    if (it == instanceIndex_.end()) return;
    Instance& instance = instances_[it->second];
    instance.blendModel = otherModel;
    instance.blendWeight = std::clamp(weight, 0.0f, 1.0f);
}

uint32_t M2Renderer::blendedPoseOf(ModelEntry& model, Instance& instance) {
    if (instance.blendFrame == frame_) return instance.blendOffset;
    instance.blendFrame = frame_;
    instance.blendOffset = kNoBones;
    const GpuModel& gpu = *model.gpu;
    auto other = models_.find(instance.blendModel);
    const GpuModel* og = other != models_.end() && other->second.gpu ? &*other->second.gpu : nullptr;
    if (!animate_ || !gpu.skinned || !og || !og->animation ||
        og->animation->bones.size() != gpu.animation->bones.size()) {
        const uint32_t offset = poseOf(model);  // autre modèle pas prêt : pose seule
        if (offset == kNoBones) return kNoBones;
        return instance.blendOffset = offset + (instance.phase % gpu.variants) * uint32_t(gpu.animation->bones.size());
    }
    const uint32_t boneCount = uint32_t(gpu.animation->bones.size());
    if (boneWrite_ + boneCount > kMaxBones) return kNoBones;
    gpu.animation->computeBlendedBones(sequenceTime(gpu, instance.phase % gpu.variants), *og->animation,
                                       sequenceTime(*og, instance.phase % og->variants), instance.blendWeight,
                                       animationMs_, static_cast<glm::mat4*>(boneBuffers_[boneRing_].mapped) + boneWrite_);
    instance.blendOffset = boneWrite_;
    boneWrite_ += boneCount;
    stats_.bones = int(boneWrite_);
    return instance.blendOffset;
}

std::optional<glm::vec3> M2Renderer::instanceTop(uint64_t key) const {
    auto it = instanceIndex_.find(key);
    if (it == instanceIndex_.end()) return std::nullopt;
    const Instance& instance = instances_[it->second];
    const auto& gpu = instance.model->gpu;
    if (!gpu || instance.hidden) return std::nullopt;
    const glm::vec3 base = glm::vec3(instance.matrix * glm::vec4(gpu->center.x, 0.0f, gpu->center.z, 1.0f));
    const glm::vec3 top = glm::vec3(instance.matrix * glm::vec4(gpu->center.x, gpu->top, gpu->center.z, 1.0f));
    return glm::vec3(base.x, std::max(base.y, top.y), base.z);
}

bool M2Renderer::moveInstance(uint64_t key, const glm::mat4& matrix) {
    auto it = instanceIndex_.find(key);
    if (it == instanceIndex_.end()) return false;
    Instance& instance = instances_[it->second];
    instance.matrix = matrix;
    instance.scale = glm::length(glm::vec3(matrix[0]));
    instance.hasBounds = false;  // modèle pas encore prêt : sphère calculée au premier dessin
    if (const auto& gpu = instance.model->gpu) {
        const glm::vec3 c = glm::vec3(matrix * glm::vec4(gpu->center, 1.0f));
        instance.cx = c.x;
        instance.cy = c.y;
        instance.cz = c.z;
        instance.radius = gpu->radius * instance.scale;
        instance.hasBounds = true;
    }
    return true;
}

void M2Renderer::setInstanceLight(uint64_t key, const glm::vec4& light) {
    if (auto it = instanceIndex_.find(key); it != instanceIndex_.end()) instances_[it->second].light = light;
}

bool M2Renderer::setInstanceModel(uint64_t key, uint32_t modelId) {
    auto it = instanceIndex_.find(key);
    if (it == instanceIndex_.end()) return false;
    Instance& instance = instances_[it->second];
    if (instance.fileDataId == modelId) return true;
    auto target = models_.find(modelId);
    if (target == models_.end() || !target->second.gpu) return false;  // pas prêt (voir retainModel)
    const uint32_t old = instance.fileDataId;
    ++target->second.refs;
    instance.model = &target->second;
    instance.fileDataId = modelId;
    moveInstance(key, instance.matrix);  // sphère englobante du nouveau modèle
    ++instancesVersion_;
    releaseModel(old);
    return true;
}

void M2Renderer::removeInstance(uint64_t key) {
    auto it = instanceIndex_.find(key);
    if (it == instanceIndex_.end()) return;
    const size_t index = it->second;
    if (--instances_[index].refs > 0) return;

    const uint32_t fdid = instances_[index].fileDataId;
    if (instances_[index].parent) --attachedCount_;
    if (instances_[index].collisionAdded && collision_) collision_->remove(instances_[index].key);
    instanceIndex_.erase(it);
    ++instancesVersion_;
    if (index + 1 != instances_.size()) {  // retrait par échange avec la dernière
        instances_[index] = instances_.back();
        instanceIndex_[instances_[index].key] = index;
    }
    instances_.pop_back();
    releaseModel(fdid);
}

M2Renderer::ModelEntry& M2Renderer::acquireModel(uint32_t fileDataId) {
    auto [modelIt, inserted] = models_.try_emplace(fileDataId);
    ++modelIt->second.refs;
    if (inserted) {
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(fileDataId);
        }
        wake_.notify_one();
    }
    return modelIt->second;
}

void M2Renderer::releaseModel(uint32_t fileDataId) {
    auto modelIt = models_.find(fileDataId);
    if (modelIt == models_.end() || --modelIt->second.refs > 0 || modelIt->second.loading) return;
    if (modelIt->second.gpu) {
        context_.destroyBufferDeferred(modelIt->second.gpu->vertices);
        context_.destroyBufferDeferred(modelIt->second.gpu->indices);
    }
    models_.erase(modelIt);
}

void M2Renderer::addGroundLayer(uint64_t owner, GroundLayer layer) {
    removeGroundLayer(owner);
    if (layer.empty()) return;
    GroundTile tile;
    tile.models = std::move(layer.models);
    for (uint32_t id : tile.models) acquireModel(id);
    tile.instances = context_.createStaticBuffer(layer.instances.data(), layer.instances.size() * sizeof(GroundInstance),
                                                 VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    tile.ranges = std::move(layer.ranges);
    tile.bounds = layer.chunkBounds;
    tile.count = layer.instances.size();
    stats_.groundStored += tile.count;
    ground_.emplace(owner, std::move(tile));
}

void M2Renderer::removeGroundLayer(uint64_t owner) {
    auto it = ground_.find(owner);
    if (it == ground_.end()) return;
    context_.destroyBufferDeferred(it->second.instances);
    for (uint32_t id : it->second.models) releaseModel(id);
    stats_.groundStored -= it->second.count;
    ground_.erase(it);
}

void M2Renderer::drawGround(VkCommandBuffer cmd, const TerrainDrawParams& params) {
    stats_.groundInstances = stats_.groundDrawCalls = 0;
    if (!groundOn_ || ground_.empty() || groundDensity_ <= 0.0f || params.wireframe) return;
    beginFrame(params.time);
    auto planes = frustumSidePlanes(params.viewProj);
    for (auto& p : planes) p /= glm::length(glm::vec3(p));
    const float maxDistance = std::min(groundDistance_, params.cullDistance);
    const float fade = std::min(groundFade_, maxDistance - 1.0f);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineGround_);
    PushConstants push{};
    push.viewProj = params.viewProj;
    push.cameraPos = glm::vec4(params.cameraPos, params.fogStart);
    push.sunDir = glm::vec4(params.sunDirection, params.fogEnd);
    push.fogColor = glm::vec4(params.fogColor, params.fogPacked());
    push.params = glm::uvec4(params.textured ? 1u : 0u, 0, 0, 0);
    push.sunColor = glm::vec4(params.sunColor, 1.0f);
    push.ambient = glm::vec4(params.ambientColor, 1.0f);
    push.cameraRight = glm::vec4(params.cameraRight, fade);
    push.cameraUp = glm::vec4(params.cameraUp, maxDistance);
    push.batchColor = glm::vec4(std::fmod(params.time, 3600.0f), animate_ ? 0.12f : 0.0f, 0.0f, 0.0f);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    VkDescriptorSet sets[2] = {textures_.descriptorSet(), params.shadowSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, params.shadowSet ? 2 : 1, sets, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &boneSets_[boneRing_], 0, nullptr);

    const glm::vec3 cam = params.cameraPos;
    VkDeviceSize zero = 0;
    const GpuModel* bound = nullptr;
    for (auto& [owner, tile] : ground_) {
        bool tileBound = false;
        int visibleChunk = -1, culledChunk = -1;
        for (const GroundRange& range : tile.ranges) {
            if (range.chunk == culledChunk) continue;
            if (range.chunk != visibleChunk) {
                const glm::vec4& b = tile.bounds[range.chunk];
                const float dx = b.x - cam.x, dz = b.z - cam.z;
                bool inside = std::sqrt(dx * dx + dz * dz) - b.w < maxDistance;
                for (size_t p = 0; inside && p < planes.size(); ++p)
                    inside = planes[p].x * b.x + planes[p].y * b.y + planes[p].z * b.z + planes[p].w >= -b.w;
                if (!inside) {
                    culledChunk = range.chunk;
                    continue;
                }
                visibleChunk = range.chunk;
            }
            auto modelIt = models_.find(tile.models[range.model]);
            if (modelIt == models_.end() || !modelIt->second.gpu || modelIt->second.gpu->indexCount == 0) continue;
            const GpuModel& gpu = *modelIt->second.gpu;
            const uint32_t count = uint32_t(float(range.count) * groundDensity_ + 0.5f);
            if (count == 0) continue;
            if (!tileBound) {
                vkCmdBindVertexBuffers(cmd, 1, 1, &tile.instances.buffer, &zero);
                tileBound = true;
            }
            if (bound != &gpu) {
                vkCmdBindVertexBuffers(cmd, 0, 1, &gpu.vertices.buffer, &zero);
                vkCmdBindIndexBuffer(cmd, gpu.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
                bound = &gpu;
            }
            vkCmdDrawIndexed(cmd, gpu.indexCount, count, 0, 0, range.first);
            ++stats_.groundDrawCalls;
            stats_.groundInstances += int(count);
        }
    }
}

void M2Renderer::removeOwner(uint64_t owner) {
    auto it = owners_.find(owner);
    if (it == owners_.end()) return;
    for (uint64_t key : it->second) removeInstance(key);
    owners_.erase(it);
}

void M2Renderer::clear() {
    while (!owners_.empty()) removeOwner(owners_.begin()->first);
}

void M2Renderer::update() {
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
        entry.poseKey = result.poseKey;
        if (entry.refs <= 0) {
            models_.erase(it);
            continue;
        }
        if (result.model) {
            entry.collision = std::make_shared<const CollisionMesh>(std::move(result.model->collision));
            collisionPending_ = true;
        }
        if (result.model && (!result.model->indices.empty() || !result.model->emitters.empty() ||
                             !result.model->sounds.empty() || !result.model->lights.empty()))
            entry.cpu = std::move(result.model);
    }

    // Collisions des instances dont le modèle vient d'arriver.
    if (collision_ && collisionPending_) {
        collisionPending_ = false;
        for (auto& inst : instances_) {
            if (inst.collisionAdded || !inst.model->collision || !inst.collision) continue;
            inst.collisionAdded = true;
            if (!inst.model->collision->empty())
                collision_->add(inst.key, inst.model->collision, inst.matrix, CollisionLayer::Solid);
        }
    }

    // Envoi au GPU une fois toutes les textures du modèle prêtes (slots inscrits dans les sommets).
    for (auto& [id, entry] : models_) {
        if (!entry.cpu) continue;
        M2Model& m = *entry.cpu;
        std::vector<uint32_t> slots(m.textures.size(), TextureManager::kDefaultTexture);
        bool ready = true;
        for (size_t t = 0; t < m.textures.size(); ++t) {
            if (auto slot = textures_.diffuse(m.textures[t])) slots[t] = *slot;
            else ready = false;
        }
        if (!ready) continue;
        for (auto& v : m.vertices) {
            const uint32_t local = v.flags >> kM2VertexTextureShift;
            const uint32_t slot = local < slots.size() ? slots[local] : TextureManager::kDefaultTexture;
            v.flags = (v.flags & 0xFFFFu) | (slot << kM2VertexTextureShift);
            if (textures_.distanceAlpha(slot)) v.flags |= kM2VertexDistanceAlpha;
        }
        GpuModel gpu;
        if (m.vertices.empty()) {
            // Modèle sans géométrie (émetteurs, sons) : tampons minimaux, jamais dessinés.
            m.vertices.emplace_back();
            m.indices.push_back(0);
        }
        const VkDeviceSize vbSize = m.vertices.size() * sizeof(M2Vertex);
        const VkDeviceSize ibSize = m.indices.size() * sizeof(uint32_t);
        gpu.vertices = context_.createStaticBuffer(m.vertices.data(), vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        gpu.indices = context_.createStaticBuffer(m.indices.data(), ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        gpu.indexCount = m.opaqueIndexCount;
        for (uint32_t i = 0; i < m.opaqueIndexCount && !gpu.alphaTested; ++i)
            gpu.alphaTested = (m.vertices[m.indices[i]].flags & kM2VertexAlphaTest) != 0;
        gpu.effects = m.effects;
        gpu.center = (m.boundsMin + m.boundsMax) * 0.5f;
        gpu.radius = m.radius;
        gpu.top = m.boundsMax.y;
        gpu.animation = m.animation;
        if (m.animation) {
            gpu.skinned = !m.animation->bones.empty();
            gpu.variants = m.animation->sequenceTracks ? 4 : 1;
        }
        gpu.sounds = std::move(m.sounds);
        gpu.attachments = std::move(m.attachments);
        if (!gpu.sounds.empty()) ++instancesVersion_;
        gpu.emitters = std::move(m.emitters);
        auto toSlot = [&](uint32_t index) {
            return index < slots.size() ? slots[index] : TextureManager::kDefaultTexture;
        };
        for (auto& emitter : gpu.emitters) {
            emitter.texture = toSlot(emitter.texture);
            if (emitter.multiTexture != 0) {
                emitter.texture2 = toSlot(emitter.texture2);
                emitter.texture3 = toSlot(emitter.texture3);
            }
        }
        entry.gpu = std::move(gpu);
        entry.cpu.reset();
    }
}

size_t M2Renderer::pendingCount() const {
    size_t count = 0;
    for (const auto& [id, entry] : models_) count += (entry.loading || entry.cpu) ? 1 : 0;
    return count;
}

bool M2Renderer::collisionReady() const {
    {
        std::lock_guard lock(mutex_);
        if (!queue_.empty() || loading_ > 0 || !loaded_.empty()) return false;
    }
    if (collisionPending_) return false;
    for (const auto& [id, entry] : models_)
        if (entry.loading) return false;
    return true;
}

bool M2Renderer::idle() const {
    {
        std::lock_guard lock(mutex_);
        if (!queue_.empty() || loading_ > 0 || !loaded_.empty()) return false;
    }
    for (const auto& [id, entry] : models_)
        if (entry.loading || entry.cpu) return false;
    return true;
}

void M2Renderer::beginFrame(float time) {
    if (context_.frameNumber() == frame_) return;
    frame_ = context_.frameNumber();
    const size_t groundStored = stats_.groundStored;
    stats_ = {};
    stats_.groundStored = groundStored;
    frameDt_ = lastTime_ < 0.0f ? 0.0f : std::clamp(time - lastTime_, 0.0f, 0.1f);
    lastTime_ = time;
    animationMs_ = uint64_t(double(time) * 1000.0);
    boneRing_ = (boneRing_ + 1) % boneBuffers_.size();
    boneWrite_ = 0;
    particleSources_.clear();
    if (attachedCount_ > 0) updateAttachments();
}

void M2Renderer::updateAttachments() {
    for (Instance& child : instances_) {
        if (!child.parent) continue;
        child.detached = true;
        const auto parentIt = instanceIndex_.find(child.parent);
        if (parentIt == instanceIndex_.end()) continue;
        Instance& parent = instances_[parentIt->second];
        ModelEntry& model = *parent.model;
        if (!model.gpu || parent.hidden) continue;
        const GpuModel& gpu = *model.gpu;
        const auto attachment = std::find_if(gpu.attachments.begin(), gpu.attachments.end(),
                                             [&](const M2Attachment& a) { return a.id == child.attachment; });
        if (attachment == gpu.attachments.end()) continue;
        // Os du point d'attache dans la pose de l'image (celle de la variante du parent), sinon au repos.
        glm::mat4 bone(1.0f);
        if (gpu.skinned && poseOf(model) != kNoBones) {
            const SharedPose& shared = sharedPoses_[model.poseKey];
            const size_t boneCount = gpu.animation->bones.size();
            const size_t index = size_t(parent.phase % gpu.variants) * boneCount + attachment->bone;
            if (attachment->bone < boneCount && index < shared.pose.size()) bone = shared.pose[index];
        }
        child.matrix = parent.matrix * bone * glm::translate(glm::mat4(1.0f), attachment->position) * child.local;
        child.light = parent.light;
        child.scale = glm::length(glm::vec3(child.matrix[0]));
        child.hasBounds = false;
        if (const auto& childGpu = child.model->gpu) {
            const glm::vec3 c = glm::vec3(child.matrix * glm::vec4(childGpu->center, 1.0f));
            child.cx = c.x;
            child.cy = c.y;
            child.cz = c.z;
            child.radius = childGpu->radius * child.scale;
            child.hasBounds = true;
        }
        child.detached = false;
    }
}

void M2Renderer::collectSounds(const glm::vec3& center, float radius, std::vector<DoodadSound>& out) {
    // Instances dont le modèle a des sons : liste refaite quand les instances ou les modèles changent.
    if (soundListVersion_ != instancesVersion_) {
        soundListVersion_ = instancesVersion_;
        soundInstances_.clear();
        for (uint32_t i = 0; i < uint32_t(instances_.size()); ++i)
            if (instances_[i].model->gpu && !instances_[i].model->gpu->sounds.empty()) soundInstances_.push_back(i);
    }
    const float r2 = radius * radius;
    for (uint32_t index : soundInstances_) {
        const Instance& instance = instances_[index];
        if (instance.hidden) continue;  // allures de la monture non affichées
        const ModelEntry* model = instance.model;
        const glm::vec3 origin(instance.matrix[3]);
        const glm::vec3 delta = origin - center;
        if (glm::dot(delta, delta) > r2) continue;
        const GpuModel& gpu = *model->gpu;
        const uint32_t variant = instance.phase % gpu.variants;
        for (size_t e = 0; e < gpu.sounds.size(); ++e) {
            const M2SoundEvent& ev = gpu.sounds[e];
            uint32_t time = 0;
            if (ev.period) {
                // Séquence « Stand » : même décalage que la pose de l'instance ; séquence globale : temps absolu.
                const bool sequence = gpu.animation && ev.period == gpu.animation->duration;
                time = sequence && animate_ ? sequenceTime(gpu, variant) % ev.period : uint32_t(animationMs_ % ev.period);
            }
            out.push_back({instance.key * 31 + e, glm::vec3(instance.matrix * glm::vec4(ev.position, 1.0f)), &ev, time});
        }
    }
}

uint32_t M2Renderer::sequenceTime(const GpuModel& model, uint32_t variant) const {
    const uint32_t duration = model.animation ? model.animation->duration : 0;
    if (duration == 0) return 0;
    return uint32_t((animationMs_ + uint64_t(variant) * duration / model.variants) % duration);
}

uint32_t M2Renderer::textureMatricesOf(ModelEntry& model) {
    const GpuModel& gpu = *model.gpu;
    if (!animate_ || !gpu.animation || gpu.animation->textureTransforms.empty()) return kNoBones;
    if (model.uvFrame == frame_) return model.uvOffset;
    model.uvFrame = frame_;
    model.uvOffset = kNoBones;
    const uint32_t count = uint32_t(gpu.animation->textureTransforms.size());
    if (boneWrite_ + count > kMaxBones) return kNoBones;
    gpu.animation->computeTextureMatrices(sequenceTime(gpu, 0), animationMs_,
                                          static_cast<glm::mat4*>(boneBuffers_[boneRing_].mapped) + boneWrite_);
    model.uvOffset = boneWrite_;
    boneWrite_ += count;
    stats_.bones = int(boneWrite_);
    return model.uvOffset;
}

uint32_t M2Renderer::poseOf(ModelEntry& model) {
    const GpuModel& gpu = *model.gpu;
    if (!animate_ || !gpu.skinned) return kNoBones;
    if (model.poseFrame == frame_) return model.poseOffset;
    model.poseFrame = frame_;
    model.poseOffset = kNoBones;
    const uint32_t boneCount = uint32_t(gpu.animation->bones.size());
    const uint32_t total = boneCount * gpu.variants;
    SharedPose& shared = sharedPoses_[model.poseKey];
    if (shared.frame == frame_ && shared.total == total) return model.poseOffset = shared.offset;
    shared.frame = frame_;
    shared.total = total;
    shared.offset = kNoBones;
    shared.pose.resize(total);
    for (uint32_t v = 0; v < gpu.variants; ++v)
        gpu.animation->computeBones(sequenceTime(gpu, v), animationMs_, &shared.pose[size_t(v) * boneCount]);
    ++stats_.animatedModels;
    if (boneWrite_ + total > kMaxBones) return kNoBones;  // tampon plein : pose de repos
    std::memcpy(static_cast<glm::mat4*>(boneBuffers_[boneRing_].mapped) + boneWrite_, shared.pose.data(),
                size_t(total) * sizeof(glm::mat4));
    model.poseOffset = shared.offset = boneWrite_;
    boneWrite_ += total;
    stats_.bones = int(boneWrite_);
    return model.poseOffset;
}

void M2Renderer::draw(VkCommandBuffer cmd, const TerrainDrawParams& params) {
    beginFrame(params.time);
    const auto start = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point start;
        float& out;
        ~Timer() { out = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count(); }
    };
    stats_.models = stats_.loadingModels = 0;
    effectRanges_.clear();
    Timer timer{start, stats_.cpuMs};
    stats_.instances = int(instances_.size());
    for (const auto& [id, entry] : models_) {
        stats_.models += entry.gpu ? 1 : 0;
        stats_.loadingModels += (entry.loading || entry.cpu) ? 1 : 0;
    }

    // Tri des instances visibles par modèle.
    auto planes = frustumSidePlanes(params.viewProj);
    for (auto& p : planes) p /= glm::length(glm::vec3(p));
    drawList_.clear();
    size_t visibleCount = 0;
    const float camX = params.cameraPos.x, camY = params.cameraPos.y, camZ = params.cameraPos.z;
    const float maxDistance = params.cullDistance;
    // Boucle chaude (des dizaines de milliers d'instances) : en flottants simples, pour rester
    // rapide aussi en Debug.
    for (uint32_t index = 0; index < uint32_t(instances_.size()); ++index) {
        Instance& instance = instances_[index];
        ModelEntry* model = instance.model;
        if (!model->gpu || instance.hidden || instance.detached) continue;
        if (!instance.hasBounds) {
            const glm::vec3 c = glm::vec3(instance.matrix * glm::vec4(model->gpu->center, 1.0f));
            instance.cx = c.x;
            instance.cy = c.y;
            instance.cz = c.z;
            instance.radius = model->gpu->radius * instance.scale;
            instance.hasBounds = true;
        }
        const float dx = instance.cx - camX, dy = instance.cy - camY, dz = instance.cz - camZ;
        const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float radius = instance.radius;
        if (distance - radius > maxDistance || radius < distance * kMinAngularSize) continue;
        bool inside = true;
        for (const auto& p : planes)
            if (p.x * instance.cx + p.y * instance.cy + p.z * instance.cz + p.w < -radius) {
                inside = false;
                break;
            }
        if (!inside) continue;
        if (model->visible.empty()) {
            drawList_.push_back(model);
            model->nearest = distance;
        }
        model->nearest = std::min(model->nearest, distance);
        model->visible.emplace_back(distance, index);
        ++visibleCount;
    }
    if (visibleCount == 0) return;
    // De l'avant vers l'arrière : le test de profondeur rejette tôt les fragments cachés (le feuillage
    // alpha-testé, très superposé, coûte cher sinon).
    std::sort(drawList_.begin(), drawList_.end(), [](const ModelEntry* a, const ModelEntry* b) { return a->nearest < b->nearest; });

    // Copie dans le tampon d'instances de cette frame (agrandi au besoin).
    ringIndex_ = (ringIndex_ + 1) % kInstanceRing;
    GpuBuffer& buffer = instanceBuffers_[ringIndex_];
    if (instanceCapacity_[ringIndex_] < visibleCount) {
        context_.destroyBufferDeferred(buffer);
        const size_t capacity = std::max<size_t>(visibleCount * 3 / 2, 4096);
        buffer = context_.createBuffer(capacity * sizeof(InstanceData), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        instanceCapacity_[ringIndex_] = capacity;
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
    push.ambient = glm::vec4(params.ambientColor, 1.0f);
    push.cameraRight = glm::vec4(params.cameraRight, 0.0f);
    push.cameraUp = glm::vec4(params.cameraUp, 0.0f);
    push.batchColor = glm::vec4(1.0f);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    static_assert(sizeof(EffectPush) == sizeof(PushConstants));
    std::memcpy(&effectPush_, &push, sizeof(push));
    effectRanges_.clear();
    effectBuffer_ = buffer.buffer;
    shadowSet_ = params.shadowSet;
    VkDescriptorSet sets[2] = {textures_.descriptorSet(), shadowSet_};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, shadowSet_ ? 2 : 1, sets, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &boneSets_[boneRing_], 0, nullptr);
    VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 1, 1, &buffer.buffer, &zero);

    auto* out = static_cast<InstanceData*>(buffer.mapped);
    uint32_t first = 0;
    for (ModelEntry* model : drawList_) {
        const uint32_t count = uint32_t(model->visible.size());
        std::sort(model->visible.begin(), model->visible.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        const GpuModel& gpu = *model->gpu;
        const bool emits = particlesOn_ && !gpu.emitters.empty() && gpu.animation;
        const uint32_t uvOffset = textureMatricesOf(*model);
        for (uint32_t i = 0; i < count; ++i) {
            Instance& instance = instances_[model->visible[i].second];
            const uint32_t bones = instanceBones(*model, instance);
            out[first + i] = {instance.matrix, instance.light, bones, uvOffset, {}};
            if (emits && model->visible[i].first < kParticleDistance) {
                // Pose de l'instance pour placer ses émetteurs (repos si animations coupées).
                const uint32_t variant = instance.phase % gpu.variants;
                const size_t boneCount = gpu.animation->bones.size();
                const auto& pose = sharedPoses_[model->poseKey].pose;
                const bool posed = animate_ && model->poseFrame == frame_ && pose.size() >= (variant + 1) * boneCount;
                particleSources_.push_back({instance.key, &gpu.emitters, gpu.animation.get(),
                                            posed ? &pose[variant * boneCount] : nullptr,
                                            posed ? boneCount : 0, instance.matrix,
                                            animate_ ? sequenceTime(gpu, variant) : 0, animationMs_,
                                            model->visible[i].first});
            }
        }
        model->visible.clear();
        if (!model->gpu->effects.empty()) effectRanges_.push_back({&*model->gpu, first, count});
        if (model->gpu->indexCount > 0) {
            vkCmdBindVertexBuffers(cmd, 0, 1, &model->gpu->vertices.buffer, &zero);
            vkCmdBindIndexBuffer(cmd, model->gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, model->gpu->indexCount, count, 0, 0, first);
            ++stats_.drawCalls;
            stats_.drawnTriangles += size_t(model->gpu->indexCount / 3) * count;
        }
        first += count;
    }
    stats_.drawnInstances = int(visibleCount);
}

void M2Renderer::drawEffects(VkCommandBuffer cmd, const TerrainDrawParams& params, VkDescriptorSet sceneSet,
                             bool softFade) {
    stats_.drawnEffects = 0;
    if (params.wireframe) return;
    if (particlesOn_) drawParticles(cmd);
    else {
        particles_.clear();
        particleSources_.clear();
    }
    if (effectRanges_.empty() || !glows_ || !effectPipelines_[2]) return;
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSet sets[2] = {textures_.descriptorSet(), shadowSet_};
    VkDeviceSize zero = 0;
    uint32_t bound = 0;
    bool first = true;
    // Fondu doux contre la scène : plans proche et lointain en bits de flottants (0 : sans fondu).
    const uint32_t softNear = softFade ? std::bit_cast<uint32_t>(params.nearPlane) : 0u;
    const uint32_t softFar = softFade ? std::bit_cast<uint32_t>(params.farPlane) : 0u;
    // Du plus lointain au plus proche (meilleur ordre pour les effets transparents).
    for (auto it = effectRanges_.rbegin(); it != effectRanges_.rend(); ++it) {
        const GpuModel& model = *it->model;
        vkCmdBindVertexBuffers(cmd, 0, 1, &model.vertices.buffer, &zero);
        vkCmdBindIndexBuffer(cmd, model.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        for (const auto& effect : model.effects) {
            if (effect.blend != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, effectPipelines_[effect.blend]);
                if (first) {
                    vkCmdPushConstants(cmd, layout_, stages, 0, sizeof(effectPush_), &effectPush_);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, shadowSet_ ? 2 : 1, sets, 0,
                                            nullptr);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &boneSets_[boneRing_],
                                            0, nullptr);
                    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 3, 1, &sceneSet, 0, nullptr);
                    vkCmdBindVertexBuffers(cmd, 1, 1, &effectBuffer_, &zero);
                    first = false;
                }
                bound = effect.blend;
            }
            struct {
                glm::uvec4 params;
                glm::vec4 sunColor, ambient, cameraRight, cameraUp, batchColor;
            } batch{glm::uvec4(effectPush_.params.x, effect.blend, softNear, softFar), effectPush_.sunColor,
                    effectPush_.ambient, effectPush_.cameraRight, effectPush_.cameraUp, effect.color};
            static_assert(sizeof(batch) == sizeof(PushConstants) - kBatchOffset);
            vkCmdPushConstants(cmd, layout_, stages, kBatchOffset, sizeof(batch), &batch);
            vkCmdDrawIndexed(cmd, effect.indexCount, it->count, effect.firstIndex, 0, it->firstInstance);
            ++stats_.drawnEffects;
        }
    }
}

void M2Renderer::drawParticles(VkCommandBuffer cmd) {
    const auto start = std::chrono::steady_clock::now();
    particleRing_ = (particleRing_ + 1) % particleBuffers_.size();
    GpuBuffer& buffer = particleBuffers_[particleRing_];
    if (!buffer.buffer)
        buffer = context_.createBuffer(kMaxSprites * sizeof(ParticleSprite), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    particles_.update(particleSources_, frameDt_, static_cast<ParticleSprite*>(buffer.mapped), kMaxSprites,
                      particleBatches_);
    stats_.particles = int(particles_.particleCount());
    stats_.particleSystems = int(particleSources_.size());
    particleSources_.clear();

    if (!particleBatches_.empty()) {
        // Même état que les effets (constantes de la frame, textures) ; mélange selon le lot.
        const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        vkCmdPushConstants(cmd, layout_, stages, 0, sizeof(effectPush_), &effectPush_);
        VkDescriptorSet set = textures_.descriptorSet();
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
        VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &buffer.buffer, &zero);
        int bound = -1;
        for (const auto& batch : particleBatches_) {
            const uint32_t blend = std::min<uint32_t>(batch.blend, 7);
            const int pipeline = int(std::max<uint32_t>(blend, 2));
            if (pipeline != bound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, particlePipelines_[size_t(pipeline)]);
                bound = pipeline;
            }
            const glm::uvec4 batchParams(effectPush_.params.x, blend, 0, 0);
            vkCmdPushConstants(cmd, layout_, stages, kBatchOffset, sizeof(batchParams), &batchParams);
            vkCmdDraw(cmd, 4, batch.count, 0, batch.first);
        }
    }
    stats_.particleCpuMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void M2Renderer::drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade, const TerrainDrawParams& params) {
    beginFrame(params.time);
    const auto start = std::chrono::steady_clock::now();
    if (cascade.index == 0) {
        // Première cascade de la frame : nouveau tampon d'instances.
        shadowRing_ = (shadowRing_ + 1) % kInstanceRing;
        shadowWrite_ = 0;
        stats_.shadowInstances = 0;
        stats_.shadowCpuMs = 0.0f;
    }
    auto planes = frustumSidePlanes(cascade.viewProj);
    for (auto& p : planes) p /= glm::length(glm::vec3(p));
    // Un objet plus petit qu'un texel et demi ne projette pas d'ombre visible.
    const float minRadius = cascade.texelWorld * 1.5f;
    shadowList_.clear();
    size_t count = 0;
    for (uint32_t index = 0; index < uint32_t(instances_.size()); ++index) {
        Instance& instance = instances_[index];
        ModelEntry* model = instance.model;
        if (!model->gpu || model->gpu->indexCount == 0 || !instance.hasBounds || instance.hidden || instance.detached) continue;
        if (instance.light.a > 0.5f || instance.radius < minRadius) continue;  // intérieurs : pas de soleil
        bool inside = true;
        for (const auto& p : planes)
            if (p.x * instance.cx + p.y * instance.cy + p.z * instance.cz + p.w < -instance.radius) {
                inside = false;
                break;
            }
        if (!inside) continue;
        if (model->visible.empty()) shadowList_.push_back(model);
        model->visible.emplace_back(0.0f, index);
        ++count;
    }
    if (count > 0) {
        GpuBuffer& buffer = shadowBuffers_[shadowRing_];
        if (shadowCapacity_[shadowRing_] < shadowWrite_ + count) {
            // Agrandi en cours de frame : les cascades déjà enregistrées gardent l'ancien tampon,
            // détruit une fois la frame terminée.
            context_.destroyBufferDeferred(buffer);
            const size_t capacity = std::max<size_t>((shadowWrite_ + count) * 2, 8192);
            buffer = context_.createBuffer(capacity * sizeof(InstanceData), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            shadowCapacity_[shadowRing_] = capacity;
            shadowWrite_ = 0;
        }
        // Modèles sans feuillage d'abord, sans shader de fragments (test de profondeur anticipé).
        std::stable_partition(shadowList_.begin(), shadowList_.end(),
                              [](const ModelEntry* m) { return !m->gpu->alphaTested; });
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineShadow_);
        bool alphaBound = false;
        PushConstants push{};
        push.viewProj = cascade.viewProj;
        push.cameraPos = glm::vec4(params.cameraPos, 0.0f);
        push.params = glm::uvec4(params.textured ? 1u : 0u, 0, 0, 0);
        push.cameraRight = glm::vec4(params.cameraRight, 0.0f);
        push.cameraUp = glm::vec4(params.cameraUp, 0.0f);
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
        VkDescriptorSet set = textures_.descriptorSet();  // test alpha du feuillage
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &boneSets_[boneRing_], 0, nullptr);
        VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(cmd, 1, 1, &buffer.buffer, &zero);
        auto* out = static_cast<InstanceData*>(buffer.mapped);
        uint32_t first = uint32_t(shadowWrite_);
        for (ModelEntry* model : shadowList_) {
            const uint32_t n = uint32_t(model->visible.size());
            for (uint32_t i = 0; i < n; ++i) {
                Instance& instance = instances_[model->visible[i].second];
                out[first + i] = {instance.matrix, instance.light, instanceBones(*model, instance), kNoBones, {}};
            }
            model->visible.clear();
            if (model->gpu->alphaTested && !alphaBound) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineShadowAlpha_);
                alphaBound = true;
            }
            vkCmdBindVertexBuffers(cmd, 0, 1, &model->gpu->vertices.buffer, &zero);
            vkCmdBindIndexBuffer(cmd, model->gpu->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdDrawIndexed(cmd, model->gpu->indexCount, n, 0, 0, first);
            first += n;
        }
        shadowWrite_ = first;
        stats_.shadowInstances += int(count);
    }
    stats_.shadowCpuMs += std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
}

} // namespace wow
