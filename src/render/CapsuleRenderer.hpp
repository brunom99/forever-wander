#pragma once
#include <string>

#include <glm/vec3.hpp>

#include "render/VulkanContext.hpp"

namespace wow {

struct TerrainDrawParams;
struct ShadowCascade;

// Capsule du mode personnage, générée dans le vertex shader (sans tampon de sommets).
class CapsuleRenderer {
public:
    CapsuleRenderer(VulkanContext& context, const std::string& shaderDir);
    ~CapsuleRenderer();
    CapsuleRenderer(const CapsuleRenderer&) = delete;
    CapsuleRenderer& operator=(const CapsuleRenderer&) = delete;

    // feet : base de la capsule ; facing : orientation (convention de Camera::yaw).
    void draw(VkCommandBuffer cmd, const TerrainDrawParams& params, const glm::vec3& feet, float radius, float height,
              float facing, const glm::vec3& color);
    // Ombre portée de la capsule dans une cascade.
    void drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade, const glm::vec3& feet, float radius, float height);

private:
    VulkanContext& context_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline shadowPipeline_ = VK_NULL_HANDLE;
};

} // namespace wow
