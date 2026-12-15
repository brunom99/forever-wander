#pragma once
#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <glm/vec4.hpp>

#include "formats/Adt.hpp"

namespace wow {

class CascStorage;

// Herbes et petites plantes semées sur le relief selon la texture du sol (« ground effects » du jeu,
// réglés par groundEffectDensity / groundEffectDist). Chaque couche de texture d'un chunk désigne un
// effet (GroundEffectTexture : densité, jusqu'à 4 modèles pondérés), chaque carré de 8 x 8 par chunk
// prend l'effet de sa couche dominante.

// Brin semé : position (repère du viewer), lacet et échelle compactés.
struct GroundInstance {
    float x, y, z;
    uint32_t packed;  // bits 0-7 : lacet (x 2pi / 256) ; bits 8-15 : échelle x 100
};
static_assert(sizeof(GroundInstance) == 16);

// Instances d'un modèle dans un chunk, mélangées : les `n` premières forment un semis plus clairsemé
// mais uniforme (densité réglable sans tout recalculer).
struct GroundRange {
    uint16_t chunk;  // iy * 16 + ix
    uint16_t model;  // index dans GroundLayer::models
    uint32_t first, count;
};

// Semis d'une tuile, à la densité maximale.
struct GroundLayer {
    std::vector<uint32_t> models;  // FileDataIDs des modèles
    std::vector<GroundInstance> instances;
    std::vector<GroundRange> ranges;           // triés par chunk
    std::array<glm::vec4, 256> chunkBounds{};  // sphère de chaque chunk semé (xyz, rayon)
    bool empty() const { return instances.empty(); }
};

// Tables GroundEffectTexture et GroundEffectDoodad.
class GroundEffectTable {
public:
    struct Effect {
        uint32_t density = 0;  // brins par carré à la densité par défaut du jeu (groundEffectDensity 64)
        std::array<uint32_t, 4> models{};  // FileDataID, 0 = aucun
        std::array<uint32_t, 4> weights{};
        std::array<float, 4> sizeMin{}, sizeMax{};
    };
    explicit GroundEffectTable(const CascStorage& storage);
    const Effect* find(uint32_t id) const;
    size_t size() const { return effects_.size(); }

private:
    std::unordered_map<uint32_t, Effect> effects_;
};

// Densité du jeu au maximum (groundEffectDensity 256) : 4 fois celle par défaut.
constexpr uint32_t kGroundDensityMax = 256;
constexpr uint32_t kGroundDensityDefault = 64;

// Ce qu'il faut garder d'une tuile pour la semer plus tard : effets de sol et relief.
struct GroundSource {
    int tileX = 0, tileY = 0;
    std::vector<GroundEffectChunk> chunks;
    TerrainHeights heights;
};

// Sème une tuile. Vide si elle n'a aucun effet de sol.
GroundLayer generateGroundLayer(const GroundSource& source, const GroundEffectTable& table);

// Semis en arrière-plan (un fil) : seules les tuiles proches de la caméra sont semées.
class GroundSeeder {
public:
    explicit GroundSeeder(const GroundEffectTable& table);
    ~GroundSeeder();
    GroundSeeder(const GroundSeeder&) = delete;
    GroundSeeder& operator=(const GroundSeeder&) = delete;

    void request(int key, std::shared_ptr<const GroundSource> source);
    std::vector<std::pair<int, GroundLayer>> takeReady();

private:
    void run();

    const GroundEffectTable& table_;
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::pair<int, std::shared_ptr<const GroundSource>>> queue_;
    std::vector<std::pair<int, GroundLayer>> ready_;
    bool stop_ = false;
};

} // namespace wow
