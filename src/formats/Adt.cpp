#include "formats/Adt.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#include <glm/geometric.hpp>

#include "formats/Chunk.hpp"
#include "formats/Wdt.hpp"

namespace wow {
namespace {

constexpr size_t kMcnkHeaderSize = 128;
constexpr int kChunkVerts = 145;  // 9x9 sommets "extérieurs" + 8x8 sommets centraux, entrelacés
constexpr int kTileOuter = 16 * 8 + 1;  // 129 sommets extérieurs par côté de tuile
constexpr uint32_t kFlagHighResHoles = 0x10000;
constexpr uint32_t kFlagDoNotFixAlpha = 0x8000;
constexpr uint32_t kLayerUseAlpha = 0x100;
constexpr uint32_t kLayerCompressedAlpha = 0x200;
constexpr size_t kAlphaTexels = kAlphaSize * kAlphaSize;

// Index dans MCVT : 17 rangées alternant 9 sommets extérieurs et 8 centraux.
constexpr int outerIndex(int row, int col) { return row * 17 + col; }
constexpr int innerIndex(int row, int col) { return row * 17 + 9 + col; }

struct ParsedChunk {
    bool valid = false;
    uint32_t flags = 0;
    uint32_t areaId = 0;  // AreaTable
    float baseHeight = 0.0f;
    std::array<float, kChunkVerts> heights{};
    std::array<uint32_t, kChunkVerts> colors;  // MCCV
    uint64_t holes = 0;  // bit (row * 8 + col) = trou dans le carré (row, col)
    // Ombre précalculée (MCSH) : 64 x 64 bits, un par texel du masque alpha.
    bool hasShadow = false;
    std::array<uint8_t, 512> shadow{};
    // Textures (tex0)
    uint8_t layerCount = 0;
    std::array<uint16_t, 8> textures{};
    std::array<uint32_t, 8> effects{};  // GroundEffectTexture de chaque couche
    std::array<uint8_t, 16> lowQualityMap{};  // couche dominante, 2 bits par carré
    uint64_t noEffect = 0;                     // bit (rangée * 8 + colonne) : carré sans effet de sol
};

uint64_t decodeHoles(std::span<const uint8_t> header, uint32_t flags) {
    if (flags & kFlagHighResHoles) {
        // 8 octets à l'offset 0x14 : une rangée par octet, un bit par colonne.
        return readAt<uint64_t>(header, 0x14);
    }
    // Basse résolution : 4x4 bits à l'offset 0x3C, chaque bit couvre 2x2 carrés.
    uint16_t low = readAt<uint16_t>(header, 0x3C);
    uint64_t holes = 0;
    for (int row = 0; row < 8; ++row)
        for (int col = 0; col < 8; ++col)
            if (low & (1u << ((row / 2) * 4 + col / 2))) holes |= 1ull << (row * 8 + col);
    return holes;
}

void readShadow(std::span<const uint8_t> mcsh, ParsedChunk& pc) {
    std::copy_n(mcsh.begin(), 512, pc.shadow.begin());
    pc.hasShadow = true;
}

// Décode le masque d'une couche (64 x 64 octets) depuis MCAL.
void decodeAlpha(std::span<const uint8_t> mcal, size_t offset, uint32_t layerFlags, bool bigAlpha, bool fixAlpha,
                 uint8_t* out /* 4096 octets */) {
    std::fill(out, out + kAlphaTexels, 0);
    if (offset >= mcal.size()) return;
    if (layerFlags & kLayerCompressedAlpha) {
        // RLE : octet de contrôle (bit 7 = remplissage, bits 0-6 = longueur).
        size_t in = offset, written = 0;
        while (written < kAlphaTexels && in < mcal.size()) {
            const uint8_t control = mcal[in++];
            const bool fill = control & 0x80;
            const size_t count = control & 0x7F;
            for (size_t i = 0; i < count && written < kAlphaTexels && in < mcal.size(); ++i)
                out[written++] = fill ? mcal[in] : mcal[in++];
            if (fill) ++in;
        }
    } else if (bigAlpha) {
        const size_t n = std::min(kAlphaTexels, mcal.size() - offset);
        std::copy_n(mcal.begin() + std::ptrdiff_t(offset), n, out);
    } else {
        // 4 bits par texel, poids faible en premier.
        for (size_t i = 0; i < kAlphaTexels / 2 && offset + i < mcal.size(); ++i) {
            out[i * 2] = uint8_t((mcal[offset + i] & 0x0F) * 17);
            out[i * 2 + 1] = uint8_t((mcal[offset + i] >> 4) * 17);
        }
        if (fixAlpha) {  // la dernière ligne et la dernière colonne recopient l'avant-dernière
            for (int y = 0; y < kAlphaSize; ++y) out[y * kAlphaSize + 63] = out[y * kAlphaSize + 62];
            std::copy_n(out + 62 * kAlphaSize, kAlphaSize, out + 63 * kAlphaSize);
        }
    }
}

// --- Liquides (MH2O) --------------------------------------------------------------------------
//
// MH2O : 256 en-têtes { uint32 ofsInstances; uint32 layerCount; uint32 ofsAttributes; }, puis des
// instances de 24 octets :
//   uint16 liquidType; uint16 liquidObjectOrLvf; float minHeight, maxHeight;
//   uint8 xOffset, yOffset, width, height; uint32 ofsExistsBitmap; uint32 ofsVertexData;
// (offsets relatifs au début des données de MH2O).
//
// Le format des sommets (LVF) n'est donné directement que si liquidObjectOrLvf < 42 ; sinon il
// vient des tables DB2 LiquidObject -> LiquidType -> LiquidMaterial. Sans DB2, on le déduit de la
// place occupée par les données de sommets (n = (width + 1) * (height + 1)) :
//   LVF 0 : hauteurs (float) + profondeurs (uint8)       5n octets   eau
//   LVF 1 : hauteurs + coordonnées de texture (2 uint16) 8n octets   lave, slime
//   LVF 2 : profondeurs seules                           n octets    océan
//   LVF 3 : hauteurs + coordonnées + profondeurs         9n octets

struct LiquidInstance {
    int chunk;
    LiquidKind kind;
    int vertexFormat;  // 0..3, 4 = pas de données de sommets
    int x, y, width, height;
    std::vector<uint8_t> exists;  // width * height
    std::vector<float> heights;   // (width + 1) * (height + 1)
};

bool heightsPlausible(std::span<const uint8_t> data, size_t offset, size_t n, float minH, float maxH) {
    if (offset + n * 4 > data.size()) return false;
    for (size_t i = 0; i < n; ++i) {
        const float h = readAt<float>(data, offset + i * 4);
        // 0 : sommet inutilisé (hors des carrés existants de l'instance), fréquent sur Forever.
        if (h == 0.0f) continue;
        if (!std::isfinite(h) || h < minH - 2.0f || h > maxH + 2.0f) return false;
    }
    return true;
}

std::vector<LiquidInstance> decodeMh2o(std::span<const uint8_t> mh2o) {
    std::vector<LiquidInstance> result;
    if (mh2o.size() < 256 * 12) return result;

    // Tous les offsets connus, pour mesurer la place occupée par chaque bloc de sommets.
    std::vector<size_t> offsets{mh2o.size()};
    for (size_t c = 0; c < 256; ++c) {
        const uint32_t ofsInstances = readAt<uint32_t>(mh2o, c * 12);
        const uint32_t count = readAt<uint32_t>(mh2o, c * 12 + 4);
        const uint32_t ofsAttributes = readAt<uint32_t>(mh2o, c * 12 + 8);
        if (ofsAttributes) offsets.push_back(ofsAttributes);
        if (!ofsInstances) continue;
        offsets.push_back(ofsInstances);
        for (uint32_t i = 0; i < count; ++i) {
            const size_t o = ofsInstances + i * 24;
            if (const uint32_t bitmap = readAt<uint32_t>(mh2o, o + 16)) offsets.push_back(bitmap);
            if (const uint32_t vertices = readAt<uint32_t>(mh2o, o + 20)) offsets.push_back(vertices);
        }
    }
    std::sort(offsets.begin(), offsets.end());

    for (size_t c = 0; c < 256; ++c) {
        const uint32_t ofsInstances = readAt<uint32_t>(mh2o, c * 12);
        const uint32_t count = readAt<uint32_t>(mh2o, c * 12 + 4);
        if (!ofsInstances) continue;
        for (uint32_t i = 0; i < count; ++i) {
            const size_t o = ofsInstances + i * 24;
            if (o + 24 > mh2o.size()) break;
            const uint16_t type = readAt<uint16_t>(mh2o, o);
            const uint16_t objectOrLvf = readAt<uint16_t>(mh2o, o + 2);
            const float minH = readAt<float>(mh2o, o + 4);
            const float maxH = readAt<float>(mh2o, o + 8);
            LiquidInstance inst;
            inst.chunk = int(c);
            inst.x = mh2o[o + 12];
            inst.y = mh2o[o + 13];
            inst.width = mh2o[o + 14];
            inst.height = mh2o[o + 15];
            if (inst.width == 0 || inst.height == 0 || inst.x + inst.width > 8 || inst.y + inst.height > 8) continue;
            const uint32_t ofsBitmap = readAt<uint32_t>(mh2o, o + 16);
            const uint32_t ofsVertices = readAt<uint32_t>(mh2o, o + 20);

            const size_t quads = size_t(inst.width) * inst.height;
            inst.exists.assign(quads, 1);
            if (ofsBitmap)
                for (size_t q = 0; q < quads; ++q)
                    inst.exists[q] = (readAt<uint8_t>(mh2o, ofsBitmap + q / 8) >> (q % 8)) & 1;

            const size_t n = size_t(inst.width + 1) * (inst.height + 1);
            inst.heights.assign(n, minH);
            inst.vertexFormat = 4;
            if (ofsVertices) {
                if (objectOrLvf < 42) {
                    inst.vertexFormat = objectOrLvf;
                } else {
                    const size_t next = *std::upper_bound(offsets.begin(), offsets.end(), size_t(ofsVertices));
                    const size_t available = next - ofsVertices;
                    // Format dont la taille correspond (à l'alignement près), les plus gros d'abord.
                    inst.vertexFormat = -1;
                    for (int lvf : {3, 1, 0, 2}) {
                        const size_t size = n * (lvf == 3 ? 9 : lvf == 1 ? 8 : lvf == 0 ? 5 : 1);
                        if (size > available || available - size > 7) continue;
                        if (lvf != 2 && !heightsPlausible(mh2o, ofsVertices, n, minH, maxH)) continue;
                        inst.vertexFormat = lvf;
                        break;
                    }
                    if (inst.vertexFormat < 0)  // bloc non contigu : hauteurs si elles sont plausibles
                        inst.vertexFormat = heightsPlausible(mh2o, ofsVertices, n, minH, maxH) ? 0 : 2;
                }
                if (inst.vertexFormat != 2)
                    for (size_t v = 0; v < n; ++v) inst.heights[v] = readAt<float>(mh2o, ofsVertices + v * 4);
            }

            // Nature du liquide : anciens types (1 à 20 : eau, océan, lave, slime en alternance),
            // objet 42 = océan, sinon d'après le format des sommets.
            if (type >= 1 && type <= 20) inst.kind = LiquidKind((type - 1) % 4);
            else if (objectOrLvf == 42) inst.kind = LiquidKind::Ocean;
            else if (inst.vertexFormat == 1 || inst.vertexFormat == 3) inst.kind = LiquidKind::Magma;
            else inst.kind = LiquidKind::Water;
            result.push_back(std::move(inst));
        }
    }
    return result;
}

// Lit _tex0.adt : liste des textures, couches et masques de chaque chunk.
void parseTex0(std::span<const uint8_t> tex0, bool bigAlpha, std::array<ParsedChunk, 256>& chunks, TerrainTile& tile) {
    std::vector<uint8_t> layerAlpha(kAlphaTexels);
    ChunkReader reader(tex0);
    Chunk chunk;
    size_t mcnkIndex = 0;
    while (reader.next(chunk)) {
        if (chunk.id == fourcc("MDID")) {
            for (size_t i = 0; i + 4 <= chunk.data.size(); i += 4)
                tile.diffuseTextures.push_back(readAt<uint32_t>(chunk.data, i));
            continue;
        }
        if (chunk.id != fourcc("MCNK")) continue;
        // Dans les fichiers _tex0, les MCNK n'ont pas d'en-tête et sont rangés ligne par ligne.
        if (mcnkIndex >= 256) break;
        ParsedChunk& pc = chunks[mcnkIndex];
        const size_t index = mcnkIndex++;

        std::span<const uint8_t> mcly, mcal;
        ChunkReader sub(chunk.data);
        Chunk subChunk;
        while (sub.next(subChunk)) {
            if (subChunk.id == fourcc("MCLY")) mcly = subChunk.data;
            else if (subChunk.id == fourcc("MCAL")) mcal = subChunk.data;
            else if (subChunk.id == fourcc("MCSH") && subChunk.data.size() >= 512) readShadow(subChunk.data, pc);
        }

        pc.layerCount = uint8_t(std::min<size_t>(mcly.size() / 16, 8));
        // Couches 4 à 7 : second jeu de 256 masques, créé à la première rencontre.
        if (pc.layerCount > 4 && tile.alphaMaps.size() < 512 * kAlphaTexels * 4)
            tile.alphaMaps.resize(512 * kAlphaTexels * 4, 0);
        for (uint8_t layer = 0; layer < pc.layerCount; ++layer) {
            const uint32_t texture = readAt<uint32_t>(mcly, layer * 16u);
            const uint32_t flags = readAt<uint32_t>(mcly, layer * 16u + 4);
            const uint32_t offset = readAt<uint32_t>(mcly, layer * 16u + 8);
            pc.textures[layer] = uint16_t(std::min<uint32_t>(texture, 0xFFFF));
            pc.effects[layer] = readAt<uint32_t>(mcly, layer * 16u + 12);
            if (layer == 0 || !(flags & kLayerUseAlpha)) continue;
            decodeAlpha(mcal, offset, flags, bigAlpha, !(pc.flags & kFlagDoNotFixAlpha), layerAlpha.data());
            uint8_t* rgba = tile.alphaMaps.data() + (layer < 4 ? index : 256 + index) * kAlphaTexels * 4;
            const size_t channel = layer < 4 ? layer - 1 : layer - 4;
            for (size_t t = 0; t < kAlphaTexels; ++t) rgba[t * 4 + channel] = layerAlpha[t];
        }
        if (pc.layerCount == 0) {
            pc.layerCount = 1;
            pc.textures[0] = 0xFFFF;  // pas de texture : sera remplacée par la texture par défaut
        }
    }
}

} // namespace

LiquidStats inspectLiquids(std::span<const uint8_t> rootAdt) {
    LiquidStats stats;
    ChunkReader reader(rootAdt);
    Chunk chunk;
    while (reader.next(chunk))
        if (chunk.id == fourcc("MH2O"))
            for (const auto& inst : decodeMh2o(chunk.data)) {
                stats.byVertexFormat[inst.vertexFormat]++;
                stats.byKind[int(inst.kind)]++;
            }
    return stats;
}

std::optional<LiquidCells> readLiquidCells(std::span<const uint8_t> rootAdt) {
    ChunkReader reader(rootAdt);
    Chunk chunk;
    while (reader.next(chunk)) {
        if (chunk.id != fourcc("MH2O")) continue;
        LiquidCells cells;
        cells.level.assign(128 * 128, 0.0f);
        cells.kind.assign(128 * 128, kNoLiquid);
        cells.corner.assign(128 * 128 * 4, 0);
        bool any = false;
        for (const auto& inst : decodeMh2o(chunk.data)) {
            const int cx = inst.chunk % 16, cy = inst.chunk / 16;
            const int stride = inst.width + 1;
            for (int j = 0; j < inst.height; ++j)
                for (int i = 0; i < inst.width; ++i) {
                    if (!inst.exists[size_t(j * inst.width + i)]) continue;
                    const size_t a = size_t(j * stride + i);
                    const float level = (inst.heights[a] + inst.heights[a + 1] + inst.heights[a + size_t(stride)] +
                                         inst.heights[a + size_t(stride) + 1]) * 0.25f;
                    const size_t cell = size_t((cy * 8 + inst.y + j) * 128 + cx * 8 + inst.x + i);
                    if (cells.kind[cell] != kNoLiquid && cells.level[cell] >= level) continue;
                    cells.level[cell] = level;
                    const float corner[4] = {inst.heights[a], inst.heights[a + 1], inst.heights[a + size_t(stride)],
                                             inst.heights[a + size_t(stride) + 1]};
                    for (int k = 0; k < 4; ++k)
                        cells.corner[cell * 4 + size_t(k)] =
                            int8_t(std::clamp(std::lround((corner[k] - level) * 100.0f), -127l, 127l));
                    cells.kind[cell] = uint8_t(inst.kind);
                    any = true;
                }
        }
        if (!any) return std::nullopt;
        return cells;
    }
    return std::nullopt;
}

std::vector<AdtChunkInfo> inspectAdtChunks(std::span<const uint8_t> rootAdt) {
    std::vector<AdtChunkInfo> result;
    ChunkReader reader(rootAdt);
    Chunk chunk;
    while (reader.next(chunk)) {
        if (chunk.id != fourcc("MCNK")) continue;
        AdtChunkInfo info{};
        info.flags = readAt<uint32_t>(chunk.data, 0x00);
        info.indexX = readAt<uint32_t>(chunk.data, 0x04);
        info.indexY = readAt<uint32_t>(chunk.data, 0x08);
        for (int i = 0; i < 3; ++i) info.position[i] = readAt<float>(chunk.data, 0x68 + size_t(i) * 4);
        result.push_back(info);
    }
    return result;
}

std::optional<TerrainTile> buildTerrainTile(std::span<const uint8_t> rootAdt, std::span<const uint8_t> tex0,
                                            bool bigAlpha, int tileX, int tileY) {
    std::array<ParsedChunk, 256> chunks{};

    ChunkReader reader(rootAdt);
    Chunk chunk;
    int found = 0;
    std::span<const uint8_t> mh2o;
    while (reader.next(chunk)) {
        if (chunk.id == fourcc("MH2O")) mh2o = chunk.data;
        if (chunk.id != fourcc("MCNK") || chunk.data.size() < kMcnkHeaderSize) continue;
        auto header = chunk.data.first(kMcnkHeaderSize);
        uint32_t ix = readAt<uint32_t>(header, 0x04);
        uint32_t iy = readAt<uint32_t>(header, 0x08);
        if (ix >= 16 || iy >= 16) continue;
        ParsedChunk& pc = chunks[iy * 16 + ix];
        pc.flags = readAt<uint32_t>(header, 0x00);
        pc.areaId = readAt<uint32_t>(header, 0x34);
        pc.baseHeight = readAt<float>(header, 0x68 + 8);  // position[2] = altitude de base
        pc.holes = decodeHoles(header, pc.flags);
        for (size_t i = 0; i < 16; ++i) pc.lowQualityMap[i] = header[0x40 + i];
        pc.noEffect = readAt<uint64_t>(header, 0x50);
        pc.colors.fill(0x7F7F7F7F);

        ChunkReader sub(chunk.data.subspan(kMcnkHeaderSize));
        Chunk subChunk;
        while (sub.next(subChunk)) {
            if (subChunk.id == fourcc("MCVT") && subChunk.data.size() >= kChunkVerts * 4) {
                for (int i = 0; i < kChunkVerts; ++i) pc.heights[size_t(i)] = readAt<float>(subChunk.data, size_t(i) * 4);
                pc.valid = true;
            } else if (subChunk.id == fourcc("MCCV") && subChunk.data.size() >= kChunkVerts * 4) {
                for (int i = 0; i < kChunkVerts; ++i) pc.colors[size_t(i)] = readAt<uint32_t>(subChunk.data, size_t(i) * 4);
            } else if (subChunk.id == fourcc("MCSH") && subChunk.data.size() >= 512) {
                readShadow(subChunk.data, pc);
            }
        }
        found += pc.valid ? 1 : 0;
    }
    if (found == 0) return std::nullopt;

    TerrainTile tile;
    tile.alphaMaps.assign(256 * kAlphaTexels * 4, 0);
    if (!tex0.empty()) parseTex0(tex0, bigAlpha, chunks, tile);
    for (size_t i = 0; i < 256; ++i) tile.areaIds[i] = chunks[i].areaId;
    tile.groundEffects.resize(256);
    for (size_t i = 0; i < 256; ++i) {
        const ParsedChunk& pc = chunks[i];
        GroundEffectChunk& ge = tile.groundEffects[i];
        std::copy_n(pc.effects.begin(), 4, ge.effects.begin());  // carte basse résolution : couches 0 à 3
        for (int cell = 0; cell < 64; ++cell) {
            const int row = cell / 8, col = cell % 8;
            const uint8_t layer = (pc.lowQualityMap[size_t(row * 2 + col / 4)] >> ((col % 4) * 2)) & 3;
            const bool none = !pc.valid || layer >= pc.layerCount || (pc.noEffect >> cell) & 1 ||
                              (pc.holes >> cell) & 1 || pc.effects[layer] == 0;
            ge.layers[size_t(cell)] = none ? 0xFF : layer;
        }
    }
    // Ombres précalculées dans le 4e canal des masques (255 = à l'ombre du soleil).
    for (size_t i = 0; i < 256; ++i) {
        const ParsedChunk& pc = chunks[i];
        if (!pc.hasShadow) continue;
        ++tile.shadowChunks;
        uint8_t* rgba = tile.alphaMaps.data() + i * kAlphaTexels * 4;
        const bool fix = !(pc.flags & kFlagDoNotFixAlpha);
        for (int y = 0; y < kAlphaSize; ++y)
            for (int x = 0; x < kAlphaSize; ++x) {
                // Comme les masques alpha : sans le drapeau, la dernière ligne et colonne recopient l'avant-dernière.
                const int sx = fix ? std::min(x, kAlphaSize - 2) : x, sy = fix ? std::min(y, kAlphaSize - 2) : y;
                const bool shadowed = pc.shadow[size_t(sy * 8 + sx / 8)] & (1u << (sx % 8));
                rgba[size_t(y * kAlphaSize + x) * 4 + 3] = shadowed ? 255 : 0;
            }
    }

    // Grille de hauteurs des sommets extérieurs à l'échelle de la tuile, pour des normales
    // continues d'un chunk à l'autre.
    std::vector<float> outer(size_t(kTileOuter * kTileOuter), 0.0f);
    for (int cy = 0; cy < 16; ++cy)
        for (int cx = 0; cx < 16; ++cx) {
            const ParsedChunk& pc = chunks[size_t(cy * 16 + cx)];
            if (!pc.valid) continue;
            for (int r = 0; r <= 8; ++r)
                for (int c = 0; c <= 8; ++c)
                    outer[size_t((cy * 8 + r) * kTileOuter + cx * 8 + c)] =
                        pc.baseHeight + pc.heights[size_t(outerIndex(r, c))];
        }
    auto outerAt = [&](int gx, int gz) {
        gx = std::clamp(gx, 0, kTileOuter - 1);
        gz = std::clamp(gz, 0, kTileOuter - 1);
        return outer[size_t(gz * kTileOuter + gx)];
    };

    TerrainMesh& mesh = tile.mesh;
    mesh.tileX = tileX;
    mesh.tileY = tileY;
    mesh.vertices.reserve(size_t(found) * kChunkVerts);
    mesh.indices.reserve(size_t(found) * 8 * 8 * 12);
    mesh.minHeight = std::numeric_limits<float>::max();
    mesh.maxHeight = std::numeric_limits<float>::lowest();

    tile.heights.heights.assign(size_t(256) * kChunkVerts, 0.0f);
    for (size_t i = 0; i < 256; ++i) {
        const ParsedChunk& pc = chunks[i];
        if (!pc.valid) continue;
        tile.heights.valid[i] = 1;
        tile.heights.holes[i] = pc.holes;
        for (int v = 0; v < kChunkVerts; ++v)
            tile.heights.heights[i * kChunkVerts + size_t(v)] = pc.baseHeight + pc.heights[size_t(v)];
    }

    const float tileOriginX = float(tileX) * kTileSize;
    const float tileOriginZ = float(tileY) * kTileSize;

    for (int cy = 0; cy < 16; ++cy)
        for (int cx = 0; cx < 16; ++cx) {
            const ParsedChunk& pc = chunks[size_t(cy * 16 + cx)];
            if (!pc.valid) continue;
            const auto base = uint16_t(mesh.vertices.size());
            const float chunkX = tileOriginX + float(cx) * kChunkSize;
            const float chunkZ = tileOriginZ + float(cy) * kChunkSize;

            for (int row = 0; row < 17; ++row) {
                const bool inner = (row % 2) == 1;
                const int count = inner ? 8 : 9;
                for (int col = 0; col < count; ++col) {
                    // Les sommets sont émis dans l'ordre de MCVT : leur index local = index MCVT.
                    const int mcvt = inner ? innerIndex(row / 2, col) : outerIndex(row / 2, col);
                    const float h = pc.baseHeight + pc.heights[size_t(mcvt)];
                    const float fx = inner ? float(col) + 0.5f : float(col);
                    const float fz = float(row) * 0.5f;

                    // Normale par différences centrées sur la grille extérieure de la tuile.
                    const int gx = cx * 8 + col;
                    const int gz = cy * 8 + row / 2;
                    float dx, dz;
                    if (!inner) {
                        dx = (outerAt(gx + 1, gz) - outerAt(gx - 1, gz)) / (2.0f * kUnitSize);
                        dz = (outerAt(gx, gz + 1) - outerAt(gx, gz - 1)) / (2.0f * kUnitSize);
                    } else {
                        const float a = outerAt(gx, gz), b = outerAt(gx + 1, gz);
                        const float c = outerAt(gx, gz + 1), d = outerAt(gx + 1, gz + 1);
                        dx = ((b + d) - (a + c)) / (2.0f * kUnitSize);
                        dz = ((c + d) - (a + b)) / (2.0f * kUnitSize);
                    }

                    TerrainVertex v{};
                    v.position = glm::vec3(chunkX + fx * kUnitSize, h, chunkZ + fz * kUnitSize);
                    v.normal = glm::normalize(glm::vec3(-dx, 1.0f, -dz));
                    v.color = pc.colors[size_t(mcvt)];
                    v.chunkUv = glm::vec2(fx / 8.0f, fz / 8.0f);
                    for (int l = 0; l < 8; ++l) v.textures[l] = pc.textures[size_t(l)];
                    v.chunkIndex = uint8_t(cy * 16 + cx);
                    v.layerCount = std::max<uint8_t>(pc.layerCount, 1);
                    mesh.vertices.push_back(v);
                    mesh.minHeight = std::min(mesh.minHeight, h);
                    mesh.maxHeight = std::max(mesh.maxHeight, h);
                }
            }

            // 4 triangles par carré, en éventail autour du sommet central.
            for (int r = 0; r < 8; ++r)
                for (int c = 0; c < 8; ++c) {
                    if (pc.holes & (1ull << (r * 8 + c))) continue;
                    const uint16_t tl = uint16_t(base + outerIndex(r, c));
                    const uint16_t tr = uint16_t(base + outerIndex(r, c + 1));
                    const uint16_t bl = uint16_t(base + outerIndex(r + 1, c));
                    const uint16_t br = uint16_t(base + outerIndex(r + 1, c + 1));
                    const uint16_t center = uint16_t(base + innerIndex(r, c));
                    const uint16_t tris[12] = {center, tl, tr, center, tr, br, center, br, bl, center, bl, tl};
                    mesh.indices.insert(mesh.indices.end(), std::begin(tris), std::end(tris));
                }
        }

    // Liquides : une grille par instance, profondeur = hauteur du liquide - hauteur du terrain.
    WaterMesh& water = tile.water;
    water.minHeight = std::numeric_limits<float>::max();
    water.maxHeight = std::numeric_limits<float>::lowest();
    for (const auto& inst : decodeMh2o(mh2o)) {
        const int cx = inst.chunk % 16, cy = inst.chunk / 16;
        const auto base = uint32_t(water.vertices.size());
        for (int j = 0; j <= inst.height; ++j)
            for (int i = 0; i <= inst.width; ++i) {
                const int col = inst.x + i, row = inst.y + j;
                const float h = inst.heights[size_t(j * (inst.width + 1) + i)];
                const float ground = outerAt(cx * 8 + col, cy * 8 + row);
                WaterVertex v;
                v.position = glm::vec3(tileOriginX + float(cx) * kChunkSize + float(col) * kUnitSize, h,
                                       tileOriginZ + float(cy) * kChunkSize + float(row) * kUnitSize);
                v.depth = std::max(h - ground, 0.0f);
                v.kind = uint32_t(inst.kind);
                water.vertices.push_back(v);
                water.minHeight = std::min(water.minHeight, h);
                water.maxHeight = std::max(water.maxHeight, h);
            }
        const uint32_t stride = uint32_t(inst.width + 1);
        for (int j = 0; j < inst.height; ++j)
            for (int i = 0; i < inst.width; ++i) {
                if (!inst.exists[size_t(j * inst.width + i)]) continue;
                const uint32_t a = base + uint32_t(j) * stride + uint32_t(i);
                const uint32_t quad[6] = {a, a + 1, a + stride, a + 1, a + stride + 1, a + stride};
                water.indices.insert(water.indices.end(), std::begin(quad), std::end(quad));
            }
    }
    // Surfaces de liquide pour la nage (requêtes verticales).
    if (!water.indices.empty()) {
        auto mesh = std::make_shared<CollisionMesh>();
        mesh->vertices.reserve(water.vertices.size());
        for (const auto& v : water.vertices) mesh->vertices.push_back(v.position);
        mesh->indices = water.indices;
        for (size_t i = 0; i + 2 < water.indices.size(); i += 3)
            mesh->tags.push_back(uint8_t(water.vertices[water.indices[i]].kind));
        mesh->build();
        tile.waterCollision = std::move(mesh);
    }

    return tile;
}

} // namespace wow
