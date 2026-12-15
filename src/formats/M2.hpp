#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "formats/Wmo.hpp"  // FileReader

namespace wow {

// Placement d'un doodad (modèle M2 : arbre, rocher, mobilier...) : entrée MDDF d'un _obj0.adt.
struct DoodadPlacement {
    uint32_t fileDataId = 0;
    uint32_t uniqueId = 0;
    glm::vec3 position{0.0f};  // repère du viewer
    glm::vec3 rotation{0.0f};  // degrés
    float scale = 1.0f;
};
std::vector<DoodadPlacement> parseObj0Doodads(std::span<const uint8_t> obj0);

struct M2Vertex {
    glm::vec3 position;  // repère du modèle, axes réordonnés comme le viewer : (x, z, -y)
    glm::vec3 normal;
    glm::vec2 uv;
    uint32_t flags;      // bits 0-7 : kM2Vertex* ; bits 16-31 : texture (index local, puis slot GPU)
    glm::vec3 pivot;     // centre de rotation du billboard (repère du modèle)
    uint8_t bones[4];    // os du squelette (index dans M2Animation::bones)
    uint8_t weights[4];  // poids (somme 255)
};
static_assert(sizeof(M2Vertex) == 56);
constexpr uint32_t kM2VertexUnlit = 1;
constexpr uint32_t kM2VertexAlphaTest = 2;
constexpr uint32_t kM2VertexBillboard = 4;          // tourné vers la caméra
constexpr uint32_t kM2VertexBillboardCylinder = 8;  // tourné vers la caméra autour de la verticale
constexpr uint32_t kM2VertexEffect = 16;            // sommet d'un effet (évite le partage avec l'opaque)
constexpr uint32_t kM2VertexCullBack = 32;          // matériau à une face : face arrière masquée
constexpr uint32_t kM2VertexDistanceAlpha = 64;     // alpha en champ de distance (coupé à 0,5 sans renfort)
constexpr uint32_t kM2VertexTextureShift = 16;
// Bits 8-15 : animation de texture (M2Animation::textureTransforms) + 1 ; 0 : coordonnées fixes.
constexpr uint32_t kM2VertexUvAnimShift = 8;

// Effet (lueur, halo, flamme, rayon...) : couche transparente dessinée après les objets opaques.
// blend : mode du jeu (2 alpha, 3 additif sans alpha, 4 additif, 5 modulé, 6 modulé x2, 7 alpha prémultiplié).
struct M2EffectBatch {
    uint32_t firstIndex = 0, indexCount = 0;
    uint8_t blend = 4;
    glm::vec4 color{1.0f};  // couleur et transparence au repos
};

// Piste d'animation (M2Track) réduite à la séquence choisie, ou à sa séquence globale.
template <class T>
struct M2Track {
    int16_t globalSequence = -1;
    uint16_t interpolation = 0;   // 0 : par paliers ; sinon linéaire (courbes traitées en linéaire)
    std::vector<uint32_t> times;  // ms
    std::vector<T> values;
    bool empty() const { return times.empty(); }
};

struct M2Bone {
    int16_t parent = -1;
    glm::vec3 pivot{0.0f};
    M2Track<glm::vec3> translation;
    M2Track<glm::quat> rotation;
    M2Track<glm::vec3> scale;
};

// Animation de texture (défilement des cascades, de l'eau, de la lave ; rotation des runes).
struct M2TextureTransform {
    M2Track<glm::vec3> translation;
    M2Track<glm::quat> rotation;
    M2Track<glm::vec3> scale;
};

// Animation au repos du modèle : séquence « Stand » (balancement des arbres, drapeaux, roues) et
// séquences globales (boucles indépendantes). Valeurs dans le repère réordonné du modèle.
struct M2Animation {
    uint32_t duration = 0;                  // ms de la séquence
    std::vector<uint32_t> globalSequences;  // ms
    std::vector<M2Bone> bones;              // parents avant enfants non garanti
    bool sequenceTracks = false;            // des pistes suivent la séquence (sinon : globales seules)
    std::vector<M2TextureTransform> textureTransforms;

    // Temps : position dans la séquence (ms) et temps absolu (ms, pour les séquences globales).
    template <class T>
    T sample(const M2Track<T>& track, uint32_t sequenceMs, uint64_t absoluteMs, const T& fallback) const;
    // Matrices des os (repère du modèle au repos -> repère animé), `out` de bones.size() éléments.
    void computeBones(uint32_t sequenceMs, uint64_t absoluteMs, glm::mat4* out) const;
    // Pose mélangée avec celle d'une autre séquence du même squelette (`other`, même nombre d'os) :
    // `weight` = part de `other` (0 à 1), interpolée os par os avant la composition des parents.
    void computeBlendedBones(uint32_t sequenceMs, const M2Animation& other, uint32_t otherMs, float weight,
                             uint64_t absoluteMs, glm::mat4* out) const;
    // Matrices des coordonnées de texture (uv' = M * (u, v, 0, 1)), `out` de textureTransforms.size().
    void computeTextureMatrices(uint32_t sequenceMs, uint64_t absoluteMs, glm::mat4* out) const;
};

// Piste « fausse » (FBlock) des particules : clés sur la vie de la particule, temps de 0 à 1.
template <class T>
struct M2LifeTrack {
    std::vector<float> times;
    std::vector<T> values;
    T sample(float t, const T& fallback) const {
        if (values.empty()) return fallback;
        if (times.size() != values.size() || values.size() == 1 || t <= times.front()) return values.front();
        for (size_t i = 1; i < times.size(); ++i)
            if (t <= times[i]) {
                const float span = times[i] - times[i - 1];
                const float f = span > 0.0f ? (t - times[i - 1]) / span : 1.0f;
                return T(values[i - 1] + (values[i] - values[i - 1]) * f);
            }
        return values.back();
    }
};

// Lumière ponctuelle du modèle (torches, braseros, lanternes) : couleur et portée au repos.
// Point d'attache (casque, épaulières, armes...) : os et position au repos (repère réordonné du modèle).
struct M2Attachment {
    uint32_t id = 0;  // 0 bouclier, 1 main droite, 2 main gauche, 5 épaule droite, 6 épaule gauche, 11 casque...
    uint16_t bone = 0;
    glm::vec3 position{0.0f};
};

struct M2Light {
    uint16_t type = 1;         // 0 directionnelle, 1 ponctuelle
    uint16_t bone = 0xFFFF;
    glm::vec3 position{0.0f};  // repère réordonné du modèle (os au repos compris)
    glm::vec3 color{0.0f};     // diffuse x intensité
    glm::vec3 ambient{0.0f};   // ambiante x intensité
    float attenuationStart = 0.0f, attenuationEnd = 0.0f;  // yards
};

// Événement du modèle : ici seulement les sons d'ambiance des doodads ($DSL boucle, $DSO ponctuel,
// $SND son), dont la donnée est un SoundKit.
struct M2SoundEvent {
    char tag[4]{};             // « DSL », « DSO », « SND », « WNG » ou « WGG » (sans le $)
    uint32_t soundKit = 0;
    glm::vec3 position{0.0f};  // repère réordonné du modèle (pivot de l'os + décalage)
    // Instants de déclenchement (ms) dans une boucle de `period` ms (séquence « Stand » ou séquence
    // globale) ; vide : son joué en continu ($DSL) ou au hasard.
    std::vector<uint32_t> times;
    uint32_t period = 0;
    float gain = 1.0f;         // volume relatif (ailes de la créature)
};

// Émetteur de particules (flammes, fumées, étincelles, chutes de feuilles).
struct M2Emitter {
    uint32_t flags = 0;
    glm::vec3 position{0.0f};  // repère du modèle
    uint16_t bone = 0;
    uint32_t texture = 0;      // index local dans M2Model::textures, puis slot GPU
    uint8_t blend = 4;         // mêmes modes que les matériaux M2
    uint8_t type = 1;          // 1 plan, 2 sphère, 3 spline, 4 os
    uint16_t rows = 1, cols = 1;  // atlas de la texture
    M2Track<float> speed, speedVariation, verticalRange, horizontalRange, lifespan, rate, areaLength, areaWidth,
        zSource;
    M2Track<glm::vec3> gravity;  // vecteur, repère réordonné du modèle
    M2Track<uint8_t> enabled;
    float lifespanVary = 0.0f, rateVary = 0.0f;
    M2LifeTrack<glm::vec3> color;  // 0 à 1
    M2LifeTrack<float> alpha;
    M2LifeTrack<glm::vec2> scale;  // demi-taille du sprite
    glm::vec2 scaleVary{0.0f};
    M2LifeTrack<float> headCell;   // case de l'atlas
    M2LifeTrack<float> tailCell;   // case de l'atlas de la traînée
    float tailLength = 0.0f;       // secondes de trajet couvertes par la traînée
    std::string geometryModel;     // particules-modèles : nom du modèle émis (vide : sprites)
    std::string recursionModel;    // alias des émetteurs d'un autre modèle
    // Scintillement : chaque particule n'est visible qu'une partie du temps (twinklePercent), à une
    // taille tirée entre twinkleMin et twinkleMax, renouvelée twinkleSpeed fois par seconde.
    float twinkleSpeed = 0.0f, twinklePercent = 1.0f, twinkleMin = 1.0f, twinkleMax = 1.0f;
    float drag = 0.0f, baseSpin = 0.0f, baseSpinVary = 0.0f, spin = 0.0f, spinVary = 0.0f;
    glm::vec3 wind{0.0f};
    float windTime = 0.0f;
    // Multi-texture (drapeau 0x10000000) : deux textures de plus qui défilent sous la première.
    // 0 : une texture ; 1 : couleur = t1 x t2, alpha = t1 x t2 x t3 ; 2 : couleur et alpha = t1 x t2 x t3.
    uint8_t multiTexture = 0;
    uint32_t texture2 = 0, texture3 = 0;  // comme texture
    glm::vec2 texScale{1.0f};             // répétitions des textures 2 et 3 sur le sprite
    glm::vec2 texSpeed[2]{}, texSpeedVary[2]{};  // défilement (par seconde) et sa variation au hasard
    // EXP2 : multiplicateurs de couleur et d'alpha, seuil d'alpha sur la vie de la particule.
    float colorMult = 1.0f, alphaMult = 1.0f;
    M2LifeTrack<float> alphaCutoff;
};
constexpr uint32_t kEmitterMultiTexture = 0x10000000;
constexpr uint32_t kEmitterLit = 0x1;
constexpr uint32_t kEmitterVelocityAligned = 0x4;  // tête orientée selon la vitesse
constexpr uint32_t kEmitterTailClampAge = 0x400;   // traînée limitée à l'âge de la particule
constexpr uint32_t kEmitterHead = 0x20000;         // dessine la tête (sprite)
constexpr uint32_t kEmitterTail = 0x40000;         // dessine la traînée
constexpr uint32_t kEmitterHorizontal = 0x1000;     // sprite à plat (plan XY du modèle)
constexpr uint32_t kEmitterScaleVaryXY = 0x80000;
constexpr uint32_t kEmitterRandomCell = 0x200000;
constexpr uint32_t kEmitterEmitAlongUp = 0x100;      // sphère : vitesse vers le haut, pas vers l'extérieur

struct M2Model {
    std::vector<M2Vertex> vertices;
    std::vector<uint32_t> indices;   // géométrie opaque [0, opaqueIndexCount), puis les effets
    uint32_t opaqueIndexCount = 0;
    std::vector<M2EffectBatch> effects;
    std::vector<uint32_t> textures;  // FileDataIDs (0 = texture remplaçable, inconnue)
    glm::vec3 boundsMin{0.0f}, boundsMax{0.0f};
    float radius = 0.0f;
    CollisionMesh collision;  // géométrie de collision du modèle (repère réordonné)
    std::shared_ptr<const M2Animation> animation;  // nul si aucun os n'a de piste
    std::vector<M2Emitter> emitters;
    std::vector<M2SoundEvent> sounds;
    std::vector<M2Light> lights;
    std::vector<M2Attachment> attachments;
    // Diagnostic.
    uint32_t version = 0, skippedBatches = 0, batchCount = 0;
    std::vector<uint16_t> geosetIds;     // identifiants des sous-maillages de la vue (tous, triés, uniques)
    std::vector<uint32_t> textureTypes;  // type de chaque texture du modèle (0 : fichier, 1 peau, 6 cheveux...)
};

// Modèle (géométrie au repos, squelette et animation au repos, émetteurs) avec sa première vue (.skin).
// nullopt si le fichier est illisible ou pas au format chunké (MD21).
// animationId / variation : séquence jouée (AnimationData, ex. 135 = vol ; variante 0, 1…), sinon la
// variante 0, sinon « Stand » (0), sinon la première.
// skins : textures des créatures (CreatureDisplayInfo.TextureVariationFileDataID) pour les textures
// remplaçables de type 11, 12 et 13 ; 0 = inconnue.
// wings : SoundKits des ailes de la créature (CreatureSoundData : battement, vol plané), joués aux
// événements $WNG et $WGG de l'animation ; 0 = muet.
using CreatureSkins = std::array<uint32_t, 3>;
struct CreatureWingSounds {
    uint32_t kits[2]{};   // battement, vol plané
    float gain = 1.0f;    // volume relatif des ailes
    uint32_t operator[](int i) const { return kits[i]; }
};
// Apparence d'un modèle de personnage (PNJ humanoïde) : textures remplaçables par type (1 peau du
// corps, 2 cape, 6 cheveux...) et sous-maillages (géosets) affichés : corps (0), coiffure, barbe,
// oreilles, bottes, manches, robe... ; vide : tous.
struct CharacterLook {
    static constexpr uint32_t kTextureTypes = 32;
    std::array<uint32_t, kTextureTypes> textures{};
    std::vector<uint16_t> geosets;  // triés
};
std::optional<M2Model> loadM2(uint32_t fileDataId, const FileReader& read, uint16_t animationId = 0,
                              uint16_t variation = 0, const CreatureSkins& skins = {},
                              const CreatureWingSounds& wings = {}, const CharacterLook* look = nullptr);

namespace detail {
template <class T>
T interpolate(const T& a, const T& b, float f) {
    return T(a + (b - a) * f);
}
inline glm::quat interpolate(const glm::quat& a, glm::quat b, float f) {
    if (glm::dot(a, b) < 0.0f) b = -b;  // plus court chemin
    return glm::normalize(a * (1.0f - f) + b * f);
}
inline uint8_t interpolate(uint8_t a, uint8_t, float) { return a; }
} // namespace detail

template <class T>
T M2Animation::sample(const M2Track<T>& track, uint32_t sequenceMs, uint64_t absoluteMs, const T& fallback) const {
    const auto& times = track.times;
    if (times.empty()) return fallback;
    uint32_t t = sequenceMs;
    if (track.globalSequence >= 0) {
        const size_t g = size_t(track.globalSequence);
        const uint32_t length = g < globalSequences.size() ? globalSequences[g] : 0;
        t = length ? uint32_t(absoluteMs % length) : 0;
    }
    if (times.size() == 1 || t <= times.front()) return track.values.front();
    if (t >= times.back()) return track.values.back();
    const size_t i = size_t(std::upper_bound(times.begin(), times.end(), t) - times.begin());  // times[i-1] <= t < times[i]
    if (track.interpolation == 0) return track.values[i - 1];
    const float f = float(t - times[i - 1]) / float(times[i] - times[i - 1]);
    return detail::interpolate(track.values[i - 1], track.values[i], f);
}

} // namespace wow
