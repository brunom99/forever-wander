#pragma once
#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "world/Lighting.hpp"

namespace wow {

class CascStorage;

// Étalonnage des couleurs du jeu (LightData ColorGradingFileDataID) : tables 32 x 32 x 32 rangées en
// bande dans un BLP 1024 x 32 (x = rouge + 32 x bleu, y = vert), appliquées aux couleurs finales
// encodées en gamma. Mélange les tables pondérées de l'éclairage en une seule table 3D.
class ColorGrading {
public:
    static constexpr uint32_t kSize = 32;
    static constexpr size_t kBytes = size_t(kSize) * kSize * kSize * 4;

    explicit ColorGrading(const CascStorage& storage) : storage_(storage) {}

    // Table 3D RGBA8 (texel (r, g, b) à ((b x 32 + g) x 32 + r) x 4) des poids donnés (le reste :
    // identité). Retourne false si elle n'a pas sensiblement changé depuis le dernier appel.
    bool build(const std::array<LightingState::Grading, 4>& grading, std::vector<uint8_t>& out);
    static std::vector<uint8_t> identity();

private:
    const std::vector<uint8_t>& table(uint32_t fileDataId);  // vide si illisible

    const CascStorage& storage_;
    std::unordered_map<uint32_t, std::vector<uint8_t>> tables_;
    std::array<LightingState::Grading, 4> last_{};
    bool built_ = false;
};

} // namespace wow
