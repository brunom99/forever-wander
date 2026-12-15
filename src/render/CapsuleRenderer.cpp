#include "render/CapsuleRenderer.hpp"

#include <stdexcept>

#include "render/TerrainRenderer.hpp"

namespace wow {
namespace {

struct PushConstants {
    glm::mat4 viewProj;
    glm::vec4 base;       // xyz = pieds, w = rayon
    glm::vec4 shape;      // x = hauteur, y = orientation
    glm::vec4 color;
    glm::vec4 cameraPos;  // w = début du brouillard
    glm::vec4 sunDir;     // w = fin du brouillard
    glm::vec4 sunColor;
    glm::vec4 ambient;
    glm::vec4 fogColor;
};
static_assert(sizeof(PushConstants) == 192);

constexpr uint32_t kSegments = 24, kRings = 8;  // comme dans capsule.vert
constexpr uint32_t kVertexCount = (2 * kRings + 1) * kSegments * 6;

} // namespace

CapsuleRenderer::CapsuleRenderer(VulkanContext& context, const std::string& shaderDir) : context_(context) {
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(context_.device(), &layoutInfo, nullptr, &layout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreatePipelineLayout (capsule) a échoué");

    VkShaderModule vert = context_.loadShader(shaderDir + "/capsule.vert.spv");
    VkShaderModule frag = context_.loadShader(shaderDir + "/capsule.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

    auto create = [&](bool shadow) {
        VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = 1;
        viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.polygonMode = VK_POLYGON_MODE_FILL;
        raster.cullMode = VK_CULL_MODE_NONE;
        raster.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        depth.depthTestEnable = VK_TRUE;
        depth.depthWriteEnable = VK_TRUE;
        depth.depthCompareOp = VK_COMPARE_OP_GREATER_OR_EQUAL;  // profondeur inversée
        if (shadow) {  // cartes d'ombres : profondeur classique, sans couleur ni shader de fragments
            depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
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
        info.stageCount = shadow ? 1 : 2;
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
        VkPipeline pipeline = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS)
            throw std::runtime_error("vkCreateGraphicsPipelines (capsule) a échoué");
        return pipeline;
    };
    pipeline_ = create(false);
    shadowPipeline_ = create(true);
    vkDestroyShaderModule(context_.device(), vert, nullptr);
    vkDestroyShaderModule(context_.device(), frag, nullptr);
}

CapsuleRenderer::~CapsuleRenderer() {
    if (pipeline_) vkDestroyPipeline(context_.device(), pipeline_, nullptr);
    if (shadowPipeline_) vkDestroyPipeline(context_.device(), shadowPipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(context_.device(), layout_, nullptr);
}

void CapsuleRenderer::draw(VkCommandBuffer cmd, const TerrainDrawParams& p, const glm::vec3& feet, float radius,
                           float height, float facing, const glm::vec3& color) {
    PushConstants push;
    push.viewProj = p.viewProj;
    push.base = glm::vec4(feet, radius);
    push.shape = glm::vec4(height, facing, 0.0f, 0.0f);
    push.color = glm::vec4(color, 1.0f);
    push.cameraPos = glm::vec4(p.cameraPos, p.fogStart);
    push.sunDir = glm::vec4(p.sunDirection, p.fogEnd);
    push.sunColor = glm::vec4(p.sunColor, 1.0f);
    push.ambient = glm::vec4(p.ambientColor, 1.0f);
    push.fogColor = glm::vec4(p.fogColor, 1.0f);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, kVertexCount, 1, 0, 0);
}

void CapsuleRenderer::drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade, const glm::vec3& feet, float radius,
                                 float height) {
    PushConstants push{};
    push.viewProj = cascade.viewProj;
    push.base = glm::vec4(feet, radius);
    push.shape = glm::vec4(height, 0.0f, 0.0f, 0.0f);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, kVertexCount, 1, 0, 0);
}

} // namespace wow
