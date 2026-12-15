#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "casc/CascStorage.hpp"
#include "formats/Wdt.hpp"

namespace wow {

struct MapInfo {
    const char* name;       // nom affiché
    const char* directory;  // dossier dans world/maps/
    uint32_t wdtFileDataId;
    float startX, startY;   // position de départ, coordonnées du jeu (nord, ouest, haut)
    float startZ = 250.0f;
    uint32_t mapId = 0;     // ID de la carte (Map.db2), pour l'éclairage (Light.db2)
};

// Cartes connues. Les FileDataIDs sont stables entre versions du client.
inline const std::vector<MapInfo>& knownMaps() {
    static const std::vector<MapInfo> maps = {
        {"Eastern Kingdoms", "azeroth", 775971, -9464.0f, 62.0f, 250.0f, 0},  // Comté-de-l'Or
        {"Kalimdor", "kalimdor", 782779, 1629.0f, -4373.0f, 250.0f, 1},        // Orgrimmar
        // Donjons : position = entrée de l'instance.
        {"The Deadmines", "deadminesinstance", 780605, -16.4f, -383.1f, 64.0f, 36},
        {"Wailing Caverns", "wailingcaverns", 791429, -163.5f, 132.9f, -70.0f, 43},
        {"The Stockade", "stormwindjail", 791060, 54.2f, 0.3f, -15.0f, 34},
        {"Molten Core", "moltencore", 788659, 1096.0f, -467.0f, -100.0f, 409},
        {"Blackrock Depths", "blackrockdepths", 780172, 456.9f, 34.0f, -65.0f, 230},
    };
    return maps;
}

// Charge le WDT d'une carte, par FileDataID puis par nom en secours.
inline std::optional<Wdt> loadWdt(const CascStorage& storage, const MapInfo& map) {
    auto bytes = storage.read(map.wdtFileDataId);
    if (!bytes) {
        const std::string dir = map.directory;
        bytes = storage.read("world/maps/" + dir + "/" + dir + ".wdt");
    }
    if (!bytes) return std::nullopt;
    return parseWdt(*bytes);
}

} // namespace wow
