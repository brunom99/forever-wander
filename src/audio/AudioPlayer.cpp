#include "audio/AudioPlayer.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include <glm/geometric.hpp>

#include "audio/AudioDecoder.hpp"
#include "casc/CascStorage.hpp"

namespace wow {
namespace {

constexpr float kBufferSeconds = 0.4f;         // décodé d'avance dans chaque flux
constexpr float kSpatialBufferSeconds = 0.12f; // sons placés : le panoramique suit vite la caméra
constexpr float kMusicFadeIn = 0.5f;           // s
constexpr float kAmbienceFade = 2.0f;
constexpr float kFadeOut = 2.0f;
constexpr float kLoopFade = 1.0f;              // boucles placées qui apparaissent ou disparaissent
constexpr float kFirstMusicDelay = 1.0f;       // s après l'arrivée dans une zone
constexpr float kRetryDelay = 10.0f;           // après un fichier illisible
constexpr size_t kCachedFileMax = 2u << 20;    // octets : fichiers gardés en mémoire (sons ponctuels)
constexpr int kMaxStartsPerTick = 4;           // ouvertures de voix placées par tour (20 ms)

enum class Kind { Music, Ambience, Effect };

// Atténuation avec la distance : plein volume jusqu'à minDistance, nul à maxDistance.
float distanceGain(const SpatialSound& s, float distance) {
    if (distance <= s.minDistance) return 1.0f;
    if (distance >= s.maxDistance || s.maxDistance <= s.minDistance) return 0.0f;
    const float t = (distance - s.minDistance) / (s.maxDistance - s.minDistance);
    return (1.0f - t) * (1.0f - t);
}

} // namespace

struct AudioPlayer::Voice {
    std::unique_ptr<AudioDecoder> decoder;
    SDL_AudioStream* stream = nullptr;
    uint32_t file = 0;
    bool loop = false;
    bool ended = false;    // décodage terminé (le flux finit de jouer)
    Kind kind = Kind::Effect;
    float volume = 1.0f;   // du SoundKit
    float fadeLevel = 0.0f, fadeTarget = 1.0f, fadeSpeed = 1.0f;  // niveau par seconde
    bool spatial = false;
    SpatialSound sound;    // si spatial
    std::vector<float> buffer, stereo;

    ~Voice() {
        if (stream) SDL_DestroyAudioStream(stream);
    }
};

AudioPlayer::AudioPlayer(const CascStorage& storage) : storage_(storage) {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "Son indisponible : %s\n", SDL_GetError());
        return;
    }
    device_ = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    if (!device_) {
        std::fprintf(stderr, "Aucun périphérique audio : %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }
    thread_ = std::thread([this] { run(); });
}

AudioPlayer::~AudioPlayer() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
    if (device_) {
        SDL_CloseAudioDevice(device_);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
}

void AudioPlayer::setZone(const ZoneSounds& sounds, bool night) {
    std::lock_guard lock(mutex_);
    if (desired_.sounds.musicSet == sounds.musicSet && desired_.sounds.ambienceSet == sounds.ambienceSet &&
        desired_.night == night)
        return;
    desired_.sounds = sounds;
    desired_.night = night;
}

void AudioPlayer::setVolumes(bool enabled, float master, float music, float ambience, float effects) {
    std::lock_guard lock(mutex_);
    desired_.enabled = enabled;
    desired_.master = std::clamp(master, 0.0f, 1.0f);
    desired_.music = std::clamp(music, 0.0f, 1.0f);
    desired_.ambience = std::clamp(ambience, 0.0f, 1.0f);
    desired_.effects = std::clamp(effects, 0.0f, 1.0f);
}

void AudioPlayer::setListener(const glm::vec3& position, const glm::vec3& right) {
    std::lock_guard lock(mutex_);
    desired_.listener = position;
    desired_.right = right;
}

void AudioPlayer::setLoops(std::vector<Loop> loops) {
    std::lock_guard lock(mutex_);
    desiredLoops_ = std::move(loops);
    loopsChanged_ = true;
}

void AudioPlayer::playOneShot(uint32_t file, const SpatialSound& sound) {
    std::lock_guard lock(mutex_);
    if (pendingOneShots_.size() < kMaxOneShots) pendingOneShots_.emplace_back(file, sound);
}

AudioPlayer::Status AudioPlayer::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}

std::shared_ptr<const std::vector<uint8_t>> AudioPlayer::fileBytes(uint32_t fileDataId) {
    if (auto it = fileCache_.find(fileDataId); it != fileCache_.end()) return it->second;
    auto bytes = storage_.read(fileDataId);
    if (!bytes) return nullptr;
    auto shared = std::make_shared<const std::vector<uint8_t>>(std::move(*bytes));
    if (shared->size() <= kCachedFileMax) {
        if (fileCache_.size() >= 256) fileCache_.clear();
        fileCache_[fileDataId] = shared;
    }
    return shared;
}

std::unique_ptr<AudioPlayer::Voice> AudioPlayer::startVoice(uint32_t fileDataId, bool loop, float volume,
                                                            const SpatialSound* spatial) {
    auto bytes = fileBytes(fileDataId);
    if (!bytes) return nullptr;
    auto decoder = AudioDecoder::open(*bytes);
    if (!decoder) return nullptr;
    // Sons placés : toujours en stéréo, le panoramique étant appliqué au décodage.
    const SDL_AudioSpec spec{SDL_AUDIO_F32, spatial ? 2 : decoder->channels(), decoder->rate()};
    SDL_AudioStream* stream = SDL_CreateAudioStream(&spec, &spec);  // sortie : format du périphérique
    if (!stream) return nullptr;
    auto voice = std::make_unique<Voice>();
    voice->stream = stream;
    voice->decoder = std::move(decoder);
    voice->file = fileDataId;
    voice->loop = loop;
    voice->volume = volume;
    if (spatial) {
        voice->spatial = true;
        voice->sound = *spatial;
    }
    SDL_SetAudioStreamGain(stream, 0.0f);
    if (!SDL_BindAudioStream(device_, stream)) return nullptr;
    return voice;
}

void AudioPlayer::feed(Voice& voice, const Desired& d) {
    const int channels = voice.decoder->channels();
    const int outChannels = voice.spatial ? 2 : channels;
    const int frameBytes = outChannels * int(sizeof(float));
    const float seconds = voice.spatial ? kSpatialBufferSeconds : kBufferSeconds;
    const int wanted = int(float(voice.decoder->rate()) * seconds) * frameBytes;
    constexpr size_t kChunk = 1024;
    voice.buffer.resize(kChunk * size_t(channels));

    // Panoramique à puissance constante, adouci (une source à droite reste un peu audible à gauche) et
    // nul quand la source est tout près.
    float left = 1.0f, right = 1.0f;
    if (voice.spatial) {
        const glm::vec3 to = voice.sound.position - d.listener;
        const float distance = glm::length(to);
        float pan = distance > 0.01f ? glm::dot(to / distance, d.right) * 0.8f : 0.0f;
        pan *= std::clamp(distance / std::max(voice.sound.minDistance, 1.0f), 0.0f, 1.0f);
        const float angle = (pan + 1.0f) * 0.25f * 3.14159265f;
        left = std::cos(angle) * 1.41421356f;
        right = std::sin(angle) * 1.41421356f;
        voice.stereo.resize(kChunk * 2);
    }

    int queued = SDL_GetAudioStreamQueued(voice.stream);
    int rewinds = 0;
    while (!voice.ended && queued >= 0 && queued < wanted) {
        const size_t frames = voice.decoder->read(voice.buffer.data(), kChunk);
        if (frames == 0) {
            if (voice.loop && rewinds++ < 2 && voice.decoder->rewind()) continue;
            voice.ended = true;
            SDL_FlushAudioStream(voice.stream);
            break;
        }
        const float* data = voice.buffer.data();
        if (voice.spatial) {
            for (size_t i = 0; i < frames; ++i) {
                float mono = 0.0f;
                for (int c = 0; c < channels; ++c) mono += voice.buffer[i * size_t(channels) + size_t(c)];
                mono /= float(channels);
                voice.stereo[i * 2] = mono * left;
                voice.stereo[i * 2 + 1] = mono * right;
            }
            data = voice.stereo.data();
        }
        SDL_PutAudioStreamData(voice.stream, data, int(frames) * frameBytes);
        queued += int(frames) * frameBytes;
    }
}

bool AudioPlayer::fade(Voice& voice, float dt) {
    if (voice.fadeLevel < voice.fadeTarget) voice.fadeLevel = std::min(voice.fadeTarget, voice.fadeLevel + voice.fadeSpeed * dt);
    else voice.fadeLevel = std::max(voice.fadeTarget, voice.fadeLevel - voice.fadeSpeed * dt);
    const bool silent = voice.fadeLevel <= 0.0f && voice.fadeTarget <= 0.0f;
    const bool drained = voice.ended && SDL_GetAudioStreamQueued(voice.stream) <= 0;
    return !(silent || drained);
}

// Gain : fondu x volume du SoundKit x distance x réglages.
void AudioPlayer::applyGain(Voice& v, const Desired& d) {
    const float on = d.enabled ? d.master : 0.0f;
    const float category = v.kind == Kind::Music ? d.music : v.kind == Kind::Ambience ? d.ambience : d.effects;
    const float distance = v.spatial ? distanceGain(v.sound, glm::length(v.sound.position - d.listener)) : 1.0f;
    SDL_SetAudioStreamGain(v.stream, v.fadeLevel * v.volume * on * category * distance);
}

void AudioPlayer::run() {
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    double last = 0.0;
    int failed = 0;
    std::vector<Loop> loops;
    std::vector<std::pair<uint32_t, SpatialSound>> oneShots;
    const bool log = std::getenv("FOREVERWANDER_SOUNDLOG") != nullptr;  // diagnostic : sons placés joués
    for (;;) {
        Desired d;
        bool loopsChanged = false;
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(20), [&] { return stop_; });
            if (stop_) break;
            d = desired_;
            if (loopsChanged_) {
                loops = std::move(desiredLoops_);
                desiredLoops_.clear();
                loopsChanged_ = false;
                loopsChanged = true;
            }
            oneShots.swap(pendingOneShots_);
            pendingOneShots_.clear();
        }
        const double now = std::chrono::duration<double>(Clock::now() - start).count();
        const float dt = float(std::min(now - last, 0.25));
        last = now;
        const size_t period = d.night ? 1 : 0;

        // Musique : changement de zone -> fondu de sortie, puis un morceau de la nouvelle zone.
        if (d.sounds.musicSet != playingMusicSet_) {
            if (music_) {
                music_->fadeTarget = 0.0f;
                music_->fadeSpeed = 1.0f / kFadeOut;
                fadingOut_.push_back(std::move(music_));
            }
            playingMusicSet_ = d.sounds.musicSet;
            silenceUntil_ = now + kFirstMusicDelay;
        }
        const auto& tracks = d.sounds.music[period];
        if (!music_ && !tracks.empty() && d.enabled && now >= silenceUntil_) {
            // Au hasard, sans rejouer le précédent quand c'est possible.
            uint32_t file = tracks[std::uniform_int_distribution<size_t>(0, tracks.size() - 1)(random_)];
            if (file == lastMusicFile_ && tracks.size() > 1)
                file = tracks[(std::find(tracks.begin(), tracks.end(), file) - tracks.begin() + 1) % tracks.size()];
            music_ = startVoice(file, false, d.sounds.musicVolume[period], nullptr);
            if (music_) {
                music_->kind = Kind::Music;
                music_->fadeSpeed = 1.0f / kMusicFadeIn;
                lastMusicFile_ = file;
                std::printf("Musique : fichier %u\n", file);
            } else {
                std::fprintf(stderr, "Musique illisible : fichier %u\n", file);
                ++failed;
                silenceUntil_ = now + kRetryDelay;
            }
        }
        if (music_) {
            feed(*music_, d);
            if (!fade(*music_, dt)) {  // morceau terminé : silence avant le suivant
                music_.reset();
                const uint32_t lo = d.sounds.silenceMin[period], hi = std::max(lo, d.sounds.silenceMax[period]);
                silenceUntil_ = now + double(std::uniform_int_distribution<uint32_t>(lo, hi)(random_)) / 1000.0;
            }
        }

        // Ambiance : boucle du jour ou de la nuit, en fondu enchaîné.
        const uint32_t ambienceKey = d.sounds.ambienceSet * 2 + uint32_t(period);
        if (ambienceKey != playingAmbienceKey_) {
            if (ambience_) {
                ambience_->fadeTarget = 0.0f;
                ambience_->fadeSpeed = 1.0f / kAmbienceFade;
                fadingOut_.push_back(std::move(ambience_));
            }
            playingAmbienceKey_ = ambienceKey;
            const auto& files = d.sounds.ambience[period];
            if (!files.empty()) {
                const uint32_t file = files[std::uniform_int_distribution<size_t>(0, files.size() - 1)(random_)];
                ambience_ = startVoice(file, true, d.sounds.ambienceVolume[period], nullptr);
                if (ambience_) {
                    ambience_->kind = Kind::Ambience;
                    ambience_->fadeSpeed = 1.0f / kAmbienceFade;
                    std::printf("Ambiance : fichier %u\n", file);
                } else {
                    std::fprintf(stderr, "Ambiance illisible : fichier %u\n", file);
                    ++failed;
                }
            }
        }

        // Boucles placées : celles qui ne sont plus demandées s'éteignent, les nouvelles démarrent.
        if (loopsChanged) {
            for (auto it = loops_.begin(); it != loops_.end();) {
                const bool wanted = std::any_of(loops.begin(), loops.end(), [&](const Loop& l) { return l.key == it->first; });
                if (wanted) {
                    ++it;
                    continue;
                }
                it->second->fadeTarget = 0.0f;
                it->second->fadeSpeed = 1.0f / kLoopFade;
                fadingOut_.push_back(std::move(it->second));
                it = loops_.erase(it);
            }
        }
        int starts = 0;
        for (const Loop& l : loops) {
            auto it = loops_.find(l.key);
            if (it != loops_.end()) {
                it->second->sound = l.sound;
                continue;
            }
            if (loops_.size() >= kMaxLoops || starts >= kMaxStartsPerTick) continue;
            ++starts;
            auto voice = startVoice(l.file, true, l.sound.volume, &l.sound);
            if (!voice) {
                ++failed;
                continue;
            }
            if (log) std::printf("Boucle : fichier %u à %.1f yards\n", l.file, double(glm::length(l.sound.position - d.listener)));
            voice->fadeSpeed = 1.0f / kLoopFade;
            loops_.emplace(l.key, std::move(voice));
        }
        for (auto& [key, voice] : loops_) voice->volume = voice->sound.volume;  // volume suivi (heure du jour)

        // Sons ponctuels placés.
        for (const auto& [file, sound] : oneShots) {
            if (oneShots_.size() >= kMaxOneShots) break;
            auto voice = startVoice(file, false, sound.volume, &sound);
            if (!voice) {
                ++failed;
                continue;
            }
            if (log) std::printf("Son ponctuel : fichier %u à %.1f yards\n", file, double(glm::length(sound.position - d.listener)));
            voice->fadeLevel = 1.0f;  // attaque franche
            oneShots_.push_back(std::move(voice));
        }

        if (ambience_) {
            feed(*ambience_, d);
            fade(*ambience_, dt);
        }
        if (music_) applyGain(*music_, d);
        if (ambience_) applyGain(*ambience_, d);
        for (auto& [key, voice] : loops_) {
            feed(*voice, d);
            fade(*voice, dt);
            applyGain(*voice, d);
        }
        for (auto it = oneShots_.begin(); it != oneShots_.end();) {
            feed(**it, d);
            if (!fade(**it, dt)) {
                it = oneShots_.erase(it);
                continue;
            }
            applyGain(**it, d);
            ++it;
        }
        for (auto it = fadingOut_.begin(); it != fadingOut_.end();) {
            feed(**it, d);
            if (!fade(**it, dt)) {
                it = fadingOut_.erase(it);
                continue;
            }
            applyGain(**it, d);
            ++it;
        }

        std::lock_guard lock(mutex_);
        status_.musicFile = music_ ? music_->file : 0;
        status_.silenceLeft = music_ ? 0.0f : float(std::max(0.0, silenceUntil_ - now));
        status_.ambienceFile = ambience_ ? ambience_->file : 0;
        status_.loops = int(loops_.size());
        status_.oneShots = int(oneShots_.size());
        status_.failedFiles = failed;
    }
    music_.reset();
    ambience_.reset();
    loops_.clear();
    oneShots_.clear();
    fadingOut_.clear();
}

} // namespace wow
