#pragma once
#include <optional>

#include <glm/vec3.hpp>

namespace wow {

class CollisionWorld;

// Entrées du personnage pour une image.
struct CharacterInput {
    glm::vec3 move{0.0f};  // déplacement voulu dans le plan (longueur 0 ou 1)
    glm::vec3 swim{0.0f};  // en nageant : même déplacement, mais en 3D (suit l'inclinaison de la caméra)
    bool jump = false;     // Espace : saut, ou remonter en nageant
    bool descend = false;  // en nageant : plonger
    bool sprint = false;
    float turn = 0.0f;     // vol : rotation (-1 à gauche, +1 à droite)
    // Oiseau : la marche garde l'orientation (rotation par `turn`) au lieu de suivre le déplacement.
    bool keepFacing = false;
    // Vol, clic droit maintenu : avancer suit l'inclinaison de la caméra (aimPitch, radians).
    bool aim = false;
    float aimPitch = 0.0f;
    // Vol, gâchette gauche de la manette : piqué (0 à 1), descente très rapide.
    float plunge = 0.0f;
    // Vol : facteur d'accélération analogique (gâchette droite), en plus de sprint.
    float sprintAmount = 0.0f;
    // Vol : multiplie la vitesse de montée (bouton RB de la manette : montée puissante).
    float climbFactor = 1.0f;
};

// Personnage en capsule : marche sur le relief, les bâtiments et les objets, monte les marches,
// est arrêté par les murs, saute, tombe et nage.
struct Character {
    // Dimensions d'un humain du jeu (yards).
    static constexpr float kRadius = 0.45f;
    static constexpr float kHeight = 2.0f;
    static constexpr float kStepHeight = 0.6f;      // marche franchie sans sauter
    static constexpr float kRunSpeed = 7.0f;        // vitesse de course du jeu
    static constexpr float kSwimSpeed = 4.72f;      // vitesse de nage du jeu
    static constexpr float kSprintFactor = 4.0f;    // Maj : pour traverser vite
    static constexpr float kGravity = 19.29f;       // yards / s²
    static constexpr float kJumpSpeed = 8.0f;       // saut d'environ 1,65 yard
    static constexpr float kMaxSlopeCos = 0.6428f;  // pente maximale gravissable : 50°
    static constexpr float kGroundSnap = 0.6f;      // descente absorbée sans décoller
    static constexpr float kSwimDepth = 1.5f;       // on nage quand l'eau dépasse cette hauteur (poitrine)
    // Vol (oiseau) : hauteur absolue réglée par Espace / Ctrl ; le relief ne fait que l'empêcher de
    // descendre sous kMinAltitude au-dessus du sol.
    static constexpr float kFlySpeed = 14.0f;
    static constexpr float kClimbSpeed = 8.0f;
    static constexpr float kTurnSpeed = 1.5f;        // rad/s (environ 85°/s)
    static constexpr float kMinAltitude = 0.4f;
    // Près du sol (sous cette hauteur) sans monter, il redescend de lui-même pour s'y poser.
    static constexpr float kLandingAltitude = 3.0f;
    static constexpr float kTakeoffAltitude = 4.0f;  // hauteur prise d'un coup au décollage
    static constexpr float kMaxAltitude = 1000.0f;
    static constexpr float kFlyRadius = 0.5f, kFlyHeight = 0.8f;
    static constexpr float kDiveBoost = 1.35f;  // vitesse en vol plané descendant (Ctrl)
    // Piqué (gâchette gauche) : vitesse de chute ajoutée (yards/s) et élan vers l'avant.
    static constexpr float kPlungeSpeed = 45.0f;
    static constexpr float kPlungeBoost = 1.8f;

    glm::vec3 position{0.0f};  // pieds
    glm::vec3 velocity{0.0f};  // vitesse verticale et élan horizontal en l'air
    float facing = 0.0f;       // direction du regard (même convention que Camera::yaw)
    bool grounded = false;
    bool steep = false;        // sur une pente trop raide : glisse
    bool swimming = false;
    bool blocked = false;      // contre un mur à cette image
    float speedFactor = 1.0f;  // touches + et - : multiplie les vitesses de marche et de nage
    glm::vec3 spawn{0.0f};
    float altitude = 4.0f;     // vol : hauteur au-dessus du sol ou de l'eau (mesurée)
    float climb = 0.0f;        // vol : vitesse verticale de l'image (inclinaison du modèle)
    float diveBoost = 1.0f;    // vol : accélération progressive en descendant (vol plané)
    float walkSpeed = kRunSpeed;  // vitesse de marche (l'oiseau marche lentement)
    float stepHeight = kStepHeight;     // marche franchie sans sauter (l'oiseau monte les trottoirs)
    float maxSlopeCos = kMaxSlopeCos;   // pente maximale gravissable (cosinus)
    float runFactor = kSprintFactor;  // au sol, Maj : course (walkSpeed x runFactor)
    bool flying = true;        // oiseau : en vol (fly), sinon posé (update)
    // Vol : au ras d'un sol solide sans monter (ni Espace ni clic droit vers le ciel) : il s'y pose.
    bool landingReady = false;
    bool takingOff = false;  // vol : monte jusqu'à kTakeoffAltitude (décollage)

    void place(const glm::vec3& feet);
    void update(float dt, const CharacterInput& input, const CollisionWorld& world);
    // Vol : avance dans la direction du regard (input.move en repère du personnage : x à droite, z en
    // avant), tourne avec input.turn, monte et descend avec jump / descend.
    void fly(float dt, const CharacterInput& input, const CollisionWorld& world);
    // Surface sous le personnage (sol, objet ou eau), nullopt si rien n'est chargé.
    std::optional<float> surfaceBelow(const CollisionWorld& world) const;

private:
    void moveHorizontal(const glm::vec3& delta, const CollisionWorld& world);
    // Surface praticable (pas trop raide, à moins d'une marche de `y`) sous le point (x, z) ? Sondée
    // autour des pattes : les chanfreins des trottoirs et des marches ne bloquent ni ne font glisser.
    bool walkableAt(float x, float z, float y, const CollisionWorld& world) const;
};

} // namespace wow
