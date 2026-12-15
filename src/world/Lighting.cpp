#include "world/Lighting.hpp"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include "casc/CascStorage.hpp"
#include "formats/Db2.hpp"

namespace wow {
namespace {

constexpr uint32_t kLightDb2 = 1375579;
constexpr uint32_t kLightDataDb2 = 1375580;

// Light : GameCoords[3], GameFalloffStart, GameFalloffEnd, ContinentID, LightParamsID[8].
enum LightField : uint32_t { kCoords = 0, kFalloffStart = 1, kFalloffEnd = 2, kContinent = 3, kParams = 4 };
// LightData (WoWDBDefs, layout 360DA016).
enum LightDataField : uint32_t {
    kParamId = 1, kTime = 2, kDirect = 3, kAmbient = 4, kSkyTop = 5, kSkyMiddle = 6, kSkyBand1 = 7, kSkyBand2 = 8,
    kSkySmog = 9, kSkyFog = 10, kSun = 11, kCloudSun = 12, kCloudEmissive = 13, kCloudAmbient1 = 14,
    kCloudAmbient2 = 15, kOceanClose = 16, kOceanFar = 17, kRiverClose = 18, kRiverFar = 19,
    kFogEnd = 21, kFogScaler = 22, kCloudDensity = 31, kColorGrading = 32,
};

// Couleur 0x00RRGGBB -> linéaire.
glm::vec3 color(uint32_t v) {
    auto c = [&](int shift) { return std::pow(float((v >> shift) & 0xFF) / 255.0f, 2.2f); };
    return {c(16), c(8), c(0)};
}

} // namespace

LightingState LightingState::lerp(const LightingState& to, float t) const {
    LightingState r;
    auto mix = [&](const glm::vec3& a, const glm::vec3& b) { return a + (b - a) * t; };
    r.direct = mix(direct, to.direct);
    r.ambient = mix(ambient, to.ambient);
    r.skyTop = mix(skyTop, to.skyTop);
    r.skyMiddle = mix(skyMiddle, to.skyMiddle);
    r.skyBand1 = mix(skyBand1, to.skyBand1);
    r.skyBand2 = mix(skyBand2, to.skyBand2);
    r.skySmog = mix(skySmog, to.skySmog);
    r.skyFog = mix(skyFog, to.skyFog);
    r.sun = mix(sun, to.sun);
    r.oceanClose = mix(oceanClose, to.oceanClose);
    r.oceanFar = mix(oceanFar, to.oceanFar);
    r.riverClose = mix(riverClose, to.riverClose);
    r.riverFar = mix(riverFar, to.riverFar);
    r.fogEnd = fogEnd + (to.fogEnd - fogEnd) * t;
    r.fogScaler = fogScaler + (to.fogScaler - fogScaler) * t;
    r.cloudSun = mix(cloudSun, to.cloudSun);
    r.cloudEmissive = mix(cloudEmissive, to.cloudEmissive);
    r.cloudAmbient1 = mix(cloudAmbient1, to.cloudAmbient1);
    r.cloudAmbient2 = mix(cloudAmbient2, to.cloudAmbient2);
    r.cloudDensity = cloudDensity + (to.cloudDensity - cloudDensity) * t;
    // Étalonnages : poids des deux côtés pondérés, les 4 plus forts gardés.
    std::array<Grading, 8> all{};
    size_t n = 0;
    auto add = [&](const Grading& g, float w) {
        if (g.fileDataId == 0 || g.weight * w <= 0.0f) return;
        for (size_t i = 0; i < n; ++i)
            if (all[i].fileDataId == g.fileDataId) { all[i].weight += g.weight * w; return; }
        all[n++] = {g.fileDataId, g.weight * w};
    };
    for (const Grading& g : grading) add(g, 1.0f - t);
    for (const Grading& g : to.grading) add(g, t);
    std::sort(all.begin(), all.begin() + n, [](const Grading& a, const Grading& b) { return a.weight > b.weight; });
    for (size_t i = 0; i < r.grading.size(); ++i) r.grading[i] = i < n ? all[i] : Grading{};
    return r;
}

std::unique_ptr<Lighting> Lighting::load(const CascStorage& storage) {
    auto lightBytes = storage.read(kLightDb2);
    auto dataBytes = storage.read(kLightDataDb2);
    if (!lightBytes || !dataBytes) return nullptr;
    auto lights = Db2::parse(std::move(*lightBytes));
    auto data = Db2::parse(std::move(*dataBytes));
    if (!lights || !data) return nullptr;

    auto result = std::make_unique<Lighting>();
    for (const auto& row : lights->rows()) {
        Zone zone;
        zone.position = {lights->getFloat(row, kCoords, 0), lights->getFloat(row, kCoords, 1),
                         lights->getFloat(row, kCoords, 2)};
        zone.falloffStart = lights->getFloat(row, kFalloffStart);
        zone.falloffEnd = lights->getFloat(row, kFalloffEnd);
        zone.params = lights->get(row, kParams, 0) & 0xFFFF;
        zone.global = zone.position == glm::vec3(0.0f);
        if (zone.params != 0) result->zonesByMap_[lights->get(row, kContinent) & 0xFFFF].push_back(zone);
    }
    // Les zones locales les plus larges d'abord : les plus petites, appliquées ensuite, l'emportent.
    for (auto& [map, zones] : result->zonesByMap_)
        std::stable_sort(zones.begin(), zones.end(), [](const Zone& a, const Zone& b) {
            if (a.global != b.global) return a.global;
            return a.falloffEnd > b.falloffEnd;
        });

    for (const auto& row : data->rows()) {
        Keyframe k;
        k.time = int(data->get(row, kTime) & 0xFFFF);
        LightingState& s = k.state;
        s.direct = color(data->get(row, kDirect));
        s.ambient = color(data->get(row, kAmbient));
        s.skyTop = color(data->get(row, kSkyTop));
        s.skyMiddle = color(data->get(row, kSkyMiddle));
        s.skyBand1 = color(data->get(row, kSkyBand1));
        s.skyBand2 = color(data->get(row, kSkyBand2));
        s.skySmog = color(data->get(row, kSkySmog));
        s.skyFog = color(data->get(row, kSkyFog));
        s.sun = color(data->get(row, kSun));
        s.oceanClose = color(data->get(row, kOceanClose));
        s.oceanFar = color(data->get(row, kOceanFar));
        s.riverClose = color(data->get(row, kRiverClose));
        s.riverFar = color(data->get(row, kRiverFar));
        // En pouces dans la table (yards x 36, comme les distances du client classique) ; 0 : non renseigné
        // à cette heure, repris de l'image clé précédente plus bas.
        s.fogEnd = data->getFloat(row, kFogEnd) / 36.0f;
        s.fogScaler = data->getFloat(row, kFogScaler);
        s.cloudSun = color(data->get(row, kCloudSun));
        s.cloudEmissive = color(data->get(row, kCloudEmissive));
        s.cloudAmbient1 = color(data->get(row, kCloudAmbient1));
        s.cloudAmbient2 = color(data->get(row, kCloudAmbient2));
        s.cloudDensity = std::clamp(data->getFloat(row, kCloudDensity), 0.0f, 1.0f);
        // Étalonnage : 0 = aucun (identité) à cette heure.
        if (const uint32_t grading = data->get(row, kColorGrading)) s.grading[0] = {grading, 1.0f};
        result->keyframesByParams_[data->get(row, kParamId) & 0xFFFF].push_back(k);
    }
    for (auto& [params, frames] : result->keyframesByParams_) {
        std::sort(frames.begin(), frames.end(), [](const Keyframe& a, const Keyframe& b) { return a.time < b.time; });
        // Fin du brouillard absente (0) : celle de l'image clé précédente (cycle de 24 h), au lieu d'une
        // interpolation vers 0.
        for (size_t i = 0, n = frames.size(); i < n; ++i) {
            if (frames[i].state.fogEnd > 0.0f) continue;
            for (size_t k = 1; k < n; ++k) {
                const float previous = frames[(i + n - k) % n].state.fogEnd;
                if (previous > 0.0f) { frames[i].state.fogEnd = previous; break; }
            }
        }
    }
    return result;
}

bool Lighting::hasMap(uint32_t mapId) const { return zonesByMap_.contains(mapId); }

LightingState Lighting::sampleParams(uint32_t params, float hours) const {
    auto it = keyframesByParams_.find(params);
    if (it == keyframesByParams_.end() || it->second.empty()) return {};
    const auto& frames = it->second;
    if (frames.size() == 1) return frames.front().state;

    // Interpolation entre les deux images clés qui encadrent l'heure (cycle de 24 h).
    const float t = std::fmod(hours, 24.0f) * 120.0f;  // demi-minutes
    size_t next = 0;
    while (next < frames.size() && float(frames[next].time) <= t) ++next;
    const Keyframe& a = frames[(next + frames.size() - 1) % frames.size()];
    const Keyframe& b = frames[next % frames.size()];
    float span = float(b.time - a.time);
    float elapsed = t - float(a.time);
    if (span <= 0.0f) span += 2880.0f;
    if (elapsed < 0.0f) elapsed += 2880.0f;
    return a.state.lerp(b.state, std::clamp(elapsed / span, 0.0f, 1.0f));
}

LightingState Lighting::sample(uint32_t mapId, const glm::vec3& position, float hours) const {
    auto it = zonesByMap_.find(mapId);
    if (it == zonesByMap_.end()) return {};
    LightingState result;
    bool haveGlobal = false;
    for (const Zone& zone : it->second) {
        if (zone.global) {
            if (!haveGlobal) result = sampleParams(zone.params, hours);
            haveGlobal = true;
            continue;
        }
        const float d = glm::distance(zone.position, position);
        if (d >= zone.falloffEnd) continue;
        const float w = d <= zone.falloffStart
                            ? 1.0f
                            : 1.0f - (d - zone.falloffStart) / std::max(zone.falloffEnd - zone.falloffStart, 1.0f);
        const LightingState local = sampleParams(zone.params, hours);
        result = haveGlobal ? result.lerp(local, w) : local;
        haveGlobal = true;
    }
    return result;
}

glm::vec3 lightDirection(float hours) {
    // Angle polaire (depuis le zénith) de la direction « depuis la lumière » ; azimut fixe à 225°.
    constexpr float kPhi[4] = {2.2165682f, 1.9198622f, 2.2165682f, 1.9198622f};  // 0 h, 6 h, 12 h, 18 h
    float t = std::fmod(std::fmod(hours, 24.0f) + 24.0f, 24.0f) / 6.0f;
    const int i = std::min(int(t), 3);
    const float phi = kPhi[i] + (kPhi[(i + 1) % 4] - kPhi[i]) * (t - float(i));
    constexpr float kTheta = 3.9269907f;
    // Vers la lumière, repère du jeu (nord, ouest, haut), puis viewer (est = -ouest, haut, sud = -nord).
    const glm::vec3 wow = -glm::vec3(std::sin(phi) * std::cos(kTheta), std::sin(phi) * std::sin(kTheta), std::cos(phi));
    return glm::normalize(glm::vec3(-wow.y, wow.z, -wow.x));
}

glm::vec3 sunDirection(float hours) {
    // Lever à l'est (+X) à 6 h, zénith (un peu au sud, +Z) à midi, coucher à l'ouest à 18 h.
    const float h = (hours - 12.0f) / 12.0f * glm::pi<float>();
    return glm::normalize(glm::vec3(-std::sin(h), std::cos(h) * 0.9f, 0.35f));
}

} // namespace wow
