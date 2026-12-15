#include "render/PostProcess.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace wow {
namespace {

struct PushConstants {
    glm::vec2 texel;
    uint32_t mode;
    float threshold;
    float intensity;
    float rayIntensity;  // composition : 0 sans rayons
    glm::vec2 sun;       // rayons : position du soleil (UV)
    glm::vec4 sunColor;  // w : visibilité
    glm::vec4 grading;   // x : 1 avec l'étalonnage des couleurs
};
static_assert(sizeof(PushConstants) == 64);

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string(what) + " (post-traitement) a échoué");
}

void barrier(VkCommandBuffer cmd, VkImage image, uint32_t mip, VkImageLayout oldLayout, VkImageLayout newLayout,
             VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
             VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

constexpr VkPipelineStageFlags2 kColorStage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
constexpr VkPipelineStageFlags2 kShaderStage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr VkAccessFlags2 kColorWrite = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags2 kColorReadWrite = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags2 kSampled = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;

} // namespace

PostProcess::PostProcess(VulkanContext& context, const std::string& shaderDir) : context_(context) {
    VkDevice device = context_.device();

    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                         nullptr};
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 1;
    setInfo.pBindings = &binding;
    check(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout_), "vkCreateDescriptorSetLayout");

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 + kMaxLevels};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = 4 + kMaxLevels;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool_), "vkCreateDescriptorPool");
    std::array<VkDescriptorSetLayout, 4 + kMaxLevels> layouts;
    layouts.fill(setLayout_);
    std::array<VkDescriptorSet, 4 + kMaxLevels> sets{};
    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = pool_;
    allocInfo.descriptorSetCount = uint32_t(layouts.size());
    allocInfo.pSetLayouts = layouts.data();
    check(vkAllocateDescriptorSets(device, &allocInfo, sets.data()), "vkAllocateDescriptorSets");
    sceneSet_ = sets[0];
    depthSet_ = sets[1];
    raysSet_ = sets[2];
    lutSet_ = sets[3];
    std::copy(sets.begin() + 4, sets.end(), levelSets_.begin());

    // Source, bloom (composition) ou profondeur (rayons), rayons (composition), étalonnage.
    VkDescriptorSetLayout pipelineSets[4] = {setLayout_, setLayout_, setLayout_, setLayout_};
    VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
    VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layoutInfo.setLayoutCount = 4;
    layoutInfo.pSetLayouts = pipelineSets;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &range;
    check(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout_), "vkCreatePipelineLayout");

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    check(vkCreateSampler(device, &sampler, nullptr, &sampler_), "vkCreateSampler");
    sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
    check(vkCreateSampler(device, &sampler, nullptr, &nearest_), "vkCreateSampler");

    VkShaderModule vert = context_.loadShader(shaderDir + "/post.vert.spv");
    VkShaderModule frag = context_.loadShader(shaderDir + "/bloom.frag.spv");
    reducePipeline_ = createPipeline(vert, frag, VulkanContext::kSceneFormat, false);
    enlargePipeline_ = createPipeline(vert, frag, VulkanContext::kSceneFormat, true);
    compositePipeline_ = createPipeline(vert, frag, context_.swapchainFormat(), false);
    vkDestroyShaderModule(device, vert, nullptr);
    vkDestroyShaderModule(device, frag, nullptr);

    // Étalonnage : texture 3D 32^3, filtrée linéairement (table à l'identité tant qu'aucune n'est donnée).
    VkImageCreateInfo lutInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    lutInfo.imageType = VK_IMAGE_TYPE_3D;
    lutInfo.format = VK_FORMAT_R8G8B8A8_UNORM;
    lutInfo.extent = {kLutSize, kLutSize, kLutSize};
    lutInfo.mipLevels = 1;
    lutInfo.arrayLayers = 1;
    lutInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    lutInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    lutInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    lut_ = context_.createImage(lutInfo, VK_IMAGE_VIEW_TYPE_3D);
    VkDescriptorImageInfo lutDescriptor{sampler_, lut_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = lutSet_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &lutDescriptor;
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    std::vector<uint8_t> identity(size_t(kLutSize) * kLutSize * kLutSize * 4);
    for (uint32_t b = 0; b < kLutSize; ++b)
        for (uint32_t g = 0; g < kLutSize; ++g)
            for (uint32_t r = 0; r < kLutSize; ++r) {
                uint8_t* t = &identity[size_t((b * kLutSize + g) * kLutSize + r) * 4];
                t[0] = uint8_t(r * 255 / (kLutSize - 1));
                t[1] = uint8_t(g * 255 / (kLutSize - 1));
                t[2] = uint8_t(b * 255 / (kLutSize - 1));
                t[3] = 255;
            }
    setGradingTable(identity);
}

void PostProcess::setGradingTable(const std::vector<uint8_t>& rgba) {
    const size_t bytes = size_t(kLutSize) * kLutSize * kLutSize * 4;
    if (rgba.size() < bytes) return;
    if (lutStaging_.buffer) context_.destroyBufferDeferred(lutStaging_);
    lutStaging_ = context_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(lutStaging_.mapped, rgba.data(), bytes);
    lutPending_ = true;
}

PostProcess::~PostProcess() {
    VkDevice device = context_.device();
    vkDeviceWaitIdle(device);
    destroyTargets();
    for (VkPipeline p : {reducePipeline_, enlargePipeline_, compositePipeline_})
        if (p) vkDestroyPipeline(device, p, nullptr);
    if (lut_.image) context_.destroyImageDeferred(lut_);
    if (lutStaging_.buffer) context_.destroyBufferDeferred(lutStaging_);
    vkDestroySampler(device, sampler_, nullptr);
    vkDestroySampler(device, nearest_, nullptr);
    vkDestroyPipelineLayout(device, layout_, nullptr);
    vkDestroyDescriptorPool(device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
}

VkPipeline PostProcess::createPipeline(VkShaderModule vert, VkShaderModule frag, VkFormat format, bool additive) {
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
    if (additive) {
        blendAttachment.blendEnable = VK_TRUE;
        blendAttachment.srcColorBlendFactor = blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blendAttachment;

    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamicStates;

    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;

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
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline),
          "vkCreateGraphicsPipelines");
    return pipeline;
}

void PostProcess::destroyTargets() {
    VkDevice device = context_.device();
    for (auto& view : levelViews_) {
        if (view) vkDestroyImageView(device, view, nullptr);
        view = VK_NULL_HANDLE;
    }
    if (chain_.image) context_.destroyImageDeferred(chain_);
    if (rays_.image) context_.destroyImageDeferred(rays_);
    levels_ = 0;
}

void PostProcess::rebuild(VkExtent2D extent) {
    // Rare (redimensionnement) : on attend que le GPU n'utilise plus les anciennes cibles.
    // (pas de flushDeferred : la frame en cours d'enregistrement utilise déjà des ressources différées)
    vkDeviceWaitIdle(context_.device());
    destroyTargets();
    extent_ = extent;
    generation_ = context_.swapchainGeneration();

    VkDescriptorImageInfo sceneInfo{sampler_, context_.sceneView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = sceneSet_;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &sceneInfo;
    vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    VkDescriptorImageInfo depthInfo{nearest_, context_.depthCopyView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    write.dstSet = depthSet_;
    write.pImageInfo = &depthInfo;
    vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);

    // Rayons du soleil : moitié de l'écran.
    raysExtent_ = {std::max(extent.width / 2, 1u), std::max(extent.height / 2, 1u)};
    {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VulkanContext::kSceneFormat;
        info.extent = {raysExtent_.width, raysExtent_.height, 1};
        info.mipLevels = 1;
        info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        rays_ = context_.createImage(info, VK_IMAGE_VIEW_TYPE_2D);
        VkDescriptorImageInfo raysInfo{sampler_, rays_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        write.dstSet = raysSet_;
        write.pImageInfo = &raysInfo;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }

    // Niveaux : moitié de l'écran, puis divisions par 2, tant qu'il reste au moins 4 pixels.
    uint32_t w = extent.width / 2, h = extent.height / 2;
    levels_ = 0;
    while (levels_ < kMaxLevels && w >= 4 && h >= 4) {
        levelExtents_[levels_++] = {w, h};
        w /= 2;
        h /= 2;
    }
    if (levels_ == 0) return;

    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VulkanContext::kSceneFormat;
    info.extent = {levelExtents_[0].width, levelExtents_[0].height, 1};
    info.mipLevels = levels_;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    chain_ = context_.createImage(info, VK_IMAGE_VIEW_TYPE_2D);
    for (uint32_t i = 0; i < levels_; ++i) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = chain_.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = info.format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, 1};
        check(vkCreateImageView(context_.device(), &viewInfo, nullptr, &levelViews_[i]), "vkCreateImageView");
        VkDescriptorImageInfo levelInfo{sampler_, levelViews_[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        write.dstSet = levelSets_[i];
        write.pImageInfo = &levelInfo;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }
}

void PostProcess::pass(VkCommandBuffer cmd, VkPipeline pipeline, VkImageView target, VkExtent2D extent,
                       VkDescriptorSet source, VkDescriptorSet second, VkExtent2D sourceExtent, uint32_t mode,
                       const Settings& settings, bool load) {
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, extent};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    vkCmdBeginRendering(cmd, &info);
    VkViewport viewport{0.0f, 0.0f, float(extent.width), float(extent.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    VkDescriptorSet sets[4] = {source, second, source, lutSet_};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 4, sets, 0, nullptr);
    PushConstants push{glm::vec2(1.0f / float(sourceExtent.width), 1.0f / float(sourceExtent.height)),
                       mode,
                       settings.threshold,
                       settings.intensity,
                       settings.rayIntensity,
                       glm::vec2(settings.sunU, settings.sunV),
                       glm::vec4(settings.sunR, settings.sunG, settings.sunB, settings.sunVisible),
                       glm::vec4(0.0f)};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}

void PostProcess::record(const FrameInfo& frame, const Settings& settings) {
    if (frame.extent.width != extent_.width || frame.extent.height != extent_.height ||
        context_.swapchainGeneration() != generation_)
        rebuild(frame.extent);
    VkCommandBuffer cmd = frame.cmd;

    // Table d'étalonnage en attente : copiée dans la texture 3D.
    if (lutPending_) {
        lutPending_ = false;
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask = kShaderStage;
        b.srcAccessMask = 0;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = lut_.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {kLutSize, kLutSize, kLutSize};
        vkCmdCopyBufferToImage(cmd, lutStaging_.buffer, lut_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask = kShaderStage;
        b.dstAccessMask = kSampled;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier2(cmd, &dep);
        lutReady_ = true;
    }

    barrier(cmd, context_.sceneImage(), 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kColorStage, kColorWrite, kShaderStage, kSampled);

    const bool bloom = settings.bloom && levels_ > 0;
    if (bloom) {
        // Extraction puis réductions successives.
        for (uint32_t i = 0; i < levels_; ++i) {
            barrier(cmd, chain_.image, i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    kShaderStage, 0, kColorStage, kColorWrite);
            const VkDescriptorSet source = i == 0 ? sceneSet_ : levelSets_[i - 1];
            pass(cmd, reducePipeline_, levelViews_[i], levelExtents_[i], source, source,
                 i == 0 ? extent_ : levelExtents_[i - 1], i == 0 ? 0u : 1u, settings, false);
            barrier(cmd, chain_.image, i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kColorStage, kColorWrite, kShaderStage, kSampled);
        }
        // Agrandissements : chaque niveau reçoit le flou du niveau inférieur.
        for (uint32_t i = levels_ - 1; i-- > 0;) {
            barrier(cmd, chain_.image, i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kShaderStage, kSampled, kColorStage, kColorReadWrite);
            pass(cmd, enlargePipeline_, levelViews_[i], levelExtents_[i], levelSets_[i + 1], levelSets_[i + 1],
                 levelExtents_[i + 1], 2u, settings, true);
            barrier(cmd, chain_.image, i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kColorStage, kColorWrite, kShaderStage, kSampled);
        }
    }

    // Rayons du soleil : le ciel autour du soleil, flouté vers lui (moitié de l'écran).
    const bool rays = settings.godRays && settings.sunVisible > 0.0f;
    if (rays) {
        barrier(cmd, rays_.image, 0, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, kShaderStage, 0,
                kColorStage, kColorWrite);
        pass(cmd, reducePipeline_, rays_.view, raysExtent_, sceneSet_, depthSet_, extent_, 4u, settings, false);
        barrier(cmd, rays_.image, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                kColorStage, kColorWrite, kShaderStage, kSampled);
    }

    // Composition dans la swapchain (le rendu reste ouvert pour l'interface).
    context_.beginSwapchainRendering(frame);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, compositePipeline_);
    VkDescriptorSet sets[4] = {sceneSet_, bloom ? levelSets_[0] : sceneSet_, rays ? raysSet_ : sceneSet_, lutSet_};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 4, sets, 0, nullptr);
    PushConstants push{glm::vec2(1.0f / float(extent_.width), 1.0f / float(extent_.height)),
                       3u,
                       settings.threshold,
                       bloom ? settings.intensity : 0.0f,
                       rays ? settings.rayIntensity : 0.0f,
                       glm::vec2(settings.sunU, settings.sunV),
                       glm::vec4(settings.sunR, settings.sunG, settings.sunB, settings.sunVisible),
                       glm::vec4(settings.grading && lutReady_ ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f)};
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

} // namespace wow
