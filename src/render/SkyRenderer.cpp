#include "render/SkyRenderer.hpp"

#include <stdexcept>

#include <glm/matrix.hpp>

namespace wow {
namespace {

struct PushConstants {
    glm::mat4 inverseViewProj;
    glm::vec4 cameraPos;
    glm::vec4 sunDir;    // w = 1 si le soleil est au-dessus de l'horizon
    glm::vec4 sunColor;
    glm::vec4 colors[6]; // zénith, milieu, bande 1, bande 2, brume, horizon
    glm::vec4 cloudSun;      // w = couverture (CloudDensity)
    glm::vec4 cloudEmissive; // w = temps (s)
    glm::vec4 cloudAmbient;  // ombre des nuages (couche 1)
};
static_assert(sizeof(PushConstants) == 256);

} // namespace

SkyRenderer::SkyRenderer(VulkanContext& context, const std::string& shaderDir) : context_(context) {
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    if (vkCreatePipelineLayout(context_.device(), &layoutInfo, nullptr, &layout_) != VK_SUCCESS)
        throw std::runtime_error("vkCreatePipelineLayout (ciel) a échoué");

    VkShaderModule vert = context_.loadShader(shaderDir + "/sky.vert.spv");
    VkShaderModule frag = context_.loadShader(shaderDir + "/sky.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName = "main";
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName = "main";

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
    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blendAttachment;
    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;
    const VkFormat colorFormat = VulkanContext::kSceneFormat;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &colorFormat;
    rendering.depthAttachmentFormat = VulkanContext::kDepthFormat;

    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = 2;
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
    const VkResult result = vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline_);
    vkDestroyShaderModule(context_.device(), vert, nullptr);
    vkDestroyShaderModule(context_.device(), frag, nullptr);
    if (result != VK_SUCCESS) throw std::runtime_error("vkCreateGraphicsPipelines (ciel) a échoué");
}

SkyRenderer::~SkyRenderer() {
    if (pipeline_) vkDestroyPipeline(context_.device(), pipeline_, nullptr);
    if (layout_) vkDestroyPipelineLayout(context_.device(), layout_, nullptr);
}

void SkyRenderer::draw(VkCommandBuffer cmd, const glm::mat4& viewProj, const glm::vec3& cameraPos,
                       const glm::vec3& sunDir, const LightingState& l, float time, bool clouds) {
    PushConstants push;
    push.inverseViewProj = glm::inverse(viewProj);
    push.cameraPos = glm::vec4(cameraPos, 1.0f);
    push.sunDir = glm::vec4(sunDir, sunDir.y > -0.05f ? 1.0f : 0.0f);
    push.sunColor = glm::vec4(l.sun, 1.0f);
    push.colors[0] = glm::vec4(l.skyTop, 1.0f);
    push.colors[1] = glm::vec4(l.skyMiddle, 1.0f);
    push.colors[2] = glm::vec4(l.skyBand1, 1.0f);
    push.colors[3] = glm::vec4(l.skyBand2, 1.0f);
    push.colors[4] = glm::vec4(l.skySmog, 1.0f);
    push.colors[5] = glm::vec4(l.skyFog, 1.0f);
    push.cloudSun = glm::vec4(l.cloudSun, clouds ? l.cloudDensity : 0.0f);
    push.cloudEmissive = glm::vec4(l.cloudEmissive, time);
    push.cloudAmbient = glm::vec4(l.cloudAmbient1, 1.0f);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

} // namespace wow
