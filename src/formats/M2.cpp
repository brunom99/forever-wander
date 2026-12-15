#include "formats/M2.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

#include "formats/Chunk.hpp"

namespace wow {
namespace {

constexpr uint16_t kMddfUseFileDataId = 0x40;

// Les chunks des M2 sont écrits à l'endroit ("MD21"), contrairement à ceux des ADT/WMO.
constexpr uint32_t tag(const char (&s)[5]) {
    return uint32_t(uint8_t(s[0])) | (uint32_t(uint8_t(s[1])) << 8) | (uint32_t(uint8_t(s[2])) << 16) |
           (uint32_t(uint8_t(s[3])) << 24);
}

struct M2Array {
    uint32_t count, offset;
};
M2Array readArray(std::span<const uint8_t> d, size_t o) { return {readAt<uint32_t>(d, o), readAt<uint32_t>(d, o + 4)}; }
// Le tableau tient-il dans les données (éléments de `stride` octets) ?
bool fits(std::span<const uint8_t> d, const M2Array& a, size_t stride) {
    return size_t(a.offset) + size_t(a.count) * stride <= d.size();
}

glm::vec3 readVec3(std::span<const uint8_t> d, size_t o) {
    return {readAt<float>(d, o), readAt<float>(d, o + 4), readAt<float>(d, o + 8)};
}
glm::vec3 reorder(const glm::vec3& v) { return {v.x, v.z, -v.y}; }

// En-tête MD20 (client >= 7.x, version 272+) : positions des tableaux utilisés.
constexpr size_t kGlobalLoops = 0x14;
constexpr size_t kSequences = 0x1C;
constexpr size_t kBones = 0x2C;
constexpr size_t kEvents = 0x100;
constexpr size_t kAttachments = 0xF0;  // M2Attachment : 40 octets
constexpr size_t kLights = 0x108;
constexpr size_t kLightStride = 156;
constexpr size_t kEventStride = 36;  // identifiant, donnée, os, position, piste d'activation
constexpr size_t kEmitters = 0x128;
constexpr size_t kEmitterStride = 492;  // M2Particle des clients modernes (avec multiTextureParam)
constexpr size_t kVertices = 0x3C;
constexpr size_t kColors = 0x48;
constexpr size_t kTextureWeights = 0x58;
constexpr uint16_t kMaterialNoDepthWrite = 0x10;  // M2Material : n'écrit pas la profondeur
constexpr size_t kTextures = 0x50;
constexpr size_t kTextureTransforms = 0x60;      // M2TextureTransform : 3 pistes (60 octets)
constexpr size_t kTextureTransformCombos = 0x98;  // uint16 : index d'animation de texture (-1 : aucune)
constexpr size_t kMaterials = 0x70;
constexpr size_t kTextureCombos = 0x80;
constexpr size_t kTextureCoordCombos = 0x88;
constexpr size_t kTextureWeightCombos = 0x90;
constexpr size_t kBoundingBox = 0xA0;          // CAaBox (min, max) du modèle
constexpr size_t kCollisionIndices = 0xD8;    // uint16, 3 par triangle
constexpr size_t kCollisionPositions = 0xE0;  // vec3

// Vue .skin.
constexpr size_t kSkinVertices = 4;
constexpr size_t kSkinIndices = 12;
constexpr size_t kSkinSubmeshes = 28;
constexpr size_t kSkinBatches = 36;

// Quaternion compressé (4 x int16) des os.
glm::quat readCompressedQuat(std::span<const uint8_t> d, size_t o) {
    auto c = [&](int k) {
        const int v = readAt<int16_t>(d, o + size_t(k) * 2);
        return float(v < 0 ? v + 32768 : v - 32767) / 32767.0f;
    };
    // Rotation propre (x, y, z) -> (x, z, -y) : la partie vectorielle suit le même réordonnancement.
    return glm::normalize(glm::quat(c(3), c(0), c(2), -c(1)));
}

// Contexte de lecture des pistes : séquence choisie, et si ses clés sont dans le fichier principal
// (sinon dans un .anim, non lu : seules les pistes des séquences globales sont gardées).
struct TrackSource {
    std::span<const uint8_t> d;
    uint32_t sequence = 0;
    bool embedded = false;
};

template <class T, class Read>
M2Track<T> readTrack(const TrackSource& s, size_t o, size_t valueSize, Read readValue) {
    M2Track<T> track;
    const auto d = s.d;
    track.interpolation = readAt<uint16_t>(d, o);
    track.globalSequence = readAt<int16_t>(d, o + 2);
    const bool global = track.globalSequence >= 0;
    if (!global && !s.embedded) return track;
    const uint32_t index = global ? 0 : s.sequence;
    const M2Array times = readArray(d, o + 4), values = readArray(d, o + 12);
    if (index >= times.count || index >= values.count || !fits(d, times, 8) || !fits(d, values, 8)) return track;
    const M2Array t = readArray(d, times.offset + size_t(index) * 8);
    const M2Array v = readArray(d, values.offset + size_t(index) * 8);
    // Courbes (bézier, hermite) : valeur, tangente d'entrée, tangente de sortie.
    const size_t stride = valueSize * (track.interpolation >= 2 ? 3 : 1);
    const uint32_t n = std::min(t.count, v.count);
    if (n == 0 || !fits(d, M2Array{n, t.offset}, 4) || !fits(d, M2Array{n, v.offset}, stride)) return track;
    track.times.reserve(n);
    track.values.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t time = readAt<uint32_t>(d, t.offset + size_t(i) * 4);
        if (!track.times.empty() && time < track.times.back()) break;  // clés désordonnées : tronquées
        track.times.push_back(time);
        track.values.push_back(readValue(size_t(v.offset) + i * stride));
    }
    return track;
}

// Piste sur la vie d'une particule : temps en fixed16 (0 à 32767), puis valeurs.
template <class T, class Read>
M2LifeTrack<T> readLifeTrack(std::span<const uint8_t> d, size_t o, size_t valueSize, Read readValue) {
    M2LifeTrack<T> track;
    const M2Array t = readArray(d, o), v = readArray(d, o + 8);
    const uint32_t n = std::min(t.count, v.count);
    if (n == 0 || n > 64 || !fits(d, M2Array{n, t.offset}, 2) || !fits(d, M2Array{n, v.offset}, valueSize))
        return track;
    for (uint32_t i = 0; i < n; ++i) {
        track.times.push_back(float(readAt<int16_t>(d, t.offset + size_t(i) * 2)) / 32767.0f);
        track.values.push_back(readValue(size_t(v.offset) + i * valueSize));
    }
    return track;
}

} // namespace

void M2Animation::computeBones(uint32_t sequenceMs, uint64_t absoluteMs, glm::mat4* out) const {
    computeBlendedBones(sequenceMs, *this, sequenceMs, 0.0f, absoluteMs, out);
}

void M2Animation::computeBlendedBones(uint32_t sequenceMs, const M2Animation& other, uint32_t otherMs, float weight,
                                      uint64_t absoluteMs, glm::mat4* out) const {
    const size_t n = std::min<size_t>(bones.size(), 256);
    const bool blend = weight > 0.0f && &other != this && other.bones.size() == bones.size();
    uint8_t state[256] = {};  // 0 à faire, 1 en cours, 2 fait
    auto compute = [&](auto& self, size_t i) -> void {
        if (state[i] == 2) return;
        if (state[i] == 1) {  // cycle (fichier corrompu)
            out[i] = glm::mat4(1.0f);
            state[i] = 2;
            return;
        }
        state[i] = 1;
        const M2Bone& bone = bones[i];
        glm::vec3 t = sample(bone.translation, sequenceMs, absoluteMs, glm::vec3(0.0f));
        glm::quat q = sample(bone.rotation, sequenceMs, absoluteMs, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        glm::vec3 s = sample(bone.scale, sequenceMs, absoluteMs, glm::vec3(1.0f));
        if (blend) {
            const M2Bone& b = other.bones[i];
            const glm::quat q2 = other.sample(b.rotation, otherMs, absoluteMs, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
            t = glm::mix(t, other.sample(b.translation, otherMs, absoluteMs, glm::vec3(0.0f)), weight);
            q = glm::slerp(q, glm::dot(q, q2) < 0.0f ? -q2 : q2, weight);  // chemin le plus court
            s = glm::mix(s, other.sample(b.scale, otherMs, absoluteMs, glm::vec3(1.0f)), weight);
        }
        // Pivot -> translation -> rotation -> échelle, autour du pivot.
        glm::mat4 m = glm::mat4_cast(q);
        m[0] *= s.x;
        m[1] *= s.y;
        m[2] *= s.z;
        m[3] = glm::vec4(bone.pivot + t - glm::vec3(m * glm::vec4(bone.pivot, 0.0f)), 1.0f);
        if (bone.parent >= 0 && size_t(bone.parent) < n && size_t(bone.parent) != i) {
            self(self, size_t(bone.parent));
            m = out[bone.parent] * m;
        }
        out[i] = m;
        state[i] = 2;
    };
    for (size_t i = 0; i < n; ++i) compute(compute, i);
}

void M2Animation::computeTextureMatrices(uint32_t sequenceMs, uint64_t absoluteMs, glm::mat4* out) const {
    for (size_t i = 0; i < textureTransforms.size(); ++i) {
        const M2TextureTransform& tt = textureTransforms[i];
        const glm::vec3 t = sample(tt.translation, sequenceMs, absoluteMs, glm::vec3(0.0f));
        const glm::quat q = sample(tt.rotation, sequenceMs, absoluteMs, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
        const glm::vec3 s = sample(tt.scale, sequenceMs, absoluteMs, glm::vec3(1.0f));
        // Translation, puis rotation et échelle autour du centre de la texture (0,5 ; 0,5).
        glm::mat4 rs = glm::mat4_cast(q);
        rs[0] *= s.x;
        rs[1] *= s.y;
        rs[2] *= s.z;
        const glm::vec3 center(0.5f, 0.5f, 0.0f);
        rs[3] = glm::vec4(center - glm::vec3(rs * glm::vec4(center, 0.0f)) + t, 1.0f);
        out[i] = rs;
    }
}

std::vector<DoodadPlacement> parseObj0Doodads(std::span<const uint8_t> obj0) {
    std::vector<DoodadPlacement> result;
    ChunkReader reader(obj0);
    Chunk chunk;
    while (reader.next(chunk)) {
        if (chunk.id != fourcc("MDDF")) continue;
        for (size_t o = 0; o + 36 <= chunk.data.size(); o += 36) {
            const uint16_t flags = readAt<uint16_t>(chunk.data, o + 34);
            if (!(flags & kMddfUseFileDataId)) continue;  // nom introuvable sans listfile
            DoodadPlacement p;
            p.fileDataId = readAt<uint32_t>(chunk.data, o);
            p.uniqueId = readAt<uint32_t>(chunk.data, o + 4);
            p.position = readVec3(chunk.data, o + 8);
            p.rotation = readVec3(chunk.data, o + 20);
            p.scale = float(readAt<uint16_t>(chunk.data, o + 32)) / 1024.0f;
            result.push_back(p);
        }
    }
    return result;
}

std::optional<M2Model> loadM2(uint32_t fileDataId, const FileReader& read, uint16_t animationId,
                              uint16_t variation, const CreatureSkins& skins, const CreatureWingSounds& wings,
                              const CharacterLook* look) {
    auto file = read(fileDataId);
    if (!file) return std::nullopt;

    std::span<const uint8_t> md20, exp2;
    std::vector<uint32_t> skinIds, textureIds;
    ChunkReader reader(*file);
    Chunk chunk;
    while (reader.next(chunk)) {
        if (chunk.id == tag("MD21")) md20 = chunk.data;
        else if (chunk.id == tag("EXP2")) exp2 = chunk.data;
        else if (chunk.id == tag("SFID"))
            for (size_t o = 0; o + 4 <= chunk.data.size(); o += 4) skinIds.push_back(readAt<uint32_t>(chunk.data, o));
        else if (chunk.id == tag("TXID"))
            for (size_t o = 0; o + 4 <= chunk.data.size(); o += 4) textureIds.push_back(readAt<uint32_t>(chunk.data, o));
    }
    if (md20.size() < 0x100 || std::memcmp(md20.data(), "MD20", 4) != 0 || skinIds.empty()) return std::nullopt;
    auto skinFile = read(skinIds[0]);
    if (!skinFile || skinFile->size() < 48 || std::memcmp(skinFile->data(), "SKIN", 4) != 0) return std::nullopt;
    const std::span<const uint8_t> skin(*skinFile);

    M2Model model;
    model.version = readAt<uint32_t>(md20, 4);
    const M2Array vertices = readArray(md20, kVertices);
    const M2Array textures = readArray(md20, kTextures);
    const M2Array materials = readArray(md20, kMaterials);
    const M2Array combos = readArray(md20, kTextureCombos);
    const M2Array skinVertices = readArray(skin, kSkinVertices);
    const M2Array skinIndices = readArray(skin, kSkinIndices);
    const M2Array submeshes = readArray(skin, kSkinSubmeshes);
    const M2Array batches = readArray(skin, kSkinBatches);
    if (!fits(md20, vertices, 48) || !fits(md20, textures, 16) || !fits(md20, materials, 4) ||
        !fits(md20, combos, 2) || !fits(skin, skinVertices, 2) || !fits(skin, skinIndices, 2) ||
        !fits(skin, submeshes, 48) || !fits(skin, batches, 24))
        return std::nullopt;

    // Os : billboards (sprites tournés vers la caméra : halos, flammes, rayons).
    const M2Array bones = readArray(md20, kBones);
    const bool bonesOk = fits(md20, bones, 88);
    auto billboardOf = [&](uint32_t bone, glm::vec3& pivot) -> uint32_t {
        for (int depth = 0; bonesOk && bone < bones.count && depth < 16; ++depth) {
            const size_t o = bones.offset + size_t(bone) * 88;
            const uint32_t flags = readAt<uint32_t>(md20, o + 4);
            if (flags & 0x78) {
                pivot = reorder(readVec3(md20, o + 76));
                return (flags & 0x8) ? kM2VertexBillboard : kM2VertexBillboardCylinder;
            }
            const int16_t parent = readAt<int16_t>(md20, o + 8);
            if (parent < 0) break;
            bone = uint32_t(parent);
        }
        return 0;
    };

    // Séquence jouée : celle demandée (première variante), sinon « Stand » (id 0), sinon la première.
    TrackSource source{md20};
    auto animation = std::make_shared<M2Animation>();
    const M2Array sequences = readArray(md20, kSequences);
    if (sequences.count > 0 && fits(md20, sequences, 64)) {
        uint32_t pick = 0;
        bool found = false;
        const std::pair<uint16_t, int> wanted[] = {{animationId, variation}, {animationId, -1}, {0, -1}};
        for (auto [id, var] : wanted) {
            for (uint32_t i = 0; i < sequences.count && !found; ++i) {
                const size_t so = sequences.offset + size_t(i) * 64;
                if (readAt<uint16_t>(md20, so) == id && (var < 0 || readAt<uint16_t>(md20, so + 2) == var)) {
                    pick = i;
                    found = true;
                }
            }
            if (found) break;
        }
        uint32_t flags = readAt<uint32_t>(md20, sequences.offset + size_t(pick) * 64 + 12);
        // Alias : données d'une autre séquence, en suivant la chaîne (ex. Stand -> 25 -> 193).
        for (int hop = 0; hop < 16 && (flags & 0x40); ++hop) {
            const uint16_t alias = readAt<uint16_t>(md20, sequences.offset + size_t(pick) * 64 + 62);
            if (alias >= sequences.count) break;
            pick = alias;
            flags = readAt<uint32_t>(md20, sequences.offset + size_t(pick) * 64 + 12);
        }
        source.sequence = pick;
        source.embedded = (flags & 0x20) != 0;
        animation->duration = readAt<uint32_t>(md20, sequences.offset + size_t(pick) * 64 + 4);
    }
    const M2Array globalLoops = readArray(md20, kGlobalLoops);
    if (fits(md20, globalLoops, 4))
        for (uint32_t i = 0; i < globalLoops.count; ++i)
            animation->globalSequences.push_back(readAt<uint32_t>(md20, globalLoops.offset + size_t(i) * 4));
    bool hasTracks = false;
    if (bonesOk && bones.count <= 256) {
        auto readPosition = [&](size_t o) { return reorder(readVec3(md20, o)); };
        auto readScale = [&](size_t o) {
            const glm::vec3 s = readVec3(md20, o);
            return glm::vec3(s.x, s.z, s.y);
        };
        auto readRotation = [&](size_t o) { return readCompressedQuat(md20, o); };
        animation->bones.resize(bones.count);
        for (uint32_t b = 0; b < bones.count; ++b) {
            const size_t o = bones.offset + size_t(b) * 88;
            M2Bone& bone = animation->bones[b];
            bone.parent = readAt<int16_t>(md20, o + 8);
            bone.pivot = reorder(readVec3(md20, o + 76));
            bone.translation = readTrack<glm::vec3>(source, o + 16, 12, readPosition);
            bone.rotation = readTrack<glm::quat>(source, o + 36, 8, readRotation);
            bone.scale = readTrack<glm::vec3>(source, o + 56, 12, readScale);
            const bool any = !bone.translation.empty() || !bone.rotation.empty() || !bone.scale.empty();
            hasTracks |= any;
            animation->sequenceTracks |= (!bone.translation.empty() && bone.translation.globalSequence < 0) ||
                                         (!bone.rotation.empty() && bone.rotation.globalSequence < 0) ||
                                         (!bone.scale.empty() && bone.scale.globalSequence < 0);
        }
    }
    // Animations de texture (coordonnées de texture : valeurs sans réordonnancement des axes).
    const M2Array textureTransforms = readArray(md20, kTextureTransforms);
    if (textureTransforms.count > 0 && textureTransforms.count < 255 && fits(md20, textureTransforms, 60)) {
        auto readVec = [&](size_t o) { return readVec3(md20, o); };
        auto readQuat = [&](size_t o) {
            return glm::quat(readAt<float>(md20, o + 12), readAt<float>(md20, o), readAt<float>(md20, o + 4),
                             readAt<float>(md20, o + 8));
        };
        for (uint32_t i = 0; i < textureTransforms.count; ++i) {
            const size_t o = textureTransforms.offset + size_t(i) * 60;
            M2TextureTransform tt;
            tt.translation = readTrack<glm::vec3>(source, o, 12, readVec);
            tt.rotation = readTrack<glm::quat>(source, o + 20, 16, readQuat);
            tt.scale = readTrack<glm::vec3>(source, o + 40, 12, readVec);
            for (const M2Track<glm::vec3>* track : {&tt.translation, &tt.scale})
                animation->sequenceTracks |= !track->empty() && track->globalSequence < 0;
            animation->sequenceTracks |= !tt.rotation.empty() && tt.rotation.globalSequence < 0;
            animation->textureTransforms.push_back(std::move(tt));
        }
    }
    if (animation->duration == 0) animation->sequenceTracks = false;

    // Couleur et transparence fixes d'un batch : première valeur des pistes d'animation.
    const M2Array colors = readArray(md20, kColors);
    const M2Array weights = readArray(md20, kTextureWeights);
    const M2Array weightCombos = readArray(md20, kTextureWeightCombos);
    const M2Array coordCombos = readArray(md20, kTextureCoordCombos);
    auto trackValue = [&](size_t track, size_t valueSize, auto readValue, auto fallback) {
        const M2Array perSequence = readArray(md20, track + 12);
        if (!fits(md20, perSequence, 8)) return fallback;
        for (uint32_t i = 0; i < std::min<uint32_t>(perSequence.count, 4); ++i) {
            const M2Array values = readArray(md20, perSequence.offset + size_t(i) * 8);
            if (values.count > 0 && fits(md20, values, valueSize)) return readValue(size_t(values.offset));
        }
        return fallback;
    };
    auto fixed16 = [&](size_t o) { return float(readAt<int16_t>(md20, o)) / 32767.0f; };
    auto batchColor = [&](size_t bo) {
        glm::vec4 color(1.0f);
        const int16_t colorIndex = readAt<int16_t>(skin, bo + 8);
        if (colorIndex >= 0 && uint32_t(colorIndex) < colors.count && fits(md20, colors, 40)) {
            const size_t co = colors.offset + size_t(colorIndex) * 40;
            const glm::vec3 rgb = trackValue(co, 12, [&](size_t o) { return readVec3(md20, o); }, glm::vec3(1.0f));
            color = glm::vec4(rgb, trackValue(co + 20, 2, fixed16, 1.0f));
        }
        const uint16_t weightCombo = readAt<uint16_t>(skin, bo + 20);
        if (weightCombo < weightCombos.count && fits(md20, weightCombos, 2) && fits(md20, weights, 20)) {
            const uint16_t w = readAt<uint16_t>(md20, weightCombos.offset + size_t(weightCombo) * 2);
            if (w < weights.count) color.a *= trackValue(weights.offset + size_t(w) * 20, 2, fixed16, 1.0f);
        }
        return glm::clamp(color, glm::vec4(0.0f), glm::vec4(1.0f));
    };

    for (uint32_t s = 0; s < submeshes.count; ++s)
        model.geosetIds.push_back(readAt<uint16_t>(skin, submeshes.offset + size_t(s) * 48));
    std::sort(model.geosetIds.begin(), model.geosetIds.end());
    model.geosetIds.erase(std::unique(model.geosetIds.begin(), model.geosetIds.end()), model.geosetIds.end());
    for (uint32_t i = 0; i < textures.count; ++i) model.textureTypes.push_back(readAt<uint32_t>(md20, textures.offset + i * 16u));
    // Personnage : seuls les géosets choisis (identifiant du sous-maillage, premier champ).
    auto shown = [&](uint32_t submesh) {
        if (!look || look->geosets.empty()) return true;
        const uint16_t id = readAt<uint16_t>(skin, submeshes.offset + size_t(submesh) * 48);
        return std::binary_search(look->geosets.begin(), look->geosets.end(), id);
    };
    // Couche de base de chaque sous-maillage : celle de plus bas niveau.
    std::vector<int> layerOf(submeshes.count, -1);
    std::vector<uint32_t> batchOf(submeshes.count, 0);
    model.batchCount = batches.count;
    for (uint32_t b = 0; b < batches.count; ++b) {
        const size_t o = batches.offset + size_t(b) * 24;
        const uint16_t submesh = readAt<uint16_t>(skin, o + 4);
        const int layer = readAt<uint16_t>(skin, o + 12);
        if (submesh >= submeshes.count || !shown(submesh)) continue;
        if (layerOf[submesh] < 0 || layer < layerOf[submesh]) {
            layerOf[submesh] = layer;
            batchOf[submesh] = b;
        }
    }

    std::unordered_map<uint64_t, uint32_t> outputVertex;  // (sommet M2, bits de matériau) -> sommet produit
    auto emit = [&](uint32_t submesh, uint32_t bits, std::vector<uint32_t>& out) {
        const size_t so = submeshes.offset + size_t(submesh) * 48;
        const uint32_t indexStart = readAt<uint16_t>(skin, so + 8) | (uint32_t(readAt<uint16_t>(skin, so + 2)) << 16);
        const uint32_t indexCount = readAt<uint16_t>(skin, so + 10);
        if (size_t(indexStart) + indexCount > skinIndices.count) return;
        for (uint32_t i = indexStart; i < indexStart + indexCount; ++i) {
            const uint16_t local = readAt<uint16_t>(skin, skinIndices.offset + size_t(i) * 2);
            if (local >= skinVertices.count) {
                out.push_back(0);
                continue;
            }
            const uint32_t global = readAt<uint16_t>(skin, skinVertices.offset + size_t(local) * 2);
            if (global >= vertices.count) {
                out.push_back(0);
                continue;
            }
            auto [it, inserted] = outputVertex.try_emplace((uint64_t(global) << 32) | bits, 0);
            if (inserted) {
                const size_t vo = vertices.offset + size_t(global) * 48;
                M2Vertex v{};
                v.position = reorder(readVec3(md20, vo));
                v.normal = reorder(readVec3(md20, vo + 20));
                v.uv = {readAt<float>(md20, vo + 32), readAt<float>(md20, vo + 36)};
                v.flags = bits;
                for (int k = 0; k < 4; ++k) {
                    v.weights[k] = readAt<uint8_t>(md20, vo + 12 + k);
                    v.bones[k] = readAt<uint8_t>(md20, vo + 16 + k);
                }
                // Os principal du sommet (plus fort poids).
                int best = 0;
                for (int k = 1; k < 4; ++k)
                    if (readAt<uint8_t>(md20, vo + 12 + k) > readAt<uint8_t>(md20, vo + 12 + best)) best = k;
                v.pivot = v.position;
                v.flags |= billboardOf(readAt<uint8_t>(md20, vo + 16 + best), v.pivot);
                it->second = uint32_t(model.vertices.size());
                model.vertices.push_back(v);
            }
            out.push_back(it->second);
        }
    };
    // FileDataID d'une texture du modèle (0 : remplaçable, inconnue).
    auto textureFdidOf = [&](uint32_t textureIndex) -> uint32_t {
        if (textureIndex >= textures.count) return 0;
        const uint32_t type = readAt<uint32_t>(md20, textures.offset + textureIndex * 16u);
        if (type >= 11 && type <= 13) return skins[type - 11];  // peau de créature
        if (look && type > 0 && type < CharacterLook::kTextureTypes) return look->textures[type];  // personnage
        return (type == 0 && textureIndex < textureIds.size()) ? textureIds[textureIndex] : 0;
    };
    auto localTexture = [&](uint32_t textureFdid) {
        auto found = std::find(model.textures.begin(), model.textures.end(), textureFdid);
        const uint32_t local = uint32_t(found - model.textures.begin());
        if (found == model.textures.end()) model.textures.push_back(textureFdid);
        return local;
    };
    // Animation de texture d'un batch : bits kM2VertexUvAnimShift (index + 1), 0 si aucune ou immobile.
    const M2Array transformCombos = readArray(md20, kTextureTransformCombos);
    auto uvAnimOf = [&](size_t bo) -> uint32_t {
        const uint16_t combo = readAt<uint16_t>(skin, bo + 22);
        if (combo >= transformCombos.count || !fits(md20, transformCombos, 2)) return 0;
        const int16_t index = readAt<int16_t>(md20, transformCombos.offset + size_t(combo) * 2);
        if (index < 0 || size_t(index) >= animation->textureTransforms.size()) return 0;
        const M2TextureTransform& tt = animation->textureTransforms[size_t(index)];
        if (tt.translation.empty() && tt.rotation.empty() && tt.scale.empty()) return 0;
        return uint32_t(index + 1) << kM2VertexUvAnimShift;
    };
    auto textureOf = [&](size_t bo) {
        const uint16_t comboIndex = readAt<uint16_t>(skin, bo + 16);
        uint32_t textureFdid = 0;
        if (comboIndex < combos.count) textureFdid = textureFdidOf(readAt<uint16_t>(md20, combos.offset + comboIndex * 2u));
        return localTexture(textureFdid);
    };

    // Géométrie opaque : couche de base, opaque ou alpha testée.
    std::vector<uint8_t> effectBatch(batches.count, 0);
    for (uint32_t b = 0; b < batches.count; ++b) {
        const size_t bo = batches.offset + size_t(b) * 24;
        const uint16_t submesh = readAt<uint16_t>(skin, bo + 4);
        if (submesh >= submeshes.count || !shown(submesh)) continue;
        const uint16_t materialIndex = readAt<uint16_t>(skin, bo + 10);
        const uint16_t blend = materialIndex < materials.count
                                   ? readAt<uint16_t>(md20, materials.offset + materialIndex * 4u + 2) : 0;
        const bool base = batchOf[submesh] == b;
        const uint16_t flags = materialIndex < materials.count ? readAt<uint16_t>(md20, materials.offset + materialIndex * 4u) : 0;
        // Couche de base transparente qui n'écrit pas la profondeur (cascades, voiles d'eau) : vraie
        // transparence ; les autres (feuillage) sont traitées en alpha testé ci-dessous.
        if (base && (blend < 2 || (blend == 2 && !(flags & kMaterialNoDepthWrite)))) continue;
        // Effets : couche de base additive / modulée, ou couches supérieures transparentes.
        // Les couches à reflet d'environnement (coordonnées -1) ne sont pas rendues.
        if (blend < 2 || blend > 7) {
            ++model.skippedBatches;
            continue;
        }
        const uint16_t coordCombo = readAt<uint16_t>(skin, bo + 18);
        if (coordCombo < coordCombos.count && fits(md20, coordCombos, 2) &&
            readAt<int16_t>(md20, coordCombos.offset + size_t(coordCombo) * 2) < 0) {
            ++model.skippedBatches;
            continue;
        }
        effectBatch[b] = uint8_t(blend);
    }

    for (uint32_t s = 0; s < submeshes.count; ++s) {
        if (layerOf[s] < 0) continue;
        const size_t bo = batches.offset + size_t(batchOf[s]) * 24;
        const uint16_t materialIndex = readAt<uint16_t>(skin, bo + 10);
        const uint16_t materialFlags = materialIndex < materials.count
                                           ? readAt<uint16_t>(md20, materials.offset + materialIndex * 4u) : 0;
        const uint16_t blend = materialIndex < materials.count
                                   ? readAt<uint16_t>(md20, materials.offset + materialIndex * 4u + 2) : 0;
        // 0 opaque, 1 alpha testé, 2 transparent (traité en alpha testé, sauf sans écriture de profondeur).
        if (blend > 2 || (blend == 2 && (materialFlags & kMaterialNoDepthWrite))) continue;
        // Transparence (couleur x poids de texture) nulle : invisible dans le jeu, comme les volumes
        // d'émission (pavé de fallingembers.m2, Steppes ardentes).
        if (batchColor(bo).a < 0.01f) {
            ++model.skippedBatches;
            continue;
        }
        // Matériau à une face (sans 0x4) : faces arrière masquées comme dans le jeu (sinon les ailes du
        // drake, doublées dos à dos, scintillent en damier).
        const uint32_t bits = (textureOf(bo) << kM2VertexTextureShift) | ((materialFlags & 0x1) ? kM2VertexUnlit : 0) |
                              (blend != 0 ? kM2VertexAlphaTest : 0) | ((materialFlags & 0x4) ? 0 : kM2VertexCullBack) |
                              uvAnimOf(bo);
        emit(s, bits, model.indices);
    }
    model.opaqueIndexCount = uint32_t(model.indices.size());

    // Effets, dans l'ordre des batches (celui du jeu, par priorité).
    for (uint32_t b = 0; b < batches.count; ++b) {
        if (!effectBatch[b]) continue;
        const size_t bo = batches.offset + size_t(b) * 24;
        const glm::vec4 color = batchColor(bo);
        if (color.a < 0.01f) continue;  // invisible au repos (apparaît par animation)
        const uint16_t materialIndex = readAt<uint16_t>(skin, bo + 10);
        const uint16_t materialFlags = readAt<uint16_t>(md20, materials.offset + materialIndex * 4u);
        const uint32_t bits = (textureOf(bo) << kM2VertexTextureShift) | ((materialFlags & 0x1) ? kM2VertexUnlit : 0) |
                              kM2VertexEffect | uvAnimOf(bo);
        M2EffectBatch effect;
        effect.firstIndex = uint32_t(model.indices.size());
        emit(readAt<uint16_t>(skin, bo + 4), bits, model.indices);
        effect.indexCount = uint32_t(model.indices.size()) - effect.firstIndex;
        effect.blend = effectBatch[b];
        effect.color = color;
        if (effect.indexCount > 0) model.effects.push_back(effect);
    }

    // Points d'attache.
    const M2Array attachments = readArray(md20, kAttachments);
    if (attachments.count < 256 && fits(md20, attachments, 40))
        for (uint32_t i = 0; i < attachments.count; ++i) {
            const size_t o = attachments.offset + size_t(i) * 40;
            model.attachments.push_back({readAt<uint32_t>(md20, o), readAt<uint16_t>(md20, o + 4), reorder(readVec3(md20, o + 8))});
        }

    // Émetteurs de particules (les modèles émis comme particules ne sont pas gérés).
    const M2Array emitters = readArray(md20, kEmitters);
    if (emitters.count > 0 && emitters.count <= 64 && fits(md20, emitters, kEmitterStride)) {
        auto readFloat = [&](size_t o) { return readAt<float>(md20, o); };
        auto readByte = [&](size_t o) { return readAt<uint8_t>(md20, o); };
        for (uint32_t e = 0; e < emitters.count; ++e) {
            const size_t o = emitters.offset + size_t(e) * kEmitterStride;
            if (readArray(md20, o + 24).count > 0 || readArray(md20, o + 32).count > 0) continue;
            M2Emitter em;
            em.flags = readAt<uint32_t>(md20, o + 4);
            em.position = reorder(readVec3(md20, o + 8));
            em.bone = readAt<uint16_t>(md20, o + 20);
            const uint16_t rawTexture = readAt<uint16_t>(md20, o + 22);
            // Multi-texture : trois index de 5 bits.
            const bool multi = (em.flags & kEmitterMultiTexture) != 0;
            const uint32_t textureFdid = textureFdidOf(multi ? (rawTexture & 0x1F) : rawTexture);
            if (textureFdid == 0) continue;
            em.texture = localTexture(textureFdid);
            if (multi) {
                const uint32_t t2 = textureFdidOf((rawTexture >> 5) & 0x1F), t3 = textureFdidOf((rawTexture >> 10) & 0x1F);
                if (t2 && t3) {
                    em.multiTexture = (em.flags & 0x40000000) ? 2 : 1;
                    em.texture2 = localTexture(t2);
                    em.texture3 = localTexture(t3);
                    // Échelle : 5 bits de fraction (/32) et 3 de partie entière ; défilement en virgule fixe 6.9.
                    auto scale = [](uint8_t x) { return float(x & 0x1F) / 32.0f + float(x >> 5); };
                    em.texScale = {scale(readAt<uint8_t>(md20, o + 44)), scale(readAt<uint8_t>(md20, o + 45))};
                    auto fp69 = [&](size_t p) {
                        const uint16_t x = readAt<uint16_t>(md20, p);
                        const float v = float(x & 0x1FF) / 512.0f + float((x >> 9) & 0x3F);
                        return (x & 0x8000) ? -v : v;
                    };
                    for (int i = 0; i < 2; ++i) {
                        em.texSpeed[i] = {fp69(o + 476 + size_t(i) * 4), fp69(o + 478 + size_t(i) * 4)};
                        em.texSpeedVary[i] = {fp69(o + 484 + size_t(i) * 4), fp69(o + 486 + size_t(i) * 4)};
                    }
                }
            }
            // EXP2 (même ordre que les émetteurs) : zSource, colorMult, alphaMult, seuil d'alpha.
            if (exp2.size() >= 8) {
                const M2Array records = readArray(exp2, 0);
                if (e < records.count && fits(exp2, records, 28)) {
                    const size_t r = records.offset + size_t(e) * 28;
                    const float colorMult = readAt<float>(exp2, r + 4), alphaMult = readAt<float>(exp2, r + 8);
                    if (std::isfinite(colorMult) && colorMult > 0.0f) em.colorMult = std::min(colorMult, 16.0f);
                    if (std::isfinite(alphaMult) && alphaMult > 0.0f) em.alphaMult = std::min(alphaMult, 16.0f);
                    em.alphaCutoff = readLifeTrack<float>(exp2, r + 12, 2, [&](size_t p) {
                        return float(readAt<int16_t>(exp2, p)) / 32767.0f;
                    });
                }
            }
            em.blend = readAt<uint8_t>(md20, o + 40);
            em.type = readAt<uint8_t>(md20, o + 41);
            em.rows = std::max<uint16_t>(readAt<uint16_t>(md20, o + 48), 1);
            em.cols = std::max<uint16_t>(readAt<uint16_t>(md20, o + 50), 1);
            em.speed = readTrack<float>(source, o + 52, 4, readFloat);
            em.speedVariation = readTrack<float>(source, o + 72, 4, readFloat);
            em.verticalRange = readTrack<float>(source, o + 92, 4, readFloat);
            em.horizontalRange = readTrack<float>(source, o + 112, 4, readFloat);
            if (em.flags & 0x800000) {
                // Gravité en vecteur compressé : direction (x, y sur 8 bits) et norme signée sur 16 bits.
                em.gravity = readTrack<glm::vec3>(source, o + 132, 4, [&](size_t p) {
                    glm::vec3 dir(float(readAt<int8_t>(md20, p)) / 128.0f, float(readAt<int8_t>(md20, p + 1)) / 128.0f, 0.0f);
                    dir.z = std::sqrt(std::max(0.0f, 1.0f - dir.x * dir.x - dir.y * dir.y));
                    float magnitude = float(readAt<int16_t>(md20, p + 2)) * 0.04238648f;
                    if (magnitude < 0.0f) {
                        dir.z = -dir.z;
                        magnitude = -magnitude;
                    }
                    return reorder(dir * magnitude);
                });
            } else {
                // Gravité scalaire : vers le bas du modèle.
                em.gravity = readTrack<glm::vec3>(source, o + 132, 4,
                                                  [&](size_t p) { return glm::vec3(0.0f, -readFloat(p), 0.0f); });
            }
            em.lifespan = readTrack<float>(source, o + 152, 4, readFloat);
            em.lifespanVary = readFloat(o + 172);
            em.rate = readTrack<float>(source, o + 176, 4, readFloat);
            em.rateVary = readFloat(o + 196);
            em.areaLength = readTrack<float>(source, o + 200, 4, readFloat);
            em.areaWidth = readTrack<float>(source, o + 220, 4, readFloat);
            em.zSource = readTrack<float>(source, o + 240, 4, readFloat);
            em.color = readLifeTrack<glm::vec3>(md20, o + 260, 12, [&](size_t p) { return readVec3(md20, p) / 255.0f; });
            em.alpha = readLifeTrack<float>(md20, o + 276, 2, [&](size_t p) { return fixed16(p); });
            em.scale = readLifeTrack<glm::vec2>(md20, o + 292, 8,
                                               [&](size_t p) { return glm::vec2(readFloat(p), readFloat(p + 4)); });
            em.scaleVary = {readFloat(o + 308), readFloat(o + 312)};
            em.headCell = readLifeTrack<float>(md20, o + 316, 2, [&](size_t p) { return float(readAt<uint16_t>(md20, p)); });
            em.tailCell = readLifeTrack<float>(md20, o + 332, 2, [&](size_t p) { return float(readAt<uint16_t>(md20, p)); });
            em.tailLength = readFloat(o + 348);
            auto readName = [&](size_t p) {
                const M2Array name = readArray(md20, p);
                if (name.count == 0 || name.count > 512 || !fits(md20, name, 1)) return std::string();
                std::string s(reinterpret_cast<const char*>(md20.data() + name.offset), name.count);
                while (!s.empty() && s.back() == '\0') s.pop_back();
                return s;
            };
            em.geometryModel = readName(o + 24);
            em.recursionModel = readName(o + 32);
            em.twinkleSpeed = readFloat(o + 352);
            em.twinklePercent = readFloat(o + 356);
            em.twinkleMin = readFloat(o + 360);
            em.twinkleMax = readFloat(o + 364);
            em.drag = readFloat(o + 372);
            em.baseSpin = readFloat(o + 376);
            em.baseSpinVary = readFloat(o + 380);
            em.spin = readFloat(o + 384);
            em.spinVary = readFloat(o + 388);
            em.wind = reorder(readVec3(md20, o + 416));
            em.windTime = readFloat(o + 428);
            em.enabled = readTrack<uint8_t>(source, o + 456, 1, readByte);
            model.emitters.push_back(std::move(em));
        }
    }
    // Lumières (valeur au repos de chaque piste).
    const M2Array lights = readArray(md20, kLights);
    if (lights.count > 0 && lights.count <= 32 && fits(md20, lights, kLightStride)) {
        auto readFloat = [&](size_t p) { return readAt<float>(md20, p); };
        auto readColor = [&](size_t p) { return readVec3(md20, p); };
        for (uint32_t i = 0; i < lights.count; ++i) {
            const size_t o = lights.offset + size_t(i) * kLightStride;
            M2Light light;
            light.type = readAt<uint16_t>(md20, o);
            light.bone = readAt<uint16_t>(md20, o + 2);
            light.position = reorder(readVec3(md20, o + 4));
            auto first = [&](size_t p, size_t size, auto read, auto fallback) {
                auto track = readTrack<decltype(fallback)>(source, p, size, read);
                return track.values.empty() ? fallback : track.values.front();
            };
            const glm::vec3 ambient = first(o + 16, 12, readColor, glm::vec3(0.0f));
            const float ambientIntensity = first(o + 36, 4, readFloat, 0.0f);
            const glm::vec3 diffuse = first(o + 56, 12, readColor, glm::vec3(0.0f));
            const float diffuseIntensity = first(o + 76, 4, readFloat, 0.0f);
            light.attenuationStart = first(o + 96, 4, readFloat, 0.0f);
            light.attenuationEnd = first(o + 116, 4, readFloat, 0.0f);
            light.color = diffuse * diffuseIntensity;
            light.ambient = ambient * ambientIntensity;
            if (bonesOk && light.bone < bones.count)
                light.position += reorder(readVec3(md20, bones.offset + size_t(light.bone) * 88 + 76)) * 0.0f;
            model.lights.push_back(light);
        }
    }

    // Événements sonores ($DSL, $DSO, $SND).
    const M2Array events = readArray(md20, kEvents);
    if (events.count > 0 && events.count <= 256 && fits(md20, events, kEventStride)) {
        for (uint32_t e = 0; e < events.count; ++e) {
            const size_t o = events.offset + size_t(e) * kEventStride;
            if (md20[o] != '$') continue;
            const char tag[3] = {char(md20[o + 1]), char(md20[o + 2]), char(md20[o + 3])};
            const bool sound = (tag[0] == 'D' && tag[1] == 'S' && (tag[2] == 'L' || tag[2] == 'O')) ||
                               (tag[0] == 'S' && tag[1] == 'N' && tag[2] == 'D');
            uint32_t kit = readAt<uint32_t>(md20, o + 4);
            // Ailes ($WNG battement, $WGG vol plané) : son de la créature, pas du modèle.
            if (tag[0] == 'W' && tag[1] == 'N' && tag[2] == 'G') kit = wings[0];
            else if (tag[0] == 'W' && tag[1] == 'G' && tag[2] == 'G') kit = wings[1];
            else if (!sound) continue;
            if (kit == 0) continue;
            M2SoundEvent ev;
            std::memcpy(ev.tag, tag, 3);
            ev.soundKit = kit;
            if (tag[0] == 'W') ev.gain = wings.gain;
            ev.position = reorder(readVec3(md20, o + 12));
            const uint32_t bone = readAt<uint32_t>(md20, o + 8);
            if (bonesOk && bone < bones.count) ev.position += reorder(readVec3(md20, bones.offset + size_t(bone) * 88 + 76));
            // Piste d'activation : instants seuls (M2TrackBase).
            const int16_t global = readAt<int16_t>(md20, o + 26);
            const M2Array times = readArray(md20, o + 28);
            const uint32_t index = global >= 0 ? 0 : source.sequence;
            if ((global >= 0 || source.embedded) && index < times.count && fits(md20, times, 8)) {
                const M2Array t = readArray(md20, times.offset + size_t(index) * 8);
                if (t.count <= 64 && fits(md20, t, 4))
                    for (uint32_t i = 0; i < t.count; ++i) ev.times.push_back(readAt<uint32_t>(md20, t.offset + size_t(i) * 4));
                ev.period = global >= 0 ? (size_t(global) < animation->globalSequences.size()
                                               ? animation->globalSequences[size_t(global)] : 0)
                                        : animation->duration;
            }
            if (ev.period == 0) ev.times.clear();
            if (tag[0] == 'W' && ev.times.empty()) continue;  // ailes : seulement aux instants de l'animation
            model.sounds.push_back(ev);
        }
    }

    bool uvAnimated = false;
    for (const auto& v : model.vertices) uvAnimated |= ((v.flags >> kM2VertexUvAnimShift) & 0xFF) != 0;
    if (!uvAnimated) animation->textureTransforms.clear();
    if (hasTracks) model.animation = std::move(animation);
    else if (!model.emitters.empty() || uvAnimated) {
        animation->bones.clear();  // pistes des émetteurs ou des textures seules
        model.animation = std::move(animation);
    }

    // Géométrie de collision dédiée (souvent un simple volume grossier ; vide pour l'herbe, etc.).
    const M2Array colIndices = readArray(md20, kCollisionIndices);
    const M2Array colPositions = readArray(md20, kCollisionPositions);
    if (fits(md20, colIndices, 2) && fits(md20, colPositions, 12) && colIndices.count >= 3) {
        for (uint32_t i = 0; i < colPositions.count; ++i)
            model.collision.vertices.push_back(reorder(readVec3(md20, colPositions.offset + size_t(i) * 12)));
        for (uint32_t i = 0; i + 2 < colIndices.count; i += 3) {
            uint32_t tri[3];
            for (uint32_t k = 0; k < 3; ++k) tri[k] = readAt<uint16_t>(md20, colIndices.offset + size_t(i + k) * 2);
            if (tri[0] >= colPositions.count || tri[1] >= colPositions.count || tri[2] >= colPositions.count) continue;
            model.collision.indices.insert(model.collision.indices.end(), tri, tri + 3);
        }
        model.collision.build();
    }

    if (model.vertices.empty()) {
        // Sans géométrie visible (émetteurs seuls, ex. braises des Steppes ardentes) : boîte de l'en-tête.
        if (md20.size() >= kBoundingBox + 24) {
            const glm::vec3 a = reorder(readVec3(md20, kBoundingBox)), b = reorder(readVec3(md20, kBoundingBox + 12));
            model.boundsMin = glm::min(a, b);
            model.boundsMax = glm::max(a, b);
            model.radius = glm::length(model.boundsMax - model.boundsMin) * 0.5f;
        }
        return model;
    }
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(std::numeric_limits<float>::lowest());
    for (const auto& v : model.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    model.boundsMin = lo;
    model.boundsMax = hi;
    model.radius = glm::length(hi - lo) * 0.5f;
    return model;
}

} // namespace wow
