#include "render/ShadowMap.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace wow {
namespace {

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string(what) + " (ombres portées) a échoué");
}

// Fin des trois premières cascades (profondeur de vue, yards) : détail près de la caméra ; la
// quatrième va jusqu'à la distance des ombres réglée (View::shadowDistance).
constexpr float kSplits[ShadowMap::kCascades - 1] = {24.0f, 80.0f, 260.0f};
// Les objets jusqu'à cette distance au-delà de la tranche, côté lumière, projettent encore leur ombre
// (montagnes, tours) ; au-delà, ils sont coupés par le plan proche de la cascade.
constexpr float kCasterReach = 600.0f;

void depthBarrier(VkCommandBuffer cmd, VkImage image, VkImageLayout oldLayout, VkImageLayout newLayout,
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
    b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, ShadowMap::kLayers};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

} // namespace

ShadowMap::ShadowMap(VulkanContext& context) : context_(context) {
    VkDevice device = context_.device();

    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo setInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    setInfo.bindingCount = 2;
    setInfo.pBindings = bindings;
    check(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout_), "vkCreateDescriptorSetLayout");

    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uint32_t(kRing)},
                                     {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, uint32_t(kRing)}};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.maxSets = uint32_t(kRing);
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = sizes;
    check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool_), "vkCreateDescriptorPool");
    std::array<VkDescriptorSetLayout, kRing> layouts;
    layouts.fill(setLayout_);
    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = pool_;
    allocInfo.descriptorSetCount = uint32_t(kRing);
    allocInfo.pSetLayouts = layouts.data();
    check(vkAllocateDescriptorSets(device, &allocInfo, sets_.data()), "vkAllocateDescriptorSets");

    // Comparaison matérielle filtrée (PCF 2 x 2) : éclairé si la profondeur testée <= celle de la carte.
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.compareEnable = VK_TRUE;
    sampler.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    sampler.maxLod = 0.0f;
    check(vkCreateSampler(device, &sampler, nullptr, &sampler_), "vkCreateSampler");

    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = VulkanContext::kDepthFormat;
    imageInfo.extent = {kSize, kSize, 1};
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = kLayers;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image_ = context_.createImage(imageInfo, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    for (uint32_t i = 0; i < kLayers; ++i) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = image_.image;
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = imageInfo.format;
        viewInfo.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, i, 1};
        check(vkCreateImageView(device, &viewInfo, nullptr, &layerViews_[i]), "vkCreateImageView");
    }

    for (size_t r = 0; r < kRing; ++r) {
        uniforms_[r] = context_.createBuffer(sizeof(Uniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        std::memset(uniforms_[r].mapped, 0, sizeof(Uniforms));
        VkDescriptorBufferInfo bufferInfo{uniforms_[r].buffer, 0, sizeof(Uniforms)};
        VkDescriptorImageInfo imageDesc{sampler_, image_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet writes[2]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[0].dstSet = sets_[r];
        writes[0].dstBinding = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo = &bufferInfo;
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[1].dstSet = sets_[r];
        writes[1].dstBinding = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[1].pImageInfo = &imageDesc;
        vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    }
}

ShadowMap::~ShadowMap() {
    VkDevice device = context_.device();
    vkDeviceWaitIdle(device);
    for (auto& buffer : uniforms_) context_.destroyBufferDeferred(buffer);
    for (VkImageView view : layerViews_)
        if (view) vkDestroyImageView(device, view, nullptr);
    context_.destroyImageDeferred(image_);
    vkDestroySampler(device, sampler_, nullptr);
    vkDestroyDescriptorPool(device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
}

void ShadowMap::update(const View& view) {
    ring_ = (ring_ + 1) % kRing;
    Uniforms u{};
    enabled_ = view.enabled && view.maxDistance > 1.0f;
    const glm::vec3 forward = glm::normalize(view.forward);
    u.cameraForward = glm::vec4(forward, 0.0f);
    u.cameraPos = glm::vec4(view.position, 0.0f);
    u.skyInfo.z = 1.0f / float(kSize);
    const uint32_t lightCount = uint32_t(std::min<size_t>(lights_.size(), kMaxLights));
    u.lightCount.x = lightCount;
    for (uint32_t i = 0; i < lightCount; ++i) {
        u.lights[i * 2] = glm::vec4(lights_[i].position, lights_[i].attenStart);
        u.lights[i * 2 + 1] = glm::vec4(lights_[i].color, lights_[i].attenEnd);
    }

    if (enabled_) {
        // Repère de la caméra pour les coins des tranches.
        const glm::vec3 worldUp = std::abs(forward.y) > 0.999f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        const glm::vec3 right = glm::normalize(glm::cross(forward, worldUp));
        const glm::vec3 up = glm::cross(right, forward);
        const float tanY = std::tan(view.fovY * 0.5f), tanX = tanY * view.aspect;

        // Rotation seule vers la lumière : les cascades se calent ensuite sur leur grille de texels.
        const glm::vec3 light = glm::normalize(view.lightDirection);
        const glm::vec3 lightUp = std::abs(light.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        const glm::mat4 lightView = glm::lookAtRH(glm::vec3(0.0f), -light, lightUp);

        float nearDistance = 0.0f;
        for (uint32_t c = 0; c < kCascades; ++c) {
            const float split = c + 1 < kCascades ? kSplits[c] : std::max(view.shadowDistance, kSplits[c - 1] + 20.0f);
            const float farDistance = std::min(split, view.maxDistance);
            cascadeUsed_[c] = farDistance > nearDistance + 0.5f;
            // Sphère englobant la tranche [near, far] : centrée sur l'axe de vue, au milieu des
            // coins ; son rayon ne dépend que du champ de vision, pas de l'orientation.
            glm::vec3 corners[8];
            int k = 0;
            for (float d : {nearDistance, farDistance})
                for (float sx : {-1.0f, 1.0f})
                    for (float sy : {-1.0f, 1.0f})
                        corners[k++] = view.position + forward * d + right * (sx * tanX * d) + up * (sy * tanY * d);
            glm::vec3 center(0.0f);
            for (const auto& p : corners) center += p;
            center /= 8.0f;
            float radius = 0.0f;
            for (const auto& p : corners) radius = std::max(radius, glm::distance(p, center));
            radius = std::ceil(radius * 2.0f) * 0.5f;  // évite les variations dues aux arrondis

            // Centre calé sur un texel de la cascade, dans le repère de la lumière.
            const float texel = 2.0f * radius / float(kSize);
            glm::vec3 lc = glm::vec3(lightView * glm::vec4(center, 1.0f));
            lc.x = std::floor(lc.x / texel) * texel;
            lc.y = std::floor(lc.y / texel) * texel;
            const glm::mat4 projection = glm::orthoRH_ZO(lc.x - radius, lc.x + radius, lc.y - radius, lc.y + radius,
                                                         -lc.z - radius - kCasterReach, -lc.z + radius);
            cascades_[c] = {projection * lightView, texel, c};
            u.cascades[c] = cascades_[c].viewProj;
            u.splits[int(c)] = farDistance;
            u.texelWorld[int(c)] = texel;
            nearDistance = farDistance;
        }
        u.cameraForward.w = 1.0f;
    }

    // Couche du ciel : vue orthographique de haut en bas, calée sur sa grille de texels (pas de
    // scintillement quand la caméra bouge). Profondeur classique : 0 au plus haut.
    sky_ = view.skyOcclusion;
    if (sky_) {
        constexpr float kAbove = 400.0f, kBelow = 300.0f;
        const float texel = 2.0f * kSkyRadius / float(kSize);
        const float cx = std::floor(view.position.x / texel) * texel;
        const float cz = std::floor(view.position.z / texel) * texel;
        const glm::vec3 eye(cx, view.position.y + kAbove, cz);
        const glm::mat4 skyView = glm::lookAtRH(eye, eye - glm::vec3(0, 1, 0), glm::vec3(0, 0, -1));
        const glm::mat4 projection =
            glm::orthoRH_ZO(-kSkyRadius, kSkyRadius, -kSkyRadius, kSkyRadius, 0.0f, kAbove + kBelow);
        cascades_[kSkyLayer] = {projection * skyView, texel, kSkyLayer};
        u.sky = cascades_[kSkyLayer].viewProj;
        u.skyInfo.x = 1.0f;
        u.skyInfo.y = 1.0f / (2.0f * kSkyRadius);
    }
    std::memcpy(uniforms_[ring_].mapped, &u, sizeof(u));
}

void ShadowMap::record(VkCommandBuffer cmd, const DrawCasters& draw) {
    // Ombres désactivées : la carte doit tout de même être dans sa mise en page de lecture.
    if (!enabled_ && !sky_ && initialized_) return;
    depthBarrier(cmd, image_.image, initialized_ ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                 VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                 VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    initialized_ = true;

    for (uint32_t c = 0; c < kLayers; ++c) {
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView = layerViews_[c];
        depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {1.0f, 0};  // profondeur classique ici : 1 = rien
        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea = {{0, 0}, {kSize, kSize}};
        info.layerCount = 1;
        info.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &info);
        VkViewport viewport{0.0f, 0.0f, float(kSize), float(kSize), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, {kSize, kSize}};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        if (c == kSkyLayer ? sky_ : enabled_ && cascadeUsed_[c]) draw(cmd, cascades_[c]);
        vkCmdEndRendering(cmd);
    }

    depthBarrier(cmd, image_.image, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                 VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

} // namespace wow
