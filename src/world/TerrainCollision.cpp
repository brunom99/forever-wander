#include "world/TerrainCollision.hpp"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>

#include "formats/Wdt.hpp"
#include "world/TerrainStreamer.hpp"

namespace wow {
namespace {

constexpr int kVerts = 145;
constexpr int outerIndex(int row, int col) { return row * 17 + col; }
constexpr int innerIndex(int row, int col) { return row * 17 + 9 + col; }

} // namespace

void TerrainCollision::add(int key, int tileX, int tileY, TerrainHeights heights) {
    if (heights.heights.empty()) return;
    tiles_[key] = std::make_unique<Tile>(Tile{tileX, tileY, std::move(heights)});
}

void TerrainCollision::remove(int key) { tiles_.erase(key); }

void TerrainCollision::clear() { tiles_.clear(); }

const TerrainCollision::Tile* TerrainCollision::tileAt(float x, float z, int& chunk, float& fx, float& fz) const {
    const int tx = int(std::floor(x / kTileSize)), ty = int(std::floor(z / kTileSize));
    if (tx < 0 || ty < 0 || tx >= kMapTiles || ty >= kMapTiles) return nullptr;
    auto it = tiles_.find(tileKey(tx, ty));
    if (it == tiles_.end()) return nullptr;
    // Position en carrés (0..128) dans la tuile.
    const float ux = std::clamp((x - float(tx) * kTileSize) / kUnitSize, 0.0f, 127.999f);
    const float uz = std::clamp((z - float(ty) * kTileSize) / kUnitSize, 0.0f, 127.999f);
    const int cx = int(ux) / 8, cy = int(uz) / 8;
    chunk = cy * 16 + cx;
    if (!it->second->heights.valid[size_t(chunk)]) return nullptr;
    fx = ux - float(cx * 8);
    fz = uz - float(cy * 8);
    return it->second.get();
}

bool TerrainCollision::covers(float x, float z) const {
    int chunk;
    float fx, fz;
    return tileAt(x, z, chunk, fx, fz) != nullptr;
}

std::optional<GroundHit> TerrainCollision::ground(float x, float z) const {
    int chunk;
    float fx, fz;
    const Tile* tile = tileAt(x, z, chunk, fx, fz);
    if (!tile) return std::nullopt;
    return groundInChunk(tile->heights, chunk, fx, fz);
}

std::optional<GroundHit> groundInChunk(const TerrainHeights& heights, int chunk, float fx, float fz) {
    const int c = std::clamp(int(fx), 0, 7), r = std::clamp(int(fz), 0, 7);
    if (heights.holes[size_t(chunk)] & (1ull << (r * 8 + c))) return std::nullopt;

    const float* h = heights.heights.data() + size_t(chunk) * kVerts;
    const float u = fx - float(c), v = fz - float(r);  // 0..1 dans le carré (u vers l'est, v vers le sud)
    // Sommets du carré, en unités de carré : coins et centre.
    const glm::vec3 tl(0.0f, h[outerIndex(r, c)], 0.0f);
    const glm::vec3 tr(1.0f, h[outerIndex(r, c + 1)], 0.0f);
    const glm::vec3 bl(0.0f, h[outerIndex(r + 1, c)], 1.0f);
    const glm::vec3 br(1.0f, h[outerIndex(r + 1, c + 1)], 1.0f);
    const glm::vec3 center(0.5f, h[innerIndex(r, c)], 0.5f);

    // Le triangle est celui du bord le plus proche (les diagonales séparent les 4 triangles).
    glm::vec3 a, b;
    const float dTop = v, dRight = 1.0f - u, dBottom = 1.0f - v, dLeft = u;
    const float m = std::min({dTop, dRight, dBottom, dLeft});
    if (m == dTop) { a = tl; b = tr; }
    else if (m == dRight) { a = tr; b = br; }
    else if (m == dBottom) { a = br; b = bl; }
    else { a = bl; b = tl; }

    // Plan du triangle (center, a, b), en yards pour la normale.
    const glm::vec3 scale(kUnitSize, 1.0f, kUnitSize);
    const glm::vec3 p0 = center * scale, p1 = a * scale, p2 = b * scale;
    glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
    if (n.y < 0.0f) n = -n;
    n = glm::normalize(n);
    const float px = u * kUnitSize, pz = v * kUnitSize;
    const float height = p0.y - (n.x * (px - p0.x) + n.z * (pz - p0.z)) / n.y;
    return GroundHit{height, n};
}

std::optional<glm::vec3> TerrainCollision::raycast(const glm::vec3& origin, const glm::vec3& direction,
                                                   float maxDistance) const {
    // Marche le long du rayon, puis dichotomie entre le dernier point au-dessus et le premier en dessous.
    auto below = [&](float t) {
        const glm::vec3 p = origin + direction * t;
        auto g = ground(p.x, p.z);
        return g && p.y <= g->height;
    };
    float previous = 0.0f;
    float t = 0.0f;
    while (t < maxDistance) {
        const float step = std::max(0.25f, t * 0.004f);
        t = std::min(t + step, maxDistance);
        if (below(t)) {
            float lo = previous, hi = t;
            for (int i = 0; i < 24; ++i) {
                const float mid = 0.5f * (lo + hi);
                (below(mid) ? hi : lo) = mid;
            }
            const glm::vec3 p = origin + direction * hi;
            if (auto g = ground(p.x, p.z)) return glm::vec3(p.x, g->height, p.z);
            return p;
        }
        previous = t;
    }
    return std::nullopt;
}

} // namespace wow
