#pragma once
#include <cstdint>
#include <random>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

#include "audio/AudioPlayer.hpp"
#include "render/M2Renderer.hpp"
#include "world/ZoneSounds.hpp"

namespace wow {

// Sons placés autour de la caméra : émetteurs du monde (SoundEmitters.db2) et sons des doodads
// ($DSL en boucle, $DSO / $SND aux instants de leur animation). Décide à chaque frame quelles boucles
// jouent (les plus fortes) et quand partent les sons ponctuels (instants de l'animation, sinon intervalle
// au hasard de SoundKitAdvanced), selon la portée et les heures de chaque SoundKit.
class SoundScene {
public:
    SoundScene(const ZoneSoundTable& table, AudioPlayer& audio) : table_(table), audio_(audio) {}

    // Carte courante : ses émetteurs du monde, convertis dans le repère du viewer.
    void setMap(uint32_t mapId);
    // timeSeconds : horloge du viewer (celle des animations) ; hours : heure du jour (0 à 24).
    void update(const glm::vec3& listener, const glm::vec3& right, float timeSeconds, float hours,
                const std::vector<M2Renderer::DoodadSound>& doodads);
    // Plus rien (son coupé) : les boucles s'éteignent.
    void clear();

    // Rayon de recherche des doodads sonores (au-delà, leurs SoundKit sont inaudibles).
    static constexpr float kRadius = 120.0f;

    int audibleSources() const { return audible_; }

private:
    struct Emitter {
        uint64_t key;
        glm::vec3 position;
        uint32_t soundKit;
    };
    struct State {
        double nextPlay = -1.0;   // son à intervalle : prochain départ (s)
        uint32_t lastTime = 0;    // son aux instants de l'animation : temps de la frame précédente
        bool primed = false;
        uint64_t seen = 0;        // dernière mise à jour qui l'a vu
    };
    // Une source (émetteur ou événement de doodad) ; times / period : instants de l'animation.
    void visit(uint64_t key, const glm::vec3& position, uint32_t soundKit, bool loopTag,
               const std::vector<uint32_t>* times, uint32_t period, uint32_t eventTime, float gain);

    const ZoneSoundTable& table_;
    AudioPlayer& audio_;
    std::vector<Emitter> emitters_;
    std::unordered_map<uint64_t, State> states_;
    std::vector<std::pair<float, AudioPlayer::Loop>> loops_;  // (gain estimé, boucle) de la frame
    std::vector<uint64_t> loopKeys_;                          // boucles demandées à la frame précédente
    glm::vec3 listener_{0.0f};
    double now_ = 0.0;
    uint32_t msOfDay_ = 0;
    uint64_t updates_ = 0;
    int audible_ = 0;
    std::mt19937 random_{std::random_device{}()};
};

} // namespace wow
