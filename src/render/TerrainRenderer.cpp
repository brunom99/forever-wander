#include "render/TerrainRenderer.hpp"

#include "formats/Wdt.hpp"
#include "render/Frustum.hpp"
#include "render/TextureManager.hpp"

#include <algorithm>
#include <limits>
#include <bit>
#include <array>
#include <cstring>
#include <stdexcept>

namespace wow {
namespace {

struct PushConstants {
    glm::mat4 viewProj;
    glm::vec4 cameraPos;  // w = début du brouillard
    glm::vec4 sunDir;     // w = fin du brouillard
    glm::vec4 fogColor;
    glm::uvec4 params;    // x = slot des masques alpha de la tuile, y = 1 si texturé, z = temps (float)
    glm::vec4 sunColor;
    glm::vec4 ambient;
    glm::vec4 skyColor;
    glm::vec4 riverClose, riverFar, oceanClose, oceanFar;
};
static_assert(sizeof(PushConstants) == 240);

PushConstants makePush(const TerrainDrawParams& p) {
    PushConstants push;
    push.viewProj = p.viewProj;
    push.cameraPos = glm::vec4(p.cameraPos, p.fogStart);
    push.sunDir = glm::vec4(p.sunDirection, p.fogEnd);
    push.fogColor = glm::vec4(p.fogColor, p.fogPacked());
    push.params = glm::uvec4(0, p.textured ? 1 : 0, std::bit_cast<uint32_t>(p.time), 0);
    push.sunColor = glm::vec4(p.sunColor, p.nearPlane);
    push.ambient = glm::vec4(p.ambientColor, p.farPlane);
    push.skyColor = glm::vec4(p.skyColor, 1.0f);
    push.riverClose = glm::vec4(p.riverClose, 1.0f);
    push.riverFar = glm::vec4(p.riverFar, 1.0f);
    push.oceanClose = glm::vec4(p.oceanClose, 1.0f);
    push.oceanFar = glm::vec4(p.oceanFar, 1.0f);
    return push;
}
constexpr uint32_t kTileParamsOffset = offsetof(PushConstants, params);

} // namespace

TerrainRenderer::TerrainRenderer(VulkanContext& context, TextureManager& textures, VkDescriptorSetLayout shadowLayout,
                                 const std::string& shaderDir)
    : context_(context), textures_(textures) {
    VkDevice device = context_.device();
    VkDescriptorSetLayoutBinding sceneBindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},  // couleur
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},  // profondeur
    };
    VkDescriptorSetLayoutCreateInfo sceneLayoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    sceneLayoutInfo.bindingCount = 2;
    sceneLayoutInfo.pBindings = sceneBindings;
    if (vkCreateDescriptorSetLayout(device, &sceneLayoutInfo, nullptr, &sceneLayout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreateDescriptorSetLayout (eau) a échoué");
    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &scenePool_) != VK_SUCCESS)
        throw std::runtime_error("vkCreateDescriptorPool (eau) a échoué");
    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = scenePool_;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &sceneLayout_;
    if (vkAllocateDescriptorSets(device, &allocInfo, &sceneSet_) != VK_SUCCESS)
        throw std::runtime_error("vkAllocateDescriptorSets (eau) a échoué");
    VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_LINEAR;
    samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samplerInfo.maxLod = 0.0f;
    if (vkCreateSampler(device, &samplerInfo, nullptr, &linearSampler_) != VK_SUCCESS)
        throw std::runtime_error("vkCreateSampler (eau) a échoué");
    samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_NEAREST;
    if (vkCreateSampler(device, &samplerInfo, nullptr, &nearestSampler_) != VK_SUCCESS)
        throw std::runtime_error("vkCreateSampler (eau) a échoué");

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkDescriptorSetLayout setLayouts[3] = {textures_.layout(), shadowLayout, sceneLayout_};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 3;
    layoutInfo.pSetLayouts = setLayouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(context_.device(), &layoutInfo, nullptr, &layout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreatePipelineLayout (terrain) a échoué");

    VkShaderModule vert = context_.loadShader(shaderDir + "/terrain.vert.spv");
    VkShaderModule frag = context_.loadShader(shaderDir + "/terrain.frag.spv");
    pipelineFill_ = createPipeline(vert, frag, VK_POLYGON_MODE_FILL, PipelineKind::Terrain);
    if (context_.wireframeSupported())
        pipelineWire_ = createPipeline(vert, frag, VK_POLYGON_MODE_LINE, PipelineKind::Terrain);
    pipelineShadow_ = createPipeline(vert, VK_NULL_HANDLE, VK_POLYGON_MODE_FILL, PipelineKind::Shadow);
    vkDestroyShaderModule(context_.device(), vert, nullptr);
    vkDestroyShaderModule(context_.device(), frag, nullptr);

    VkShaderModule waterVert = context_.loadShader(shaderDir + "/water.vert.spv");
    VkShaderModule waterFrag = context_.loadShader(shaderDir + "/water.frag.spv");
    pipelineWater_ = createPipeline(waterVert, waterFrag, VK_POLYGON_MODE_FILL, PipelineKind::Water);
    vkDestroyShaderModule(context_.device(), waterVert, nullptr);
    vkDestroyShaderModule(context_.device(), waterFrag, nullptr);
}

TerrainRenderer::~TerrainRenderer() {
    clear();
    VkDevice device = context_.device();
    if (pipelineFill_) vkDestroyPipeline(device, pipelineFill_, nullptr);
    if (pipelineWire_) vkDestroyPipeline(device, pipelineWire_, nullptr);
    if (pipelineWater_) vkDestroyPipeline(device, pipelineWater_, nullptr);
    if (pipelineShadow_) vkDestroyPipeline(device, pipelineShadow_, nullptr);
    if (layout_) vkDestroyPipelineLayout(device, layout_, nullptr);
    vkDestroySampler(device, linearSampler_, nullptr);
    vkDestroySampler(device, nearestSampler_, nullptr);
    vkDestroyDescriptorPool(device, scenePool_, nullptr);
    vkDestroyDescriptorSetLayout(device, sceneLayout_, nullptr);
}

void TerrainRenderer::updateSceneSet() {
    // Les vues ne changent qu'avec la swapchain, recréée après vkDeviceWaitIdle : le set n'est
    // utilisé par aucune frame en vol.
    if (context_.swapchainGeneration() == sceneSetGeneration_) return;
    sceneSetGeneration_ = context_.swapchainGeneration();
    VkDescriptorImageInfo images[2] = {
        {linearSampler_, context_.sceneCopyView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {nearestSampler_, context_.depthCopyView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = sceneSet_;
    write.dstBinding = 0;
    write.descriptorCount = 2;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = images;
    vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
}

VkPipeline TerrainRenderer::createPipeline(VkShaderModule vert, VkShaderModule frag, VkPolygonMode mode,
                                           PipelineKind kind) {
    const bool water = kind == PipelineKind::Water;
    const bool shadow = kind == PipelineKind::Shadow;  // profondeur seule, sans shader de fragments
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    VkVertexInputBindingDescription binding{0, water ? uint32_t(sizeof(WaterVertex)) : uint32_t(sizeof(TerrainVertex)),
                                            VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(TerrainVertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(TerrainVertex, normal)},
        {2, 0, VK_FORMAT_B8G8R8A8_UNORM, offsetof(TerrainVertex, color)},
        {3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(TerrainVertex, chunkUv)},
        {4, 0, VK_FORMAT_R16G16B16A16_UINT, offsetof(TerrainVertex, textures)},
        {5, 0, VK_FORMAT_R8G8B8A8_UINT, offsetof(TerrainVertex, chunkIndex)},
        {6, 0, VK_FORMAT_R16G16B16A16_UINT, offsetof(TerrainVertex, textures) + 4 * sizeof(uint16_t)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount = 1;
    vertexInput.pVertexBindingDescriptions = &binding;
    vertexInput.vertexAttributeDescriptionCount = uint32_t(std::size(attributes));
    vertexInput.pVertexAttributeDescriptions = attributes;
    VkVertexInputAttributeDescription waterAttributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(WaterVertex, position)},
        {1, 0, VK_FORMAT_R32_SFLOAT, offsetof(WaterVertex, depth)},
        {2, 0, VK_FORMAT_R32_UINT, offsetof(WaterVertex, kind)},
    };
    if (water) {
        vertexInput.vertexAttributeDescriptionCount = uint32_t(std::size(waterAttributes));
        vertexInput.pVertexAttributeDescriptions = waterAttributes;
    }

    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = mode;
    raster.cullMode = VK_CULL_MODE_NONE;  // le relief est vu des deux côtés (sous-sols, falaises)
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    // L'eau écrit sa profondeur : les effets (cascades) s'arrêtent à la surface et s'y fondent.
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;  // profondeur inversée
    if (shadow) {
        depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;  // cartes d'ombres : profondeur classique
        raster.depthClampEnable = context_.depthClampSupported() ? VK_TRUE : VK_FALSE;  // casters hors cascade
        raster.depthBiasEnable = VK_TRUE;
        raster.depthBiasConstantFactor = 1.0f;
        raster.depthBiasSlopeFactor = 1.5f;
    }

    VkPipelineColorBlendAttachmentState blendAttachment{};
    if (water) {
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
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
        throw std::runtime_error("vkCreateGraphicsPipelines (terrain) a échoué");
    return pipeline;
}

void TerrainRenderer::upload(int key, const TerrainMesh& mesh, const WaterMesh& water, uint32_t alphaSlot) {
    remove(key);
    GpuTile tile;
    tile.alphaSlot = alphaSlot;
    if (!mesh.indices.empty()) {  // une tuile entièrement trouée n'a rien à dessiner
        const VkDeviceSize vbSize = mesh.vertices.size() * sizeof(TerrainVertex);
        const VkDeviceSize ibSize = mesh.indices.size() * sizeof(uint16_t);
        tile.vertices = context_.createStaticBuffer(mesh.vertices.data(), vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        tile.indices = context_.createStaticBuffer(mesh.indices.data(), ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        tile.indexCount = uint32_t(mesh.indices.size());
    }
    tile.boundsMin = glm::vec3(float(mesh.tileX) * kTileSize, mesh.minHeight, float(mesh.tileY) * kTileSize);
    tile.boundsMax = tile.boundsMin + glm::vec3(kTileSize, mesh.maxHeight - mesh.minHeight, kTileSize);
    if (!water.indices.empty()) {
        const VkDeviceSize vbSize = water.vertices.size() * sizeof(WaterVertex);
        const VkDeviceSize ibSize = water.indices.size() * sizeof(uint32_t);
        tile.waterVertices = context_.createStaticBuffer(water.vertices.data(), vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
        tile.waterIndices = context_.createStaticBuffer(water.indices.data(), ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        tile.waterIndexCount = uint32_t(water.indices.size());
        tile.waterCpu = water.vertices;
        setWaterBounds(tile);
    }
    tiles_.emplace(key, tile);
}

void TerrainRenderer::setWaterBounds(GpuTile& tile) {
    float low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
    for (const auto& v : tile.waterCpu) {
        low = std::min(low, v.position.y);
        high = std::max(high, v.position.y);
    }
    tile.waterMin = glm::vec3(tile.boundsMin.x, low, tile.boundsMin.z);
    tile.waterMax = glm::vec3(tile.boundsMax.x, high + 1.0f, tile.boundsMax.z);
}

void TerrainRenderer::applyRiverFlow(const FlowField& field) {
    for (auto& [key, tile] : tiles_) {
        if (tile.waterCpu.empty()) continue;
        field.apply(tile.waterCpu);
        setWaterBounds(tile);  // paliers raccordés : altitudes modifiées
        context_.destroyBufferDeferred(tile.waterVertices);
        tile.waterVertices = context_.createStaticBuffer(tile.waterCpu.data(), tile.waterCpu.size() * sizeof(WaterVertex),
                                                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    }
}

void TerrainRenderer::remove(int key) {
    auto it = tiles_.find(key);
    if (it == tiles_.end()) return;
    context_.destroyBufferDeferred(it->second.vertices);
    context_.destroyBufferDeferred(it->second.indices);
    context_.destroyBufferDeferred(it->second.waterVertices);
    context_.destroyBufferDeferred(it->second.waterIndices);
    textures_.releaseAlphaArray(it->second.alphaSlot);
    if (it->second.shadowSlot != kNoShadow) textures_.releaseAlphaArray(it->second.shadowSlot);
    tiles_.erase(it);
}

bool TerrainRenderer::setShadow(int key, uint32_t slot) {
    auto it = tiles_.find(key);
    if (it == tiles_.end()) return false;
    if (it->second.shadowSlot != kNoShadow) textures_.releaseAlphaArray(it->second.shadowSlot);
    it->second.shadowSlot = slot;
    return true;
}

void TerrainRenderer::clear() {
    while (!tiles_.empty()) remove(tiles_.begin()->first);
    while (!extraWater_.empty()) removeWater(extraWater_.begin()->first);
}

void TerrainRenderer::uploadWater(uint64_t key, const WaterMesh& water) {
    removeWater(key);
    if (water.indices.empty()) return;
    GpuWater gpu;
    const VkDeviceSize vbSize = water.vertices.size() * sizeof(WaterVertex);
    const VkDeviceSize ibSize = water.indices.size() * sizeof(uint32_t);
    gpu.vertices = context_.createStaticBuffer(water.vertices.data(), vbSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    gpu.indices = context_.createStaticBuffer(water.indices.data(), ibSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    gpu.indexCount = uint32_t(water.indices.size());
    gpu.boundsMin = glm::vec3(std::numeric_limits<float>::max());
    gpu.boundsMax = glm::vec3(std::numeric_limits<float>::lowest());
    for (const auto& v : water.vertices) {
        gpu.boundsMin = glm::min(gpu.boundsMin, v.position);
        gpu.boundsMax = glm::max(gpu.boundsMax, v.position + glm::vec3(0.0f, 1.0f, 0.0f));
    }
    extraWater_.emplace(key, gpu);
}

void TerrainRenderer::removeWater(uint64_t key) {
    auto it = extraWater_.find(key);
    if (it == extraWater_.end()) return;
    context_.destroyBufferDeferred(it->second.vertices);
    context_.destroyBufferDeferred(it->second.indices);
    extraWater_.erase(it);
}

std::vector<int> TerrainRenderer::residentKeys() const {
    std::vector<int> keys;
    keys.reserve(tiles_.size());
    for (const auto& [key, tile] : tiles_) keys.push_back(key);
    return keys;
}

void TerrainRenderer::draw(VkCommandBuffer cmd, const TerrainDrawParams& params) {
    stats_ = {};
    stats_.residentTiles = int(tiles_.size());
    VkPipeline pipeline = (params.wireframe && pipelineWire_) ? pipelineWire_ : pipelineFill_;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

    PushConstants push = makePush(params);
    const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    vkCmdPushConstants(cmd, layout_, stages, 0, sizeof(push), &push);
    VkDescriptorSet sets[2] = {textures_.descriptorSet(), params.shadowSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, params.shadowSet ? 2 : 1, sets, 0, nullptr);

    const auto planes = frustumSidePlanes(params.viewProj);
    for (const auto& [key, tile] : tiles_) {
        if (!boxVisible(planes, tile.boundsMin, tile.boundsMax) || tile.indexCount == 0) continue;
        // Terrain : z = slot de la carte d'ombres (aucune : ~0), w = numéro de la tuile (origine).
        push.params.x = tile.alphaSlot;
        push.params.z = params.terrainShadows ? tile.shadowSlot : kNoShadow;
        push.params.w = uint32_t(key);
        vkCmdPushConstants(cmd, layout_, stages, kTileParamsOffset, sizeof(push.params), &push.params);
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &tile.vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, tile.indices.buffer, 0, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(cmd, tile.indexCount, 1, 0, 0, 0);
        ++stats_.drawnTiles;
        stats_.drawnTriangles += tile.indexCount / 3;
    }

}

void TerrainRenderer::drawWater(VkCommandBuffer cmd, const TerrainDrawParams& params) {
    stats_.drawnWaterTiles = 0;
    if (!params.water) return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineWater_);
    PushConstants push = makePush(params);
    // Eau : x = slots des images de l'eau et de l'océan, w = du magma et du slime (16 bits chacun).
    push.params.x = (params.liquidSlots[0] & 0xFFFFu) | (params.liquidSlots[1] << 16);
    push.params.w = (params.liquidSlots[2] & 0xFFFFu) | (params.liquidSlots[3] << 16);
    // Soleil visible dans les w libres des couleurs des liquides.
    push.riverClose.w = params.visibleSun.x;
    push.riverFar.w = params.visibleSun.y;
    push.oceanClose.w = params.visibleSun.z;
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    updateSceneSet();
    VkDescriptorSet sets[2] = {textures_.descriptorSet(), params.shadowSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, params.shadowSet ? 2 : 1, sets, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 2, 1, &sceneSet_, 0, nullptr);
    const auto planes = frustumSidePlanes(params.viewProj);
    for (const auto& [key, tile] : tiles_) {
        if (tile.waterIndexCount == 0 || !boxVisible(planes, tile.waterMin, tile.waterMax)) continue;
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &tile.waterVertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, tile.waterIndices.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, tile.waterIndexCount, 1, 0, 0, 0);
        ++stats_.drawnWaterTiles;
    }
    for (const auto& [key, water] : extraWater_) {
        if (!boxVisible(planes, water.boundsMin, water.boundsMax)) continue;
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &water.vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, water.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, water.indexCount, 1, 0, 0, 0);
    }
}

void TerrainRenderer::drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineShadow_);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(glm::mat4),
                       &cascade.viewProj);
    const auto planes = frustumSidePlanes(cascade.viewProj);
    for (const auto& [key, tile] : tiles_) {
        if (tile.indexCount == 0 || !boxVisible(planes, tile.boundsMin, tile.boundsMax)) continue;
        VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(cmd, 0, 1, &tile.vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, tile.indices.buffer, 0, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(cmd, tile.indexCount, 1, 0, 0, 0);
    }
}

} // namespace wow
