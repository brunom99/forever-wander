#pragma once
#include <string>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "render/VulkanContext.hpp"
#include "world/Lighting.hpp"

namespace wow {

// Ciel : dégradé du jeu (LightData) selon la hauteur de la direction de vue, et disque du soleil.
// Dessiné en premier, en plein écran, sans profondeur.
class SkyRenderer {
public:
    SkyRenderer(VulkanContext& context, const std::string& shaderDir);
    ~SkyRenderer();
    SkyRenderer(const SkyRenderer&) = delete;
    SkyRenderer& operator=(const SkyRenderer&) = delete;

    void draw(VkCommandBuffer cmd, const glm::mat4& viewProj, const glm::vec3& cameraPos, const glm::vec3& sunDir,
              const LightingState& lighting, float time, bool clouds);  // time : dérive des nuages (s)

private:
    VulkanContext& context_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

} // namespace wow
