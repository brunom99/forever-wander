#include "world/CreatureMovement.hpp"

#include <algorithm>
#include <cmath>

#include "formats/Wdt.hpp"

namespace wow {
namespace {

glm::vec3 viewerFromWow(const glm::vec3& w) { return {kMapHalfSize - w.y, w.z, kMapHalfSize - w.x}; }

constexpr float kPi = 3.14159265f;
constexpr float kTurnRate = 7.0f;      // rad/s : demi-tour en moins d'une demi-seconde
constexpr float kStepUp = 1.5f;        // yards : sol cherché depuis cette hauteur au-dessus des pieds
constexpr float kWanderWaitMin = 3.0f;  // s : pause entre deux déplacements d'errance
constexpr float kWanderWaitMax = 12.0f;
constexpr float kNoOrientation = 100.0f;  // chemin : point sans orientation imposée

float wrapAngle(float a) {
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

} // namespace

CreatureMotion::CreatureMotion(const CreatureSpawn& spawn, std::span<const CreatureWaypoint> path, float speed)
    : home_(viewerFromWow(spawn.position)),
      position_(home_),
      yaw_(yawFromOrientation(spawn.orientation)),
      targetYaw_(yaw_),
      speed_(speed),
      wander_(spawn.movement == 1 ? spawn.wander : 0.0f),
      path_(spawn.movement == 2 ? path : std::span<const CreatureWaypoint>{}),
      random_(spawn.guid * 0x9E3779B1u + 0x6A09E667u) {
    // Départs étalés : les créatures ne partent pas toutes en même temps.
    wait_ = random01() * (path_.empty() ? kWanderWaitMax : 2.0f);
}

float CreatureMotion::random01() {
    random_ ^= random_ << 13;
    random_ ^= random_ >> 17;
    random_ ^= random_ << 5;
    return float(random_ & 0xFFFFFF) / float(0x1000000);
}

void CreatureMotion::chooseNext(const GroundQuery& ground) {
    turnAtArrival_ = false;
    if (!path_.empty()) {
        const CreatureWaypoint& p = path_[nextPoint_ % path_.size()];
        nextPoint_ = (nextPoint_ + 1) % uint32_t(path_.size());
        target_ = viewerFromWow(p.position);
        if (std::abs(p.orientation - kNoOrientation) > 0.01f) {
            turnAtArrival_ = true;
            arrivalYaw_ = yawFromOrientation(p.orientation);
        }
        walking_ = true;
        return;
    }
    // Errance : quelques essais de point au sol, pas trop haut ni trop bas par rapport au spawn.
    for (int attempt = 0; attempt < 4; ++attempt) {
        const float angle = random01() * 2.0f * kPi, r = wander_ * std::sqrt(random01());
        const float x = home_.x + std::cos(angle) * r, z = home_.z + std::sin(angle) * r;
        const auto y = ground(x, z, home_.y + wander_ * 0.5f + kStepUp);
        if (!y || std::abs(*y - home_.y) > std::max(2.0f, wander_ * 0.5f)) continue;
        target_ = {x, *y, z};
        walking_ = true;
        return;
    }
    wait_ = kWanderWaitMin;  // rien de praticable : on réessaiera plus tard
}

bool CreatureMotion::update(float dt, const GroundQuery& ground) {
    if (wander_ <= 0.0f && path_.empty()) return false;
    if (!walking_) {
        if (turnAtArrival_) targetYaw_ = arrivalYaw_;
        wait_ -= dt;
        if (wait_ <= 0.0f) chooseNext(ground);
    }
    if (walking_) {
        glm::vec3 to = target_ - position_;
        to.y = 0.0f;
        const float distance = std::sqrt(to.x * to.x + to.z * to.z);
        const float step = speed_ * dt;
        if (distance <= step || distance < 0.05f) {
            position_.x = target_.x;
            position_.z = target_.z;
            walking_ = false;
            if (!path_.empty()) {
                const CreatureWaypoint& reached = path_[(nextPoint_ + path_.size() - 1) % path_.size()];
                wait_ = float(reached.waitMs) / 1000.0f;
            } else {
                wait_ = kWanderWaitMin + random01() * (kWanderWaitMax - kWanderWaitMin);
            }
        } else {
            position_.x += to.x / distance * step;
            position_.z += to.z / distance * step;
            targetYaw_ = std::atan2(-to.z, to.x);
        }
        // Sol sous les pieds ; sans sol connu (tuile voisine pas chargée), hauteur du point visé.
        const float from = std::max(position_.y, target_.y) + kStepUp;
        if (const auto y = ground(position_.x, position_.z, from)) position_.y = *y;
        else if (!walking_) position_.y = target_.y;
    }
    // Rotation vers la direction voulue, au plus court.
    const float delta = wrapAngle(targetYaw_ - yaw_);
    const float turn = kTurnRate * dt;
    yaw_ = std::abs(delta) <= turn ? targetYaw_ : wrapAngle(yaw_ + (delta > 0.0f ? turn : -turn));
    return walking_;
}

} // namespace wow
