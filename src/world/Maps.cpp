#include "world/Maps.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <utility>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>

#include "formats/Chunk.hpp"
#include "formats/Db2.hpp"

namespace wow {
namespace {

constexpr uint32_t kMapDb2 = 1349477;

// Champs de Map.db2 (rang dans la définition WoWDBDefs, client 1.15 / WoW Forever).
constexpr uint32_t kFieldDirectory = 0;
constexpr uint32_t kFieldName = 1;
constexpr uint32_t kFieldInstanceType = 8;  // 0 monde, 1 donjon, 2 raid, 3 champ de bataille, 4 arène
constexpr uint32_t kFieldWdt = 21;

// Points d'arrivée dans les instances : table areatrigger_teleport des émulateurs de serveur
// (AzerothCore, données du jeu d'origine), sol + ~3 yards. Les continents et les cinq premiers
// donjons gardent les positions choisies à la main.
struct Entrance {
    uint32_t mapId;
    float x, y, z;
};
constexpr Entrance kEntrances[] = {
    {0, -9464.0f, 62.0f, 250.0f},           // Royaumes de l'Est : Comté-de-l'Or
    {1, 1629.0f, -4373.0f, 250.0f},         // Kalimdor : Orgrimmar
    {33, -229.1f, 2109.2f, 79.9f},          // Donjon d'Ombrecroc
    {34, 54.2f, 0.3f, -15.0f},              // Prison de Hurlevent
    {36, -16.4f, -383.1f, 64.0f},           // Mortemines
    {43, -163.5f, 132.9f, -70.0f},          // Cavernes des lamentations
    {47, 1943.0f, 1544.6f, 85.0f},          // Kraal de Tranchebauge
    {48, -151.9f, 107.0f, -36.9f},          // Profondeurs de Brassenoire
    {70, -226.8f, 49.1f, -43.0f},           // Uldaman
    {90, -332.2f, -2.3f, -147.9f},          // Gnomeregan
    {109, -319.2f, 99.9f, -128.9f},         // Temple englouti
    {129, 2592.6f, 1107.5f, 54.3f},         // Souilles de Tranchebauge
    {189, 1689.0f, 1053.5f, 21.7f},         // Monastère écarlate (cimetière)
    {209, 1213.5f, 841.6f, 11.9f},          // Zul'Farrak
    {229, 78.5f, -225.0f, 52.8f},           // Pic Rochenoire
    {230, 456.9f, 34.0f, -65.0f},           // Profondeurs de Rochenoire
    {249, 29.2f, -71.3f, -5.2f},            // Repaire d'Onyxia
    {289, 196.4f, 127.1f, 137.9f},          // Scholomance
    {309, -11916.1f, -1230.5f, 95.5f},      // Zul'Gurub
    {329, 3395.1f, -3380.3f, 145.7f},       // Stratholme (porte principale)
    {349, 1019.7f, -458.3f, -40.4f},        // Maraudon
    {369, 68.3f, 2490.9f, -1.3f},           // Tram des profondeurs (côté Hurlevent)
    {389, 3.8f, -14.8f, -14.8f},            // Gouffre de Ragefeu
    {409, 1096.0f, -467.0f, -100.0f},       // Cœur du Magma
    {429, 44.4f, -154.8f, 0.3f},            // Hache-tripes
    {469, -7673.0f, -1106.1f, 399.7f},      // Repaire de l'Aile noire
    {509, -8429.7f, 1512.1f, 34.9f},        // Ruines d'Ahn'Qiraj
    {531, -8231.3f, 2010.6f, 132.3f},       // Temple d'Ahn'Qiraj
    {533, 3005.7f, -3447.8f, 296.9f},       // Naxxramas
};

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = char(std::tolower(uint8_t(c)));
    return out;
}

// Clé de sauvegarde : dossier en minuscules, sans espaces ni apostrophes.
std::string directoryKey(std::string_view dir) {
    std::string out = lower(dir);
    for (char& c : out)
        if (!std::isalnum(uint8_t(c))) c = '_';
    return out;
}

// La police de l'interface (ImGui, Latin-1) n'a ni la ponctuation typographique de certains noms
// (« Cratère d’Hyjal »), ni œ (« Cœur du Magma ») : remplacés par leur équivalent simple.
std::string plainText(std::string s) {
    static const std::pair<std::string_view, std::string_view> kReplacements[] = {
        {"\u2018", "'"}, {"\u2019", "'"}, {"\u201C", "\""}, {"\u201D", "\""}, {"\u2013", "-"},
        {"\u2014", "-"}, {"\u2026", "..."}, {"\u00A0", " "}, {"\u0153", "oe"}, {"\u0152", "OE"},
    };
    for (const auto& [from, to] : kReplacements)
        for (size_t p = s.find(from); p != std::string::npos; p = s.find(from, p + to.size()))
            s.replace(p, from.size(), to);
    return s;
}

bool isTestMap(const std::string& directory, const std::string& name) {
    if (name.empty() || name.front() == '<') return true;  // « <inutilisé> », « <unused> »
    return lower(directory).find("test") != std::string::npos || lower(name).find("test") != std::string::npos;
}

std::optional<MapKind> kindOf(uint32_t instanceType) {
    switch (instanceType) {
    case 0: return MapKind::Continent;
    case 1: return MapKind::Dungeon;
    case 2: return MapKind::Raid;
    case 3: return MapKind::Battleground;
    default: return std::nullopt;  // arènes, scénarios
    }
}

std::optional<glm::vec3> knownEntrance(uint32_t mapId) {
    for (const Entrance& e : kEntrances)
        if (e.mapId == mapId) return glm::vec3(e.x, e.y, e.z);
    return std::nullopt;
}

int sortRank(const MapInfo& m) {
    if (m.kind == MapKind::Continent && m.mapId <= 1) return int(m.mapId);  // Royaumes de l'Est, Kalimdor
    return 2;
}

bool usable(const std::optional<Wdt>& wdt) { return wdt && (wdt->tileCount() > 0 || wdt->globalWmo); }

} // namespace

const char* mapKindLabel(MapKind kind) {
    switch (kind) {
    case MapKind::Continent: return "Continents";
    case MapKind::Dungeon: return "Dungeons";
    case MapKind::Raid: return "Raids";
    case MapKind::Battleground: return "Battlegrounds";
    }
    return "";
}

std::vector<MapInfo> loadMapCatalog(const CascStorage& storage) {
    std::vector<MapInfo> maps;
    auto bytes = storage.read(kMapDb2);
    auto db = bytes ? Db2::parse(std::move(*bytes)) : std::nullopt;
    if (db) {
        for (const auto& row : db->rows()) {
            const auto kind = kindOf(db->get(row, kFieldInstanceType));
            if (!kind) continue;
            MapInfo map;
            map.mapId = row.id;
            map.kind = *kind;
            map.wdtFileDataId = db->get(row, kFieldWdt);
            const std::string directory = db->getString(row, kFieldDirectory);
            map.name = plainText(db->getString(row, kFieldName));
            if (map.wdtFileDataId == 0 || isTestMap(directory, map.name)) continue;
            map.directory = directoryKey(directory);
            map.start = knownEntrance(map.mapId);
            if (!usable(loadWdt(storage, map))) continue;
            maps.push_back(std::move(map));
        }
    }
    if (maps.empty()) {
        // Map.db2 illisible : les deux continents, FileDataIDs stables entre versions du client.
        maps.push_back({"Eastern Kingdoms", "azeroth", 775971, 0, MapKind::Continent, knownEntrance(0)});
        maps.push_back({"Kalimdor", "kalimdor", 782779, 1, MapKind::Continent, knownEntrance(1)});
    }
    std::stable_sort(maps.begin(), maps.end(), [](const MapInfo& a, const MapInfo& b) {
        if (a.kind != b.kind) return a.kind < b.kind;
        if (sortRank(a) != sortRank(b)) return sortRank(a) < sortRank(b);
        return lower(a.name) < lower(b.name);
    });
    return maps;
}

int findMapById(const std::vector<MapInfo>& maps, uint32_t mapId) {
    for (size_t i = 0; i < maps.size(); ++i)
        if (maps[i].mapId == mapId) return int(i);
    return -1;
}

int findMap(const std::vector<MapInfo>& maps, std::string_view idOrDirectory) {
    uint32_t id = 0;
    const char* end = idOrDirectory.data() + idOrDirectory.size();
    if (auto [p, ec] = std::from_chars(idOrDirectory.data(), end, id); ec == std::errc() && p == end)
        return findMapById(maps, id);
    const std::string key = directoryKey(idOrDirectory);
    for (size_t i = 0; i < maps.size(); ++i)
        if (maps[i].directory == key) return int(i);
    return -1;
}

std::optional<Wdt> loadWdt(const CascStorage& storage, const MapInfo& map) {
    auto bytes = storage.read(map.wdtFileDataId);
    if (!bytes) return std::nullopt;
    return parseWdt(*bytes);
}

glm::vec3 defaultStart(const CascStorage& storage, const MapInfo& map, const Wdt& wdt) {
    if (map.start) return *map.start;

    // Donjon sans terrain : centre de la boîte du bâtiment (MOHD), ses coordonnées sont celles du jeu.
    if (wdt.globalWmo) {
        if (auto root = storage.read(wdt.globalWmo->fileDataId)) {
            ChunkReader reader(*root);
            Chunk chunk;
            while (reader.next(chunk)) {
                if (chunk.id != fourcc("MOHD")) continue;
                glm::vec3 lo, hi;
                for (int i = 0; i < 3; ++i) {
                    lo[i] = readAt<float>(chunk.data, 0x24 + size_t(i) * 4);
                    hi[i] = readAt<float>(chunk.data, 0x30 + size_t(i) * 4);
                }
                return (lo + hi) * 0.5f;
            }
        }
        return glm::vec3(0.0f);
    }

    // Terrain : la tuile existante la plus proche du centre des tuiles.
    glm::vec2 center(0.0f);
    int count = 0;
    for (int y = 0; y < kMapTiles; ++y)
        for (int x = 0; x < kMapTiles; ++x)
            if (wdt.tile(x, y).present) center += glm::vec2(float(x), float(y)), ++count;
    if (count == 0) return glm::vec3(0.0f, 0.0f, 250.0f);
    center /= float(count);
    int bestX = 0, bestY = 0;
    float best = 1e9f;
    for (int y = 0; y < kMapTiles; ++y)
        for (int x = 0; x < kMapTiles; ++x) {
            if (!wdt.tile(x, y).present) continue;
            const float d = glm::length(glm::vec2(float(x), float(y)) - center);
            if (d < best) best = d, bestX = x, bestY = y;
        }

    // Hauteur : médiane des altitudes de base des chunks (MCNK) de la tuile, un peu au-dessus.
    float z = 250.0f;
    if (const uint32_t adt = wdt.tile(bestX, bestY).rootAdt; adt != 0) {
        if (auto bytes = storage.read(adt)) {
            std::vector<float> heights;
            ChunkReader reader(*bytes);
            Chunk chunk;
            while (reader.next(chunk))
                if (chunk.id == fourcc("MCNK")) heights.push_back(readAt<float>(chunk.data, 0x70));
            if (!heights.empty()) {
                std::nth_element(heights.begin(), heights.begin() + std::ptrdiff_t(heights.size() / 2), heights.end());
                z = heights[heights.size() / 2] + 40.0f;
            }
        }
    }
    // Fichier map_X_Y : X va vers l'ouest décroissant, Y vers le nord décroissant.
    return glm::vec3(kMapHalfSize - (float(bestY) + 0.5f) * kTileSize, kMapHalfSize - (float(bestX) + 0.5f) * kTileSize, z);
}

} // namespace wow
