#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace wow {

class CascStorage;

// Sons d'une zone, de jour ([0]) et de nuit ([1]) : fichiers (FileDataID) parmi lesquels le jeu tire.
struct ZoneSounds {
    uint32_t musicSet = 0;  // ZoneMusic (0 : aucune)
    std::array<std::vector<uint32_t>, 2> music;
    std::array<float, 2> musicVolume{1.0f, 1.0f};
    std::array<uint32_t, 2> silenceMin{0, 0}, silenceMax{0, 0};  // ms entre deux morceaux
    uint32_t ambienceSet = 0;  // SoundAmbience (0 : aucune)
    std::array<std::vector<uint32_t>, 2> ambience;  // boucles
    std::array<float, 2> ambienceVolume{1.0f, 1.0f};
};

// SoundKit : fichiers parmi lesquels le jeu tire, volume et portée.
struct SoundKitInfo {
    std::vector<uint32_t> files;
    float volume = 1.0f;
    float minDistance = 0.0f;     // yards : plein volume en deçà
    float distanceCutoff = 0.0f;  // yards : inaudible au-delà (0 : inconnu)
    uint32_t flags = 0;           // 0x200 : boucle
    uint32_t soundType = 0;       // 25 doodads, 50 ambiance de zone, 52 émetteurs de zone...
    // SoundKitAdvanced : intervalle entre deux lectures d'un son ponctuel et délai initial (ms) ; heures
    // de lecture (ms depuis minuit) : apparition en fondu de [0] à [1], disparition de [2] à [3]
    // (grillons de 18 h à 6 h, par exemple) ; toutes nulles : toute la journée.
    uint32_t intervalMin = 0, intervalMax = 0, delayMin = 0, delayMax = 0;
    std::array<uint32_t, 4> hours{};
    // Volume relatif (0 à 1) à cette heure.
    float hourGain(uint32_t msOfDay) const {
        if (!hours[0] && !hours[1] && !hours[2] && !hours[3]) return 1.0f;
        constexpr uint32_t kDay = 86400000;
        auto rel = [&](uint32_t x) { return float((x % kDay + kDay - hours[0] % kDay) % kDay); };
        const float t = rel(msOfDay), b = rel(hours[1]), c = std::max(b, rel(hours[2])), d = std::max(c, rel(hours[3]));
        if (t < b) return t / b;
        if (t <= c) return 1.0f;
        if (t < d) return 1.0f - (t - c) / (d - c);
        return 0.0f;
    }
};
constexpr uint32_t kSoundKitLooping = 0x200;

// Émetteur de son placé dans le monde (SoundEmitters.db2) : cascades, fontaines, forges, oiseaux...
struct WorldSoundEmitter {
    uint32_t id = 0, mapId = 0, soundKit = 0;
    float position[3]{};  // coordonnées du jeu
};

// Tables du client : AreaTable (zone -> musique et ambiance, héritées de la zone parente),
// ZoneMusic, SoundAmbience, SoundKit, SoundKitEntry (fichiers) et SoundEmitters.
class ZoneSoundTable {
public:
    // nullptr si une table est illisible (le viewer reste alors muet).
    static std::unique_ptr<ZoneSoundTable> load(const CascStorage& storage);

    ZoneSounds lookup(uint32_t areaId) const;
    // Zone principale (sans parent) d'une sous-zone.
    uint32_t parentArea(uint32_t areaId) const;
    // Zone par défaut d'une carte (cartes sans terrain : donjons à WMO unique) ; 0 si aucune.
    uint32_t mapArea(uint32_t mapId) const {
        auto it = mapAreas_.find(mapId);
        return it != mapAreas_.end() ? it->second : 0;
    }

    // nullptr si le SoundKit est inconnu ou sans fichier.
    const SoundKitInfo* kit(uint32_t id) const {
        auto it = kits_.find(id);
        return it != kits_.end() && !it->second.files.empty() ? &it->second : nullptr;
    }
    const std::vector<WorldSoundEmitter>& emitters() const { return emitters_; }

private:
    struct Area {
        uint32_t parent = 0, ambience = 0, music = 0;
    };
    struct Music {
        std::array<uint32_t, 2> silenceMin{}, silenceMax{}, kits{};
    };

    std::unordered_map<uint32_t, Area> areas_;
    std::unordered_map<uint32_t, Music> music_;
    std::unordered_map<uint32_t, std::array<uint32_t, 2>> ambience_;  // kits jour / nuit
    std::unordered_map<uint32_t, SoundKitInfo> kits_;
    std::vector<WorldSoundEmitter> emitters_;
    std::unordered_map<uint32_t, uint32_t> mapAreas_;
};

} // namespace wow
