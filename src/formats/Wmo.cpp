#include "formats/Wmo.hpp"

#include <cmath>

#include <algorithm>
#include <limits>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "formats/Chunk.hpp"
#include "formats/Wdt.hpp"

namespace wow {
namespace {

constexpr uint32_t kModfUseFileDataId = 0x8;
constexpr uint32_t kModfHasScale = 0x4;

constexpr uint32_t kGroupHasColors = 0x4;
constexpr uint32_t kGroupExterior = 0x8;
constexpr uint32_t kGroupExteriorLit = 0x40;  // intérieur éclairé comme l'extérieur (rues de Hurlevent)
constexpr uint32_t kGroupInterior = 0x2000;
constexpr uint32_t kGroupAntiportal = 0x4000000;

constexpr size_t kMogpHeaderSize = 0x44;

glm::vec3 readVec3(std::span<const uint8_t> d, size_t o) {
    return {readAt<float>(d, o), readAt<float>(d, o + 4), readAt<float>(d, o + 8)};
}

// Repère WMO (x nord, y ouest, z haut) -> axes du viewer, sans translation.
glm::vec3 reorder(const glm::vec3& v) { return {v.x, v.z, -v.y}; }

glm::vec3 bgraToLinear(uint32_t c) {
    auto channel = [&](int shift) { return float((c >> shift) & 0xFF) / 255.0f; };
    return {channel(16), channel(8), channel(0)};
}

constexpr size_t kMliqHeaderSize = 0x1E;
constexpr float kLiquidUnit = 1600.0f / 3.0f / 128.0f;  // 4,1667 yards, comme les carrés du terrain

// Type de liquide (LiquidType.db2) -> rendu. Types de base : 1 eau, 2 océan, 3 magma, 4 slime, puis leurs
// variantes par groupes de 4 jusqu'à 20 (WMO, lentes...). Au-delà : types récents, traités comme de l'eau.
LiquidKind liquidKindOf(uint32_t id) {
    if (id >= 1 && id < 21) return LiquidKind((id - 1) & 3);
    return LiquidKind::Water;
}

// Ajoute le liquide d'un groupe (MLIQ) : grille de hauteurs posée sur un coin, carrés de 4,17 yards,
// un octet de drapeaux par carré (4 bits bas à 0xF : pas de liquide ; sinon type, voir plus bas).
void appendLiquid(std::span<const uint8_t> mliq, uint32_t groupLiquid, WmoModel& model) {
    const int32_t xVerts = readAt<int32_t>(mliq, 0x00), yVerts = readAt<int32_t>(mliq, 0x04);
    const int32_t xTiles = readAt<int32_t>(mliq, 0x08), yTiles = readAt<int32_t>(mliq, 0x0C);
    const glm::vec3 corner = readVec3(mliq, 0x10);
    if (xVerts < 2 || yVerts < 2 || xTiles < 1 || yTiles < 1 || xTiles >= xVerts || yTiles >= yVerts) return;
    const size_t vertexOffset = kMliqHeaderSize;
    const size_t tileOffset = vertexOffset + size_t(xVerts) * size_t(yVerts) * 8;
    if (tileOffset + size_t(xTiles) * size_t(yTiles) > mliq.size()) return;

    // Type : identifiant LiquidType du groupe quand MOHD le dit (drapeau 0x4) ; sinon (anciens WMO, ex. Cœur
    // du Magma), les 2 bits bas des drapeaux des carrés : 0 eau, 1 océan, 2 magma, 3 slime.
    uint32_t kind = uint32_t(LiquidKind::Water);
    if ((model.flags & 0x4) && groupLiquid != 0) {
        kind = uint32_t(liquidKindOf(groupLiquid));
    } else {
        for (int32_t t = 0; t < xTiles * yTiles; ++t) {
            const uint8_t f = readAt<uint8_t>(mliq, tileOffset + size_t(t));
            if ((f & 0x0F) == 0x0F) continue;
            kind = f & 0x03u;
            break;
        }
    }

    WaterMesh& w = model.liquid;
    const uint32_t base = uint32_t(w.vertices.size());
    for (int32_t j = 0; j < yVerts; ++j)
        for (int32_t i = 0; i < xVerts; ++i) {
            const float h = readAt<float>(mliq, vertexOffset + (size_t(j) * size_t(xVerts) + size_t(i)) * 8 + 4);
            const glm::vec3 raw(corner.x + float(i) * kLiquidUnit, corner.y + float(j) * kLiquidUnit, h);
            w.vertices.push_back({reorder(raw), 2.0f, kind});
        }
    bool any = false;
    for (int32_t j = 0; j < yTiles; ++j)
        for (int32_t i = 0; i < xTiles; ++i) {
            if ((readAt<uint8_t>(mliq, tileOffset + size_t(j) * size_t(xTiles) + size_t(i)) & 0x0F) == 0x0F) continue;
            const uint32_t a = base + uint32_t(j) * uint32_t(xVerts) + uint32_t(i);
            const uint32_t b = a + 1, c = a + uint32_t(xVerts), d = c + 1;
            const uint32_t quad[6] = {a, b, c, b, d, c};
            w.indices.insert(w.indices.end(), std::begin(quad), std::end(quad));
            any = true;
        }
    if (any) ++model.liquidGroups;
}

// Une fois tous les groupes lus : profondeur de chaque sommet (rayon vers le fond, dans les collisions
// du bâtiment), et maillage de collision du liquide pour la nage.
void finishLiquid(WmoModel& model) {
    WaterMesh& w = model.liquid;
    if (w.indices.empty()) {
        w.vertices.clear();
        return;
    }
    w.minHeight = std::numeric_limits<float>::max();
    w.maxHeight = std::numeric_limits<float>::lowest();
    for (auto& v : w.vertices) {
        float t = 30.0f;
        glm::vec3 n;
        v.depth = model.collision.raycast(v.position + glm::vec3(0.0f, -0.05f, 0.0f), glm::vec3(0, -1, 0), t, n)
                      ? t + 0.05f : 30.0f;
        w.minHeight = std::min(w.minHeight, v.position.y);
        w.maxHeight = std::max(w.maxHeight, v.position.y);
    }
    model.liquidCollision.vertices.reserve(w.vertices.size());
    for (const auto& v : w.vertices) model.liquidCollision.vertices.push_back(v.position);
    model.liquidCollision.indices = w.indices;
    for (size_t i = 0; i + 2 < w.indices.size(); i += 3) model.liquidCollision.tags.push_back(uint8_t(w.vertices[w.indices[i]].kind));
    model.liquidCollision.build();
}

// Ajoute un groupe (fichier _NNN.wmo) au modèle, triangles rangés par matériau.
void appendGroup(std::span<const uint8_t> bytes, std::vector<std::vector<uint32_t>>& indicesByMaterial,
                 WmoModel& model) {
    ChunkReader top(bytes);
    Chunk chunk;
    std::span<const uint8_t> mogp;
    while (top.next(chunk))
        if (chunk.id == fourcc("MOGP")) mogp = chunk.data;
    if (mogp.size() < kMogpHeaderSize) return;

    const uint32_t flags = readAt<uint32_t>(mogp, 8);
    if (flags & kGroupAntiportal) return;
    std::span<const uint8_t> movt, monr, motv, mocv, movi, moba, mopy, mpy2, mobr, mliq, modr;
    ChunkReader sub(mogp.subspan(kMogpHeaderSize));
    while (sub.next(chunk)) {
        auto keepFirst = [&](std::span<const uint8_t>& slot) {
            if (slot.empty()) slot = chunk.data;
        };
        switch (chunk.id) {
        case fourcc("MOVT"): keepFirst(movt); break;
        case fourcc("MONR"): keepFirst(monr); break;
        case fourcc("MOTV"): keepFirst(motv); break;
        case fourcc("MOCV"): keepFirst(mocv); break;
        case fourcc("MOVI"): keepFirst(movi); break;
        case fourcc("MOBA"): keepFirst(moba); break;
        case fourcc("MOPY"): keepFirst(mopy); break;
        case fourcc("MPY2"): keepFirst(mpy2); break;
        case fourcc("MOBR"): keepFirst(mobr); break;
        case fourcc("MLIQ"): keepFirst(mliq); break;
        case fourcc("MODR"): keepFirst(modr); break;
        default: break;
        }
    }
    // Doodads des groupes intérieurs (hors « exterior lit ») : éclairés par le bâtiment.
    if ((flags & kGroupInterior) && !(flags & (kGroupExterior | kGroupExteriorLit))) {
        for (size_t o = 0; o + 2 <= modr.size(); o += 2) {
            const uint16_t d = readAt<uint16_t>(modr, o);
            if (d < model.doodads.size()) model.doodads[d].interior = true;
        }
    }
    const size_t vertexCount = movt.size() / 12;
    if (vertexCount == 0) return;

    // Collisions : les triangles de l'arbre BSP de collision (MOBR), comme le client ; à défaut, ceux
    // que les drapeaux par triangle (MOPY : 2 octets, ou MPY2 : 4 octets) déclarent solides
    // (F_COLLISION, ou face affichée hors détail), y compris les triangles invisibles.
    {
        constexpr uint8_t kDetail = 0x04, kCollision = 0x08, kRender = 0x20;
        CollisionMesh& col = model.collision;
        const uint32_t colBase = uint32_t(col.vertices.size());
        for (size_t i = 0; i < vertexCount; ++i) col.vertices.push_back(reorder(readVec3(movt, i * 12)));
        const size_t triangleCount = movi.size() / 6;
        std::vector<uint8_t> solid(triangleCount, 0);
        if (mobr.size() >= 2) {
            for (size_t o = 0; o + 2 <= mobr.size(); o += 2) {
                const uint16_t t = readAt<uint16_t>(mobr, o);
                if (t < triangleCount) solid[t] = 1;
            }
        } else {
            const size_t stride = mpy2.empty() ? 2 : 4;
            const std::span<const uint8_t> flags = mpy2.empty() ? mopy : mpy2;
            for (size_t t = 0; t < std::min(triangleCount, flags.size() / stride); ++t) {
                const uint8_t f = readAt<uint8_t>(flags, t * stride);
                solid[t] = ((f & kCollision) || ((f & kRender) && !(f & kDetail))) ? 1 : 0;
            }
        }
        for (size_t t = 0; t < triangleCount; ++t) {
            if (!solid[t]) continue;
            for (int k = 0; k < 3; ++k) {
                const uint32_t local = readAt<uint16_t>(movi, (t * 3 + size_t(k)) * 2);
                col.indices.push_back(colBase + (local < vertexCount ? local : 0));
            }
        }
    }
    if (mliq.size() >= kMliqHeaderSize) appendLiquid(mliq, readAt<uint32_t>(mogp, 0x34), model);

    if (moba.empty()) return;

    const bool interior = (flags & kGroupInterior) && !(flags & (kGroupExterior | kGroupExteriorLit));
    const bool hasColors = (flags & kGroupHasColors) && mocv.size() >= vertexCount * 4;
    // Retouche des couleurs de sommets par le client (CMapObjGroup::FixColorVertexAlpha) : l'ambiance du
    // bâtiment est retirée, l'alpha renforce la couleur, puis le tout est divisé par deux ; le shader
    // reprend ensuite couleur x 2 + ambiance. Les sommets des lots transparents (avant la fin du
    // dernier d'entre eux) ont un calcul à part.
    std::vector<uint32_t> colors;
    if (hasColors) {
        colors.resize(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i) colors[i] = readAt<uint32_t>(mocv, i * 4);
        constexpr uint32_t kLightenInteriors = 0x8, kSkipBaseColor = 0x2;
        const bool exteriorLit = (flags & (kGroupExterior | kGroupExteriorLit)) != 0;
        const uint32_t alphaOut = exteriorLit ? 0xFF000000u : 0u;
        size_t secondFixup = 0;
        const uint16_t transBatches = readAt<uint16_t>(mogp, 0x28);
        if (transBatches > 0 && size_t(transBatches) * 24 <= moba.size())
            secondFixup = std::min<size_t>(size_t(readAt<uint16_t>(moba, (transBatches - 1) * 24 + 20)) + 1, vertexCount);
        if (model.flags & kLightenInteriors) {
            // Couleurs gardées telles quelles par le client ; divisées par deux ici pour que le « x 2 » du
            // shader les rende à leur niveau (sans cela, les sols des boutiques de Hurlevent sont brûlés).
            for (size_t i = 0; i < vertexCount; ++i) {
                const uint32_t c = colors[i];
                colors[i] = ((c >> 1) & 0x7F7F7Fu) | (i < secondFixup ? (c & 0xFF000000u) : alphaOut);
            }
        } else {
            const uint32_t amb = (model.flags & kSkipBaseColor) ? 0u : model.ambientRaw;
            for (size_t i = 0; i < vertexCount; ++i) {
                const uint32_t c = colors[i];
                const float a = float(c >> 24);
                uint32_t out = 0;
                for (int k = 0; k < 3; ++k) {  // b, g, r
                    const int value = int((c >> (8 * k)) & 0xFF), ambient = int((amb >> (8 * k)) & 0xFF);
                    float v;
                    if (i < secondFixup) {
                        const float d = float(uint8_t(value - ambient));  // octets, comme le client
                        v = std::max(0.0f, std::floor((d - a / 255.0f * d) / 2.0f));
                    } else {
                        v = std::clamp((float(value) * a / 64.0f + float(value) - float(ambient)) / 2.0f, 0.0f, 255.0f);
                    }
                    out |= uint32_t(v) << (8 * k);
                }
                colors[i] = out | (i < secondFixup ? (c & 0xFF000000u) : alphaOut);
            }
        }
    }
    const uint32_t base = uint32_t(model.vertices.size());
    for (size_t i = 0; i < vertexCount; ++i) {
        WmoVertex v{};
        v.position = reorder(readVec3(movt, i * 12));
        v.normal = reorder(readVec3(monr, i * 12));
        v.uv = {readAt<float>(motv, i * 8), readAt<float>(motv, i * 8 + 4)};
        v.color = hasColors ? colors[i] : 0xFF7F7F7Fu;
        v.flags = (interior ? kWmoVertexInterior : 0) | (hasColors ? kWmoVertexHasColor : 0);
        model.vertices.push_back(v);
    }

    const size_t indexCount = movi.size() / 2;
    constexpr uint32_t kNoMaterial = ~0u;
    std::vector<uint32_t> vertexMaterial(vertexCount, kNoMaterial);
    std::unordered_map<uint64_t, uint32_t> duplicates;
    for (size_t o = 0; o + 24 <= moba.size(); o += 24) {
        const uint8_t batchFlags = readAt<uint8_t>(moba, o + 22);
        const uint32_t material = (batchFlags & 0x2) ? readAt<uint16_t>(moba, o + 10) : readAt<uint8_t>(moba, o + 23);
        const uint32_t start = readAt<uint32_t>(moba, o + 12);
        const uint32_t count = readAt<uint16_t>(moba, o + 16);
        if (material >= indicesByMaterial.size() || start + count > indexCount) continue;
        // Le matériau est porté par les sommets (un seul appel de dessin par bâtiment) : un sommet
        // partagé avec un autre matériau est dupliqué.
        const WmoMaterial& mat = model.materials[material];
        const uint32_t materialBits = (material << kWmoVertexMaterialShift) |
                                      ((mat.flags & 0x1) ? kWmoVertexUnlit : 0) |
                                      (mat.blendMode != 0 ? kWmoVertexAlphaTest : 0);
        auto& out = indicesByMaterial[material];
        for (uint32_t i = start; i < start + count; ++i) {
            const uint32_t local = readAt<uint16_t>(movi, size_t(i) * 2);
            uint32_t index = base + (local < vertexCount ? local : 0);
            uint32_t& assigned = vertexMaterial[index - base];
            if (assigned == kNoMaterial) {
                assigned = materialBits;
                model.vertices[index].flags |= materialBits;
            } else if (assigned != materialBits) {
                auto [it, inserted] = duplicates.try_emplace((uint64_t(index) << 32) | materialBits, 0);
                if (inserted) {
                    WmoVertex copy = model.vertices[index];
                    copy.flags = (copy.flags & 0xFFu & ~(kWmoVertexUnlit | kWmoVertexAlphaTest)) | materialBits;
                    it->second = uint32_t(model.vertices.size());
                    model.vertices.push_back(copy);
                }
                index = it->second;
            }
            out.push_back(index);
        }
    }
    ++model.groupsLoaded;
}

} // namespace

std::vector<WmoPlacement> parseModf(std::span<const uint8_t> modf) {
    std::vector<WmoPlacement> result;
    for (size_t o = 0; o + 64 <= modf.size(); o += 64) {
        const uint16_t flags = readAt<uint16_t>(modf, o + 56);
        WmoPlacement p;
        p.fileDataId = readAt<uint32_t>(modf, o);
        p.uniqueId = readAt<uint32_t>(modf, o + 4);
        p.position = readVec3(modf, o + 8);
        p.rotation = readVec3(modf, o + 20);
        p.doodadSet = readAt<uint16_t>(modf, o + 58);
        if (flags & kModfHasScale) p.scale = float(readAt<uint16_t>(modf, o + 62)) / 1024.0f;
        result.push_back(p);
    }
    return result;
}

std::vector<WmoPlacement> parseObj0Wmos(std::span<const uint8_t> obj0) {
    std::vector<WmoPlacement> result;
    ChunkReader reader(obj0);
    Chunk chunk;
    while (reader.next(chunk)) {
        if (chunk.id != fourcc("MODF")) continue;
        for (size_t o = 0; o + 64 <= chunk.data.size(); o += 64) {
            if (!(readAt<uint16_t>(chunk.data, o + 56) & kModfUseFileDataId)) continue;  // nom introuvable sans listfile
            auto one = parseModf(chunk.data.subspan(o, 64));
            result.insert(result.end(), one.begin(), one.end());
        }
    }
    return result;
}

glm::mat4 wmoPlacementMatrix(const WmoPlacement& p) {
    if (p.global) {
        // Placé au centre de la carte : position du jeu = (-x, -y, z) locaux. Vérifié sur les
        // entrées connues du Cœur du Magma, des Cavernes des lamentations et de Rochenoire.
        glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::vec3(kMapHalfSize, 0.0f, kMapHalfSize));
        return glm::rotate(m, glm::radians(-90.0f), glm::vec3(0, 1, 0));
    }
    return placementMatrix(p.position, p.rotation, p.scale);
}

glm::mat4 placementMatrix(const glm::vec3& position, const glm::vec3& rotation, float scale) {
    glm::mat4 m = glm::translate(glm::mat4(1.0f), position);
    m = glm::rotate(m, glm::radians(rotation.y - 90.0f), glm::vec3(0, 1, 0));
    m = glm::rotate(m, glm::radians(-rotation.x), glm::vec3(0, 0, 1));
    m = glm::rotate(m, glm::radians(rotation.z), glm::vec3(1, 0, 0));
    return glm::scale(m, glm::vec3(scale));
}

glm::mat4 wmoDoodadMatrix(const glm::mat4& wmoMatrix, const WmoDoodad& d) {
    // Le doodad est placé dans le repère brut du WMO ; nos sommets (WMO et M2) sont réordonnés
    // par F : (x, y, z) -> (x, z, -y). Matrice = WMO * F * T * R * S * F^-1.
    const glm::mat4 f(glm::vec4(1, 0, 0, 0), glm::vec4(0, 0, -1, 0), glm::vec4(0, 1, 0, 0), glm::vec4(0, 0, 0, 1));
    const glm::mat4 fInverse = glm::transpose(f);
    const glm::quat q(d.rotation.w, d.rotation.x, d.rotation.y, d.rotation.z);
    glm::mat4 local = glm::translate(glm::mat4(1.0f), d.position) * glm::mat4_cast(q);
    local = glm::scale(local, glm::vec3(d.scale));
    return wmoMatrix * f * local * fInverse;
}

std::optional<WmoModel> loadWmo(uint32_t rootFileDataId, const FileReader& read) {
    auto root = read(rootFileDataId);
    if (!root) return std::nullopt;

    WmoModel model;
    std::vector<uint32_t> groupIds, doodadIds;
    ChunkReader reader(*root);
    Chunk chunk;
    while (reader.next(chunk)) {
        switch (chunk.id) {
        case fourcc("MOHD"):
            model.groupCount = readAt<uint32_t>(chunk.data, 4);
            model.flags = readAt<uint16_t>(chunk.data, 0x3C);
            model.ambientRaw = readAt<uint32_t>(chunk.data, 28);
            model.ambient = bgraToLinear(model.ambientRaw);
            break;
        case fourcc("MOMT"):
            for (size_t o = 0; o + 64 <= chunk.data.size(); o += 64) {
                WmoMaterial m;
                m.flags = readAt<uint32_t>(chunk.data, o);
                m.shader = readAt<uint32_t>(chunk.data, o + 4);
                m.blendMode = readAt<uint32_t>(chunk.data, o + 8);
                m.texture1 = readAt<uint32_t>(chunk.data, o + 12);
                m.texture2 = readAt<uint32_t>(chunk.data, o + 24);
                model.materials.push_back(m);
            }
            break;
        case fourcc("MODS"):
            for (size_t o = 0; o + 32 <= chunk.data.size(); o += 32)
                model.doodadSets.push_back({readAt<uint32_t>(chunk.data, o + 20), readAt<uint32_t>(chunk.data, o + 24)});
            break;
        case fourcc("MODI"):
            for (size_t o = 0; o + 4 <= chunk.data.size(); o += 4) doodadIds.push_back(readAt<uint32_t>(chunk.data, o));
            break;
        case fourcc("MODD"):
            for (size_t o = 0; o + 40 <= chunk.data.size(); o += 40) {
                WmoDoodad d;
                d.fileDataId = readAt<uint32_t>(chunk.data, o) & 0xFFFFFF;  // index dans MODI, résolu plus bas
                d.position = readVec3(chunk.data, o + 4);
                d.rotation = {readAt<float>(chunk.data, o + 16), readAt<float>(chunk.data, o + 20),
                              readAt<float>(chunk.data, o + 24), readAt<float>(chunk.data, o + 28)};
                d.scale = readAt<float>(chunk.data, o + 32);
                d.color = readAt<uint32_t>(chunk.data, o + 36);
                model.doodads.push_back(d);
            }
            break;
        case fourcc("MNLD"):  // lumières des clients récents (184 octets)
            for (size_t o = 0; o + 184 <= chunk.data.size(); o += 184) {
                WmoLight l;
                const uint32_t c = readAt<uint32_t>(chunk.data, o + 16);
                const float intensity = readAt<float>(chunk.data, o + 52);
                l.color = glm::vec3(float((c >> 16) & 0xFF), float((c >> 8) & 0xFF), float(c & 0xFF)) / 255.0f * intensity;
                l.position = reorder(readVec3(chunk.data, o + 20));
                l.attenStart = readAt<float>(chunk.data, o + 44);
                l.attenEnd = readAt<float>(chunk.data, o + 48);
                l.doodadSet = readAt<int32_t>(chunk.data, o + 12);
                if (l.attenEnd > 0.0f && intensity > 0.0f && std::isfinite(intensity)) model.lights.push_back(l);
            }
            break;
        case fourcc("MOLT"):  // anciennes lumières (48 octets)
            for (size_t o = 0; o + 48 <= chunk.data.size(); o += 48) {
                WmoLight l;
                const uint32_t c = readAt<uint32_t>(chunk.data, o + 4);
                const float intensity = readAt<float>(chunk.data, o + 20);
                l.color = glm::vec3(float((c >> 16) & 0xFF), float((c >> 8) & 0xFF), float(c & 0xFF)) / 255.0f * intensity;
                l.position = reorder(readVec3(chunk.data, o + 8));
                l.attenStart = readAt<float>(chunk.data, o + 40);
                l.attenEnd = readAt<float>(chunk.data, o + 44);
                if (readAt<uint8_t>(chunk.data, o) == 0 && l.attenEnd > 0.0f && intensity > 0.0f && std::isfinite(intensity))
                    model.lights.push_back(l);  // ponctuelles seulement
            }
            break;
        case fourcc("GFID"):
            for (size_t o = 0; o + 4 <= chunk.data.size(); o += 4) groupIds.push_back(readAt<uint32_t>(chunk.data, o));
            break;
        default:
            break;
        }
    }
    // Sans MODI, les doodads sont désignés par nom (MODN) : introuvables sans listfile.
    for (auto& d : model.doodads) d.fileDataId = d.fileDataId < doodadIds.size() ? doodadIds[d.fileDataId] : 0;

    // GFID peut lister plusieurs niveaux de détail à la suite : seul le premier nous intéresse.
    if (groupIds.size() > model.groupCount) groupIds.resize(model.groupCount);

    std::vector<std::vector<uint32_t>> indicesByMaterial(model.materials.size());
    for (uint32_t id : groupIds) {
        if (id == 0) continue;
        if (auto group = read(id)) appendGroup(*group, indicesByMaterial, model);
    }

    for (uint32_t m = 0; m < indicesByMaterial.size(); ++m) {
        auto& list = indicesByMaterial[m];
        if (list.empty()) continue;
        model.batches.push_back({uint32_t(model.indices.size()), uint32_t(list.size()), m});
        model.indices.insert(model.indices.end(), list.begin(), list.end());
    }

    model.collision.build();
    finishLiquid(model);

    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (const auto& v : model.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    if (!model.vertices.empty()) {
        model.boundsMin = lo;
        model.boundsMax = hi;
    }
    return model;
}

} // namespace wow
