#pragma once
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "formats/Wmo.hpp"
#include "render/ShadowMap.hpp"
#include "render/TerrainRenderer.hpp"
#include "render/VulkanContext.hpp"

namespace wow {

class CascStorage;
class TextureManager;
class M2Renderer;
class CollisionWorld;

struct WmoStats {
    int models = 0;          // modèles sur le GPU
    int loadingModels = 0;
    int instances = 0;
    int drawnInstances = 0;
    size_t drawnTriangles = 0;
    size_t shadowTriangles = 0;  // dessinés dans les cartes d'ombres (toutes cascades)
};

// Bâtiments (WMO). Les tuiles déclarent leurs placements ; un même bâtiment, listé par toutes
// les tuiles qu'il recouvre, n'est instancié qu'une fois (uniqueId), et un même modèle n'est
// chargé qu'une fois pour toutes ses instances.
class WmoRenderer {
public:
    // doodads : reçoit le décor (MODD) de chaque bâtiment instancié.
    WmoRenderer(VulkanContext& context, TextureManager& textures, const CascStorage& storage,
                M2Renderer& doodads, VkDescriptorSetLayout shadowLayout, const std::string& shaderDir);
    ~WmoRenderer();
    WmoRenderer(const WmoRenderer&) = delete;
    WmoRenderer& operator=(const WmoRenderer&) = delete;

    void addTile(int key, const std::vector<WmoPlacement>& placements);
    void removeTile(int key);
    void clear();
    // Monde physique qui reçoit les triangles de collision des bâtiments instanciés.
    void setCollision(CollisionWorld* world) { collision_ = world; }
    // Reçoit les liquides des bâtiments (MLIQ), dessinés avec l'eau du terrain.
    void setWaterRenderer(TerrainRenderer* water) { water_ = water; }

    // Envoie au GPU les modèles chargés et suit leurs textures. Une fois par frame.
    void update();
    void draw(VkCommandBuffer cmd, const TerrainDrawParams& params);
    // Bâtiments dans une cascade des ombres portées (avant draw() dans la frame).
    void drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade, bool textured);
    // Lumières des bâtiments à moins de `radius` d'un point (repère du viewer).
    void collectLights(const glm::vec3& center, float radius, std::vector<PointLight>& out) const;
    // Éclairage d'intérieur au point p (repère du viewer), pour un objet mobile (créature) : celui du
    // doodad le plus proche s'il est dans une pièce (même formule que les doodads des pièces) ; vide
    // dehors (doodad le plus proche extérieur, ou aucun à moins de quelques yards).
    std::optional<glm::vec4> interiorLight(const glm::vec3& p) const;
    // Plus aucun modèle ni texture en attente.
    bool idle() const;
    // Collisions de tous les modèles demandés connues (sans attendre leurs textures ni leur envoi au GPU).
    bool collisionReady() const;
    // Modèles demandés pas encore prêts à l'affichage (lecture, textures ou envoi au GPU en cours).
    size_t pendingCount() const;
    size_t modelCount() const { return models_.size(); }
    const WmoStats& stats() const { return stats_; }

private:
    struct GpuModel {
        GpuBuffer vertices, indices;
        uint32_t indexCount = 0;
        uint32_t opaqueCount = 0;  // les triangles opaques d'abord, puis ceux à test alpha
        glm::vec3 boundsMin, boundsMax;
        glm::vec3 ambient;
    };
    struct ModelEntry {
        int refs = 0;
        bool loading = true;
        std::optional<WmoModel> cpu;  // chargé, en attente de ses textures
        std::optional<GpuModel> gpu;  // prêt à dessiner
        bool doodadsKnown = false;    // chargé (doodads et doodadSets valides)
        std::vector<WmoDoodad> doodads;
        std::vector<WmoDoodadSet> doodadSets;
        std::vector<WmoLight> lights;  // repère du modèle
        glm::vec3 ambient{0.0f};       // MOHD, linéaire (doodads des pièces)
        bool lightenInteriors = false; // MOHD 0x8 : couleurs gardées telles quelles (voir Wmo.cpp)
        std::shared_ptr<const CollisionMesh> collision;  // connu une fois chargé (peut être vide)
        std::shared_ptr<const WaterMesh> liquid;                // repère du modèle
        std::shared_ptr<const CollisionMesh> liquidCollision;
    };
    struct Instance {
        WmoPlacement placement;
        glm::mat4 matrix;
        bool hasBounds = false;
        glm::vec3 boundsMin, boundsMax;  // repère du viewer
        int refs = 0;
        bool doodadsAdded = false;
        bool collisionAdded = false;
        bool liquidAdded = false;
    };
    struct Loaded {
        uint32_t fileDataId;
        std::optional<WmoModel> model;
    };

    VkPipeline createPipeline(VkShaderModule vert, VkShaderModule frag, VkPolygonMode mode, bool shadow);
    void computeBounds(Instance& instance, const GpuModel& model);
    void acquireModel(uint32_t fileDataId);
    void releaseModel(uint32_t fileDataId);
    void destroyModel(GpuModel& model);
    void addDoodads(uint32_t uniqueId, Instance& instance, const ModelEntry& model);
    // Lumière d'un doodad d'intérieur (voir addDoodads).
    static glm::vec4 interiorDoodadLight(const ModelEntry& model, const WmoDoodad& d);
    void loaderLoop();

    VulkanContext& context_;
    TextureManager& textures_;
    const CascStorage& storage_;
    M2Renderer& doodads_;
    CollisionWorld* collision_ = nullptr;
    TerrainRenderer* water_ = nullptr;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelineFill_ = VK_NULL_HANDLE;
    VkPipeline pipelineWire_ = VK_NULL_HANDLE;
    VkPipeline pipelineShadow_ = VK_NULL_HANDLE;       // profondeur seule
    VkPipeline pipelineShadowAlpha_ = VK_NULL_HANDLE;  // avec test alpha
    std::vector<std::pair<Instance*, const GpuModel*>> shadowList_;

    std::unordered_map<uint32_t, ModelEntry> models_;      // par FileDataID
    std::unordered_map<uint32_t, Instance> instances_;     // par uniqueId
    std::unordered_map<int, std::vector<uint32_t>> tiles_; // tuile -> uniqueIds
    WmoStats stats_;

    std::vector<std::thread> workers_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<uint32_t> queue_;
    std::vector<Loaded> loaded_;
    int loading_ = 0;
    bool stop_ = false;
};

} // namespace wow
