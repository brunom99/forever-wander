#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

struct SDL_Window;
struct VmaAllocator_T;
struct VmaAllocation_T;
using VmaAllocator = VmaAllocator_T*;
using VmaAllocation = VmaAllocation_T*;

namespace wow {

// Buffer visible par le CPU (mappé en permanence) : suffisant pour un viewer, et sur une carte
// avec Resizable BAR, VMA le place directement en mémoire vidéo.
struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    void* mapped = nullptr;
    VkDeviceSize size = 0;
};

struct GpuImage {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = nullptr;
    VkImageView view = VK_NULL_HANDLE;
};

struct FrameInfo {
    VkCommandBuffer cmd;
    uint32_t imageIndex;
    VkExtent2D extent;
};

struct VulkanOptions {
    bool validation = false;
    bool vsync = true;
};

class VulkanContext {
public:
    static constexpr uint32_t kFramesInFlight = 2;
    static constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
    // La scène est rendue hors écran (valeurs au-delà de 1 conservées : lueurs additives), puis
    // composée dans la swapchain par le post-traitement (bloom), avant l'interface.
    static constexpr VkFormat kSceneFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

    VulkanContext(SDL_Window* window, const VulkanOptions& options);
    ~VulkanContext();
    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    // Retourne nullopt si rien ne doit être dessiné (fenêtre réduite, swapchain recréée).
    std::optional<FrameInfo> beginFrame();
    // Commence le rendu de la scène dans l'image hors écran (couleur + profondeur effacées).
    // Profondeur inversée : effacée à 0.
    void beginRendering(const FrameInfo& frame, const float clearColor[4]);
    void endRendering(const FrameInfo& frame);
    // Rendu direct dans l'image de la swapchain (composition finale, interface), sans profondeur.
    void beginSwapchainRendering(const FrameInfo& frame);
    VkImage sceneImage() const { return sceneImage_.image; }
    VkImageView sceneView() const { return sceneImage_.view; }
    // Copie de la scène (couleur et profondeur) pour les liquides : hors de tout rendu ; la suite
    // de la scène reprend avec resumeRendering (contenus conservés).
    void copyScene(const FrameInfo& frame);
    void resumeRendering(const FrameInfo& frame);
    VkImageView sceneCopyView() const { return sceneCopy_.view; }  // SHADER_READ_ONLY_OPTIMAL
    VkImageView depthCopyView() const { return depthCopy_.view; }  // SHADER_READ_ONLY_OPTIMAL
    // Incrémenté à chaque recréation des images de la scène (descripteurs à réécrire).
    uint64_t swapchainGeneration() const { return swapchainGeneration_; }
    // Soumet et présente. Si screenshotPath est non vide, enregistre l'image en PNG.
    void endFrame(const FrameInfo& frame, const std::string& screenshotPath = {});

    void notifyResized() { swapchainDirty_ = true; }
    void waitIdle();

    GpuBuffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage);
    // Tampon en mémoire vidéo, en lecture seule pour le GPU (géométrie) : son contenu y est copié au
    // début de la prochaine frame (beginFrame), avant tout dessin. Sans Resizable BAR, les tampons de
    // createBuffer restent en mémoire système, lue à travers le bus PCIe à chaque dessin.
    GpuBuffer createStaticBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage);
    // Détruit le buffer une fois que les frames en vol qui l'utilisent sont terminées.
    void destroyBufferDeferred(GpuBuffer& buffer);
    // Image en mémoire vidéo, avec sa vue (toutes les mips et couches).
    GpuImage createImage(const VkImageCreateInfo& info, VkImageViewType viewType);
    void destroyImageDeferred(GpuImage& image);
    // Exécute `action` une fois que les frames déjà commencées sont terminées sur le GPU.
    void deferUntilIdle(std::function<void()> action);
    // Attend le GPU et exécute immédiatement toutes les actions différées.
    void flushDeferred();
    VkShaderModule loadShader(const std::string& path);

    VkInstance instance() const { return instance_; }
    VkPhysicalDevice physicalDevice() const { return physicalDevice_; }
    VkDevice device() const { return device_; }
    VkQueue queue() const { return queue_; }
    uint32_t queueFamily() const { return queueFamily_; }
    VkFormat swapchainFormat() const { return swapchainFormat_; }
    uint32_t swapchainImageCount() const { return uint32_t(swapchainImages_.size()); }
    uint32_t minImageCount() const { return minImageCount_; }
    bool wireframeSupported() const { return wireframeSupported_; }
    bool depthClampSupported() const { return depthClampSupported_; }
    float maxAnisotropy() const { return maxAnisotropy_; }
    const std::string& deviceName() const { return deviceName_; }
    uint32_t validationMessages() const { return validationMessages_; }
    // Numéro de la frame en cours d'enregistrement (incrémenté par beginFrame).
    uint64_t frameNumber() const { return frameNumber_; }

private:
    struct FrameSlot {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkSemaphore imageAcquired = VK_NULL_HANDLE;
        VkFence inFlight = VK_NULL_HANDLE;
    };
    struct PendingUpload {
        GpuBuffer staging;
        VkBuffer destination;
        VkDeviceSize size;
    };
    struct PendingDelete {
        uint64_t frame;
        std::function<void()> action;
    };

    void createInstance();
    void pickPhysicalDevice();
    void createDevice();
    void createSwapchain();
    void destroySwapchain();
    void recreateSwapchain();
    void destroyBufferNow(GpuBuffer& buffer);
    void flushDeletions(bool all);
    void captureToPng(const FrameInfo& frame, const std::string& path);

    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                       VkDebugUtilsMessageTypeFlagsEXT type,
                                                       const VkDebugUtilsMessengerCallbackDataEXT* data,
                                                       void* user);

    SDL_Window* window_;
    VulkanOptions options_;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queueFamily_ = 0;
    VmaAllocator allocator_ = nullptr;
    bool wireframeSupported_ = false;
    bool depthClampSupported_ = false;
    float maxAnisotropy_ = 1.0f;
    std::string deviceName_;
    uint32_t validationMessages_ = 0;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swapchainFormat_ = VK_FORMAT_UNDEFINED;
    VkExtent2D swapchainExtent_{};
    uint32_t minImageCount_ = 2;
    std::vector<VkImage> swapchainImages_;
    std::vector<VkImageView> swapchainViews_;
    std::vector<VkSemaphore> renderFinished_;  // un par image de la swapchain
    VkImage depthImage_ = VK_NULL_HANDLE;
    VmaAllocation depthAllocation_ = nullptr;
    VkImageView depthView_ = VK_NULL_HANDLE;
    GpuImage sceneImage_;
    GpuImage sceneCopy_, depthCopy_;
    uint64_t swapchainGeneration_ = 0;
    bool swapchainDirty_ = false;

    std::array<FrameSlot, kFramesInFlight> frames_{};
    uint64_t frameNumber_ = 0;
    std::vector<PendingDelete> pendingDeletes_;
    std::vector<PendingUpload> pendingUploads_;
};

} // namespace wow
