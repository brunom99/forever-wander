#pragma once
#include <cstdint>
#include <vector>

#include <glm/vec3.hpp>

namespace wow {

// Surface de liquide : MH2O (terrain) ou MLIQ (bâtiments).
enum class LiquidKind : uint32_t { Water = 0, Ocean = 1, Magma = 2, Slime = 3 };

struct WaterVertex {
    glm::vec3 position;
    float depth;      // hauteur de liquide au-dessus du fond (yards)
    uint32_t kind;    // LiquidKind
};
static_assert(sizeof(WaterVertex) == 20);

struct WaterMesh {
    std::vector<WaterVertex> vertices;
    std::vector<uint32_t> indices;
    float minHeight = 0.0f, maxHeight = 0.0f;
};

} // namespace wow
