#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "formats/Wmo.hpp"

namespace wow {

constexpr int kMapTiles = 64;                       // une carte = 64 x 64 tuiles (ADT)
constexpr float kTileSize = 1600.0f / 3.0f;         // 533.333 yards
constexpr float kChunkSize = kTileSize / 16.0f;     // 16 x 16 chunks (MCNK) par tuile
constexpr float kUnitSize = kChunkSize / 8.0f;      // 8 x 8 carrés par chunk
constexpr float kMapHalfSize = 32.0f * kTileSize;   // 17066.67 : centre de la carte

struct WdtTile {
    bool present = false;
    // FileDataIDs (MAID) ; 0 si absent.
    uint32_t rootAdt = 0, obj0 = 0, obj1 = 0, tex0 = 0, lod = 0;
    uint32_t mapTexture = 0, mapTextureN = 0, minimapTexture = 0;
};

// Fichier .wdt : la liste des tuiles existantes d'une carte.
struct Wdt {
    uint32_t flags = 0;                             // MPHD
    bool hasFileDataIds = false;                    // MAID présent (client moderne)
    std::array<WdtTile, kMapTiles * kMapTiles> tiles{};  // index = y * 64 + x (fichier map_x_y)
    // Carte "WMO seul" (MPHD 0x1 : la plupart des donjons) : le bâtiment unique, sans terrain.
    std::optional<WmoPlacement> globalWmo;

    const WdtTile& tile(int x, int y) const { return tiles[size_t(y * kMapTiles + x)]; }
    int tileCount() const;
};

std::optional<Wdt> parseWdt(std::span<const uint8_t> bytes);

} // namespace wow
