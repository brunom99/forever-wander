#include "world/CollisionWorld.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include <glm/geometric.hpp>
#include <glm/mat3x3.hpp>
#include <glm/matrix.hpp>

namespace wow {
namespace {

// Point du triangle abc le plus proche de p (Ericson, Real-Time Collision Detection, 5.1.5).
glm::vec3 closestPointTriangle(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    const glm::vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = glm::dot(ab, ap), d2 = glm::dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return a;
    const glm::vec3 bp = p - b;
    const float d3 = glm::dot(ab, bp), d4 = glm::dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return b;
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return a + ab * (d1 / (d1 - d3));
    const glm::vec3 cp = p - c;
    const float d5 = glm::dot(ab, cp), d6 = glm::dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return c;
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return a + ac * (d2 / (d2 - d6));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const float denom = 1.0f / (va + vb + vc);
    return a + ab * (vb * denom) + ac * (vc * denom);
}

// Boîte englobante de la boîte [lo, hi] transformée par m.
void transformBox(const glm::mat4& m, const glm::vec3& lo, const glm::vec3& hi, glm::vec3& outLo, glm::vec3& outHi) {
    outLo = glm::vec3(std::numeric_limits<float>::max());
    outHi = glm::vec3(std::numeric_limits<float>::lowest());
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 corner(i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z);
        const glm::vec3 p(m * glm::vec4(corner, 1.0f));
        outLo = glm::min(outLo, p);
        outHi = glm::max(outHi, p);
    }
}

} // namespace

void CollisionWorld::add(uint64_t key, std::shared_ptr<const CollisionMesh> mesh, const glm::mat4& matrix,
                         CollisionLayer layer) {
    remove(key);
    if (!mesh || mesh->empty()) return;
    Instance inst;
    inst.mesh = std::move(mesh);
    inst.matrix = matrix;
    inst.inverse = glm::inverse(matrix);
    inst.layer = layer;
    transformBox(matrix, inst.mesh->boundsMin(), inst.mesh->boundsMax(), inst.lo, inst.hi);

    const int x0 = int(std::floor(inst.lo.x / kCellSize)), x1 = int(std::floor(inst.hi.x / kCellSize));
    const int z0 = int(std::floor(inst.lo.z / kCellSize)), z1 = int(std::floor(inst.hi.z / kCellSize));
    inst.large = size_t(x1 - x0 + 1) * size_t(z1 - z0 + 1) > kMaxCells;
    if (inst.large) {
        large_.push_back(key);
    } else {
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) grid_[cellKey(x, z)].push_back(key);
    }
    instances_.emplace(key, std::move(inst));
}

void CollisionWorld::remove(uint64_t key) {
    auto it = instances_.find(key);
    if (it == instances_.end()) return;
    const Instance& inst = it->second;
    if (inst.large) {
        std::erase(large_, key);
    } else {
        const int x0 = int(std::floor(inst.lo.x / kCellSize)), x1 = int(std::floor(inst.hi.x / kCellSize));
        const int z0 = int(std::floor(inst.lo.z / kCellSize)), z1 = int(std::floor(inst.hi.z / kCellSize));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                auto cell = grid_.find(cellKey(x, z));
                if (cell == grid_.end()) continue;
                std::erase(cell->second, key);
                if (cell->second.empty()) grid_.erase(cell);
            }
    }
    instances_.erase(it);
}

void CollisionWorld::clear() {
    instances_.clear();
    grid_.clear();
    large_.clear();
    terrain_.clear();
}

template <typename F>
void CollisionWorld::forEachInstance(const glm::vec3& lo, const glm::vec3& hi, F&& f) const {
    const uint32_t stamp = ++stamp_;
    auto visit = [&](const Instance& inst) {
        if (inst.stamp == stamp) return;
        inst.stamp = stamp;
        if (inst.hi.x < lo.x || inst.lo.x > hi.x || inst.hi.y < lo.y || inst.lo.y > hi.y || inst.hi.z < lo.z ||
            inst.lo.z > hi.z)
            return;
        f(inst);
    };
    for (uint64_t key : large_) visit(instances_.at(key));
    const int x0 = int(std::floor(lo.x / kCellSize)), x1 = int(std::floor(hi.x / kCellSize));
    const int z0 = int(std::floor(lo.z / kCellSize)), z1 = int(std::floor(hi.z / kCellSize));
    if (double(x1 - x0 + 1) * double(z1 - z0 + 1) > 4096.0) {
        for (const auto& [key, inst] : instances_) visit(inst);  // grande zone : tout parcourir
        return;
    }
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            auto cell = grid_.find(cellKey(x, z));
            if (cell == grid_.end()) continue;
            for (uint64_t key : cell->second) visit(instances_.at(key));
        }
}

bool CollisionWorld::rayInstance(const Instance& inst, const glm::vec3& origin, const glm::vec3& direction, float& t,
                                 glm::vec3& normal, uint8_t* tag) const {
    // Rayon dans le repère du modèle : transformation affine, le paramètre t est conservé.
    const glm::vec3 localOrigin(inst.inverse * glm::vec4(origin, 1.0f));
    const glm::vec3 localDirection(inst.inverse * glm::vec4(direction, 0.0f));
    glm::vec3 localNormal;
    if (!inst.mesh->raycast(localOrigin, localDirection, t, localNormal, tag)) return false;
    normal = glm::normalize(glm::transpose(glm::mat3(inst.inverse)) * localNormal);
    return true;
}

bool CollisionWorld::covers(float x, float z) const {
    if (terrain_.covers(x, z)) return true;
    bool inside = false;
    const glm::vec3 lo(x, -1e9f, z), hi(x, 1e9f, z);
    forEachInstance(lo, hi, [&](const Instance& inst) {
        if (inst.layer == CollisionLayer::Solid) inside = true;
    });
    return inside;
}

std::optional<GroundHit> CollisionWorld::groundBelow(float x, float z, float fromY, float maxDrop) const {
    std::optional<GroundHit> best;
    float maxT = maxDrop;
    if (auto g = terrain_.ground(x, z); g && g->height <= fromY + 1e-3f) {
        best = g;
        maxT = std::max(fromY - g->height, 0.0f);
    }
    const glm::vec3 origin(x, fromY, z), down(0.0f, -1.0f, 0.0f);
    forEachInstance(glm::vec3(x, fromY - maxT, z), glm::vec3(x, fromY, z), [&](const Instance& inst) {
        if (inst.layer != CollisionLayer::Solid) return;
        glm::vec3 n;
        if (rayInstance(inst, origin, down, maxT, n)) best = GroundHit{fromY - maxT, n.y < 0.0f ? -n : n};
    });
    return best;
}

std::optional<float> CollisionWorld::terrainHeight(float x, float z) const {
    if (auto g = terrain_.ground(x, z)) return g->height;
    return std::nullopt;
}

std::optional<WaterHit> CollisionWorld::waterSurface(float x, float z, float fromY) const {
    const float top = fromY + 500.0f;
    float maxT = 1000.0f;
    bool hit = false;
    uint8_t kind = 0;
    const glm::vec3 origin(x, top, z), down(0.0f, -1.0f, 0.0f);
    forEachInstance(glm::vec3(x, top - maxT, z), glm::vec3(x, top, z), [&](const Instance& inst) {
        if (inst.layer != CollisionLayer::Water) return;
        glm::vec3 n;
        if (rayInstance(inst, origin, down, maxT, n, &kind)) hit = true;
    });
    if (!hit) return std::nullopt;
    return WaterHit{top - maxT, LiquidKind(kind & 3)};
}

std::optional<RayHit> CollisionWorld::raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
                                              bool includeWater) const {
    std::optional<RayHit> best;
    float maxT = maxDistance;
    if (auto p = terrain_.raycast(origin, direction, maxDistance)) {
        maxT = glm::distance(origin, *p);
        glm::vec3 n(0.0f, 1.0f, 0.0f);
        if (auto g = terrain_.ground(p->x, p->z)) n = g->normal;
        best = RayHit{maxT, *p, n};
    }
    const glm::vec3 end = origin + direction * maxT;
    forEachInstance(glm::min(origin, end), glm::max(origin, end), [&](const Instance& inst) {
        if (inst.layer == CollisionLayer::Water && !includeWater) return;
        glm::vec3 n;
        if (rayInstance(inst, origin, direction, maxT, n))
            best = RayHit{maxT, origin + direction * maxT, glm::dot(n, direction) > 0.0f ? -n : n};
    });
    return best;
}

CapsuleContact CollisionWorld::resolveCapsule(glm::vec3& feet, float radius, float height, float stepHeight) const {
    CapsuleContact contact;
    const glm::vec3 start = feet;
    const float a = stepHeight + radius;
    const float b = std::max(height - radius, a);

    // Triangles proches, dans le repère du viewer (la capsule bouge peu pendant la résolution).
    thread_local std::vector<std::array<glm::vec3, 3>> triangles;
    triangles.clear();
    const float margin = radius + 0.5f;
    const glm::vec3 qlo(feet.x - margin, feet.y + stepHeight - 0.5f, feet.z - margin);
    const glm::vec3 qhi(feet.x + margin, feet.y + height + 0.5f, feet.z + margin);
    forEachInstance(qlo, qhi, [&](const Instance& inst) {
        if (inst.layer != CollisionLayer::Solid) return;
        glm::vec3 llo, lhi;
        transformBox(inst.inverse, qlo, qhi, llo, lhi);
        inst.mesh->query(llo, lhi, [&](const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2) {
            triangles.push_back({glm::vec3(inst.matrix * glm::vec4(p0, 1.0f)), glm::vec3(inst.matrix * glm::vec4(p1, 1.0f)),
                                 glm::vec3(inst.matrix * glm::vec4(p2, 1.0f))});
        });
    });
    if (triangles.empty()) return contact;

    // Sphères le long de l'axe de la capsule, repoussées hors des triangles (quelques passes).
    const int samples = std::max(2, int(std::ceil((b - a) / radius)) + 1);
    for (int pass = 0; pass < 4; ++pass) {
        bool moved = false;
        for (const auto& tri : triangles)
            for (int s = 0; s < samples; ++s) {
                const float offset = a + (b - a) * float(s) / float(samples - 1);
                const glm::vec3 center = feet + glm::vec3(0.0f, offset, 0.0f);
                const glm::vec3 q = closestPointTriangle(center, tri[0], tri[1], tri[2]);
                const glm::vec3 d = center - q;
                const float dist2 = glm::dot(d, d);
                if (dist2 >= radius * radius) continue;
                const float dist = std::sqrt(dist2);
                glm::vec3 n;
                if (dist > 1e-5f) {
                    n = d / dist;
                } else {
                    n = glm::normalize(glm::cross(tri[1] - tri[0], tri[2] - tri[0]));
                }
                const float depth = radius - dist;
                if (n.y > 0.7f) continue;  // sol : géré par groundBelow (marches, rampes)
                if (n.y < -0.7f) {
                    feet.y -= depth;  // plafond
                    contact.ceiling = true;
                } else {
                    glm::vec3 h(n.x, 0.0f, n.z);
                    const float len = glm::length(h);
                    if (len < 1e-5f) continue;
                    feet += h / len * depth;
                    contact.wall = true;
                }
                moved = true;
            }
        if (!moved) break;
    }
    contact.correction = feet - start;
    return contact;
}

} // namespace wow
