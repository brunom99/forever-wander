#pragma once
#include <cstdint>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include "formats/M2.hpp"

namespace wow {

// Sprite d'une particule, tel que lu par le GPU (attributs par instance, 4 sommets par sprite).
struct ParticleSprite {
    glm::vec3 position;  // repère du viewer
    float rotation;      // radians, dans le plan du sprite
    glm::vec2 size;      // demi-taille (yards)
    uint32_t color;      // RGBA8 (espace gamma, comme le jeu)
    uint32_t slotFlags;  // bits 16-31 : slot de texture ; bit 0 : à plat ; bit 1 : éclairé
    glm::vec4 uv;        // case de l'atlas : u0, v0, u1, v1
    // Multi-texture (bits 2-3 de slotFlags : 1 ou 2, la combinaison du jeu) : slots des textures 2 et 3
    // (16 bits chacun), leur origine sur le sprite (défilante) et leurs répétitions.
    uint32_t slots23;
    float alphaCutoff;   // EXP2 : alpha en dessous duquel le pixel est jeté
    glm::vec2 mult;      // EXP2 : multiplicateurs de couleur et d'alpha
    glm::vec4 texPos;    // xy : texture 2, zw : texture 3
    glm::vec2 texScale;
    // Sprites étirés (bits 4-5 de slotFlags : 1 = traînée, 2 = tête orientée selon la vitesse) : axe du
    // sprite dans le monde, à l'opposé de la vitesse (traînée : sa longueur entière).
    glm::vec3 axis;
};
static_assert(sizeof(ParticleSprite) == 100);
constexpr uint32_t kSpriteHorizontal = 1;
constexpr uint32_t kSpriteLit = 2;
constexpr uint32_t kSpriteMultiShift = 2;
constexpr uint32_t kSpriteTail = 1u << 4;
constexpr uint32_t kSpriteAligned = 2u << 4;

// Particules des doodads (flammes, fumées, halos) : simulées sur le CPU dans le repère du monde.
// Chaque instance proche a son système, créé à la première frame où elle est proche (et préchauffé
// pour ne pas partir de zéro), oublié quand elle ne l'est plus depuis un moment.
class ParticleSystems {
public:
    struct Source {
        uint64_t key;                            // instance
        const std::vector<M2Emitter>* emitters;  // textures déjà converties en slots GPU
        const M2Animation* animation;            // pistes des émetteurs (non nul)
        const glm::mat4* bones;                  // pose de l'instance (nul : repos)
        size_t boneCount;
        glm::mat4 matrix;                        // modèle -> monde
        uint32_t sequenceMs;
        uint64_t absoluteMs;
        float distance;
    };
    struct Batch {
        uint8_t blend;  // mode de mélange M2
        uint32_t first, count;
    };

    // Avance d'un pas de `dt` secondes les systèmes des sources, puis écrit leurs sprites du plus
    // lointain au plus proche (`out`, au plus `capacity`), regroupés en lots de même mélange.
    void update(std::vector<Source>& sources, float dt, ParticleSprite* out, size_t capacity,
                std::vector<Batch>& batches);
    void clear() { systems_.clear(); }
    size_t particleCount() const { return particleCount_; }
    size_t systemCount() const { return systems_.size(); }

private:
    struct Particle {
        glm::vec3 position, velocity;
        float age, life;
        glm::vec2 sizeScale;
        float spin, spinRate;
        uint16_t cell;
        uint16_t seed;              // scintillement
        glm::vec2 texPos[2], texVel[2];  // multi-texture : origine et défilement des textures 2 et 3
    };
    struct EmitterState {
        std::vector<Particle> particles;
        float pending = 0.0f;  // particules à émettre (fraction)
    };
    struct System {
        std::vector<EmitterState> emitters;
        uint32_t random = 1;
        uint64_t lastSeen = 0;
        double lastSeenTime = 0.0;
    };

    void simulate(System& system, const Source& source, float dt, bool emit);
    float random(System& system);  // [0, 1)

    std::unordered_map<uint64_t, System> systems_;
    uint64_t tick_ = 0;
    double clock_ = 0.0;  // secondes simulées
    size_t particleCount_ = 0;
};

} // namespace wow
