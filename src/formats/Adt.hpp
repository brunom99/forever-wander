#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "formats/CollisionMesh.hpp"
#include "formats/Liquid.hpp"
#include "formats/M2.hpp"
#include "formats/Wmo.hpp"

namespace wow {

// Repère du viewer (main droite, Y vers le haut), origine au coin nord-ouest de la carte :
//   X = est   (axe x des tuiles, fichier map_X_y)
//   Y = haut  (altitude WoW)
//   Z = sud   (axe y des tuiles, fichier map_x_Y)
// Conversion vers les coordonnées du jeu (celles de .gps / des addons) :
//   wowX (nord)  = kMapHalfSize - Z
//   wowY (ouest) = kMapHalfSize - X
//   wowZ (haut)  = Y
struct TerrainVertex {
    glm::vec3 position;
    glm::vec3 normal;
    uint32_t color;          // MCCV, BGRA, 0x7F = neutre
    glm::vec2 chunkUv;       // 0..1 dans le chunk
    uint16_t textures[8];    // texture de chaque couche (index local à la tuile, puis slot GPU)
    uint8_t chunkIndex;      // 0..255 : couche du tableau de masques alpha
    uint8_t layerCount;      // 1..8 (les clients récents dépassent les 4 couches d'origine)
    uint8_t pad[2];
};
static_assert(sizeof(TerrainVertex) == 56);

// Maillage du relief d'une tuile ADT (16 x 16 chunks de 145 sommets).
struct TerrainMesh {
    int tileX = 0, tileY = 0;
    std::vector<TerrainVertex> vertices;
    std::vector<uint16_t> indices;
    float minHeight = 0.0f, maxHeight = 0.0f;
};

// Relief pour les collisions : hauteurs absolues de chaque chunk dans l'ordre de MCVT (145 sommets :
// 17 rangées alternant 9 sommets extérieurs et 8 centraux), et trous (bit rangée * 8 + colonne).
struct TerrainHeights {
    std::vector<float> heights;           // 256 x 145, vide si la tuile n'a aucun chunk
    std::array<uint64_t, 256> holes{};
    std::array<uint8_t, 256> valid{};     // 1 si le chunk a un relief
};

constexpr int kAlphaSize = 64;

// Effets de sol (herbes, fleurs) d'un chunk : effet de chaque couche de texture (GroundEffectTexture,
// MCLY) et couche dominante de chacun des 8 x 8 carrés (carte basse résolution de l'en-tête MCNK),
// 0xFF si le carré n'en a pas (drapeau « pas d'effet », trou ou chunk absent). Rangé rangée * 8 + colonne.
struct GroundEffectChunk {
    std::array<uint32_t, 4> effects{};
    std::array<uint8_t, 64> layers;
};  // masque alpha 64 x 64 par chunk

// Tuile complète prête à être envoyée au GPU.
struct TerrainTile {
    TerrainMesh mesh;
    std::vector<uint32_t> diffuseTextures;  // FileDataIDs (MDID), indexés par TerrainVertex::textures
    // 256 chunks x 64 x 64 texels RGBA8 : R, G, B = opacité des couches 1, 2, 3 ; A = ombre précalculée (MCSH).
    // Si un chunk a plus de 4 couches : 256 chunks de plus (couche chunk + 256), RGBA = couches 4 à 7.
    std::vector<uint8_t> alphaMaps;
    int shadowChunks = 0;                    // chunks avec une ombre précalculée (diagnostic)
    WaterMesh water;
    TerrainHeights heights;                  // copie CPU du relief (collisions, clic)
    std::shared_ptr<const CollisionMesh> waterCollision;  // surfaces de liquide (nage), repère du viewer
    std::vector<WmoPlacement> wmos;          // bâtiments placés par la tuile (_obj0.adt)
    std::vector<DoodadPlacement> doodads;    // doodads M2 placés par la tuile (_obj0.adt)
    std::array<uint32_t, 256> areaIds{};     // zone (AreaTable) de chaque chunk, rangé iy * 16 + ix
    std::vector<GroundEffectChunk> groundEffects;  // 256 chunks (iy * 16 + ix)
};

// Statistiques de décodage de MH2O (diagnostic) : nombre d'instances par format de sommets
// déduit (0 à 3, 4 = sans données de sommets).
struct LiquidStats {
    int byVertexFormat[5] = {};
    int byKind[4] = {};
};
LiquidStats inspectLiquids(std::span<const uint8_t> rootAdt);

// Liquides d'une tuile par carré (128 x 128, index = rangée (Z) * 128 + colonne (X)) : altitude
// moyenne de la surface et nature (kNoLiquid : pas de liquide). Plusieurs couches : la plus haute.
constexpr uint8_t kNoLiquid = 255;
struct LiquidCells {
    std::vector<float> level;
    std::vector<uint8_t> kind;
    // Altitude des 4 coins du carré (haut-gauche, haut-droit, bas-gauche, bas-droit) : écart à level, en cm.
    std::vector<int8_t> corner;
};
std::optional<LiquidCells> readLiquidCells(std::span<const uint8_t> rootAdt);

// Construit la tuile à partir de l'ADT racine (relief : MCVT, MCCV) et du _tex0.adt
// (textures : MDID, MCLY, MCAL). bigAlpha : masques 8 bits (MPHD flags & 0x84).
std::optional<TerrainTile> buildTerrainTile(std::span<const uint8_t> rootAdt, std::span<const uint8_t> tex0,
                                            bool bigAlpha, int tileX, int tileY);

// Infos de diagnostic sur le premier chunk d'un ADT (pour vérifier le repère).
struct AdtChunkInfo {
    uint32_t indexX, indexY, flags;
    float position[3];
};
std::vector<AdtChunkInfo> inspectAdtChunks(std::span<const uint8_t> rootAdt);

} // namespace wow
