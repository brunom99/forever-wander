#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "render/VulkanContext.hpp"

namespace wow {

// Post-traitement de la scène (image hors écran du VulkanContext) vers la swapchain : bloom
// (halo autour des zones très lumineuses : lueurs, feux, soleil sur la neige), rayons du soleil
// (god rays : le ciel autour du soleil, flouté vers lui à travers les feuillages, reliefs et nuages),
// puis composition.
class PostProcess {
public:
    PostProcess(VulkanContext& context, const std::string& shaderDir);
    ~PostProcess();
    PostProcess(const PostProcess&) = delete;
    PostProcess& operator=(const PostProcess&) = delete;

    struct Settings {
        bool bloom = true;
        float threshold = 1.0f;  // couleurs encodées en gamma : seul ce qui dépasse le blanc rayonne
        float intensity = 0.8f;
        // Rayons du soleil : position du soleil à l'écran (UV, peut sortir de l'écran), visibilité
        // (0 : derrière la caméra ou couché), couleur (linéaire) et intensité.
        bool godRays = false;
        float sunU = 0.5f, sunV = 0.5f;
        float sunVisible = 0.0f;
        float sunR = 1.0f, sunG = 1.0f, sunB = 1.0f;
        float rayIntensity = 1.0f;
        bool grading = false;  // table d'étalonnage des couleurs (setGradingTable)
    };

    // Nouvelle table d'étalonnage 32 x 32 x 32 RGBA8 (ColorGrading), envoyée au GPU à la prochaine frame.
    void setGradingTable(const std::vector<uint8_t>& rgba);

    // À appeler après le rendu de la scène (endRendering). Laisse ouvert un rendu dans la swapchain,
    // où l'interface peut encore être dessinée avant context.endRendering().
    void record(const FrameInfo& frame, const Settings& settings);

private:
    static constexpr uint32_t kMaxLevels = 6;
    static constexpr uint32_t kLutSize = 32;

    void rebuild(VkExtent2D extent);
    void destroyTargets();
    VkPipeline createPipeline(VkShaderModule vert, VkShaderModule frag, VkFormat format, bool additive);
    void pass(VkCommandBuffer cmd, VkPipeline pipeline, VkImageView target, VkExtent2D extent, VkDescriptorSet source,
              VkDescriptorSet second, VkExtent2D sourceExtent, uint32_t mode, const Settings& settings, bool load);

    VulkanContext& context_;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkSampler nearest_ = VK_NULL_HANDLE;  // profondeur
    VkPipeline reducePipeline_ = VK_NULL_HANDLE;   // extraction et réductions
    VkPipeline enlargePipeline_ = VK_NULL_HANDLE;  // agrandissements additifs
    VkPipeline compositePipeline_ = VK_NULL_HANDLE;

    VkExtent2D extent_{0, 0};
    uint64_t generation_ = ~0ull;  // génération de la swapchain des cibles (VulkanContext)
    GpuImage chain_;  // une mip par niveau de bloom (la première à la moitié de l'écran)
    uint32_t levels_ = 0;
    std::array<VkImageView, kMaxLevels> levelViews_{};
    std::array<VkExtent2D, kMaxLevels> levelExtents_{};
    VkDescriptorSet sceneSet_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, kMaxLevels> levelSets_{};
    GpuImage rays_;  // rayons du soleil, à la moitié de l'écran
    VkExtent2D raysExtent_{0, 0};
    VkDescriptorSet depthSet_ = VK_NULL_HANDLE;  // copie de la profondeur de la scène
    VkDescriptorSet raysSet_ = VK_NULL_HANDLE;
    GpuImage lut_;  // étalonnage des couleurs, texture 3D 32^3
    VkDescriptorSet lutSet_ = VK_NULL_HANDLE;
    GpuBuffer lutStaging_;  // table en attente d'envoi
    bool lutPending_ = false;
    bool lutReady_ = false;  // image déjà en SHADER_READ_ONLY_OPTIMAL
};

} // namespace wow
