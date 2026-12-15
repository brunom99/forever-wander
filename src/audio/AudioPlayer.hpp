#pragma once
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

#include "world/ZoneSounds.hpp"

struct SDL_AudioStream;

namespace wow {

class AudioDecoder;
class CascStorage;

// Son placé dans le monde (repère du viewer) : volume du SoundKit, plein volume jusqu'à minDistance,
// inaudible au-delà de maxDistance.
struct SpatialSound {
    glm::vec3 position{0.0f};
    float volume = 1.0f;
    float minDistance = 5.0f, maxDistance = 25.0f;
};

// Musique et ambiance sonore des zones, comme le jeu : un morceau de la zone tiré au hasard, puis un
// silence (durée de ZoneMusic) avant le suivant ; une boucle d'ambiance (jour ou nuit). Les changements
// de zone se font en fondu. S'y ajoutent les sons placés (doodads, émetteurs du monde) : boucles et sons
// ponctuels, atténués avec la distance et placés à gauche ou à droite. Lecture sur un thread dédié
// (décodage Ogg Vorbis / MP3 en continu), les flux étant mixés par SDL.
class AudioPlayer {
public:
    explicit AudioPlayer(const CascStorage& storage);
    ~AudioPlayer();
    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool ok() const { return device_ != 0; }
    // Zone courante (appelé à chaque frame ; seuls les changements ont un effet).
    void setZone(const ZoneSounds& sounds, bool night);
    // Volumes de 0 à 1 ; enabled = false coupe tout (en fondu).
    void setVolumes(bool enabled, float master, float music, float ambience, float effects);

    // Auditeur (caméra) : position et direction de sa droite.
    void setListener(const glm::vec3& position, const glm::vec3& right);
    struct Loop {
        uint64_t key = 0;  // stable d'une frame à l'autre
        uint32_t file = 0;
        SpatialSound sound;
    };
    // Boucles placées à jouer (les plus proches) : les nouvelles apparaissent en fondu, celles qui ne
    // sont plus demandées s'éteignent en fondu.
    void setLoops(std::vector<Loop> loops);
    // Son ponctuel placé (ignoré si trop de sons ponctuels jouent déjà).
    void playOneShot(uint32_t file, const SpatialSound& sound);

    struct Status {
        uint32_t musicFile = 0;     // morceau en cours (0 : silence)
        float silenceLeft = 0.0f;   // s avant le prochain morceau
        uint32_t ambienceFile = 0;
        int loops = 0, oneShots = 0;  // sons placés en cours
        int failedFiles = 0;        // illisibles ou dans un format inconnu
    };
    Status status() const;

    static constexpr size_t kMaxLoops = 16;
    static constexpr size_t kMaxOneShots = 16;

private:
    struct Voice;
    struct Desired {
        ZoneSounds sounds;
        bool night = false;
        bool enabled = true;
        float master = 1.0f, music = 0.6f, ambience = 0.8f, effects = 1.0f;
        glm::vec3 listener{0.0f}, right{1.0f, 0.0f, 0.0f};
    };

    void run();
    std::unique_ptr<Voice> startVoice(uint32_t fileDataId, bool loop, float volume, const SpatialSound* spatial);
    void feed(Voice& voice, const Desired& d);
    // Avance les fondus ; retourne false quand la voix est éteinte et terminée.
    bool fade(Voice& voice, float dt);
    void applyGain(Voice& voice, const Desired& d);
    std::shared_ptr<const std::vector<uint8_t>> fileBytes(uint32_t fileDataId);

    const CascStorage& storage_;
    uint32_t device_ = 0;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    Desired desired_;
    std::vector<Loop> desiredLoops_;
    bool loopsChanged_ = false;
    std::vector<std::pair<uint32_t, SpatialSound>> pendingOneShots_;
    Status status_;
    bool stop_ = false;
    std::thread thread_;

    // État du thread audio.
    std::unique_ptr<Voice> music_;
    std::vector<std::unique_ptr<Voice>> fadingOut_;
    std::unique_ptr<Voice> ambience_;
    std::unordered_map<uint64_t, std::unique_ptr<Voice>> loops_;
    std::vector<std::unique_ptr<Voice>> oneShots_;
    std::unordered_map<uint32_t, std::shared_ptr<const std::vector<uint8_t>>> fileCache_;  // sons ponctuels
    uint32_t playingMusicSet_ = 0, playingAmbienceKey_ = 0;
    uint32_t lastMusicFile_ = 0;
    double silenceUntil_ = 0.0;  // s (horloge du thread)
    std::mt19937 random_{std::random_device{}()};
};

} // namespace wow
