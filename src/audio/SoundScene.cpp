#include "audio/SoundScene.hpp"

#include <algorithm>

#include <glm/geometric.hpp>

#include "formats/Wdt.hpp"

namespace wow {
namespace {

constexpr float kDefaultCutoff = 30.0f;          // yards, SoundKit sans portée
constexpr uint32_t kDefaultIntervalMin = 8000;   // ms, son ponctuel sans SoundKitAdvanced
constexpr uint32_t kDefaultIntervalMax = 20000;
constexpr uint64_t kEmitterKeyBit = 1ull << 63;

} // namespace

void SoundScene::setMap(uint32_t mapId) {
    clear();
    emitters_.clear();
    for (const auto& e : table_.emitters()) {
        if (e.mapId != mapId) continue;
        // Coordonnées du jeu (x nord, y ouest, z haut) -> viewer (x est, y haut, z sud).
        const glm::vec3 position(kMapHalfSize - e.position[1], e.position[2], kMapHalfSize - e.position[0]);
        emitters_.push_back({kEmitterKeyBit | e.id, position, e.soundKit});
    }
}

void SoundScene::clear() {
    states_.clear();
    if (!loopKeys_.empty()) audio_.setLoops({});
    loopKeys_.clear();
    audible_ = 0;
}

void SoundScene::visit(uint64_t key, const glm::vec3& position, uint32_t soundKit, bool loopTag,
                       const std::vector<uint32_t>* times, uint32_t period, uint32_t eventTime, float gain) {
    const SoundKitInfo* kit = table_.kit(soundKit);
    if (!kit) return;
    SpatialSound sound;
    sound.position = position;
    sound.maxDistance = kit->distanceCutoff > 0.0f ? kit->distanceCutoff : kDefaultCutoff;
    sound.minDistance = std::min(kit->minDistance > 0.0f ? kit->minDistance : sound.maxDistance * 0.2f,
                                 sound.maxDistance * 0.95f);
    const float distance = glm::length(position - listener_);
    if (distance >= sound.maxDistance) {
        states_.erase(key);
        return;
    }
    sound.volume = kit->volume * gain * kit->hourGain(msOfDay_);
    if (sound.volume <= 0.0f) return;
    ++audible_;
    State& state = states_[key];
    state.seen = updates_;
    auto pick = [&] { return kit->files[std::uniform_int_distribution<size_t>(0, kit->files.size() - 1)(random_)]; };

    if (loopTag || (kit->flags & kSoundKitLooping)) {
        // Boucle : un fichier fixe par source ; classée par gain estimé (les plus fortes jouent).
        const float t = std::clamp((distance - sound.minDistance) / (sound.maxDistance - sound.minDistance), 0.0f, 1.0f);
        const uint32_t file = kit->files[size_t((key * 0x9E3779B97F4A7C15ull) >> 33) % kit->files.size()];
        loops_.push_back({sound.volume * (1.0f - t) * (1.0f - t), {key, file, sound}});
        return;
    }
    if (times && !times->empty() && period) {
        // Instants de l'animation : départ quand la boucle de l'animation passe un instant.
        const uint32_t previous = state.lastTime;
        state.lastTime = eventTime;
        if (!state.primed) {
            state.primed = true;
            return;
        }
        if (previous == eventTime) return;
        const bool wrapped = eventTime < previous;
        for (uint32_t t : *times) {
            const bool crossed = wrapped ? (t > previous || t <= eventTime) : (t > previous && t <= eventTime);
            if (crossed) {
                audio_.playOneShot(pick(), sound);
                break;
            }
        }
        return;
    }
    // Son ponctuel à intervalle (oiseaux, craquements, cloches) : intervalle au hasard de SoundKitAdvanced.
    const uint32_t lo = kit->intervalMax ? kit->intervalMin : kDefaultIntervalMin;
    const uint32_t hi = kit->intervalMax ? kit->intervalMax : kDefaultIntervalMax;
    auto interval = [&](uint32_t a, uint32_t b) {
        return double(std::uniform_int_distribution<uint32_t>(a, std::max(a, b))(random_)) / 1000.0;
    };
    if (state.nextPlay < 0.0) {
        // Arrivée à portée : délai initial, ou un instant au hasard dans l'intervalle.
        state.nextPlay = now_ + (kit->delayMax ? interval(kit->delayMin, kit->delayMax) : interval(0, hi));
        return;
    }
    if (now_ >= state.nextPlay) {
        audio_.playOneShot(pick(), sound);
        state.nextPlay = now_ + interval(lo, hi);
    }
}

void SoundScene::update(const glm::vec3& listener, const glm::vec3& right, float timeSeconds, float hours,
                        const std::vector<M2Renderer::DoodadSound>& doodads) {
    ++updates_;
    listener_ = listener;
    now_ = double(timeSeconds);
    msOfDay_ = uint32_t(std::clamp(hours, 0.0f, 24.0f) * 3600000.0f) % 86400000u;
    audible_ = 0;
    loops_.clear();
    audio_.setListener(listener, right);

    for (const Emitter& e : emitters_) {
        const glm::vec3 d = e.position - listener;
        if (std::abs(d.x) > 1200.0f || std::abs(d.z) > 1200.0f) continue;  // tri grossier (portées < 1000 yards)
        visit(e.key, e.position, e.soundKit, false, nullptr, 0, 0, 1.0f);
    }
    for (const auto& s : doodads) {
        const M2SoundEvent& ev = *s.event;
        const bool loopTag = ev.tag[0] == 'D' && ev.tag[1] == 'S' && ev.tag[2] == 'L';
        visit(s.key, s.position, ev.soundKit, loopTag, &ev.times, ev.period, s.eventTime, ev.gain);
    }
    // Sources sorties de portée depuis un moment : oubliées.
    if (updates_ % 64 == 0)
        std::erase_if(states_, [&](const auto& kv) { return updates_ - kv.second.seen > 64; });

    // Les boucles les plus fortes.
    std::sort(loops_.begin(), loops_.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (loops_.size() > AudioPlayer::kMaxLoops) loops_.resize(AudioPlayer::kMaxLoops);
    std::vector<uint64_t> keys;
    std::vector<AudioPlayer::Loop> request;
    for (const auto& [gain, loop] : loops_) {
        keys.push_back(loop.key);
        request.push_back(loop);
    }
    std::sort(keys.begin(), keys.end());
    // Envoi quand l'ensemble change, sinon une fois toutes les 8 frames (volume selon l'heure).
    if (keys != loopKeys_ || updates_ % 8 == 0) {
        loopKeys_ = std::move(keys);
        audio_.setLoops(std::move(request));
    }
}

} // namespace wow
