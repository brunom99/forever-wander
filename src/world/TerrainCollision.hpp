#pragma once
#include <memory>
#include <optional>
#include <unordered_map>

#include <glm/vec3.hpp>

#include "formats/Adt.hpp"

namespace wow {

// Point du sol : altitude et normale du triangle touché.
struct GroundHit {
    float height;
    glm::vec3 normal;
};

// Sol d'un chunk au point (fx, fz) exprimé en carrés (0 à 8, x vers l'est, z vers le sud) ; vide dans un
// trou. Hauteur absolue ; position relative au coin du carré.
std::optional<GroundHit> groundInChunk(const TerrainHeights& heights, int chunk, float fx, float fz);

// Relief des tuiles chargées, côté CPU, pour les collisions avec le sol.
// La triangulation est exactement celle du maillage affiché : chaque carré de 8 x 8 par chunk
// est découpé en 4 triangles autour de son sommet central, et les trous sont respectés.
class TerrainCollision {
public:
    void add(int key, int tileX, int tileY, TerrainHeights heights);
    void remove(int key);
    void clear();

    // Vrai si le relief de ce point est connu (tuile chargée et chunk présent), trou ou pas.
    bool covers(float x, float z) const;
    // Sol sous le point (x, z) du repère du viewer ; vide si inconnu ou dans un trou.
    std::optional<GroundHit> ground(float x, float z) const;
    // Premier point du sol touché par le rayon (direction normalisée), jusqu'à maxDistance.
    std::optional<glm::vec3> raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance) const;

private:
    struct Tile {
        int tileX, tileY;
        TerrainHeights heights;
    };
    const Tile* tileAt(float x, float z, int& chunk, float& fx, float& fz) const;

    std::unordered_map<int, std::unique_ptr<Tile>> tiles_;
};

} // namespace wow
