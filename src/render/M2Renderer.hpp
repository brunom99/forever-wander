#pragma once
#include <array>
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
#include <glm/vec4.hpp>

#include "formats/M2.hpp"
#include "render/ParticleSystem.hpp"
#include "render/TerrainRenderer.hpp"
#include "render/VulkanContext.hpp"
#include "world/GroundEffects.hpp"

namespace wow {

class CascStorage;
class TextureManager;
class CollisionWorld;

struct M2Instance {
    uint32_t fileDataId = 0;
    uint64_t key = 0;       // identifiant unique (un doodad listé par plusieurs tuiles n'est créé qu'une fois)
    glm::mat4 matrix{1.0f}; // modèle -> repère du viewer
    // Éclairage imposé (intérieurs) : rgb = lumière, a = 1 ; a = 0 : soleil et ambiance de la carte.
    glm::vec4 light{0.0f};
    bool collision = true;  // faux : pas de géométrie de collision (oiseau du mode personnage)
    // Objet attaché (casque, arme d'un PNJ) : suit le point d'attache `attachment` de l'instance `parent`
    // à chaque image ; matrix est alors relative au point d'attache.
    uint64_t parent = 0;
    uint32_t attachment = 0;
};

struct M2Stats {
    int models = 0;
    int loadingModels = 0;
    int instances = 0;
    int drawnInstances = 0;
    int drawCalls = 0;
    size_t drawnTriangles = 0;
    int drawnEffects = 0;  // appels de dessin des effets (lueurs, halos)
    float cpuMs = 0.0f;  // tri et enregistrement de la frame
    int shadowInstances = 0;   // dessinées dans les cartes d'ombres (toutes cascades)
    float shadowCpuMs = 0.0f;
    int animatedModels = 0;    // modèles dont la pose a été calculée cette frame
    int bones = 0;             // matrices envoyées (toutes variantes de phase)
    int particles = 0;
    int particleSystems = 0;   // instances proches avec des émetteurs
    float particleCpuMs = 0.0f;
    int groundInstances = 0;   // herbes dessinées
    int groundDrawCalls = 0;
    size_t groundStored = 0;   // herbes semées (tuiles chargées)
};

// Doodads (modèles M2) : arbres, rochers, mobilier. Dessinés par instanciation : un appel de dessin
// par modèle visible, avec la liste de ses instances visibles (reconstruite à chaque frame).
class M2Renderer {
public:
    M2Renderer(VulkanContext& context, TextureManager& textures, const CascStorage& storage,
               VkDescriptorSetLayout shadowLayout, VkDescriptorSetLayout sceneLayout, const std::string& shaderDir);
    ~M2Renderer();
    M2Renderer(const M2Renderer&) = delete;
    M2Renderer& operator=(const M2Renderer&) = delete;

    // Un propriétaire (tuile, bâtiment) déclare ses doodads ; ils disparaissent avec lui.
    void addOwner(uint64_t owner, const std::vector<M2Instance>& instances);
    // Modèle « virtuel » : le fichier fileDataId joué avec une autre séquence (AnimationData, ex. 135 =
    // vol, et sa variante), sous l'identifiant `id` à donner aux instances (M2Instance::fileDataId).
    // À déclarer avant le premier ajout d'une instance de `id`.
    // skins : textures de la créature (voir loadM2).
    // look : apparence d'un personnage (PNJ humanoïde : textures par type, géosets), voir loadM2.
    void addModelVariant(uint32_t id, uint32_t fileDataId, uint16_t animationId, uint16_t variation,
                         const CreatureSkins& skins = {}, const CreatureWingSounds& wings = {},
                         std::shared_ptr<const CharacterLook> look = {});
    // Instance masquée : ni dessinée ni dans les ombres (l'oiseau alterne deux modèles virtuels).
    void setInstanceHidden(uint64_t key, bool hidden);
    // Pose de l'instance mélangée avec la séquence du modèle `otherModel` (même fichier, autre
    // animation : fondu entre deux allures de la monture) ; weight = part de l'autre (0 : aucun mélange).
    void setInstanceBlend(uint64_t key, uint32_t otherModel, float weight);
    // Déplace une instance (objet mobile : l'oiseau du mode personnage).
    bool moveInstance(uint64_t key, const glm::mat4& matrix);  // faux si l'instance n'existe pas
    // Change le modèle d'une instance (créature qui passe du repos à la marche : autre modèle virtuel).
    // Le nouveau modèle doit être chargé (retainModel) : sinon l'instance garde l'ancien et la fonction
    // rend faux.
    bool setInstanceModel(uint64_t key, uint32_t modelId);
    // Éclairage imposé d'une instance (voir M2Instance::light) ; ses objets attachés le suivent.
    void setInstanceLight(uint64_t key, const glm::vec4& light);
    // Garde un modèle chargé sans instance (modèles de marche des créatures, prêts avant leur premier
    // pas) ; releaseRetained le libère.
    void retainModel(uint32_t modelId) { acquireModel(modelId); }
    void releaseRetained(uint32_t modelId) { releaseModel(modelId); }
    void removeOwner(uint64_t owner);
    void clear();
    // Herbes semées d'une tuile (remplace les précédentes du même propriétaire).
    void addGroundLayer(uint64_t owner, GroundLayer layer);
    void removeGroundLayer(uint64_t owner);
    // density : part des brins dessinés (1 = groundEffectDensity 256) ; distance : fin des herbes,
    // fade : début de leur disparition (yards, comme groundEffectDist / groundEffectFade).
    void setGroundEffects(bool enabled, float density, float distance, float fade) {
        groundOn_ = enabled;
        groundDensity_ = density;
        groundDistance_ = distance;
        groundFade_ = fade;
    }
    // Herbes : après draw(), dans la même passe.
    void drawGround(VkCommandBuffer cmd, const TerrainDrawParams& params);
    // Monde physique qui reçoit la géométrie de collision des doodads.
    void setCollision(CollisionWorld* world) { collision_ = world; }

    // Animations au repos (squelettes), lueurs (effets transparents), particules.
    void setFeatures(bool animations, bool glows, bool particles) {
        animate_ = animations;
        glows_ = glows;
        particlesOn_ = particles;
    }

    void update();
    void draw(VkCommandBuffer cmd, const TerrainDrawParams& params);
    // Effets transparents (lueurs, halos) et particules des instances dessinées par draw() dans la
    // même frame ; à appeler après tous les objets opaques et les liquides.
    // sceneSet : copie de la scène (set 3, toujours lié) ; softFade : sa profondeur est à jour (eau
    // comprise), les effets se fondent dans ce qu'ils touchent.
    void drawEffects(VkCommandBuffer cmd, const TerrainDrawParams& params, VkDescriptorSet sceneSet, bool softFade);
    // Doodads dans une cascade des ombres portées (avant draw() dans la frame ; feuillage alpha-testé).
    // Les instances dont le modèle vient d'arriver n'y figurent qu'à partir de la frame suivante.
    void drawShadow(VkCommandBuffer cmd, const ShadowCascade& cascade, const TerrainDrawParams& params);
    bool idle() const;
    // Point au-dessus de la géométrie d'une instance (centre en x, z ; haut du modèle), repère du viewer :
    // étiquettes des créatures. Vide si l'instance n'existe pas, est masquée ou n'est pas encore chargée.
    std::optional<glm::vec3> instanceTop(uint64_t key) const;
    // Collisions de tous les modèles demandés connues (sans attendre leurs textures ni leur envoi au GPU).
    bool collisionReady() const;
    // Modèles demandés pas encore prêts à l'affichage (lecture, textures ou envoi au GPU en cours).
    size_t pendingCount() const;
    size_t modelCount() const { return models_.size(); }
    const M2Stats& stats() const { return stats_; }

    // Sons des doodads ($DSL, $DSO, $SND) à moins de `radius` d'un point (repère du viewer).
    struct DoodadSound {
        uint64_t key;              // instance et événement
        glm::vec3 position;        // repère du viewer
        const M2SoundEvent* event;
        uint32_t eventTime;        // position (ms) dans la boucle de l'événement, phase de l'instance comprise
    };
    void collectSounds(const glm::vec3& center, float radius, std::vector<DoodadSound>& out);

private:
    static constexpr uint32_t kNoBones = 0xFFFFFFFFu;
    struct InstanceData {  // attributs par instance (binding 1)
        glm::mat4 matrix;
        glm::vec4 tint;
        uint32_t boneOffset;  // première matrice de la pose dans le tampon des os (kNoBones : statique)
        uint32_t uvOffset;    // matrices des animations de texture, dans le même tampon (kNoBones : aucune)
        uint32_t pad[2];
    };
    struct GpuModel {
        GpuBuffer vertices, indices;
        uint32_t indexCount = 0;  // géométrie opaque
        bool alphaTested = false; // feuillage : ombres dessinées avec le test alpha
        std::vector<M2EffectBatch> effects;
        glm::vec3 center;  // repère du modèle
        float radius = 0.0f;
        float top = 0.0f;  // haut de la géométrie (repère du modèle, y vers le haut)
        std::shared_ptr<const M2Animation> animation;  // pistes des os et des émetteurs
        bool skinned = false;   // os animés : pose calculée à chaque frame
        uint32_t variants = 1;  // poses décalées dans le temps (les instances ne bougent pas toutes ensemble)
        std::vector<M2Emitter> emitters;  // textures converties en slots GPU
        std::vector<M2SoundEvent> sounds;
        std::vector<M2Attachment> attachments;
    };
    struct ModelEntry {
        int refs = 0;
        bool loading = true;
        std::optional<M2Model> cpu;
        std::optional<GpuModel> gpu;
        std::shared_ptr<const CollisionMesh> collision;  // connu une fois chargé (peut être vide)
        std::vector<std::pair<float, uint32_t>> visible;  // de la frame en cours : (distance, index d'instance)
        float nearest = 0.0f;
        // Pose de la frame : variantes à la suite (bones.size() matrices chacune).
        uint64_t poseFrame = ~0ull;
        uint32_t poseOffset = kNoBones;  // dans le tampon des os de la frame
        uint64_t uvFrame = ~0ull;
        uint32_t uvOffset = kNoBones;    // matrices des animations de texture de la frame
        // Fichier et séquence d'où vient l'animation : les modèles virtuels qui ne diffèrent que par
        // leurs textures ou géosets (PNJ humanoïdes) partagent la même pose, calculée une fois.
        uint64_t poseKey = 0;
    };
    struct SharedPose {
        uint64_t frame = ~0ull;
        uint32_t offset = kNoBones, total = 0;
        std::vector<glm::mat4> pose;  // copie lue par les objets attachés
    };
    // Objets attachés : replacés sur leur parent à chaque image (beginFrame).
    void updateAttachments();
    size_t attachedCount_ = 0;
    std::unordered_map<uint64_t, SharedPose> sharedPoses_;
    struct Instance {
        uint64_t key;
        ModelEntry* model;
        uint32_t fileDataId;
        glm::mat4 matrix;
        glm::vec4 light;
        float scale;  // échelle de la matrice (pour le rayon)
        int refs = 0;
        uint32_t phase = 0;  // variante de pose (dérivée de la clé)
        // Sphère englobante dans le repère du viewer, calculée une fois le modèle chargé.
        bool hasBounds = false;
        float cx = 0, cy = 0, cz = 0, radius = 0;
        bool collisionAdded = false;
        bool collision = true;
        bool hidden = false;
        // Fondu vers la pose d'un autre modèle (setInstanceBlend), calculé une fois par frame.
        uint32_t blendModel = 0;
        float blendWeight = 0.0f;
        // Objet attaché (voir M2Instance) : local = matrice relative au point d'attache.
        uint64_t parent = 0;
        uint32_t attachment = 0;
        glm::mat4 local{1.0f};
        bool detached = false;  // parent absent ou pas prêt : non dessiné
        uint64_t blendFrame = ~0ull;
        uint32_t blendOffset = kNoBones;
    };
    struct Loaded {
        uint32_t fileDataId;
        std::optional<M2Model> model;
        uint64_t poseKey;
    };

    VkPipeline createPipeline(VkShaderModule vert, VkShaderModule frag, VkPolygonMode mode, uint32_t blendMode,
                              bool shadow = false, bool particles = false, bool ground = false);
    // Référence sur un modèle (chargement lancé au premier appel) ; release le libère au dernier.
    ModelEntry& acquireModel(uint32_t fileDataId);
    void releaseModel(uint32_t fileDataId);
    void removeInstance(uint64_t key);
    void loaderLoop();
    // Début de frame (premier appel de dessin) : temps d'animation, tampon des os.
    void beginFrame(float time);
    // Pose du modèle pour cette frame (calculée au premier appel) : décalage dans le tampon des os,
    // kNoBones si statique ou si le tampon est plein.
    uint32_t poseOf(ModelEntry& model);
    // Matrices des animations de texture du modèle pour cette frame (kNoBones si aucune).
    uint32_t textureMatricesOf(ModelEntry& model);
    uint32_t instanceBones(ModelEntry& model, Instance& instance) {
        if (instance.blendWeight > 0.0f) return blendedPoseOf(model, instance);
        const uint32_t offset = poseOf(model);
        if (offset == kNoBones) return kNoBones;
        const auto& gpu = *model.gpu;
        return offset + (instance.phase % gpu.variants) * uint32_t(gpu.animation->bones.size());
    }
    // Pose de l'instance mélangée (setInstanceBlend) ; repli sur la pose du modèle si l'autre manque.
    uint32_t blendedPoseOf(ModelEntry& model, Instance& instance);
    uint32_t sequenceTime(const GpuModel& model, uint32_t variant) const;
    void drawParticles(VkCommandBuffer cmd);

    VulkanContext& context_;
    TextureManager& textures_;
    const CascStorage& storage_;
    CollisionWorld* collision_ = nullptr;
    bool collisionPending_ = false;  // des instances attendent la collision de leur modèle
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelineFill_ = VK_NULL_HANDLE;
    VkPipeline pipelineWire_ = VK_NULL_HANDLE;
    VkPipeline pipelineShadow_ = VK_NULL_HANDLE;       // profondeur seule
    VkPipeline pipelineShadowAlpha_ = VK_NULL_HANDLE;  // avec test alpha (feuillage)
    VkDescriptorSet shadowSet_ = VK_NULL_HANDLE;  // de la frame (draw) : rejoué par drawEffects
    std::array<VkPipeline, 8> effectPipelines_{};  // par mode de mélange (2 à 7)
    std::array<VkPipeline, 8> particlePipelines_{};  // par mode de mélange (2 à 7 ; 0 et 1 : celui de 2)
    bool animate_ = true, glows_ = true, particlesOn_ = true;

    // Temps de la frame.
    uint64_t frame_ = ~0ull;
    float lastTime_ = -1.0f;
    float frameDt_ = 0.0f;
    uint64_t animationMs_ = 0;

    // Matrices des os de la frame (tampon en anneau, lu par le shader de sommets : set 2).
    static constexpr uint32_t kMaxBones = 65536;
    VkDescriptorSetLayout boneLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool bonePool_ = VK_NULL_HANDLE;
    std::array<VkDescriptorSet, VulkanContext::kFramesInFlight + 1> boneSets_{};
    std::array<GpuBuffer, VulkanContext::kFramesInFlight + 1> boneBuffers_{};
    size_t boneRing_ = 0;
    uint32_t boneWrite_ = 0;

    // Particules des instances proches dessinées cette frame.
    ParticleSystems particles_;
    std::vector<ParticleSystems::Source> particleSources_;
    std::vector<ParticleSystems::Batch> particleBatches_;
    std::array<GpuBuffer, VulkanContext::kFramesInFlight + 1> particleBuffers_{};
    size_t particleRing_ = 0;

    // Instances de la frame dont le modèle a des effets : rejouées par drawEffects().
    struct EffectRange {
        const GpuModel* model;
        uint32_t firstInstance, count;
    };
    std::vector<EffectRange> effectRanges_;
    VkBuffer effectBuffer_ = VK_NULL_HANDLE;
    struct EffectPush {
        glm::mat4 viewProj;
        glm::vec4 cameraPos, sunDir, fogColor;
        glm::uvec4 params;
        glm::vec4 sunColor, ambient, cameraRight, cameraUp, batchColor;
    } effectPush_{};

    // Herbes des tuiles.
    struct GroundTile {
        std::vector<uint32_t> models;  // FileDataIDs (références prises)
        GpuBuffer instances;
        std::vector<GroundRange> ranges;
        std::array<glm::vec4, 256> bounds{};
        size_t count = 0;
    };
    std::unordered_map<uint64_t, GroundTile> ground_;
    VkPipeline pipelineGround_ = VK_NULL_HANDLE;
    bool groundOn_ = true;
    float groundDensity_ = 1.0f, groundDistance_ = 140.0f, groundFade_ = 100.0f;

    std::unordered_map<uint32_t, ModelEntry> models_;  // par FileDataID (adresses stables)
    std::vector<Instance> instances_;                   // parcourues à chaque frame
    std::unordered_map<uint64_t, size_t> instanceIndex_;
    std::unordered_map<uint64_t, std::vector<uint64_t>> owners_;
    std::vector<ModelEntry*> drawList_;
    uint64_t instancesVersion_ = 0;        // change à chaque ajout ou retrait d'instance, ou modèle sonore prêt
    uint64_t soundListVersion_ = ~0ull;
    std::vector<uint32_t> soundInstances_;  // index des instances dont le modèle a des sons

    // Tampons d'instances, un par frame en vol (+1 de marge).
    static constexpr size_t kInstanceRing = VulkanContext::kFramesInFlight + 1;
    std::array<GpuBuffer, kInstanceRing> instanceBuffers_{};
    std::array<size_t, kInstanceRing> instanceCapacity_{};
    size_t ringIndex_ = 0;
    // Instances des cartes d'ombres : toutes les cascades d'une frame à la suite.
    std::array<GpuBuffer, kInstanceRing> shadowBuffers_{};
    std::array<size_t, kInstanceRing> shadowCapacity_{};
    size_t shadowRing_ = 0, shadowWrite_ = 0;
    std::vector<ModelEntry*> shadowList_;
    M2Stats stats_;

    std::vector<std::thread> workers_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<uint32_t> queue_;
    struct ModelVariant {
        uint32_t fileDataId;
        uint16_t animationId, variation;
        CreatureSkins skins;
        CreatureWingSounds wings;
        std::shared_ptr<const CharacterLook> look;
    };
    std::unordered_map<uint32_t, ModelVariant> variants_;  // sous mutex_ (lu par les chargeurs)
    std::vector<Loaded> loaded_;
    int loading_ = 0;
    bool stop_ = false;
};

} // namespace wow
