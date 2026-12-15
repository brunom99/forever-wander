#include "world/GroundEffects.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "casc/CascStorage.hpp"
#include "formats/Db2.hpp"
#include "formats/Wdt.hpp"
#include "world/TerrainCollision.hpp"

namespace wow {
namespace {

constexpr uint32_t kGroundEffectTexture = 1308499;  // dbfilesclient/groundeffecttexture.db2
constexpr uint32_t kGroundEffectDoodad = 1308057;   // dbfilesclient/groundeffectdoodad.db2

// Générateur pseudo-aléatoire déterministe (le même semis à chaque chargement).
struct Random {
    uint64_t state;
    explicit Random(uint64_t seed) : state(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) {}
    uint32_t next() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return uint32_t((state * 0x2545F4914F6CDD1Dull) >> 32);
    }
    float unit() { return float(next() >> 8) * (1.0f / 16777216.0f); }  // [0, 1)
};

} // namespace

GroundEffectTable::GroundEffectTable(const CascStorage& storage) {
    auto textureBytes = storage.read(kGroundEffectTexture);
    auto doodadBytes = storage.read(kGroundEffectDoodad);
    auto textures = textureBytes ? Db2::parse(std::move(*textureBytes)) : std::nullopt;
    auto doodads = doodadBytes ? Db2::parse(std::move(*doodadBytes)) : std::nullopt;
    if (!textures || !doodads) return;
    // GroundEffectTexture (D93D5678) : 0 Density, 1 Sound, 2 DoodadID[4], 3 DoodadWeight[4].
    // GroundEffectDoodad (CFD94A21) : 0 ModelFileID, 1 Flags, 2 Animscale, 3 Pushscale, 4-5 taille min-max.
    for (const auto& row : textures->rows()) {
        Effect effect;
        effect.density = textures->get(row, 0);
        bool any = false;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t doodadId = textures->get(row, 2, i) & 0xFFFF;
            const Db2::Row* doodad = doodadId ? doodads->find(doodadId) : nullptr;
            if (!doodad) continue;
            effect.models[i] = doodads->get(*doodad, 0);
            effect.weights[i] = textures->get(row, 3, i) & 0xFF;
            effect.sizeMin[i] = doodads->getFloat(*doodad, 4);
            effect.sizeMax[i] = doodads->getFloat(*doodad, 5);
            if (!(effect.sizeMin[i] > 0.05f && effect.sizeMin[i] < 10.0f)) effect.sizeMin[i] = 1.0f;
            if (!(effect.sizeMax[i] >= effect.sizeMin[i] && effect.sizeMax[i] < 10.0f)) effect.sizeMax[i] = effect.sizeMin[i];
            any |= effect.models[i] != 0 && effect.weights[i] > 0;
        }
        if (any && effect.density > 0) effects_[row.id] = effect;
    }
}

const GroundEffectTable::Effect* GroundEffectTable::find(uint32_t id) const {
    auto it = effects_.find(id);
    return it == effects_.end() ? nullptr : &it->second;
}

GroundLayer generateGroundLayer(const GroundSource& tile, const GroundEffectTable& table) {
    GroundLayer layer;
    if (tile.chunks.size() != 256 || tile.heights.heights.empty()) return layer;
    const int tileX = tile.tileX, tileY = tile.tileY;
    std::unordered_map<uint32_t, uint16_t> modelIndex;
    std::vector<std::vector<GroundInstance>> byModel;  // instances du chunk en cours, par modèle

    for (int chunk = 0; chunk < 256; ++chunk) {
        if (!tile.heights.valid[size_t(chunk)]) continue;
        const GroundEffectChunk& ge = tile.chunks[size_t(chunk)];
        const float chunkX = float(tileX) * kTileSize + float(chunk % 16) * kChunkSize;
        const float chunkZ = float(tileY) * kTileSize + float(chunk / 16) * kChunkSize;
        for (auto& list : byModel) list.clear();
        float minY = 1e9f, maxY = -1e9f;

        for (int cell = 0; cell < 64; ++cell) {
            const uint8_t l = ge.layers[size_t(cell)];
            if (l == 0xFF) continue;
            const GroundEffectTable::Effect* effect = table.find(ge.effects[l]);
            if (!effect) continue;
            uint32_t totalWeight = 0;
            for (uint32_t w : effect->weights) totalWeight += w;
            if (totalWeight == 0) continue;
            Random random((uint64_t(tileY * 64 + tileX) << 20) ^ (uint64_t(chunk) << 8) ^ uint64_t(cell));
            const uint32_t count = effect->density * kGroundDensityMax / kGroundDensityDefault;
            const int row = cell / 8, col = cell % 8;
            for (uint32_t n = 0; n < count; ++n) {
                const float fx = float(col) + random.unit(), fz = float(row) + random.unit();
                // Modèle tiré selon les poids.
                uint32_t pick = random.next() % totalWeight;
                int which = 0;
                while (which < 3 && pick >= effect->weights[size_t(which)]) pick -= effect->weights[size_t(which++)];
                const uint32_t model = effect->models[size_t(which)];
                const float size = effect->sizeMin[size_t(which)] +
                                   (effect->sizeMax[size_t(which)] - effect->sizeMin[size_t(which)]) * random.unit();
                const uint32_t yaw = random.next() & 0xFF;
                if (!model) continue;
                const auto ground = groundInChunk(tile.heights, chunk, fx, fz);
                if (!ground || ground->normal.y < 0.6f) continue;  // trou ou pente trop raide
                auto [it, inserted] = modelIndex.try_emplace(model, uint16_t(layer.models.size()));
                if (inserted) {
                    layer.models.push_back(model);
                    byModel.emplace_back();
                }
                const uint32_t scale = uint32_t(std::clamp(size * 100.0f + 0.5f, 1.0f, 255.0f));
                byModel[it->second].push_back({chunkX + fx * kUnitSize, ground->height, chunkZ + fz * kUnitSize,
                                               yaw | (scale << 8)});
                minY = std::min(minY, ground->height);
                maxY = std::max(maxY, ground->height);
            }
        }

        // Plages du chunk, mélangées (un préfixe = un semis plus clairsemé, toujours uniforme).
        Random shuffle(uint64_t(chunk) * 7919u + uint64_t(tileX * 64 + tileY));
        bool any = false;
        for (size_t m = 0; m < byModel.size(); ++m) {
            auto& list = byModel[m];
            if (list.empty()) continue;
            for (size_t i = list.size() - 1; i > 0; --i) std::swap(list[i], list[shuffle.next() % (i + 1)]);
            layer.ranges.push_back({uint16_t(chunk), uint16_t(m), uint32_t(layer.instances.size()), uint32_t(list.size())});
            layer.instances.insert(layer.instances.end(), list.begin(), list.end());
            any = true;
        }
        if (any) {
            const float half = kChunkSize * 0.5f;
            const float halfY = (maxY - minY) * 0.5f + 1.5f;  // brins compris
            layer.chunkBounds[size_t(chunk)] = glm::vec4(chunkX + half, (minY + maxY) * 0.5f + 0.75f, chunkZ + half,
                                                         std::sqrt(2.0f * half * half + halfY * halfY));
        }
    }
    return layer;
}

GroundSeeder::GroundSeeder(const GroundEffectTable& table) : table_(table) {
    worker_ = std::thread([this] { run(); });  // après la construction des autres membres
}

GroundSeeder::~GroundSeeder() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    worker_.join();
}

void GroundSeeder::request(int key, std::shared_ptr<const GroundSource> source) {
    {
        std::lock_guard lock(mutex_);
        queue_.emplace_back(key, std::move(source));
    }
    wake_.notify_one();
}

std::vector<std::pair<int, GroundLayer>> GroundSeeder::takeReady() {
    std::lock_guard lock(mutex_);
    return std::exchange(ready_, {});
}

void GroundSeeder::run() {
    for (;;) {
        std::pair<int, std::shared_ptr<const GroundSource>> job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || !queue_.empty(); });
            if (stop_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        GroundLayer layer = generateGroundLayer(*job.second, table_);
        std::lock_guard lock(mutex_);
        ready_.emplace_back(job.first, std::move(layer));
    }
}

} // namespace wow
