#pragma once
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

namespace wow {

// Caméra libre. Repère du viewer : X = est, Y = haut, Z = sud.
// yaw = 0 regarde vers le nord (-Z), pitch > 0 regarde vers le haut.
struct Camera {
    glm::vec3 position{0.0f};
    float yaw = 0.0f;
    float pitch = 0.0f;
    float fovY = glm::radians(60.0f);
    float nearPlane = 0.5f;

    glm::vec3 forward() const {
        return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), -std::cos(pitch) * std::cos(yaw)};
    }
    glm::vec3 right() const { return {std::cos(yaw), 0.0f, std::sin(yaw)}; }

    glm::mat4 view() const { return glm::lookAtRH(position, position + forward(), glm::vec3(0, 1, 0)); }

    // Profondeur inversée (proche = 1, loin = 0) pour une bonne précision à grande distance,
    // et Y inversé pour l'espace clip de Vulkan.
    glm::mat4 projection(float aspect, float farPlane) const {
        glm::mat4 p = glm::perspectiveRH_ZO(fovY, aspect, farPlane, nearPlane);
        p[1][1] *= -1.0f;
        return p;
    }
};

} // namespace wow
