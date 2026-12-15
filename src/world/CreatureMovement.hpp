#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>

#include <glm/vec3.hpp>

#include "world/Creatures.hpp"

namespace wow {

// Déplacement d'une créature, dans le repère du viewer (X est, Y haut, Z sud), à la manière du serveur :
//   - errance (mouvement 1) : attend quelques secondes, marche vers un point tiré au hasard dans le
//     rayon d'errance autour du spawn, recommence ;
//   - chemin (mouvement 2) : parcourt les points de patrouille en boucle, avec leurs attentes et
//     orientations.
// Le sol sous la créature est demandé à chaque pas (relief, bâtiments, doodads).
class CreatureMotion {
public:
    // Hauteur du sol sous (x, z), cherchée vers le bas depuis fromY ; vide s'il n'y en a pas de connu.
    using GroundQuery = std::function<std::optional<float>(float x, float z, float fromY)>;

    // spawn : position et orientation de départ ; path : points du chemin (coordonnées du jeu) ;
    // speed : yards par seconde.
    CreatureMotion(const CreatureSpawn& spawn, std::span<const CreatureWaypoint> path, float speed);

    // Avance de dt secondes. Vrai si la créature marche (animation de marche).
    bool update(float dt, const GroundQuery& ground);

    const glm::vec3& position() const { return position_; }
    // Angle de rotation du modèle autour de Y (modèle : avant en +X).
    float yaw() const { return yaw_; }
    bool walking() const { return walking_; }

private:
    void chooseNext(const GroundQuery& ground);
    float random01();

    glm::vec3 home_, position_, target_{0.0f};
    float yaw_ = 0.0f, targetYaw_ = 0.0f;
    bool turnAtArrival_ = false;  // point de chemin avec une orientation imposée
    float arrivalYaw_ = 0.0f;
    float speed_;
    float wander_;
    std::span<const CreatureWaypoint> path_;
    uint32_t nextPoint_ = 0;
    float wait_ = 0.0f;  // secondes avant de repartir
    bool walking_ = false;
    uint32_t random_;
};

// Angle de rotation du modèle (autour de Y) pour une orientation du jeu (0 = nord, sens trigonométrique).
inline float yawFromOrientation(float orientation) { return 1.5707963f + orientation; }

} // namespace wow
