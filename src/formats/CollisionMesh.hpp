#pragma once
#include <cstdint>
#include <vector>

#include <glm/vec3.hpp>

namespace wow {

// Triangles de collision d'un modèle (repère du modèle) avec une hiérarchie de boîtes (BVH)
// pour les rayons et les requêtes par boîte. Construite une fois, puis lue par plusieurs threads.
class CollisionMesh {
public:
    std::vector<glm::vec3> vertices;
    std::vector<uint32_t> indices;  // 3 par triangle
    std::vector<uint8_t> tags;      // facultatif : une étiquette par triangle (type de liquide...)

    bool empty() const { return indices.size() < 3; }
    size_t triangleCount() const { return indices.size() / 3; }
    const glm::vec3& boundsMin() const { return lo_; }
    const glm::vec3& boundsMax() const { return hi_; }

    // Construit la hiérarchie (réordonne les triangles). À appeler après avoir rempli les tableaux.
    void build();

    // Premier triangle touché par le rayon origin + t * direction, t dans [0, tMax] (direction
    // quelconque, non normalisée). Met à jour tMax et la normale (non orientée, normalisée).
    bool raycast(const glm::vec3& origin, const glm::vec3& direction, float& tMax, glm::vec3& normal,
                 uint8_t* tag = nullptr) const;

    // Appelle f(a, b, c) pour chaque triangle dont la boîte touche [lo, hi].
    template <typename F>
    void query(const glm::vec3& lo, const glm::vec3& hi, F&& f) const {
        if (nodes_.empty()) return;
        uint32_t stack[64];
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const Node& n = nodes_[stack[--top]];
            if (n.hi.x < lo.x || n.lo.x > hi.x || n.hi.y < lo.y || n.lo.y > hi.y || n.hi.z < lo.z || n.lo.z > hi.z)
                continue;
            if (n.count > 0) {
                for (uint32_t t = n.start; t < n.start + n.count; ++t)
                    f(vertices[indices[t * 3]], vertices[indices[t * 3 + 1]], vertices[indices[t * 3 + 2]]);
            } else if (top + 2 <= 64) {
                stack[top++] = uint32_t(&n - nodes_.data()) + 1;
                stack[top++] = n.right;
            }
        }
    }

private:
    struct Node {
        glm::vec3 lo, hi;
        uint32_t start = 0, count = 0;  // feuille : triangles [start, start + count)
        uint32_t right = 0;             // nœud interne : enfant gauche = suivant, droit = right
    };
    uint32_t buildNode(std::vector<uint32_t>& order, std::vector<glm::vec3>& centers, uint32_t start, uint32_t count,
                       int depth);

    std::vector<Node> nodes_;
    glm::vec3 lo_{0.0f}, hi_{0.0f};
};

} // namespace wow
