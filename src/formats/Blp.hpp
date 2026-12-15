#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace wow {

// Format de pixels d'une texture décodée, choisi pour être envoyé tel quel au GPU.
enum class BlpFormat {
    Bc1,    // DXT1 (avec ou sans alpha 1 bit)
    Bc2,    // DXT3
    Bc3,    // DXT5
    Rgba8,  // non compressé ou palette, converti en RGBA 8 bits
};

struct BlpMip {
    uint32_t width, height;
    std::vector<uint8_t> data;
};

struct BlpImage {
    BlpFormat format;
    std::vector<BlpMip> mips;  // mips[0] = pleine résolution
    // Alpha en dégradé (bit 0x40 de la taille d'alpha, arbres récents de Forever) : champ de distance à
    // couper à 0,5 tel quel, sans le renfort de l'alpha au loin des masques en tout-ou-rien.
    bool distanceAlpha = false;
};

// Texture BLP2 (format de texture de WoW).
std::optional<BlpImage> parseBlp(std::span<const uint8_t> bytes);

} // namespace wow
