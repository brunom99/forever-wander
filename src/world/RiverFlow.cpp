#include "world/RiverFlow.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>

#include <glm/geometric.hpp>

#include "casc/CascStorage.hpp"
#include "formats/Adt.hpp"
#include "formats/Wdt.hpp"

namespace wow {
namespace {

constexpr int kTileCells = 128;
constexpr int kGrid = kMapTiles * kTileCells;
constexpr float kSameSheet = 0.3f;  // écart d'altitude entre carrés d'une même nappe (yards)
constexpr float kStep = 0.5f;       // palier : eau voisine plus basse (sortie) ou plus haute (entrée)
constexpr int kReach = 2;           // carrés : franchit une berge étroite au bord d'une chute
constexpr int kSmoothPasses = 4;
constexpr float kMaxBlend = 1.6f;   // marche raccordée en pente ; au-delà : chute d'eau, laissée nette

const uint8_t kOcean = uint8_t(LiquidKind::Ocean);

} // namespace

glm::vec2 FlowField::cell(int gx, int gz, bool* exists) const {
    if (exists) *exists = false;
    if (gx < 0 || gz < 0 || gx >= kGrid || gz >= kGrid) return glm::vec2(0.0f);
    const auto& tile = tiles_[size_t((gz >> 7) * kMapTiles + (gx >> 7))];
    if (!tile) return glm::vec2(0.0f);
    const size_t i = size_t((gz & 127) * kTileCells + (gx & 127));
    if (!tile->water[i]) return glm::vec2(0.0f);
    if (exists) *exists = true;
    return glm::vec2(tile->flow[i * 2], tile->flow[i * 2 + 1]) / 127.0f;
}

glm::vec2 FlowField::atVertex(const glm::vec3& position) const {
    const int gx = int(std::lround(position.x / kUnitSize)), gz = int(std::lround(position.z / kUnitSize));
    glm::vec2 sum(0.0f);
    int count = 0;
    for (int dz = -1; dz <= 0; ++dz)
        for (int dx = -1; dx <= 0; ++dx) {
            bool exists = false;
            const glm::vec2 f = cell(gx + dx, gz + dz, &exists);
            if (!exists) continue;
            sum += f;
            ++count;
        }
    return count ? sum / float(count) : glm::vec2(0.0f);
}

float FlowField::cellLevel(int gx, int gz) const {
    if (gx < 0 || gz < 0 || gx >= kGrid || gz >= kGrid) return std::numeric_limits<float>::quiet_NaN();
    const auto& tile = tiles_[size_t((gz >> 7) * kMapTiles + (gx >> 7))];
    const size_t i = size_t((gz & 127) * kTileCells + (gx & 127));
    if (!tile || !tile->water[i]) return std::numeric_limits<float>::quiet_NaN();
    return tile->level[i];
}

float FlowField::blendedHeight(const glm::vec3& position) const {
    const int gx = int(std::lround(position.x / kUnitSize)), gz = int(std::lround(position.z / kUnitSize));
    float low = std::numeric_limits<float>::max(), high = std::numeric_limits<float>::lowest();
    int count = 0;
    bool own = false;
    for (int dz = -1; dz <= 0; ++dz)
        for (int dx = -1; dx <= 0; ++dx) {
            const int x = gx + dx, z = gz + dz;
            if (x < 0 || z < 0 || x >= kGrid || z >= kGrid) continue;
            const auto& tile = tiles_[size_t((z >> 7) * kMapTiles + (x >> 7))];
            if (!tile) continue;
            const size_t i = size_t((z & 127) * kTileCells + (x & 127));
            if (!tile->water[i]) continue;
            // Altitude de ce carré à ce coin (le sommet est à droite du carré si dx = -1, en bas si dz = -1).
            const int k = (dx < 0 ? 1 : 0) + (dz < 0 ? 2 : 0);
            const float level = tile->level[i] + float(tile->corner[i * 4 + size_t(k)]) * 0.01f;
            low = std::min(low, level);
            high = std::max(high, level);
            own = own || std::abs(level - position.y) < 0.05f;
            ++count;
        }
    // Seulement aux paliers, et pour un sommet qui appartient à l'une de ces nappes.
    if (count < 2 || !own || high - low < 0.01f || high - low > kMaxBlend) return position.y;
    // Le bord de la nappe basse monte au niveau de la nappe haute, qui reste intacte : la pente ne
    // fait qu'ajouter de l'eau. (Une moyenne abaissait le bord de la nappe haute sous la berge : l'eau
    // disparaissait par endroits, alors qu'elle est continue dans le jeu.)
    return high;
}

void FlowField::apply(std::vector<WaterVertex>& vertices) const {
    for (auto& v : vertices) {
        if ((v.kind & 0xFFu) != uint32_t(LiquidKind::Ocean)) {
            const float h = blendedHeight(v.position);
            v.depth = std::max(v.depth + (h - v.position.y), 0.0f);
            v.position.y = h;
        }
        const glm::vec2 f = glm::clamp(atVertex(v.position), -1.0f, 1.0f);
        const auto x = uint8_t(int8_t(std::lround(f.x * 127.0f)));
        const auto z = uint8_t(int8_t(std::lround(f.y * 127.0f)));
        v.kind = (v.kind & 0xFFu) | (uint32_t(x) << 8) | (uint32_t(z) << 16);
    }
}

std::shared_ptr<FlowField> computeRiverFlow(const CascStorage& storage, const Wdt& wdt, const std::atomic<bool>& cancel) {
    const auto start = std::chrono::steady_clock::now();
    auto field = std::make_shared<FlowField>();

    // Liquides de toute la carte, par carré.
    std::vector<std::unique_ptr<LiquidCells>> liquids(size_t(kMapTiles * kMapTiles));
    for (int y = 0; y < kMapTiles; ++y)
        for (int x = 0; x < kMapTiles; ++x) {
            if (cancel.load()) return nullptr;
            const WdtTile& tile = wdt.tile(x, y);
            if (!tile.present || !tile.rootAdt) continue;
            auto bytes = storage.read(tile.rootAdt);
            if (!bytes) continue;
            if (auto cells = readLiquidCells(*bytes)) {
                liquids[size_t(y * kMapTiles + x)] = std::make_unique<LiquidCells>(std::move(*cells));
                ++field->stats.tiles;
            }
        }
    auto liquidAt = [&](int gx, int gz, float& level) -> uint8_t {
        if (gx < 0 || gz < 0 || gx >= kGrid || gz >= kGrid) return kNoLiquid;
        const auto& t = liquids[size_t((gz >> 7) * kMapTiles + (gx >> 7))];
        if (!t) return kNoLiquid;
        const size_t i = size_t((gz & 127) * kTileCells + (gx & 127));
        level = t->level[i];
        return t->kind[i];
    };

    // Carrés de liquide courant (tout sauf l'océan), numérotés.
    std::vector<std::vector<int32_t>> index(liquids.size());
    std::vector<int> cellX, cellZ;
    std::vector<float> cellLevel;
    for (size_t t = 0; t < liquids.size(); ++t) {
        if (!liquids[t]) continue;
        for (size_t i = 0; i < size_t(kTileCells * kTileCells); ++i) {
            const uint8_t kind = liquids[t]->kind[i];
            if (kind == kNoLiquid || kind == kOcean) continue;
            if (index[t].empty()) index[t].assign(size_t(kTileCells * kTileCells), -1);
            index[t][i] = int32_t(cellX.size());
            cellX.push_back(int(t % kMapTiles) * kTileCells + int(i % kTileCells));
            cellZ.push_back(int(t / kMapTiles) * kTileCells + int(i / kTileCells));
            cellLevel.push_back(liquids[t]->level[i]);
        }
    }
    const size_t n = cellX.size();
    field->stats.cells = int(n);
    auto indexAt = [&](int gx, int gz) -> int {
        if (gx < 0 || gz < 0 || gx >= kGrid || gz >= kGrid) return -1;
        const auto& v = index[size_t((gz >> 7) * kMapTiles + (gx >> 7))];
        return v.empty() ? -1 : v[size_t((gz & 127) * kTileCells + (gx & 127))];
    };
    if (cancel.load()) return nullptr;

    // Nappes : carrés voisins (4-connexes) de même altitude.
    std::vector<int> region(n, -1);
    int regions = 0;
    {
        std::vector<int> stack;
        const int dx4[4] = {1, -1, 0, 0}, dz4[4] = {0, 0, 1, -1};
        for (size_t s = 0; s < n; ++s) {
            if (region[s] >= 0) continue;
            region[s] = regions;
            stack.assign(1, int(s));
            while (!stack.empty()) {
                const int c = stack.back();
                stack.pop_back();
                for (int k = 0; k < 4; ++k) {
                    const int j = indexAt(cellX[size_t(c)] + dx4[k], cellZ[size_t(c)] + dz4[k]);
                    if (j < 0 || region[size_t(j)] >= 0) continue;
                    if (std::abs(cellLevel[size_t(j)] - cellLevel[size_t(c)]) > kSameSheet) continue;
                    region[size_t(j)] = regions;
                    stack.push_back(j);
                }
            }
            ++regions;
        }
    }
    field->stats.regions = regions;

    // Sorties (eau plus basse ou mer à côté) et entrées (eau plus haute à côté).
    std::vector<uint8_t> sink(n, 0), source(n, 0);
    for (size_t i = 0; i < n; ++i) {
        const float level = cellLevel[i];
        for (int dz = -kReach; dz <= kReach; ++dz)
            for (int dx = -kReach; dx <= kReach; ++dx) {
                if (dx == 0 && dz == 0) continue;
                float other = 0.0f;
                const uint8_t kind = liquidAt(cellX[i] + dx, cellZ[i] + dz, other);
                if (kind == kNoLiquid) continue;
                // Même nappe (eau en pente, continue) : ni entrée ni sortie.
                if (const int j = indexAt(cellX[i] + dx, cellZ[i] + dz); j >= 0 && region[size_t(j)] == region[i]) continue;
                if (kind == kOcean) {
                    if (other <= level + kSameSheet) sink[i] = 1;
                } else if (other < level - kStep) {
                    sink[i] = 1;
                } else if (other > level + kStep) {
                    source[i] = 1;
                }
            }
    }
    if (cancel.load()) return nullptr;

    // Distances à travers la nappe (8-connexe), depuis les sorties puis depuis les entrées.
    const float inf = std::numeric_limits<float>::infinity();
    auto distances = [&](const std::vector<uint8_t>& seeds) {
        std::vector<float> d(n, inf);
        using Item = std::pair<float, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
        for (size_t i = 0; i < n; ++i)
            if (seeds[i]) {
                d[i] = 0.0f;
                queue.emplace(0.0f, int(i));
            }
        while (!queue.empty()) {
            const auto [dist, c] = queue.top();
            queue.pop();
            if (dist > d[size_t(c)]) continue;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dz == 0) continue;
                    const int j = indexAt(cellX[size_t(c)] + dx, cellZ[size_t(c)] + dz);
                    if (j < 0 || region[size_t(j)] != region[size_t(c)]) continue;
                    const float nd = dist + ((dx != 0 && dz != 0) ? 1.41421356f : 1.0f);
                    if (nd < d[size_t(j)]) {
                        d[size_t(j)] = nd;
                        queue.emplace(nd, j);
                    }
                }
        }
        return d;
    };
    const std::vector<float> toSink = distances(sink);
    if (cancel.load()) return nullptr;
    const std::vector<float> toSource = distances(source);
    if (cancel.load()) return nullptr;

    // Potentiel croissant vers la sortie ; courant = sa pente, vitesse selon la configuration.
    auto potential = [&](size_t i) -> float {
        const bool hasSink = std::isfinite(toSink[i]), hasSource = std::isfinite(toSource[i]);
        if (hasSink && hasSource) return toSource[i] - toSink[i];
        if (hasSink) return -toSink[i];
        if (hasSource) return toSource[i];
        return std::numeric_limits<float>::quiet_NaN();
    };
    std::vector<glm::vec2> flow(n, glm::vec2(0.0f));
    for (size_t i = 0; i < n; ++i) {
        const float p = potential(i);
        if (std::isnan(p)) continue;
        auto slope = [&](int dx, int dz) {
            const int a = indexAt(cellX[i] + dx, cellZ[i] + dz), b = indexAt(cellX[i] - dx, cellZ[i] - dz);
            const bool hasA = a >= 0 && region[size_t(a)] == region[i];
            const bool hasB = b >= 0 && region[size_t(b)] == region[i];
            if (hasA && hasB) return (potential(size_t(a)) - potential(size_t(b))) * 0.5f;
            if (hasA) return potential(size_t(a)) - p;
            if (hasB) return p - potential(size_t(b));
            return 0.0f;
        };
        const glm::vec2 g(slope(1, 0), slope(0, 1));
        const float length = glm::length(g);
        if (!(length > 1e-4f)) continue;
        const bool hasSink = std::isfinite(toSink[i]), hasSource = std::isfinite(toSource[i]);
        float speed = 1.0f;
        if (!hasSource) speed = 0.3f + 0.7f * std::exp(-toSink[i] * kUnitSize / 250.0f);  // lac qui se vide
        else if (!hasSink) speed = std::exp(-toSource[i] * kUnitSize / 200.0f);            // s'étale et s'apaise
        flow[i] = g / length * speed;
    }
    // Lissage (carrés de la même nappe) : efface les marches des distances sur la grille.
    for (int pass = 0; pass < kSmoothPasses; ++pass) {
        if (cancel.load()) return nullptr;
        std::vector<glm::vec2> next(n);
        for (size_t i = 0; i < n; ++i) {
            glm::vec2 sum(0.0f);
            int count = 0;
            for (int dz = -1; dz <= 1; ++dz)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int j = indexAt(cellX[i] + dx, cellZ[i] + dz);
                    if (j < 0 || region[size_t(j)] != region[i]) continue;
                    sum += flow[size_t(j)];
                    ++count;
                }
            next[i] = sum / float(count);
        }
        flow.swap(next);
    }

    // Rangement par tuile.
    std::vector<uint8_t> regionFlows(size_t(regions), 0);
    for (size_t i = 0; i < n; ++i) {
        const size_t t = size_t((cellZ[i] >> 7) * kMapTiles + (cellX[i] >> 7));
        auto& tile = field->tiles_[t];
        if (!tile) {
            tile = std::make_unique<FlowField::Tile>();
            tile->flow.assign(size_t(kTileCells * kTileCells * 2), 0);
            tile->water.assign(size_t(kTileCells * kTileCells), 0);
            tile->level.assign(size_t(kTileCells * kTileCells), 0.0f);
            tile->corner.assign(size_t(kTileCells * kTileCells * 4), 0);
        }
        {
            const size_t local = size_t((cellZ[i] & 127) * kTileCells + (cellX[i] & 127));
            tile->level[local] = cellLevel[i];
            const auto& source = liquids[t]->corner;
            std::copy_n(source.begin() + std::ptrdiff_t(local * 4), 4, tile->corner.begin() + std::ptrdiff_t(local * 4));
        }
        const size_t c = size_t((cellZ[i] & 127) * kTileCells + (cellX[i] & 127));
        const glm::vec2 f = glm::clamp(flow[i], -1.0f, 1.0f);
        tile->water[c] = 1;
        tile->flow[c * 2] = int8_t(std::lround(f.x * 127.0f));
        tile->flow[c * 2 + 1] = int8_t(std::lround(f.y * 127.0f));
        if (glm::length(f) > 0.05f) {
            ++field->stats.flowingCells;
            regionFlows[size_t(region[i])] = 1;
        }
    }
    field->stats.flowingRegions = int(std::count(regionFlows.begin(), regionFlows.end(), uint8_t(1)));
    field->stats.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return field;
}

RiverFlow::RiverFlow(const CascStorage& storage, const Wdt& wdt) {
    thread_ = std::thread([this, &storage, wdt] {
        field_ = computeRiverFlow(storage, wdt, cancel_);
        done_.store(field_ != nullptr);
    });
}

RiverFlow::~RiverFlow() {
    cancel_.store(true);
    if (thread_.joinable()) thread_.join();
}

} // namespace wow
