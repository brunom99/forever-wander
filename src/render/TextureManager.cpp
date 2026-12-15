#include "render/TextureManager.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "casc/CascStorage.hpp"

namespace wow {
namespace {

VkFormat vulkanFormat(BlpFormat format) {
    // Les textures du jeu sont en sRGB : le GPU les convertit en linéaire à la lecture.
    switch (format) {
    case BlpFormat::Bc1: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case BlpFormat::Bc2: return VK_FORMAT_BC2_SRGB_BLOCK;
    case BlpFormat::Bc3: return VK_FORMAT_BC3_SRGB_BLOCK;
    case BlpFormat::Rgba8: return VK_FORMAT_R8G8B8A8_SRGB;
    }
    return VK_FORMAT_R8G8B8A8_SRGB;
}

// Taille attendue d'une mip (blocs 4x4 pour les formats BC).
size_t mipByteSize(BlpFormat format, uint32_t w, uint32_t h) {
    const size_t bw = std::max(1u, (w + 3) / 4), bh = std::max(1u, (h + 3) / 4);
    switch (format) {
    case BlpFormat::Bc1: return bw * bh * 8;
    case BlpFormat::Bc2:
    case BlpFormat::Bc3: return bw * bh * 16;
    case BlpFormat::Rgba8: return size_t(w) * h * 4;
    }
    return 0;
}

void check(VkResult result, const char* what) {
    if (result != VK_SUCCESS) throw std::runtime_error(std::string(what) + " a échoué");
}

} // namespace

TextureManager::TextureManager(VulkanContext& context, const CascStorage& storage)
    : context_(context), storage_(storage) {
    VkDevice device = context_.device();

    VkPhysicalDeviceVulkan12Properties props12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    props.pNext = &props12;
    vkGetPhysicalDeviceProperties2(context_.physicalDevice(), &props);
    const uint32_t limit = std::min(props12.maxDescriptorSetUpdateAfterBindSampledImages,
                                    props12.maxPerStageDescriptorUpdateAfterBindSampledImages);
    if (limit > kMaxAlphaMaps) maxTextures_ = std::min(kMaxTextures, limit - kMaxAlphaMaps);

    const VkDescriptorBindingFlags bindingFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                                  VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                                  VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorBindingFlags flags[2] = {bindingFlags, bindingFlags};
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    flagsInfo.bindingCount = 2;
    flagsInfo.pBindingFlags = flags;
    VkDescriptorSetLayoutBinding bindings[2] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxTextures_, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxAlphaMaps, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layoutInfo.pNext = &flagsInfo;
    layoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    layoutInfo.bindingCount = 2;
    layoutInfo.pBindings = bindings;
    check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &layout_), "vkCreateDescriptorSetLayout");

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxTextures_ + kMaxAlphaMaps};
    VkDescriptorPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool_), "vkCreateDescriptorPool");

    VkDescriptorSetAllocateInfo allocInfo{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocInfo.descriptorPool = pool_;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &layout_;
    check(vkAllocateDescriptorSets(device, &allocInfo, &set_), "vkAllocateDescriptorSets");

    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    sampler.anisotropyEnable = context_.maxAnisotropy() > 1.0f ? VK_TRUE : VK_FALSE;
    sampler.maxAnisotropy = std::min(16.0f, context_.maxAnisotropy());
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    check(vkCreateSampler(device, &sampler, nullptr, &repeatSampler_), "vkCreateSampler");
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.anisotropyEnable = VK_FALSE;
    sampler.maxLod = 0.0f;
    check(vkCreateSampler(device, &sampler, nullptr, &clampSampler_), "vkCreateSampler");

    // Slot 0 : texture grise par défaut.
    BlpImage gray{BlpFormat::Rgba8, {BlpMip{1, 1, {128, 128, 128, 255}}}};
    createTexture(gray);

    loader_ = std::thread([this] { loaderLoop(); });
}

TextureManager::~TextureManager() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    loader_.join();

    for (auto& upload : uploads_) context_.destroyBufferDeferred(upload.staging);
    for (auto& image : diffuseImages_) context_.destroyImageDeferred(image);
    for (auto& image : alphaImages_) context_.destroyImageDeferred(image);
    context_.flushDeferred();  // les actions différées ne doivent pas survivre à cet objet

    VkDevice device = context_.device();
    vkDestroySampler(device, repeatSampler_, nullptr);
    vkDestroySampler(device, clampSampler_, nullptr);
    vkDestroyDescriptorPool(device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device, layout_, nullptr);
}

std::optional<uint32_t> TextureManager::diffuse(uint32_t fileDataId) {
    if (fileDataId == 0) return kDefaultTexture;
    auto it = diffuseSlots_.find(fileDataId);
    if (it != diffuseSlots_.end()) return it->second;
    diffuseSlots_.emplace(fileDataId, std::nullopt);
    {
        std::lock_guard lock(mutex_);
        queue_.push_back(fileDataId);
    }
    wake_.notify_one();
    return std::nullopt;
}

size_t TextureManager::pendingCount() const {
    std::lock_guard lock(mutex_);
    return queue_.size() + decoded_.size();
}

void TextureManager::loaderLoop() {
    for (;;) {
        uint32_t id;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            id = queue_.front();
            queue_.pop_front();
        }
        Decoded result{id, std::nullopt};
        if (auto bytes = storage_.read(id)) result.image = parseBlp(*bytes);
        std::lock_guard lock(mutex_);
        decoded_.push_back(std::move(result));
    }
}

void TextureManager::writeDescriptor(uint32_t binding, uint32_t slot, VkImageView view, VkSampler sampler) {
    VkDescriptorImageInfo imageInfo{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set_;
    write.dstBinding = binding;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &imageInfo;
    vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
}

uint32_t TextureManager::createTexture(const BlpImage& blp) {
    if (diffuseImages_.size() >= maxTextures_) return kDefaultTexture;

    // Toutes les mips à la suite dans un buffer de transfert (alignées sur 16 octets).
    std::vector<size_t> offsets;
    size_t total = 0;
    for (const auto& mip : blp.mips) {
        total = (total + 15) & ~size_t(15);
        offsets.push_back(total);
        total += mipByteSize(blp.format, mip.width, mip.height);
    }

    Upload upload;
    upload.staging = context_.createBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    auto* dst = static_cast<uint8_t*>(upload.staging.mapped);
    std::memset(dst, 0, total);
    for (size_t i = 0; i < blp.mips.size(); ++i) {
        const auto& mip = blp.mips[i];
        const size_t size = std::min(mip.data.size(), mipByteSize(blp.format, mip.width, mip.height));
        std::memcpy(dst + offsets[i], mip.data.data(), size);
        VkBufferImageCopy region{};
        region.bufferOffset = offsets[i];
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, uint32_t(i), 0, 1};
        region.imageExtent = {mip.width, mip.height, 1};
        upload.regions.push_back(region);
    }

    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = vulkanFormat(blp.format);
    info.extent = {blp.mips[0].width, blp.mips[0].height, 1};
    info.mipLevels = uint32_t(blp.mips.size());
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    GpuImage image = context_.createImage(info, VK_IMAGE_VIEW_TYPE_2D);
    upload.image = image.image;
    upload.mipLevels = info.mipLevels;
    upload.layers = 1;
    uploads_.push_back(std::move(upload));

    const auto slot = uint32_t(diffuseImages_.size());
    diffuseImages_.push_back(image);
    if (blp.distanceAlpha) distanceAlphaSlots_.insert(slot);
    writeDescriptor(0, slot, image.view, repeatSampler_);
    return slot;
}

uint32_t TextureManager::createAlphaArray(std::span<const uint8_t> rgba, uint32_t layers) {
    return createLayers(rgba, 64, 64, layers, VK_FORMAT_R8G8B8A8_UNORM);
}

uint32_t TextureManager::createTerrainShadow(std::span<const uint8_t> rg, uint32_t size) {
    return createLayers(rg, size, size, 1, VK_FORMAT_R8G8_UNORM);
}

uint32_t TextureManager::createLayers(std::span<const uint8_t> data, uint32_t width, uint32_t height, uint32_t layers,
                                      VkFormat format) {
    uint32_t slot;
    if (!freeAlphaSlots_.empty()) {
        slot = freeAlphaSlots_.back();
        freeAlphaSlots_.pop_back();
    } else {
        if (alphaImages_.size() >= kMaxAlphaMaps) throw std::runtime_error("Trop de masques alpha chargés");
        slot = uint32_t(alphaImages_.size());
        alphaImages_.emplace_back();
    }

    Upload upload;
    upload.staging = context_.createBuffer(data.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    std::memcpy(upload.staging.mapped, data.data(), data.size());
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers};
    region.imageExtent = {width, height, 1};
    upload.regions.push_back(region);

    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;  // opacités, ombres : valeurs linéaires
    info.extent = {width, height, 1};
    info.mipLevels = 1;
    info.arrayLayers = layers;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    GpuImage image = context_.createImage(info, VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    upload.image = image.image;
    upload.mipLevels = 1;
    upload.layers = layers;
    uploads_.push_back(std::move(upload));

    alphaImages_[slot] = image;
    writeDescriptor(1, slot, image.view, clampSampler_);
    return slot;
}

void TextureManager::releaseAlphaArray(uint32_t slot) {
    if (slot >= alphaImages_.size()) return;
    context_.destroyImageDeferred(alphaImages_[slot]);
    // Le slot n'est réutilisé qu'une fois les frames qui l'utilisent terminées.
    context_.deferUntilIdle([this, slot] { freeAlphaSlots_.push_back(slot); });
}

void TextureManager::recordUploads(VkCommandBuffer cmd) {
    std::vector<Decoded> decoded;
    {
        std::lock_guard lock(mutex_);
        decoded.swap(decoded_);
    }
    for (auto& d : decoded)
        diffuseSlots_[d.fileDataId] = d.image ? createTexture(*d.image) : kDefaultTexture;

    for (auto& upload : uploads_) {
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, upload.mipLevels, 0, upload.layers};
        VkImageMemoryBarrier2 toTransfer{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        toTransfer.srcStageMask = VK_PIPELINE_STAGE_2_NONE;
        toTransfer.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        toTransfer.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = upload.image;
        toTransfer.subresourceRange = range;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &toTransfer;
        vkCmdPipelineBarrier2(cmd, &dep);

        vkCmdCopyBufferToImage(cmd, upload.staging.buffer, upload.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               uint32_t(upload.regions.size()), upload.regions.data());

        VkImageMemoryBarrier2 toShader = toTransfer;
        toShader.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        toShader.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        toShader.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        toShader.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        toShader.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toShader.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        dep.pImageMemoryBarriers = &toShader;
        vkCmdPipelineBarrier2(cmd, &dep);

        context_.destroyBufferDeferred(upload.staging);
    }
    uploads_.clear();
}

} // namespace wow
