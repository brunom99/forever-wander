#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/vec3.hpp>

#include "formats/Db2.hpp"
#include "formats/M2.hpp"

namespace wow {

class CascStorage;

// Créatures du monde. Le client n'a pas leur position (elle est côté serveur) : elle vient de la base de
// l'émulateur VMaNGOS, convertie par tools/vmangos_creatures.py en data/creatures.bin.
struct CreatureTemplate {
    uint32_t entry = 0;
    const char* name = "";
    uint8_t levelMin = 0, levelMax = 0;
    uint8_t rank = 0;  // 0 normal, 1 élite, 2 rare élite, 3 boss, 4 rare
    uint8_t type = 0;  // 1 bête, 2 dragon, 3 démon, 4 élémentaire, 5 géant, 6 mort-vivant, 7 humanoïde...
    float walkSpeed = 1.0f;
};

struct CreatureWaypoint {
    glm::vec3 position;  // coordonnées du jeu
    float orientation;   // radians (100 : aucune)
    uint32_t waitMs;
};

struct CreatureSpawn {
    uint32_t guid, entry, display;
    uint16_t map;
    uint8_t movement;    // 0 immobile, 1 errance (wander), 2 chemin (waypoints)
    glm::vec3 position;  // coordonnées du jeu (nord, ouest, haut)
    float orientation;   // radians, 0 = nord, sens trigonométrique vu de dessus
    float scale;         // échelle du serveur (display_scale)
    float wander;        // yards : rayon d'errance autour du point
    uint32_t firstWaypoint, waypointCount;
    uint8_t sheath;          // armes : 0 rengainées, 1 en main, 2 arme à distance en main
    uint32_t weapons[3];     // ItemDisplayInfo : main droite, main gauche, distance (0 : aucune)
    static constexpr uint32_t kShield = 0x80000000u;  // bit de weapons[1] : la main gauche porte un bouclier
};

class CreatureSpawns {
public:
    static std::optional<CreatureSpawns> load(const std::filesystem::path& path, std::string& error);
    // Emplacement par défaut : data/creatures.bin à côté de l'exécutable, sinon dans `fallbackDir`.
    static std::filesystem::path locate(const std::filesystem::path& exeDir, const std::filesystem::path& fallbackDir);

    const std::vector<CreatureSpawn>& spawns() const { return spawns_; }
    const CreatureTemplate* findTemplate(uint32_t entry) const;
    std::span<const CreatureWaypoint> waypoints(const CreatureSpawn& s) const {
        return {waypoints_.data() + s.firstWaypoint, s.waypointCount};
    }
    // Spawns (index dans spawns()) d'une tuile ADT d'une carte ; tileKey = y * 64 + x (repère du viewer).
    const std::vector<uint32_t>& inTile(uint32_t map, int tileKey) const;

private:
    std::vector<CreatureTemplate> templates_;
    std::unordered_map<uint32_t, size_t> templateIndex_;
    std::vector<CreatureSpawn> spawns_;
    std::vector<CreatureWaypoint> waypoints_;
    std::string names_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> tiles_;  // (carte << 32) | tuile
};

// Apparence d'une créature (CreatureDisplayInfo -> CreatureModelData) : modèle, textures, échelle.
struct CreatureDisplay {
    uint32_t model = 0;        // FileDataID du .m2
    CreatureSkins skins{};     // textures remplaçables (TextureVariationFileDataID)
    float scale = 1.0f;        // CreatureDisplayInfo.CreatureModelScale x CreatureModelData.ModelScale
    uint32_t extended = 0;     // CreatureDisplayInfoExtra : PNJ humanoïde (modèle de personnage habillé)
};

class CreatureDisplays {
public:
    // nullopt si les tables du client sont illisibles.
    static std::optional<CreatureDisplays> load(const CascStorage& storage);
    const CreatureDisplay* find(uint32_t displayId) const;
    size_t size() const { return displays_.size(); }

private:
    std::unordered_map<uint32_t, CreatureDisplay> displays_;
};

// PNJ humanoïde (CreatureDisplayInfoExtra) : modèle de personnage de sa race et de son sexe, texture
// cuite du corps (peau, visage et vêtements, BakeMaterialResourcesID), coiffure, barbe et couleur des
// cheveux (options de personnalisation), géosets des pièces d'équipement (manches, robe, bottes...).
// Objet attaché à un modèle : casque, épaulière, arme.
struct NpcAttachment {
    uint32_t model = 0;    // FileDataID du .m2 de l'objet
    uint32_t texture = 0;  // sa texture (type 2), 0 : celle du modèle
    uint32_t attachment = 0;  // point d'attache (M2Attachment::id)
};

struct NpcLook {
    uint32_t model = 0;  // FileDataID du .m2 de personnage
    float scale = 1.0f;
    std::shared_ptr<const CharacterLook> look;
    std::vector<NpcAttachment> attachments;  // casque, épaulières
    // Diagnostic.
    uint32_t race = 0, sex = 0, bake = 0, hdBake = 0;
    std::vector<uint32_t> choices;                     // ChrCustomizationChoice
    std::vector<std::pair<uint32_t, uint32_t>> items;  // (ItemDisplayInfo, emplacement)
};

class NpcAppearances {
public:
    // nullopt si les tables du client sont illisibles.
    static std::optional<NpcAppearances> load(const CascStorage& storage, const CreatureDisplays& displays);
    std::optional<NpcLook> resolve(uint32_t extraId) const;
    // Modèle et texture d'un objet (ItemDisplayInfo) : variante de la race et du sexe (casques), du côté
    // (position 0 gauche, 1 droite : épaulières) ; resource : 0 ou 1 (ModelResourcesID[2]).
    std::optional<NpcAttachment> item(uint32_t itemDisplay, uint32_t resource, uint32_t race, uint32_t sex,
                                      int position, uint32_t attachment) const;

private:
    struct Tables;
    std::shared_ptr<const Tables> tables_;
};

} // namespace wow
