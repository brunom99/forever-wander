#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "render/TerrainRenderer.hpp"
#include "render/VulkanContext.hpp"

namespace wow {

// Lumière ponctuelle locale (torches et lanternes des bâtiments), repère du viewer, couleur en gamma.
struct PointLight {
    glm::vec3 position{0.0f};
    float attenStart = 0.0f;
    glm::vec3 color{0.0f};
    float attenEnd = 0.0f;
};

// Ombres portées du soleil (ou de la lune) : cartes de profondeur en cascades, vues depuis la
// lumière. Chaque cascade couvre une tranche de distance de la caméra, de plus en plus large ; elle
// est ajustée à la sphère englobant sa tranche (rayon fixe, indépendant de l'orientation) et calée
// sur ses texels, pour que les ombres ne scintillent pas quand la caméra bouge.
//
// Les shaders lisent le set 1 : binding 0 = matrices et paramètres (et lumières locales de la frame),
// binding 1 = la carte (sampler2DArrayShadow). Voir shaders/shadow.glsl.
class ShadowMap {
public:
    static constexpr uint32_t kCascades = 4;
    // Couche supplémentaire : occlusion du ciel, profondeur vue d'en haut autour de la caméra (bâtiments
    // et relief). Une surface sous un toit (tunnel, arche) ne reçoit qu'une partie de l'ambiance.
    static constexpr uint32_t kSkyLayer = kCascades;
    static constexpr uint32_t kLayers = kCascades + 1;
    static constexpr float kSkyRadius = 96.0f;  // yards autour de la caméra
    static constexpr uint32_t kSize = 2048;
    static constexpr uint32_t kMaxLights = 64;

    explicit ShadowMap(VulkanContext& context);
    ~ShadowMap();
    ShadowMap(const ShadowMap&) = delete;
    ShadowMap& operator=(const ShadowMap&) = delete;

    VkDescriptorSetLayout layout() const { return setLayout_; }

    struct View {
        glm::vec3 position, forward;  // caméra
        float fovY, aspect;
        glm::vec3 lightDirection;  // vers la lumière, normalisé
        float maxDistance;         // les ombres s'arrêtent avant (brouillard)
        float shadowDistance;      // fin de la dernière cascade (réglage), au-delà de kSplits[2]
        bool enabled;
        bool skyOcclusion;  // couche d'occlusion du ciel (bâtiments et relief vus d'en haut)
    };
    // Lumières locales de la frame (les kMaxLights premières), à donner avant update().
    void setLights(const std::vector<PointLight>& lights) { lights_ = lights; }
    // Calcule les cascades de la frame et prépare le set de descripteurs à lier.
    void update(const View& view);
    bool enabled() const { return enabled_; }
    // Set de la frame en cours (ombres désactivées : les shaders ne lisent pas la carte).
    VkDescriptorSet descriptorSet() const { return sets_[ring_]; }

    // Hors de tout rendu : dessine les ombres des objets dans chaque cascade, puis la couche du ciel
    // (cascade d'index kSkyLayer : seuls le relief et les bâtiments y sont attendus).
    using DrawCasters = std::function<void(VkCommandBuffer, const ShadowCascade&)>;
    void record(VkCommandBuffer cmd, const DrawCasters& draw);

private:
    struct Uniforms {  // std140, voir shadow.glsl
        glm::mat4 cascades[kCascades];
        glm::vec4 splits;          // fin de chaque cascade (profondeur de vue)
        glm::vec4 cameraForward;   // xyz ; w : 1 si les ombres sont actives
        glm::vec4 cameraPos;       // xyz
        glm::vec4 texelWorld;      // taille d'un texel en yards, par cascade
        glm::mat4 sky;             // projection de la couche du ciel
        glm::vec4 skyInfo;         // x : 1 si active ; y : 1 yard en coordonnées de texture ; z : 1 / kSize
        glm::uvec4 lightCount;     // x
        glm::vec4 lights[kMaxLights * 2];  // position + début d'atténuation, couleur + fin
    };
    std::vector<PointLight> lights_;

    VulkanContext& context_;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    GpuImage image_;  // tableau de kLayers couches, vue d'ensemble pour l'échantillonnage
    std::array<VkImageView, kLayers> layerViews_{};
    bool initialized_ = false;  // l'image a reçu sa première mise en page

    static constexpr size_t kRing = VulkanContext::kFramesInFlight + 1;
    std::array<GpuBuffer, kRing> uniforms_{};
    std::array<VkDescriptorSet, kRing> sets_{};
    size_t ring_ = 0;

    std::array<ShadowCascade, kLayers> cascades_{};
    std::array<bool, kCascades> cascadeUsed_{};  // tranche non vide (brouillard proche : les dernières sont vides)
    bool enabled_ = false;
    bool sky_ = false;
};

} // namespace wow
