#include "app/Character.hpp"

#include <algorithm>
#include <cmath>

#include <glm/geometric.hpp>

#include "world/CollisionWorld.hpp"

namespace wow {
namespace {

constexpr float kFallLimit = -3000.0f;  // tombé dans un trou sans fond : retour au point de départ

} // namespace

void Character::place(const glm::vec3& feet) {
    position = feet;
    spawn = feet;
    velocity = glm::vec3(0.0f);
    grounded = false;
    steep = false;
    swimming = false;
}

void Character::moveHorizontal(const glm::vec3& rawDelta, const CollisionWorld& world) {
    glm::vec3 delta(rawDelta.x, 0.0f, rawDelta.z);
    const float length = glm::length(delta);
    if (length < 1e-6f) return;
    // Pas plus courts que le rayon : on ne traverse pas un mur fin entre deux images.
    const int steps = std::max(1, int(std::ceil(length / (kRadius * 0.5f))));
    const glm::vec3 step = delta / float(steps);

    // Un pas est refusé s'il sort du relief connu ou gravit une pente trop raide (au sol). Un bord
    // raide mais court (chanfrein d'un trottoir, nez de marche) passe si le sol juste derrière, dans la
    // direction du pas, est praticable à moins d'une marche.
    auto allowed = [&](const glm::vec3& d) {
        const glm::vec3 target = position + d;
        if (!world.covers(target.x, target.z)) return false;
        if (!grounded || swimming) return true;
        auto g = world.groundBelow(target.x, target.z, position.y + stepHeight);
        if (!(g && g->height > position.y + 0.05f && g->normal.y < maxSlopeCos)) return true;
        const float dl = std::sqrt(d.x * d.x + d.z * d.z);
        if (dl < 1e-6f) return false;
        const float ux = d.x / dl, uz = d.z / dl;
        for (float ahead : {kRadius * 0.5f, kRadius})
            if (walkableAt(target.x + ux * ahead, target.z + uz * ahead, position.y, world)) return true;
        return false;
    };
    for (int i = 0; i < steps; ++i) {
        glm::vec3 d = step;
        if (!allowed(d)) {
            // On glisse le long de l'obstacle sur l'un des deux axes.
            const glm::vec3 dx(d.x, 0.0f, 0.0f), dz(0.0f, 0.0f, d.z);
            if (std::abs(d.x) > 1e-6f && allowed(dx)) d = dx;
            else if (std::abs(d.z) > 1e-6f && allowed(dz)) d = dz;
            else return;
        }
        position += d;
        const CapsuleContact contact = world.resolveCapsule(position, kRadius, kHeight, stepHeight);
        if (contact.wall) blocked = true;
        if (contact.ceiling && velocity.y > 0.0f) velocity.y = 0.0f;
    }
}

bool Character::walkableAt(float x, float z, float y, const CollisionWorld& world) const {
    auto g = world.groundBelow(x, z, y + stepHeight);
    return g && g->normal.y >= maxSlopeCos && g->height >= y - stepHeight;
}

std::optional<float> Character::surfaceBelow(const CollisionWorld& world) const {
    std::optional<float> surface;
    if (auto g = world.groundBelow(position.x, position.z, position.y + 0.5f)) surface = g->height;
    // Passé sous le relief (placé trop bas) : le relief au-dessus fait office de sol, pour l'y remonter.
    if (auto t = world.terrain().ground(position.x, position.z); t && t->height > position.y + 0.5f) surface = t->height;
    if (auto w = world.waterSurface(position.x, position.z, position.y - 50.0f); w && w->height <= position.y + 0.5f)
        surface = surface ? std::max(*surface, w->height) : w->height;
    return surface;
}

void Character::fly(float dt, const CharacterInput& input, const CollisionWorld& world) {
    blocked = false;
    grounded = false;
    swimming = false;
    steep = false;
    if (!world.covers(position.x, position.z)) return;

    const float plunge = std::clamp(input.plunge, 0.0f, 1.0f);
    const bool descending = input.descend || plunge > 0.0f;
    const float diveTarget =
        plunge > 0.0f ? kDiveBoost + (kPlungeBoost - kDiveBoost) * plunge : (input.descend ? kDiveBoost : 1.0f);
    diveBoost += (diveTarget - diveBoost) * std::min(1.0f, dt * (plunge > 0.0f ? 3.0f : 1.5f));
    const float sprint = input.sprint ? 1.0f : std::clamp(input.sprintAmount, 0.0f, 1.0f);
    const float boost = (1.0f + (kSprintFactor - 1.0f) * sprint) * speedFactor;
    facing += input.turn * kTurnSpeed * dt;
    const glm::vec3 forward(std::sin(facing), 0.0f, -std::cos(facing));
    const glm::vec3 right(std::cos(facing), 0.0f, std::sin(facing));
    // Clic droit : l'avance suit l'inclinaison de la caméra (monter ou piquer).
    const float aimCos = input.aim ? std::cos(input.aimPitch) : 1.0f;
    const float aimSin = input.aim ? std::sin(input.aimPitch) : 0.0f;
    glm::vec3 move = forward * (input.move.z * aimCos) + right * input.move.x;
    if (glm::dot(move, move) > 1.0f) move = glm::normalize(move);

    // Murs : capsule de la taille de l'oiseau, poussée hors des obstacles à chaque pas.
    const glm::vec3 delta = move * (kFlySpeed * boost * diveBoost * dt);
    const float length = glm::length(delta);
    const int steps = std::max(1, int(std::ceil(length / (kFlyRadius * 0.5f))));
    for (int i = 0; i < steps && length > 1e-6f; ++i) {
        const glm::vec3 target = position + delta / float(steps);
        if (!world.covers(target.x, target.z)) break;
        position = target;
        const CapsuleContact contact = world.resolveCapsule(position, kFlyRadius, kFlyHeight, 0.2f);
        if (contact.wall) blocked = true;
    }

    // Altitude voulue, puis suivi doux du sol (toits, collines) ; jamais sous la surface.
    if (takingOff && (altitude >= kTakeoffAltitude || descending)) takingOff = false;
    const float vertical =
        (input.jump || takingOff ? std::max(1.0f, input.climbFactor) : 0.0f) - (descending ? 1.0f : 0.0f);
    // Hauteur absolue : seuls Espace et Ctrl la changent. Le relief qui monte sous l'oiseau le soulève
    // (en douceur), jamais plus haut que la hauteur minimale au-dessus de lui.
    const float previousY = position.y;
    position.y += vertical * kClimbSpeed * std::max(1.0f, boost * 0.5f) * dt;
    position.y += input.move.z * aimSin * kFlySpeed * boost * diveBoost * dt;
    position.y -= plunge * kPlungeSpeed * std::max(1.0f, boost * 0.5f) * dt;
    // Monter : Espace, ou avancer clic droit maintenu caméra levée. Sinon, au ras du sol, il se pose.
    const bool goingUp = input.jump || takingOff || (input.aim && input.move.z > 0.0f && aimSin > 0.1f);
    // Près du sol sans monter : redescend doucement pour se poser.
    if (!goingUp && !descending && altitude < kLandingAltitude) position.y -= kClimbSpeed * 0.5f * dt;
    landingReady = false;
    if (auto surface = surfaceBelow(world)) {
        const float floor = *surface + kMinAltitude;
        if (position.y < floor) position.y = std::max(position.y + (floor - position.y) * std::min(1.0f, dt * 8.0f),
                                                      *surface + 0.1f);
        position.y = std::min(position.y, *surface + kMaxAltitude);
        altitude = position.y - *surface;
        // Posé seulement sur un sol solide (pas sur l'eau).
        if (!goingUp && altitude <= kMinAltitude + 0.05f) {
            auto ground = world.groundBelow(position.x, position.z, position.y + 0.5f);
            landingReady = ground && ground->height >= *surface - 0.01f;
        }
    }
    // Plafond (tunnel, voûte) : on reste dessous.
    if (position.y > previousY) {
        const CapsuleContact contact = world.resolveCapsule(position, kFlyRadius, kFlyHeight, 0.2f);
        if (contact.ceiling) position.y = std::min(position.y, previousY);
    }
    climb = dt > 0.0f ? (position.y - previousY) / dt : 0.0f;
}

void Character::update(float dt, const CharacterInput& input, const CollisionWorld& world) {
    blocked = false;
    // Sol pas encore chargé sous le personnage : il attend, suspendu.
    if (!world.covers(position.x, position.z)) return;

    const float boost = (input.sprint ? runFactor : 1.0f) * speedFactor;
    if (input.keepFacing) facing += input.turn * kTurnSpeed * dt;
    else if (glm::dot(input.move, input.move) > 0.0f) facing = std::atan2(input.move.x, -input.move.z);

    // Eau : on nage quand elle dépasse la poitrine, on en sort quand elle redescend sous la taille.
    const auto water = world.waterSurface(position.x, position.z, position.y);
    const float depth = water ? water->height - position.y : -1e9f;
    if (!swimming && depth > kSwimDepth) {
        swimming = true;
        velocity = glm::vec3(0.0f);
    } else if (swimming && depth < kSwimDepth - 0.3f) {
        swimming = false;
        grounded = false;
        velocity = glm::vec3(0.0f);
    }

    if (swimming) {
        grounded = false;
        steep = false;
        glm::vec3 v = input.swim * (kSwimSpeed * boost);
        if (input.jump) v.y += kSwimSpeed;
        if (input.descend) v.y -= kSwimSpeed;
        moveHorizontal(v * dt, world);
        position.y += v.y * dt;
        if (water) position.y = std::min(position.y, water->height - kSwimDepth);  // la tête reste hors de l'eau
        if (auto g = world.groundBelow(position.x, position.z, position.y + stepHeight); g && position.y < g->height)
            position.y = g->height;
        return;
    }

    const float speed = walkSpeed * boost;
    const glm::vec3 walk = input.move * speed;

    if (grounded) {
        moveHorizontal(walk * dt, world);
        auto g = world.groundBelow(position.x, position.z, position.y + stepHeight);
        const float snap = kGroundSnap + speed * dt * 1.5f;
        if (g && position.y - g->height <= snap) {
            position.y = g->height;  // suit le sol, monte les marches
            // Trop raide : glisse, sauf si un sol praticable est sous l'empreinte des pattes (bord
            // d'un trottoir, nez de marche).
            steep = g->normal.y < maxSlopeCos;
            if (steep) {
                const float r = kRadius * 0.8f;
                const float probes[4][2] = {{r, 0.0f}, {-r, 0.0f}, {0.0f, r}, {0.0f, -r}};
                for (const auto& p : probes)
                    if (walkableAt(position.x + p[0], position.z + p[1], position.y, world)) {
                        steep = false;
                        break;
                    }
            }
            if (steep) {
                // La normale pointe vers l'aval : on glisse.
                const glm::vec3 downhill(g->normal.x, 0.0f, g->normal.z);
                if (glm::dot(downhill, downhill) > 1e-8f) {
                    moveHorizontal(glm::normalize(downhill) * 6.0f * dt, world);
                    if (auto g2 = world.groundBelow(position.x, position.z, position.y + stepHeight))
                        position.y = std::max(g2->height, position.y - 6.0f * dt);
                }
            } else if (input.jump) {
                velocity = glm::vec3(walk.x, kJumpSpeed, walk.z);
                grounded = false;
            }
        } else {
            // Rebord ou trou : on tombe en gardant l'élan.
            grounded = false;
            velocity = glm::vec3(walk.x, 0.0f, walk.z);
        }
        if (grounded) return;
    }

    // En l'air : l'élan horizontal est conservé (comme dans le jeu), la gravité s'applique.
    steep = false;
    velocity.y -= kGravity * dt;
    moveHorizontal(velocity * dt, world);
    const float previousY = position.y;
    position.y += velocity.y * dt;
    if (velocity.y > 0.0f) {
        const CapsuleContact contact = world.resolveCapsule(position, kRadius, kHeight, stepHeight);
        if (contact.ceiling) velocity.y = 0.0f;
    }
    auto g = world.groundBelow(position.x, position.z, std::max(previousY, position.y) + 0.05f);
    if (g && position.y <= g->height) {
        position.y = g->height;
        velocity = glm::vec3(0.0f);
        grounded = true;
    }
    if (position.y < kFallLimit) place(spawn);
}

} // namespace wow
