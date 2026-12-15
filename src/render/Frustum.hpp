#pragma once
#include <array>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

namespace wow {

// Plans latéraux du frustum (espace clip Vulkan), extraits de viewProj.
inline std::array<glm::vec4, 4> frustumSidePlanes(const glm::mat4& m) {
    auto row = [&](int i) { return glm::vec4(m[0][i], m[1][i], m[2][i], m[3][i]); };
    return {row(3) + row(0), row(3) - row(0), row(3) + row(1), row(3) - row(1)};
}

inline bool boxVisible(const std::array<glm::vec4, 4>& planes, const glm::vec3& lo, const glm::vec3& hi) {
    for (const auto& p : planes) {
        // Sommet de la boîte le plus loin dans la direction de la normale du plan.
        const glm::vec3 v(p.x >= 0 ? hi.x : lo.x, p.y >= 0 ? hi.y : lo.y, p.z >= 0 ? hi.z : lo.z);
        if (p.x * v.x + p.y * v.y + p.z * v.z + p.w < 0) return false;
    }
    return true;
}

} // namespace wow
