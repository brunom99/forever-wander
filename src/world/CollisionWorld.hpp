#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "formats/CollisionMesh.hpp"
#include "formats/Liquid.hpp"
#include "world/TerrainCollision.hpp"

namespace wow {

enum class CollisionLayer : uint8_t { Solid, Water };

// Surface de liquide au-dessus d'un point.
struct WaterHit {
    float height;
    LiquidKind kind;
};

struct RayHit {
    float distance;
    glm::vec3 point;
    glm::vec3 normal;  // orientée vers l'origine du rayon
};

// Résultat de la résolution d'une capsule contre les obstacles.
struct CapsuleContact {
    glm::vec3 correction{0.0f};  // déplacement appliqué pour sortir des obstacles
    bool wall = false;
    bool ceiling = false;
};

// Monde physique : relief (TerrainCollision) + instances de maillages de collision (bâtiments WMO,
// doodads M2, surfaces de liquide), rangées dans une grille horizontale pour les requêtes locales.
// Tout se passe sur le thread principal.
class CollisionWorld {
public:
    TerrainCollision& terrain() { return terrain_; }
    const TerrainCollision& terrain() const { return terrain_; }

    // Clés réservées : voir les constantes ci-dessous (M2 : leur clé d'instance telle quelle).
    static constexpr uint64_t kWmoKey = 1ull << 62;
    static constexpr uint64_t kWaterKey = 1ull << 61;
    static constexpr uint64_t kWmoWaterKey = 1ull << 60;  // | uniqueId du bâtiment

    void add(uint64_t key, std::shared_ptr<const CollisionMesh> mesh, const glm::mat4& matrix, CollisionLayer layer);
    void remove(uint64_t key);
    void clear();
    size_t instanceCount() const { return instances_.size(); }

    // Vrai si le sol de ce point est connu : relief chargé, ou à l'intérieur d'un bâtiment chargé
    // (cartes sans terrain : donjons).
    bool covers(float x, float z) const;
    // Surface solide la plus haute sous le point (x, fromY, z), relief et objets confondus.
    std::optional<GroundHit> groundBelow(float x, float z, float fromY, float maxDrop = 2000.0f) const;
    // Relief seul (sans doodads ni bâtiments), si la tuile est chargée.
    std::optional<float> terrainHeight(float x, float z) const;
    // Surface de liquide la plus haute au-dessus de (x, z) (jusqu'à fromY + 500).
    std::optional<WaterHit> waterSurface(float x, float z, float fromY) const;
    // Premier obstacle solide (et liquide si demandé) touché par le rayon (direction normalisée).
    std::optional<RayHit> raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
                                  bool includeWater = false) const;
    // Sort une capsule verticale (pieds, rayon, hauteur) des obstacles solides. La partie basse,
    // jusqu'à stepHeight, est ignorée : les marches et le sol sont gérés par groundBelow.
    CapsuleContact resolveCapsule(glm::vec3& feet, float radius, float height, float stepHeight) const;

private:
    struct Instance {
        std::shared_ptr<const CollisionMesh> mesh;
        glm::mat4 matrix, inverse;
        glm::vec3 lo, hi;  // boîte dans le repère du viewer
        CollisionLayer layer;
        bool large = false;
        mutable uint32_t stamp = 0;
    };
    static constexpr float kCellSize = 32.0f;
    static constexpr size_t kMaxCells = 2048;  // au-delà : liste des grandes instances

    static uint64_t cellKey(int x, int z) { return (uint64_t(uint32_t(x)) << 32) | uint32_t(z); }
    // Appelle f(instance) une fois pour chaque instance dont la boîte touche [lo, hi].
    template <typename F>
    void forEachInstance(const glm::vec3& lo, const glm::vec3& hi, F&& f) const;
    bool rayInstance(const Instance& inst, const glm::vec3& origin, const glm::vec3& direction, float& t,
                     glm::vec3& normal, uint8_t* tag = nullptr) const;

    TerrainCollision terrain_;
    std::unordered_map<uint64_t, Instance> instances_;
    std::unordered_map<uint64_t, std::vector<uint64_t>> grid_;
    std::vector<uint64_t> large_;
    mutable uint32_t stamp_ = 0;
};

} // namespace wow
