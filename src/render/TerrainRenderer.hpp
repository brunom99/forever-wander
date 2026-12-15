#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "formats/Adt.hpp"
#include "world/RiverFlow.hpp"
#include "render/VulkanContext.hpp"

namespace wow {
class TextureManager;
}

namespace wow {

// Une cascade des ombres portées : projection orthographique depuis la lumière.
struct ShadowCascade {
    glm::mat4 viewProj;
    float texelWorld = 0.0f;  // taille d'un texel en yards : les objets plus petits ne projettent rien
    uint32_t index = 0;
};

struct TerrainDrawParams {
    glm::mat4 viewProj;
    // Set 1 des shaders (ombres portées, ShadowMap) ; lié avec le set des textures.
    VkDescriptorSet shadowSet = VK_NULL_HANDLE;
    glm::vec3 cameraPos;
    glm::vec3 cameraRight{1.0f, 0.0f, 0.0f}, cameraUp{0.0f, 1.0f, 0.0f};  // billboards
    glm::vec3 sunDirection;  // vers le soleil, normalisé
    glm::vec3 fogColor;
    float fogStart, fogEnd;
    float atmosphere = 0.0f;  // 0 ou 1 : brume au sol et brouillard éclairé vers le soleil (fog.glsl)
    // Hauteur de la caméra au-dessus du sol : le brouillard du jeu est dense au sol et s'éclaircit en
    // altitude (fog.glsl) ; cullDistance : au-delà, tout est dans le brouillard (doodads, ombres).
    float fogAltitude = 0.0f;
    float cullDistance = 1e9f;
    // Champ w de fogColor : ambiance (0 ou 1) + 2 x altitude en 1/16 de yard (paliers invisibles).
    float fogPacked() const { return atmosphere + 2.0f * std::round(std::clamp(fogAltitude, 0.0f, 20000.0f) * 16.0f); }
    bool wireframe = false;
    bool textured = true;  // sinon : couleurs selon l'altitude
    bool water = true;
    bool terrainShadows = true;  // ombres du relief (TerrainShadows)
    float time = 0.0f;     // secondes, pour l'animation de l'eau
    float nearPlane = 0.5f, farPlane = 10000.0f;  // projection : profondeur linéaire de la scène
    // Éclairage (LightData), couleurs linéaires.
    glm::vec3 sunColor{1.0f, 0.96f, 0.88f};
    glm::vec3 ambientColor{0.25f, 0.28f, 0.34f};
    glm::vec3 skyColor{0.35f, 0.55f, 0.80f};  // reflets de l'eau
    // Soleil dessiné dans le ciel (vers lui, normalisé) : son reflet sur l'eau. Distinct de sunDirection,
    // la lumière du jeu, qui vient toujours du nord-ouest.
    glm::vec3 visibleSun{0.0f, 1.0f, 0.0f};
    glm::vec3 riverClose{0.10f, 0.32f, 0.30f}, riverFar{0.02f, 0.10f, 0.12f};
    glm::vec3 oceanClose{0.06f, 0.30f, 0.34f}, oceanFar{0.01f, 0.06f, 0.12f};
    // Image courante de l'animation de surface de chaque liquide (slot de texture, 0 : rendu procédural).
    uint32_t liquidSlots[4] = {0, 0, 0, 0};
};

struct TerrainStats {
    int residentTiles = 0;
    int drawnTiles = 0;
    size_t drawnTriangles = 0;
    int drawnWaterTiles = 0;
};

class TerrainRenderer {
public:
    // shadowLayout : set 1 des shaders (ombres portées).
    TerrainRenderer(VulkanContext& context, TextureManager& textures, VkDescriptorSetLayout shadowLayout,
                    const std::string& shaderDir);
    // Copie de la scène (couleur, profondeur) : layout et set, lus aussi par les effets des M2.
    VkDescriptorSetLayout sceneLayout() const { return sceneLayout_; }
    VkDescriptorSet sceneSet() { updateSceneSet(); return sceneSet_; }
    ~TerrainRenderer();
    TerrainRenderer(const TerrainRenderer&) = delete;
    TerrainRenderer& operator=(const TerrainRenderer&) = delete;

    // alphaSlot : masques de la tuile dans le TextureManager (libérés avec la tuile).
    void upload(int key, const TerrainMesh& mesh, const WaterMesh& water, uint32_t alphaSlot);
    void remove(int key);
    void clear();
    std::vector<int> residentKeys() const;
    // Liquides hors terrain (bâtiments : MLIQ), déjà dans le repère du viewer.
    void uploadWater(uint64_t key, const WaterMesh& water);
    // Courant des rivières, calculé après le chargement des premières tuiles : renvoie leurs sommets.
    void applyRiverFlow(const FlowField& field);
    void removeWater(uint64_t key);
    // Carte d'ombres de la tuile (slot du TextureManager, libéré avec la tuile ou au remplacement).
    // Faux si la tuile n'est pas chargée : l'appelant libère alors le slot.
    bool setShadow(int key, uint32_t slot);
    static constexpr uint32_t kNoShadow = ~0u;

    // Le sol (opaque), puis les liquides (transparents) après tous les objets opaques.
    void draw(VkCommandBuffer cmd, const TerrainDrawParams& params);
    void drawWater(VkCommandBuffer cmd, const TerrainDrawParams& params);
    // Relief dans une cascade des ombres portées (hors de tout autre rendu, profondeur seule).
    void drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade);
    const TerrainStats& stats() const { return stats_; }

private:
    struct GpuTile {
        GpuBuffer vertices, indices;
        uint32_t indexCount = 0;
        uint32_t alphaSlot = 0;
        uint32_t shadowSlot = kNoShadow;
        glm::vec3 boundsMin, boundsMax;
        GpuBuffer waterVertices, waterIndices;
        uint32_t waterIndexCount = 0;
        glm::vec3 waterMin, waterMax;
        std::vector<WaterVertex> waterCpu;  // pour y ranger le courant des rivières après coup
    };
    enum class PipelineKind { Terrain, Water, Shadow };

    VkPipeline createPipeline(VkShaderModule vert, VkShaderModule frag, VkPolygonMode mode, PipelineKind kind);
    void updateSceneSet();
    static void setWaterBounds(GpuTile& tile);  // boîte des liquides, d'après waterCpu

    VulkanContext& context_;
    TextureManager& textures_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelineFill_ = VK_NULL_HANDLE;
    VkPipeline pipelineWire_ = VK_NULL_HANDLE;
    VkPipeline pipelineWater_ = VK_NULL_HANDLE;
    VkPipeline pipelineShadow_ = VK_NULL_HANDLE;
    // Set 2 des liquides : copie de la scène (couleur, profondeur), VulkanContext::copyScene.
    VkDescriptorSetLayout sceneLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool scenePool_ = VK_NULL_HANDLE;
    VkDescriptorSet sceneSet_ = VK_NULL_HANDLE;
    VkSampler linearSampler_ = VK_NULL_HANDLE, nearestSampler_ = VK_NULL_HANDLE;
    uint64_t sceneSetGeneration_ = 0;  // génération de la swapchain décrite dans sceneSet_
    std::unordered_map<int, GpuTile> tiles_;
    struct GpuWater {
        GpuBuffer vertices, indices;
        uint32_t indexCount = 0;
        glm::vec3 boundsMin, boundsMax;
    };
    std::unordered_map<uint64_t, GpuWater> extraWater_;
    TerrainStats stats_;
};

} // namespace wow
