#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "formats/CollisionMesh.hpp"
#include "formats/Liquid.hpp"

namespace wow {

// Placement d'un WMO (bâtiment) : entrée MODF d'un _obj0.adt, ou du WDT d'une carte "WMO seul"
// (donjons). Coordonnées de placement = repère du viewer (X est, Y haut, Z sud).
struct WmoPlacement {
    uint32_t fileDataId = 0;
    uint32_t uniqueId = 0;      // le même WMO est listé par chaque tuile qu'il recouvre
    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f};   // degrés
    float scale = 1.0f;
    uint16_t doodadSet = 0;
    bool global = false;        // WMO unique d'une carte sans terrain : coordonnées locales = du jeu
};

// Entrées MODF dont le nom est un FileDataID (les autres, par nom, sont ignorées).
std::vector<WmoPlacement> parseModf(std::span<const uint8_t> modf);
// Les placements d'un fichier _obj0.adt.
std::vector<WmoPlacement> parseObj0Wmos(std::span<const uint8_t> obj0);
// Placement MODF/MDDF (position, rotation en degrés, échelle) -> matrice vers le repère du viewer,
// pour des sommets réordonnés (x, z, -y).
glm::mat4 placementMatrix(const glm::vec3& position, const glm::vec3& rotationDegrees, float scale);
// Matrice modèle -> repère du viewer.
glm::mat4 wmoPlacementMatrix(const WmoPlacement& placement);

struct WmoVertex {
    glm::vec3 position;  // repère du modèle, axes réordonnés comme le viewer : (x, z, -y)
    glm::vec3 normal;
    glm::vec2 uv;
    uint32_t color;      // MOCV (BGRA) : éclairage précalculé des intérieurs
    uint32_t flags;      // bits 0-7 : kWmoVertex* ; bits 16-31 : matériau (puis slot de texture, au rendu)
};
static_assert(sizeof(WmoVertex) == 40);
constexpr uint32_t kWmoVertexInterior = 1;
constexpr uint32_t kWmoVertexHasColor = 2;
constexpr uint32_t kWmoVertexUnlit = 4;
constexpr uint32_t kWmoVertexAlphaTest = 8;
constexpr uint32_t kWmoVertexMaterialShift = 16;

struct WmoMaterial {
    uint32_t flags = 0;      // 0x1 sans éclairage, 0x4 deux faces...
    uint32_t shader = 0;
    uint32_t blendMode = 0;  // 0 opaque, 1 alpha testé, 2+ transparent
    uint32_t texture1 = 0;   // FileDataIDs
    uint32_t texture2 = 0;
};

// Triangles d'un matériau, tous groupes confondus.
struct WmoBatch {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    uint32_t material = 0;
};

// Doodad du décor d'un WMO (MODD), en coordonnées locales brutes du WMO.
struct WmoDoodad {
    uint32_t fileDataId = 0;
    glm::vec3 position{0.0f};
    glm::vec4 rotation{0.0f, 0.0f, 0.0f, 1.0f};  // quaternion (x, y, z, w)
    float scale = 1.0f;
    uint32_t color = 0;  // BGRA
    bool interior = false;  // cité (MODR) par un groupe intérieur : éclairage du bâtiment, pas du ciel
};
// Lumière ponctuelle du bâtiment (MNLD, ou MOLT des anciens WMO) : torches, lanternes, foyers.
struct WmoLight {
    glm::vec3 position{0.0f};  // repère du modèle réordonné
    glm::vec3 color{0.0f};     // espace gamma (0 à 1), intensité comprise
    float attenStart = 0.0f, attenEnd = 0.0f;  // yards : plein effet, puis nul
    int32_t doodadSet = -1;    // jeu de doodads qui l'allume (-1 : toujours)
};

struct WmoDoodadSet {
    uint32_t start = 0, count = 0;
};

struct WmoModel {
    std::vector<WmoVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<WmoMaterial> materials;
    std::vector<WmoBatch> batches;
    glm::vec3 boundsMin{0.0f}, boundsMax{0.0f};  // repère du modèle réordonné
    glm::vec3 ambient{0.0f};                      // MOHD, linéaire
    uint32_t groupCount = 0, groupsLoaded = 0;
    std::vector<WmoDoodad> doodads;
    std::vector<WmoDoodadSet> doodadSets;  // le jeu 0 est toujours affiché, plus celui du placement
    std::vector<WmoLight> lights;
    CollisionMesh collision;               // triangles solides (MOPY), repère du modèle réordonné
    // Liquides des groupes (MLIQ), repère du modèle réordonné ; profondeur mesurée sur les collisions.
    WaterMesh liquid;
    CollisionMesh liquidCollision;
    uint32_t liquidGroups = 0;
    uint32_t flags = 0;  // MOHD
    uint32_t ambientRaw = 0;  // MOHD, BGRA tel quel (retouche des couleurs de sommets)
};

// Matrice d'un doodad du WMO -> repère du viewer, à partir de la matrice de placement du WMO.
glm::mat4 wmoDoodadMatrix(const glm::mat4& wmoMatrix, const WmoDoodad& doodad);

using FileReader = std::function<std::optional<std::vector<uint8_t>>(uint32_t fileDataId)>;
// Lit le fichier racine puis ses groupes (GFID). nullopt si la racine est illisible.
std::optional<WmoModel> loadWmo(uint32_t rootFileDataId, const FileReader& read);

} // namespace wow
