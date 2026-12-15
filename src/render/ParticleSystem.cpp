#include "render/ParticleSystem.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include <glm/common.hpp>

namespace wow {
namespace {

constexpr size_t kMaxPerEmitter = 1024;
constexpr size_t kMaxParticles = 32768;  // au-delà, plus aucune émission
constexpr float kForgetAfter = 3.0f;     // secondes sans être proche : système oublié
constexpr float kPrewarmStep = 1.0f / 20.0f;
constexpr float kMaxPrewarm = 3.0f;

glm::vec3 reorder(const glm::vec3& v) { return {v.x, v.z, -v.y}; }

// Table du scintillement (128 valeurs dans [0, 1), comme RandTable du client).
const std::array<float, 128>& twinkleTable() {
    static const std::array<float, 128> table = [] {
        std::array<float, 128> t{};
        uint32_t x = 0x2545F491u;
        for (float& v : t) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            v = float(x >> 8) * (1.0f / 16777216.0f);
        }
        return t;
    }();
    return table;
}

uint32_t packColor(const glm::vec3& rgb, float a) {
    auto byte = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return byte(rgb.r) | (byte(rgb.g) << 8) | (byte(rgb.b) << 16) | (byte(a) << 24);
}

} // namespace

float ParticleSystems::random(System& system) {
    uint32_t x = system.random;  // xorshift32
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    system.random = x;
    return float(x >> 8) * (1.0f / 16777216.0f);
}

void ParticleSystems::simulate(System& s, const Source& src, float dt, bool emit) {
    const M2Animation& anim = *src.animation;
    const glm::mat3 axes(src.matrix);  // rotation et échelle de l'instance
    auto sample = [&](const auto& track, auto fallback) {
        return anim.sample(track, src.sequenceMs, src.absoluteMs, fallback);
    };
    auto signedRandom = [&] { return random(s) * 2.0f - 1.0f; };

    for (size_t e = 0; e < s.emitters.size(); ++e) {
        const M2Emitter& em = (*src.emitters)[e];
        EmitterState& st = s.emitters[e];

        // Mouvement : gravité (vecteur du modèle), traînée, vent au début de la vie.
        const glm::vec3 gravity = axes * sample(em.gravity, glm::vec3(0.0f));
        const float drag = std::clamp(1.0f - em.drag * dt, 0.0f, 1.0f);
        const glm::vec3 wind = axes * em.wind;
        for (size_t i = 0; i < st.particles.size();) {
            Particle& p = st.particles[i];
            p.age += dt;
            if (p.age >= p.life) {
                p = st.particles.back();
                st.particles.pop_back();
                continue;
            }
            if (em.multiTexture != 0)
                for (int k = 0; k < 2; ++k) p.texPos[k] = glm::fract(p.texPos[k] + p.texVel[k] * dt);
            p.velocity = (p.velocity + gravity * dt) * drag;
            p.position += p.velocity * dt;
            if (p.age < em.windTime) p.position += wind * dt;
            ++i;
        }

        if (!emit) continue;
        if (!em.enabled.empty() && sample(em.enabled, uint8_t(1)) == 0) continue;
        const float rate = sample(em.rate, 0.0f) + signedRandom() * em.rateVary;
        st.pending = std::min(st.pending + std::max(rate, 0.0f) * dt, 64.0f);
        if (st.pending < 1.0f) continue;

        // Repère de l'émetteur : instance, puis os qui le porte.
        glm::mat4 frame = src.matrix;
        if (src.bones && em.bone < src.boneCount) frame = frame * src.bones[em.bone];
        const glm::mat3 frameAxes(frame);
        const float length = sample(em.areaLength, 0.0f), width = sample(em.areaWidth, 0.0f);
        const float vertical = sample(em.verticalRange, 0.0f), horizontal = sample(em.horizontalRange, 0.0f);
        const float speed = sample(em.speed, 0.0f), speedVariation = sample(em.speedVariation, 0.0f);
        const float lifespan = sample(em.lifespan, 1.0f), zSource = sample(em.zSource, 0.0f);
        const uint32_t cells = uint32_t(em.rows) * em.cols;

        while (st.pending >= 1.0f && st.particles.size() < kMaxPerEmitter) {
            st.pending -= 1.0f;
            // Direction (repère du jeu, z en haut) : écart à la verticale dans le cône, azimut.
            const float polar = signedRandom() * vertical, azimuth = signedRandom() * horizontal;
            glm::vec3 dir(std::sin(polar) * std::cos(azimuth), std::sin(polar) * std::sin(azimuth), std::cos(polar));
            glm::vec3 offset;
            if (em.type == 2) {  // sphère : rayon entre longueur et largeur, vers l'extérieur
                offset = dir * (length + (width - length) * random(s));
                if (em.flags & kEmitterEmitAlongUp) dir = glm::vec3(0.0f, 0.0f, 1.0f);
            } else {             // plan (et spline, os : traités comme un plan)
                offset = glm::vec3(signedRandom() * 0.5f * length, signedRandom() * 0.5f * width, 0.0f);
            }
            // Source en dessous de l'émetteur : la vitesse s'en éloigne.
            if (zSource > 0.001f) dir = glm::normalize(offset + glm::vec3(0.0f, 0.0f, zSource));

            Particle p;
            p.position = glm::vec3(frame * glm::vec4(em.position + reorder(offset), 1.0f));
            p.velocity = frameAxes * reorder(dir) * (speed * (1.0f + signedRandom() * speedVariation));
            p.life = std::max(lifespan + signedRandom() * em.lifespanVary, 0.05f);
            const float vary = signedRandom() * em.scaleVary.x;
            p.sizeScale = (em.flags & kEmitterScaleVaryXY)
                              ? glm::vec2(1.0f + vary, 1.0f + signedRandom() * em.scaleVary.y)
                              : glm::vec2(1.0f + vary);
            p.spin = em.baseSpin + signedRandom() * em.baseSpinVary;
            p.spinRate = em.spin + signedRandom() * em.spinVary;
            p.seed = uint16_t(random(s) * 65536.0f);
            for (int k = 0; k < 2; ++k) {
                p.texPos[k] = glm::vec2(random(s), random(s));
                p.texVel[k] = em.texSpeed[k] + em.texSpeedVary[k] * signedRandom();
            }
            p.cell = cells > 1 ? uint16_t(std::min<uint32_t>(uint32_t(random(s) * float(cells)), cells - 1)) : 0;
            // Né au cours du pas : réparti dans le temps (pas de paquets au préchauffage).
            p.age = random(s) * dt;
            p.position += p.velocity * p.age;
            if (p.age < p.life) st.particles.push_back(p);
        }
    }
}

void ParticleSystems::update(std::vector<Source>& sources, float dt, ParticleSprite* out, size_t capacity,
                             std::vector<Batch>& batches) {
    ++tick_;
    const uint64_t now = tick_;
    clock_ += dt;
    batches.clear();
    const bool emit = particleCount_ < kMaxParticles;
    particleCount_ = 0;
    size_t written = 0;

    // Du plus lointain au plus proche : les sprites transparents se superposent à peu près bien.
    std::sort(sources.begin(), sources.end(), [](const Source& a, const Source& b) { return a.distance > b.distance; });
    for (const Source& src : sources) {
        const size_t emitterCount = src.emitters->size();
        auto [it, inserted] = systems_.try_emplace(src.key);
        System& s = it->second;
        s.lastSeen = now;
        s.lastSeenTime = clock_;
        if (s.emitters.size() != emitterCount) s.emitters.assign(emitterCount, {});
        if (inserted) {
            // Préchauffage : comme si l'objet émettait depuis un moment.
            s.random = uint32_t(src.key * 0x9E3779B97F4A7C15ull >> 32) | 1u;
            float longest = 0.0f;
            for (const auto& em : *src.emitters)
                longest = std::max(longest, src.animation->sample(em.lifespan, src.sequenceMs, src.absoluteMs, 1.0f) +
                                                em.lifespanVary);
            for (float t = 0.0f; t < std::min(longest, kMaxPrewarm); t += kPrewarmStep)
                simulate(s, src, kPrewarmStep, emit);
        }
        simulate(s, src, dt, emit);

        // Sprites.
        const float instanceScale = glm::length(glm::vec3(src.matrix[0]));
        for (size_t e = 0; e < emitterCount; ++e) {
            const M2Emitter& em = (*src.emitters)[e];
            const auto& particles = s.emitters[e].particles;
            particleCount_ += particles.size();
            if (particles.empty() || written >= capacity) continue;
            if (batches.empty() || batches.back().blend != em.blend)
                batches.push_back({em.blend, uint32_t(written), 0});
            const uint32_t cells = uint32_t(em.rows) * em.cols;
            const uint32_t flags = (em.texture << 16) | ((em.flags & kEmitterHorizontal) ? kSpriteHorizontal : 0u) |
                                   ((em.flags & kEmitterLit) ? kSpriteLit : 0u) |
                                   (uint32_t(em.multiTexture & 3) << kSpriteMultiShift);
            const uint32_t slots23 = (em.texture2 & 0xFFFFu) | (em.texture3 << 16);
            const auto& table = twinkleTable();
            const float twinkleVary = em.twinkleMax - em.twinkleMin;
            const bool twinkles = em.twinklePercent < 1.0f || twinkleVary != 0.0f;
            // Échelle (0, 0) : fichiers sans scintillement renseigné, taille normale.
            const bool noTwinkleScale = em.twinkleMin == 0.0f && em.twinkleMax == 0.0f;
            // Tête et / ou traînée, selon les drapeaux (sans l'un ni l'autre : tête, par prudence).
            const bool drawHead = (em.flags & kEmitterHead) || !(em.flags & kEmitterTail);
            const bool drawTail = (em.flags & kEmitterTail) != 0;
            for (const Particle& p : particles) {
                // Scintillement : visible une partie du temps, taille tirée au hasard (comme le client).
                const uint32_t index = twinkles ? (uint32_t(int(p.age * em.twinkleSpeed) + p.seed) & 0x7Fu) : 0u;
                if (em.twinklePercent < table[index]) continue;
                const float twinkleScale = noTwinkleScale ? 1.0f : twinkleVary * table[index] + em.twinkleMin;
                const float t = std::clamp(p.age / p.life, 0.0f, 1.0f);
                const glm::vec2 size = em.scale.sample(t, glm::vec2(1.0f)) * p.sizeScale * (instanceScale * twinkleScale);
                const uint32_t color = packColor(em.color.sample(t, glm::vec3(1.0f)), em.alpha.sample(t, 1.0f));
                const float cutoff = em.alphaCutoff.values.empty() ? 0.0f : em.alphaCutoff.sample(t, 0.0f);
                auto cellUv = [&](const M2LifeTrack<float>& track) {
                    uint32_t cell = p.cell;
                    if (!track.values.empty()) {
                        const uint32_t c = uint32_t(std::max(track.sample(t, 0.0f), 0.0f));
                        cell = (em.flags & kEmitterRandomCell) ? (c + p.cell) % cells : std::min(c, cells - 1);
                    }
                    const float col = float(cell % em.cols), row = float(cell / em.cols);
                    return glm::vec4(col / em.cols, row / em.rows, (col + 1.0f) / em.cols, (row + 1.0f) / em.rows);
                };
                auto emitSprite = [&](const glm::vec3& position, const glm::vec2& spriteSize, uint32_t mode,
                                      const glm::vec3& axis, const glm::vec4& uv) {
                    if (written >= capacity) return;
                    ParticleSprite& sprite = out[written++];
                    sprite.position = position;
                    sprite.rotation = p.spin + p.spinRate * p.age;
                    sprite.size = spriteSize;
                    sprite.color = color;
                    sprite.slotFlags = flags | mode;
                    sprite.uv = uv;
                    sprite.slots23 = slots23;
                    sprite.alphaCutoff = cutoff;
                    sprite.mult = glm::vec2(em.colorMult, em.alphaMult);
                    sprite.texPos = glm::vec4(p.texPos[0], p.texPos[1]);
                    sprite.texScale = em.texScale;
                    sprite.axis = axis;
                    ++batches.back().count;
                };
                const float speed = glm::length(p.velocity);
                if (drawHead) {
                    // Tête orientée selon la vitesse (0x4, hors sprites à plat) : axe à l'opposé de la vitesse.
                    const bool aligned = (em.flags & kEmitterVelocityAligned) && !(em.flags & kEmitterHorizontal) &&
                                         speed > 1e-4f;
                    emitSprite(p.position, size, aligned ? kSpriteAligned : 0u, aligned ? -p.velocity : glm::vec3(0.0f),
                               cellUv(em.headCell));
                }
                if (drawTail) {
                    // Traînée : le trajet des `tailLength` dernières secondes (au plus l'âge si 0x400), centrée
                    // sur son milieu ; sans vitesse, un point minuscule comme le client.
                    const float trail = (em.flags & kEmitterTailClampAge) ? std::min(p.age, em.tailLength) : em.tailLength;
                    const glm::vec3 axis = -p.velocity * trail;
                    if (glm::length(axis) > 1e-4f) emitSprite(p.position + axis * 0.5f, size, kSpriteTail, axis, cellUv(em.tailCell));
                    else emitSprite(p.position, size * 0.05f, 0u, glm::vec3(0.0f), cellUv(em.tailCell));
                }
            }
        }
    }

    for (auto it = systems_.begin(); it != systems_.end();) {
        if (it->second.lastSeen != now && clock_ - it->second.lastSeenTime > kForgetAfter) it = systems_.erase(it);
        else ++it;
    }
}

} // namespace wow
