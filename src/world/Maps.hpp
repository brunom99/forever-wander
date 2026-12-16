#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

#include "casc/CascStorage.hpp"
#include "formats/Wdt.hpp"

namespace wow {

// Catégorie d'une carte (Map.db2, InstanceType), dans l'ordre du menu.
enum class MapKind { Continent, Dungeon, Raid, Battleground };
const char* mapKindLabel(MapKind kind);

struct MapInfo {
    std::string name;       // nom affiché (Map.db2, langue du client)
    std::string directory;  // clé de sauvegarde : dossier dans world/maps/, en minuscules
    uint32_t wdtFileDataId = 0;
    uint32_t mapId = 0;     // ID de la carte (Map.db2), pour l'éclairage (Light.db2) et les sons
    MapKind kind = MapKind::Continent;
    // Position de départ, coordonnées du jeu (nord, ouest, haut) : entrée de l'instance quand elle
    // est connue, sinon calculée au chargement (voir defaultStart).
    std::optional<glm::vec3> start;
};

// Cartes jouables, lues dans Map.db2 : continents, donjons, raids, champs de bataille. Les cartes
// de test et celles dont le WDT est illisible ou vide sont écartées. Ordre : par catégorie, puis
// Royaumes de l'Est et Kalimdor en tête, puis par nom. Sans Map.db2 : les deux continents seuls.
std::vector<MapInfo> loadMapCatalog(const CascStorage& storage);

// Index dans le catalogue d'une carte désignée par son ID (Map.db2) ou son dossier ; -1 si absente.
int findMap(const std::vector<MapInfo>& maps, std::string_view idOrDirectory);
int findMapById(const std::vector<MapInfo>& maps, uint32_t mapId);

// Charge le WDT d'une carte, par FileDataID.
std::optional<Wdt> loadWdt(const CascStorage& storage, const MapInfo& map);

// Position de départ d'une carte sans entrée connue : au-dessus du centre du bâtiment unique (donjon
// sans terrain), ou au-dessus du sol de la tuile la plus proche du centre des tuiles existantes.
glm::vec3 defaultStart(const CascStorage& storage, const MapInfo& map, const Wdt& wdt);

} // namespace wow
