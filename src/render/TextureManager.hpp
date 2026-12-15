#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "formats/Blp.hpp"
#include "render/VulkanContext.hpp"

namespace wow {

class CascStorage;

// Textures du jeu côté GPU, accessibles aux shaders par un index ("bindless") :
//   set 0, binding 0 : sampler2D textures[]        (textures du jeu ; slot 0 = gris par défaut)
//   set 0, binding 1 : sampler2DArray alphaMaps[]  (masques de mélange du terrain, un par tuile)
// Les BLP sont lus et décodés sur un thread ; l'envoi au GPU est enregistré dans la frame suivante.
class TextureManager {
public:
    // Plafond des textures du jeu (jamais libérées : un continent en charge ~4000, un changement de carte
    // en ajoute autant). Réduit au besoin à la limite du GPU, voir maxTextures_.
    static constexpr uint32_t kMaxTextures = 16384;
    static constexpr uint32_t kMaxAlphaMaps = 2048;  // masques + ombres du relief, par tuile
    static constexpr uint32_t kDefaultTexture = 0;

    TextureManager(VulkanContext& context, const CascStorage& storage);
    ~TextureManager();
    TextureManager(const TextureManager&) = delete;
    TextureManager& operator=(const TextureManager&) = delete;

    // Slot de la texture si elle est prête (kDefaultTexture si illisible) ; sinon lance son
    // chargement et retourne nullopt.
    std::optional<uint32_t> diffuse(uint32_t fileDataId);
    // Texture prête dont l'alpha est un champ de distance (BlpImage::distanceAlpha).
    bool distanceAlpha(uint32_t slot) const { return distanceAlphaSlots_.contains(slot); }

    // Tableau de masques 64 x 64 RGBA8 (une couche par chunk). Retourne le slot.
    uint32_t createAlphaArray(std::span<const uint8_t> rgba, uint32_t layers);
    // Ombres du relief d'une tuile (size x size, RG8), même espace de slots que les masques.
    uint32_t createTerrainShadow(std::span<const uint8_t> rg, uint32_t size);
    void releaseAlphaArray(uint32_t slot);

    // Récupère les textures décodées et enregistre les copies vers le GPU. À appeler au début
    // de chaque frame, avant le rendu.
    void recordUploads(VkCommandBuffer cmd);

    VkDescriptorSetLayout layout() const { return layout_; }
    VkDescriptorSet descriptorSet() const { return set_; }
    size_t loadedCount() const { return diffuseImages_.size(); }
    size_t pendingCount() const;

private:
    struct Upload {
        GpuBuffer staging;
        VkImage image;
        uint32_t mipLevels, layers;
        std::vector<VkBufferImageCopy> regions;
    };
    struct Decoded {
        uint32_t fileDataId;
        std::optional<BlpImage> image;
    };

    uint32_t createTexture(const BlpImage& image);
    uint32_t createLayers(std::span<const uint8_t> data, uint32_t width, uint32_t height, uint32_t layers,
                          VkFormat format);
    void writeDescriptor(uint32_t binding, uint32_t slot, VkImageView view, VkSampler sampler);
    void loaderLoop();

    VulkanContext& context_;
    uint32_t maxTextures_ = kMaxTextures;
    const CascStorage& storage_;
    VkDescriptorSetLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkSampler repeatSampler_ = VK_NULL_HANDLE;
    VkSampler clampSampler_ = VK_NULL_HANDLE;

    std::unordered_map<uint32_t, std::optional<uint32_t>> diffuseSlots_;  // nullopt = en cours
    std::unordered_set<uint32_t> distanceAlphaSlots_;
    std::vector<GpuImage> diffuseImages_;                                 // index = slot
    std::vector<GpuImage> alphaImages_;                                   // index = slot
    std::vector<uint32_t> freeAlphaSlots_;
    std::vector<Upload> uploads_;

    std::thread loader_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<uint32_t> queue_;
    std::vector<Decoded> decoded_;
    bool stop_ = false;
};

} // namespace wow
