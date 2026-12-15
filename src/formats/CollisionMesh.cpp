#include "formats/CollisionMesh.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <glm/geometric.hpp>

namespace wow {
namespace {

constexpr uint32_t kLeafSize = 4;
constexpr int kMaxDepth = 48;  // la pile de parcours (64) doit suffire

// Rayon contre boîte : intervalle [t0, t1] non vide dans [0, tMax] ?
bool hitBox(const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& origin, const glm::vec3& inverse, float tMax) {
    float t0 = 0.0f, t1 = tMax;
    for (int a = 0; a < 3; ++a) {
        float near = (lo[a] - origin[a]) * inverse[a];
        float far = (hi[a] - origin[a]) * inverse[a];
        if (near > far) std::swap(near, far);
        if (std::isnan(near)) near = -std::numeric_limits<float>::infinity();  // 0 * inf : rayon dans le plan
        if (std::isnan(far)) far = std::numeric_limits<float>::infinity();
        t0 = std::max(t0, near);
        t1 = std::min(t1, far);
        if (t0 > t1) return false;
    }
    return true;
}

} // namespace

void CollisionMesh::build() {
    nodes_.clear();
    const uint32_t count = uint32_t(triangleCount());
    indices.resize(size_t(count) * 3);
    if (count == 0) return;

    lo_ = glm::vec3(std::numeric_limits<float>::max());
    hi_ = glm::vec3(std::numeric_limits<float>::lowest());
    for (uint32_t i : indices) {
        lo_ = glm::min(lo_, vertices[i]);
        hi_ = glm::max(hi_, vertices[i]);
    }

    std::vector<uint32_t> order(count);
    std::vector<glm::vec3> centers(count);
    for (uint32_t t = 0; t < count; ++t) {
        order[t] = t;
        centers[t] = (vertices[indices[t * 3]] + vertices[indices[t * 3 + 1]] + vertices[indices[t * 3 + 2]]) / 3.0f;
    }
    nodes_.reserve(size_t(count / kLeafSize) * 2 + 1);
    buildNode(order, centers, 0, count, 0);

    // Triangles réordonnés dans l'ordre des feuilles.
    std::vector<uint32_t> sorted(indices.size());
    for (uint32_t i = 0; i < count; ++i)
        for (int k = 0; k < 3; ++k) sorted[size_t(i) * 3 + size_t(k)] = indices[size_t(order[i]) * 3 + size_t(k)];
    indices = std::move(sorted);
    if (tags.size() == count) {
        std::vector<uint8_t> sortedTags(count);
        for (uint32_t i = 0; i < count; ++i) sortedTags[i] = tags[order[i]];
        tags = std::move(sortedTags);
    } else {
        tags.clear();
    }
}

uint32_t CollisionMesh::buildNode(std::vector<uint32_t>& order, std::vector<glm::vec3>& centers, uint32_t start,
                                  uint32_t count, int depth) {
    const uint32_t self = uint32_t(nodes_.size());
    nodes_.emplace_back();
    Node node;
    node.lo = glm::vec3(std::numeric_limits<float>::max());
    node.hi = glm::vec3(std::numeric_limits<float>::lowest());
    glm::vec3 clo = node.lo, chi = node.hi;
    for (uint32_t i = start; i < start + count; ++i) {
        const uint32_t t = order[i];
        for (int k = 0; k < 3; ++k) {
            const glm::vec3& v = vertices[indices[size_t(t) * 3 + size_t(k)]];
            node.lo = glm::min(node.lo, v);
            node.hi = glm::max(node.hi, v);
        }
        clo = glm::min(clo, centers[t]);
        chi = glm::max(chi, centers[t]);
    }

    if (count <= kLeafSize || depth >= kMaxDepth) {
        node.start = start;
        node.count = count;
        nodes_[self] = node;
        return self;
    }

    // Découpe à la médiane des centres, sur l'axe le plus long.
    const glm::vec3 extent = chi - clo;
    const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
    const uint32_t half = count / 2;
    std::nth_element(order.begin() + start, order.begin() + start + half, order.begin() + start + count,
                     [&](uint32_t a, uint32_t b) { return centers[a][axis] < centers[b][axis]; });
    buildNode(order, centers, start, half, depth + 1);
    node.right = buildNode(order, centers, start + half, count - half, depth + 1);
    nodes_[self] = node;
    return self;
}

bool CollisionMesh::raycast(const glm::vec3& origin, const glm::vec3& direction, float& tMax, glm::vec3& normal,
                            uint8_t* tag) const {
    if (nodes_.empty()) return false;
    const glm::vec3 inverse(1.0f / direction.x, 1.0f / direction.y, 1.0f / direction.z);
    bool hit = false;
    uint32_t stack[64];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const uint32_t index = stack[--top];
        const Node& n = nodes_[index];
        if (!hitBox(n.lo, n.hi, origin, inverse, tMax)) continue;
        if (n.count == 0) {
            if (top + 2 <= 64) {
                stack[top++] = index + 1;
                stack[top++] = n.right;
            }
            continue;
        }
        for (uint32_t t = n.start; t < n.start + n.count; ++t) {
            // Möller-Trumbore, triangles à deux faces.
            const glm::vec3& a = vertices[indices[size_t(t) * 3]];
            const glm::vec3 e1 = vertices[indices[size_t(t) * 3 + 1]] - a;
            const glm::vec3 e2 = vertices[indices[size_t(t) * 3 + 2]] - a;
            const glm::vec3 p = glm::cross(direction, e2);
            const float det = glm::dot(e1, p);
            if (std::abs(det) < 1e-12f) continue;
            const float invDet = 1.0f / det;
            const glm::vec3 s = origin - a;
            const float u = glm::dot(s, p) * invDet;
            if (u < 0.0f || u > 1.0f) continue;
            const glm::vec3 q = glm::cross(s, e1);
            const float v = glm::dot(direction, q) * invDet;
            if (v < 0.0f || u + v > 1.0f) continue;
            const float tHit = glm::dot(e2, q) * invDet;
            if (tHit < 0.0f || tHit > tMax) continue;
            tMax = tHit;
            const glm::vec3 c = glm::cross(e1, e2);
            const float len = glm::length(c);
            normal = len > 0.0f ? c / len : glm::vec3(0, 1, 0);
            if (tag) *tag = tags.empty() ? 0 : tags[t];
            hit = true;
        }
    }
    return hit;
}

} // namespace wow
