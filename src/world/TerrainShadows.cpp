#include "world/TerrainShadows.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

#include <glm/geometric.hpp>

#include "formats/Wdt.hpp"
#include "world/TerrainStreamer.hpp"

namespace wow {

namespace {
constexpr int kGrid = 129;  // sommets extérieurs : 16 chunks x 8 carrés + 1
constexpr float kNoHeight = std::numeric_limits<float>::quiet_NaN();
// Écart angulaire du soleil au-delà duquel une tuile est recalculée (~0,6°).
constexpr float kRecomputeDot = 0.99994f;
} // namespace

struct TerrainShadows::Grid {
    std::vector<float> h = std::vector<float>(size_t(kGrid) * kGrid, kNoHeight);
    float maxHeight = std::numeric_limits<float>::lowest();
};

// Vue figée des hauteurs pendant un calcul : accès direct par numéro de tuile.
struct TerrainShadows::Snapshot {
    std::array<const Grid*, size_t(kMapTiles) * kMapTiles> grids{};
    std::vector<std::shared_ptr<const Grid>> keepAlive;
    float maxHeight = std::numeric_limits<float>::lowest();

    float height(float x, float z) const {
        const int tx = int(std::floor(x / kTileSize)), ty = int(std::floor(z / kTileSize));
        if (tx < 0 || ty < 0 || tx >= kMapTiles || ty >= kMapTiles) return kNoHeight;
        const Grid* g = grids[size_t(tileKey(tx, ty))];
        if (!g) return kNoHeight;
        float ux = (x - float(tx) * kTileSize) / kUnitSize, uz = (z - float(ty) * kTileSize) / kUnitSize;
        ux = std::clamp(ux, 0.0f, 128.0f);
        uz = std::clamp(uz, 0.0f, 128.0f);
        const int i = std::min(int(ux), 127), j = std::min(int(uz), 127);
        const float fx = ux - float(i), fz = uz - float(j);
        const float* row0 = g->h.data() + size_t(j) * kGrid + i;
        const float* row1 = row0 + kGrid;
        const float a = row0[0], b = row0[1], c = row1[0], d = row1[1];
        if (std::isnan(a) || std::isnan(b) || std::isnan(c) || std::isnan(d)) {
            // Bord d'un chunk absent : le sommet connu le plus haut.
            float best = kNoHeight;
            for (float v : {a, b, c, d})
                if (!std::isnan(v) && (std::isnan(best) || v > best)) best = v;
            return best;
        }
        return (a * (1.0f - fx) + b * fx) * (1.0f - fz) + (c * (1.0f - fx) + d * fx) * fz;
    }
};

TerrainShadows::TerrainShadows() {
    const unsigned cores = std::max(2u, std::thread::hardware_concurrency());
    const unsigned count = std::clamp(cores / 4, 1u, 3u);
    for (unsigned i = 0; i < count; ++i) workers_.emplace_back([this] { workerLoop(); });
}

TerrainShadows::~TerrainShadows() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    for (auto& worker : workers_) worker.join();
}

void TerrainShadows::add(int key, int tileX, int tileY, const TerrainHeights& heights) {
    if (heights.heights.empty()) return;
    auto grid = std::make_shared<Grid>();
    for (int chunk = 0; chunk < 256; ++chunk) {
        if (!heights.valid[size_t(chunk)]) continue;
        const int cx = chunk % 16, cy = chunk / 16;
        const float* h = heights.heights.data() + size_t(chunk) * 145;
        for (int r = 0; r <= 8; ++r)
            for (int c = 0; c <= 8; ++c) {
                const float v = h[r * 17 + c];
                grid->h[size_t(cy * 8 + r) * kGrid + size_t(cx * 8 + c)] = v;
                grid->maxHeight = std::max(grid->maxHeight, v);
            }
    }
    {
        std::lock_guard lock(mutex_);
        Tile& tile = tiles_[key];
        tile = Tile{tileX, tileY, std::move(grid), nullptr, glm::vec3(0.0f), false, ++generation_};
        // Les voisines déjà calculées ignoraient ce relief : à refaire.
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = tileX + dx, ny = tileY + dy;
                if (nx < 0 || ny < 0 || nx >= kMapTiles || ny >= kMapTiles) continue;
                auto it = tiles_.find(tileKey(nx, ny));
                if (it == tiles_.end()) continue;
                it->second.ao = nullptr;
                it->second.computedFor = glm::vec3(0.0f);
                it->second.generation = ++generation_;  // un calcul en cours sera jeté
            }
    }
    wake_.notify_all();
}

void TerrainShadows::remove(int key) {
    std::lock_guard lock(mutex_);
    tiles_.erase(key);
}

void TerrainShadows::clear() {
    std::lock_guard lock(mutex_);
    tiles_.clear();
    results_.clear();
}

void TerrainShadows::update(const glm::vec3& lightDirection, const glm::vec3& cameraPos) {
    bool changed;
    {
        std::lock_guard lock(mutex_);
        changed = glm::dot(lightDirection, light_) < kRecomputeDot;
        if (changed) light_ = lightDirection;
        camera_ = cameraPos;
    }
    if (changed) wake_.notify_all();
}

std::vector<TerrainShadows::Result> TerrainShadows::takeResults() {
    std::lock_guard lock(mutex_);
    return std::exchange(results_, {});
}

bool TerrainShadows::idle() const {
    std::lock_guard lock(mutex_);
    if (busy_ > 0 || !results_.empty()) return false;
    for (const auto& [key, tile] : tiles_)
        if (!tile.computing && glm::dot(tile.computedFor, light_) < kRecomputeDot) return false;
    return true;
}

// Appelé verrou pris : la tuile la plus proche de la caméra dont l'ombre est périmée.
bool TerrainShadows::pickJob(int& key, Tile& copy, glm::vec3& light) {
    float best = std::numeric_limits<float>::max();
    Tile* chosen = nullptr;
    for (auto& [k, tile] : tiles_) {
        if (tile.computing || glm::dot(tile.computedFor, light_) >= kRecomputeDot) continue;
        const float cx = (float(tile.tileX) + 0.5f) * kTileSize - camera_.x;
        const float cz = (float(tile.tileY) + 0.5f) * kTileSize - camera_.z;
        const float d = cx * cx + cz * cz;
        if (d < best) {
            best = d;
            chosen = &tile;
            key = k;
        }
    }
    if (!chosen) return false;
    chosen->computing = true;
    copy = *chosen;
    light = light_;
    return true;
}

void TerrainShadows::workerLoop() {
    for (;;) {
        int key = 0;
        Tile job;
        glm::vec3 light;
        auto snapshot = std::make_unique<Snapshot>();
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [&] { return stop_ || pickJob(key, job, light); });
            if (stop_) return;
            ++busy_;
            snapshot->keepAlive.reserve(tiles_.size());
            for (const auto& [k, tile] : tiles_) {
                snapshot->grids[size_t(k)] = tile.grid.get();
                snapshot->keepAlive.push_back(tile.grid);
                snapshot->maxHeight = std::max(snapshot->maxHeight, tile.grid->maxHeight);
            }
        }

        const Snapshot& s = *snapshot;
        const float texel = kTileSize / float(kSize);
        const float originX = float(job.tileX) * kTileSize, originZ = float(job.tileY) * kTileSize;

        // Occlusion ambiante : hauteur de l'horizon dans 8 directions, jusqu'à ~24 yards.
        std::shared_ptr<const std::vector<uint8_t>> ao = job.ao;
        if (!ao) {
            auto values = std::make_shared<std::vector<uint8_t>>(size_t(kSize) * kSize, uint8_t(255));
            static const float kDistances[] = {1.5f, 3.0f, 6.0f, 12.0f, 24.0f};
            static const float kInvSqrt2 = 0.70710678f;
            static const float kDirs[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                                              {kInvSqrt2, kInvSqrt2}, {-kInvSqrt2, kInvSqrt2},
                                              {kInvSqrt2, -kInvSqrt2}, {-kInvSqrt2, -kInvSqrt2}};
            for (int j = 0; j < kSize; ++j)
                for (int i = 0; i < kSize; ++i) {
                    const float x = originX + (float(i) + 0.5f) * texel, z = originZ + (float(j) + 0.5f) * texel;
                    const float h0 = s.height(x, z);
                    if (std::isnan(h0)) continue;
                    float occlusion = 0.0f;
                    for (const auto& dir : kDirs) {
                        float slope = 0.0f;
                        for (float d : kDistances) {
                            const float h = s.height(x + dir[0] * d, z + dir[1] * d);
                            if (!std::isnan(h)) slope = std::max(slope, (h - h0) / d);
                        }
                        occlusion += slope / std::sqrt(1.0f + slope * slope);  // sinus de l'horizon
                    }
                    const float value = std::clamp(1.0f - occlusion / 8.0f * 1.3f, 0.0f, 1.0f);
                    (*values)[size_t(j) * kSize + i] = uint8_t(value * 255.0f + 0.5f);
                }
            ao = std::move(values);
        }

        // Ombre portée : marche vers la lumière sur le relief, pénombre élargie avec la distance.
        std::vector<uint8_t> rg(size_t(kSize) * kSize * 2);
        const float horizontal = std::sqrt(light.x * light.x + light.z * light.z);
        const float rise = horizontal > 1e-4f ? light.y / horizontal : 1e6f;
        const float dx = horizontal > 1e-4f ? light.x / horizontal : 0.0f;
        const float dz = horizontal > 1e-4f ? light.z / horizontal : 0.0f;
        const float maxDistance = 900.0f;
        for (int j = 0; j < kSize; ++j)
            for (int i = 0; i < kSize; ++i) {
                const size_t index = size_t(j) * kSize + i;
                rg[index * 2 + 1] = (*ao)[index];
                const float x = originX + (float(i) + 0.5f) * texel, z = originZ + (float(j) + 0.5f) * texel;
                const float h0 = s.height(x, z);
                float visibility = 1.0f;
                if (!std::isnan(h0) && light.y < 0.999f) {
                    const float start = h0 + 0.4f;
                    for (float t = 1.0f; t < maxDistance; t += std::max(1.5f, t * 0.08f)) {
                        const float rayY = start + rise * t;
                        if (rayY > s.maxHeight) break;
                        const float h = s.height(x + dx * t, z + dz * t);
                        if (std::isnan(h)) continue;
                        const float d = (rayY - h) / (0.6f + t * 0.03f);
                        if (d < 1.0f) {
                            const float k = std::clamp(d * 0.5f + 0.5f, 0.0f, 1.0f);
                            visibility = std::min(visibility, k * k * (3.0f - 2.0f * k));
                            if (visibility <= 0.0f) break;
                        }
                    }
                }
                rg[index * 2] = uint8_t(visibility * 255.0f + 0.5f);
            }

        {
            std::lock_guard lock(mutex_);
            --busy_;
            auto it = tiles_.find(key);
            if (it != tiles_.end()) it->second.computing = false;
            if (it != tiles_.end() && it->second.generation == job.generation) {
                it->second.computedFor = light;
                if (!it->second.ao) it->second.ao = ao;
                // Une ancienne carte de la même tuile encore en attente est remplacée.
                std::erase_if(results_, [&](const Result& r) { return r.key == key; });
                results_.push_back({key, std::move(rg)});
            }
        }
        wake_.notify_all();
    }
}

} // namespace wow
