#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

namespace wow {

class CascStorage;

// Éclairage d'un instant et d'un lieu (couleurs linéaires).
struct LightingState {
    glm::vec3 direct{1.0f, 0.96f, 0.88f};   // lumière du soleil (ou de la lune)
    glm::vec3 ambient{0.25f, 0.28f, 0.34f};
    // Dégradé du ciel, du zénith à l'horizon.
    glm::vec3 skyTop{0.25f, 0.45f, 0.75f}, skyMiddle{0.35f, 0.55f, 0.80f}, skyBand1{0.45f, 0.62f, 0.85f},
        skyBand2{0.50f, 0.66f, 0.85f}, skySmog{0.55f, 0.68f, 0.85f}, skyFog{0.55f, 0.68f, 0.85f};
    glm::vec3 sun{1.0f, 0.95f, 0.85f};
    glm::vec3 oceanClose{0.10f, 0.30f, 0.38f}, oceanFar{0.02f, 0.10f, 0.20f};
    glm::vec3 riverClose{0.12f, 0.30f, 0.30f}, riverFar{0.04f, 0.14f, 0.16f};
    float fogEnd = 1e9f;    // yards
    float fogScaler = 0.4f; // début du brouillard = fogEnd * fogScaler
    // Nuages : face au soleil, lumière propre, ombre (couches 1 et 2), couverture (0 à 1).
    glm::vec3 cloudSun{1.0f, 0.95f, 0.85f}, cloudEmissive{0.0f}, cloudAmbient1{0.35f, 0.42f, 0.55f},
        cloudAmbient2{0.35f, 0.42f, 0.55f};
    float cloudDensity = 0.5f;
    // Étalonnage des couleurs (LightData ColorGradingFileDataID : table 32x32x32 en BLP) : poids des
    // tables mélangées ; le reste (1 - somme) est l'identité. Vide : pas d'étalonnage.
    struct Grading {
        uint32_t fileDataId = 0;
        float weight = 0.0f;
    };
    std::array<Grading, 4> grading{};

    LightingState lerp(const LightingState& to, float t) const;
};

// Tables Light / LightData du client : zones d'éclairage de chaque carte et leurs couleurs selon
// l'heure. Une zone en (0, 0, 0) éclaire toute la carte ; les autres, sphériques, la remplacent
// progressivement entre leurs rayons intérieur et extérieur.
class Lighting {
public:
    // nullptr si les tables sont illisibles (le viewer garde alors un éclairage fixe).
    static std::unique_ptr<Lighting> load(const CascStorage& storage);

    // wowPosition : coordonnées du jeu ; hours : 0 à 24.
    LightingState sample(uint32_t mapId, const glm::vec3& wowPosition, float hours) const;
    bool hasMap(uint32_t mapId) const;

private:
    struct Zone {
        glm::vec3 position;
        float falloffStart, falloffEnd;
        uint32_t params;  // LightParams du temps clair
        bool global;
    };
    struct Keyframe {
        int time;  // demi-minutes (0 à 2880)
        LightingState state;
    };

    LightingState sampleParams(uint32_t params, float hours) const;

    std::unordered_map<uint32_t, std::vector<Zone>> zonesByMap_;
    std::unordered_map<uint32_t, std::vector<Keyframe>> keyframesByParams_;
};

// Direction vers le soleil (repère du viewer) à une heure donnée ; sous l'horizon la nuit.
glm::vec3 sunDirection(float hours);

// Direction de la lumière directionnelle du jeu (vers la lumière, repère du viewer). Ce n'est pas le
// soleil visible : le client l'éclaire toujours du nord-ouest, à 37° de hauteur à midi et à minuit,
// 20° à 6 h et 18 h (tables du client, reprises de WebWowViewerCpp).
glm::vec3 lightDirection(float hours);

} // namespace wow
