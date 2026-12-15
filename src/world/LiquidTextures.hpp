#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace wow {

class CascStorage;

// Images de l'animation de surface des liquides (LiquidTypeXTexture.db2), par LiquidKind :
// eau (lake_a), océan (ocean_h), magma (lava), slime. Vides si la table est illisible.
using LiquidFrames = std::array<std::vector<uint32_t>, 4>;  // FileDataIDs dans l'ordre de l'animation
LiquidFrames loadLiquidFrames(const CascStorage& storage);

} // namespace wow
