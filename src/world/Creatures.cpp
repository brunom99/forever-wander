#include "world/Creatures.hpp"

#include <cmath>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <map>

#include "casc/CascStorage.hpp"
#include "formats/Wdt.hpp"
#include "formats/Db2.hpp"

namespace wow {
namespace {

template <class T>
T take(const std::vector<char>& bytes, size_t& offset) {
    T value{};
    if (offset + sizeof(T) <= bytes.size()) std::memcpy(&value, bytes.data() + offset, sizeof(T));
    offset += sizeof(T);
    return value;
}

// Tuile ADT (repère du viewer) d'un point en coordonnées du jeu ; -1 hors de la carte.
int tileOf(const glm::vec3& wow) {
    const int x = int(std::floor((kMapHalfSize - wow.y) / kTileSize));
    const int y = int(std::floor((kMapHalfSize - wow.x) / kTileSize));
    if (x < 0 || y < 0 || x >= kMapTiles || y >= kMapTiles) return -1;
    return y * kMapTiles + x;
}

constexpr uint32_t kCreatureDisplayInfo = 1108759u;
// Tables des personnages (FileDataIDs du listfile communautaire).
constexpr uint32_t kCreatureDisplayInfoExtra = 1264997u;
constexpr uint32_t kCreatureDisplayInfoOption = 3692043u;
constexpr uint32_t kNpcModelItemSlotDisplayInfo = 1340661u;
constexpr uint32_t kChrCustomizationElement = 3512765u;
constexpr uint32_t kChrCustomizationGeoset = 3456171u;
constexpr uint32_t kChrCustomizationMaterial = 3459652u;
constexpr uint32_t kChrModelTextureLayer = 3548976u;
constexpr uint32_t kChrRaceXChrModel = 3490304u;
constexpr uint32_t kChrModel = 3384313u;
constexpr uint32_t kTextureFileData = 982459u;
constexpr uint32_t kItemDisplayInfo = 1266429u;
constexpr uint32_t kModelFileData = 1337833u;
constexpr uint32_t kComponentModelFileData = 1349053u;
constexpr uint32_t kHelmetGeosetData = 2821752u;
constexpr uint32_t kCreatureModelData = 1365368u;

} // namespace

std::optional<CreatureSpawns> CreatureSpawns::load(const std::filesystem::path& path, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "introuvable : " + path.string();
        return std::nullopt;
    }
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    size_t o = 0;
    char magic[4];
    for (char& c : magic) c = take<char>(bytes, o);
    const uint32_t version = take<uint32_t>(bytes, o);
    if (std::memcmp(magic, "WCRE", 4) != 0 || version != 2) {
        error = "format inconnu : " + path.string();
        return std::nullopt;
    }
    const uint32_t templateCount = take<uint32_t>(bytes, o), spawnCount = take<uint32_t>(bytes, o);
    const uint32_t waypointCount = take<uint32_t>(bytes, o), nameBytes = take<uint32_t>(bytes, o);
    const size_t expected = o + size_t(templateCount) * 16 + size_t(spawnCount) * 60 + size_t(waypointCount) * 20 + nameBytes;
    if (bytes.size() < expected) {
        error = "fichier tronqué : " + path.string();
        return std::nullopt;
    }

    CreatureSpawns result;
    std::vector<uint32_t> nameOffsets;
    result.templates_.resize(templateCount);
    nameOffsets.resize(templateCount);
    for (uint32_t i = 0; i < templateCount; ++i) {
        auto& t = result.templates_[i];
        t.entry = take<uint32_t>(bytes, o);
        nameOffsets[i] = take<uint32_t>(bytes, o);
        t.levelMin = take<uint8_t>(bytes, o);
        t.levelMax = take<uint8_t>(bytes, o);
        t.rank = take<uint8_t>(bytes, o);
        t.type = take<uint8_t>(bytes, o);
        t.walkSpeed = take<float>(bytes, o);
        result.templateIndex_[t.entry] = i;
    }
    result.spawns_.resize(spawnCount);
    for (auto& s : result.spawns_) {
        s.guid = take<uint32_t>(bytes, o);
        s.entry = take<uint32_t>(bytes, o);
        s.display = take<uint32_t>(bytes, o);
        s.map = take<uint16_t>(bytes, o);
        s.movement = take<uint8_t>(bytes, o);
        s.sheath = take<uint8_t>(bytes, o);
        s.position.x = take<float>(bytes, o);
        s.position.y = take<float>(bytes, o);
        s.position.z = take<float>(bytes, o);
        s.orientation = take<float>(bytes, o);
        s.scale = take<float>(bytes, o);
        s.wander = take<float>(bytes, o);
        s.firstWaypoint = take<uint32_t>(bytes, o);
        s.waypointCount = take<uint32_t>(bytes, o);
        for (uint32_t& w : s.weapons) w = take<uint32_t>(bytes, o);
        if (size_t(s.firstWaypoint) + s.waypointCount > waypointCount) s.firstWaypoint = s.waypointCount = 0;
    }
    result.waypoints_.resize(waypointCount);
    for (auto& w : result.waypoints_) {
        w.position.x = take<float>(bytes, o);
        w.position.y = take<float>(bytes, o);
        w.position.z = take<float>(bytes, o);
        w.orientation = take<float>(bytes, o);
        w.waitMs = take<uint32_t>(bytes, o);
    }
    result.names_.assign(bytes.data() + o, nameBytes);
    if (result.names_.empty() || result.names_.back() != '\0') result.names_.push_back('\0');
    for (uint32_t i = 0; i < templateCount; ++i)
        result.templates_[i].name = result.names_.c_str() + std::min<size_t>(nameOffsets[i], result.names_.size() - 1);

    for (uint32_t i = 0; i < spawnCount; ++i) {
        const auto& s = result.spawns_[i];
        const int tile = tileOf(s.position);
        if (tile >= 0) result.tiles_[(uint64_t(s.map) << 32) | uint32_t(tile)].push_back(i);
    }
    return result;
}

std::filesystem::path CreatureSpawns::locate(const std::filesystem::path& exeDir, const std::filesystem::path& fallbackDir) {
    const auto local = exeDir / "data" / "creatures.bin";
    if (std::filesystem::exists(local)) return local;
    return fallbackDir / "creatures.bin";
}

const CreatureTemplate* CreatureSpawns::findTemplate(uint32_t entry) const {
    const auto it = templateIndex_.find(entry);
    return it == templateIndex_.end() ? nullptr : &templates_[it->second];
}

const std::vector<uint32_t>& CreatureSpawns::inTile(uint32_t map, int tileKey) const {
    static const std::vector<uint32_t> none;
    const auto it = tiles_.find((uint64_t(map) << 32) | uint32_t(tileKey));
    return it == tiles_.end() ? none : it->second;
}

std::optional<CreatureDisplays> CreatureDisplays::load(const CascStorage& storage) {
    auto displayBytes = storage.read(kCreatureDisplayInfo);
    auto modelBytes = storage.read(kCreatureModelData);
    auto displays = displayBytes ? Db2::parse(std::move(*displayBytes)) : std::nullopt;
    auto models = modelBytes ? Db2::parse(std::move(*modelBytes)) : std::nullopt;
    if (!displays || !models) return std::nullopt;
    // Disposition du client 1.60 (WoWDBDefs) : CreatureDisplayInfo 1 ModelID, 4 CreatureModelScale,
    // 7 ExtendedDisplayInfoID, 27 TextureVariationFileDataID[4] ; CreatureModelData (ID hors ligne)
    // 2 FileDataID, 21 ModelScale.
    CreatureDisplays result;
    result.displays_.reserve(displays->rows().size());
    for (const auto& row : displays->rows()) {
        const Db2::Row* model = models->find(displays->get(row, 1) & 0xFFFF);
        if (!model) continue;
        CreatureDisplay d;
        d.model = models->get(*model, 2);
        if (!d.model) continue;
        float displayScale = displays->getFloat(row, 4), modelScale = models->getFloat(*model, 21);
        if (!(displayScale > 0.0f && displayScale < 100.0f)) displayScale = 1.0f;
        if (!(modelScale > 0.0f && modelScale < 100.0f)) modelScale = 1.0f;
        d.scale = displayScale * modelScale;
        d.extended = displays->get(row, 7);
        for (int i = 0; i < 3; ++i) d.skins[size_t(i)] = displays->get(row, 27, uint32_t(i));
        result.displays_.emplace(row.id, d);
    }
    return result;
}

const CreatureDisplay* CreatureDisplays::find(uint32_t displayId) const {
    const auto it = displays_.find(displayId);
    return it == displays_.end() ? nullptr : &it->second;
}

// Tables des PNJ humanoïdes, indexées une fois. Disposition du client 1.60 (WoWDBDefs ; champs comptés
// sans les ID ni les relations hors ligne).
struct NpcAppearances::Tables {
    Db2 extra, items, elements, geosets, materials, itemDisplays;
    std::unordered_map<uint32_t, std::vector<uint32_t>> choicesByExtra;            // CreatureDisplayInfoOption
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> itemsByExtra;  // (ItemDisplayInfo, emplacement)
    std::unordered_map<uint32_t, std::vector<size_t>> elementsByChoice;           // lignes de ChrCustomizationElement
    std::unordered_map<uint32_t, uint32_t> textureOfMaterial;                     // MaterialResourcesID -> FileDataID
    std::unordered_map<uint32_t, uint32_t> typeOfTarget;                          // ChrModelTextureTarget -> type de texture
    std::map<std::pair<uint32_t, uint32_t>, CreatureDisplay> modelOfRace;         // (race, sexe) -> modèle
    std::unordered_map<uint32_t, std::vector<uint32_t>> filesOfModel;              // ModelResourcesID -> FileDataIDs
    struct Component {
        uint8_t gender, race, position;  // 2 / 0 / 255 : indifférent (valeurs du client)
    };
    std::unordered_map<uint32_t, Component> components;                           // FileDataID -> variante
    std::unordered_map<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>> helmetHides;  // vis -> (race, groupe)
    uint32_t textureOf(uint32_t material) const {
        const auto it = textureOfMaterial.find(material);
        return it == textureOfMaterial.end() ? 0u : it->second;
    }
};

namespace {

// Géoset d'un groupe : groupe x 100 + valeur (valeur 1 : forme par défaut, sans pièce d'équipement).
using GeosetGroups = std::map<uint32_t, uint32_t>;

// Géosets d'une pièce d'équipement (ItemDisplayInfo.GeosetGroup), selon l'emplacement du PNJ
// (NPCModelItemSlotDisplayInfo.ItemSlot : 0 tête, 1 épaules, 2 chemise, 3 torse, 4 ceinture, 5 jambes,
// 6 pieds, 7 poignets, 8 mains, 9 tabard, 10 cape).
void applyItemGeosets(uint32_t slot, const uint32_t (&g)[6], GeosetGroups& groups) {
    auto set = [&](uint32_t group, uint32_t value) {
        if (value) groups[group] = 1 + value;
    };
    switch (slot) {
    case 2:  // chemise
    case 3:  // torse : manches, buste, robe
        set(8, g[0]);
        set(10, g[1]);
        set(13, g[2]);
        set(22, g[3]);
        break;
    case 4: set(18, g[0]); break;  // ceinture
    case 5:                        // jambes : pantalon, genouillères, robe
        set(11, g[0]);
        set(9, g[1]);
        set(13, g[2]);
        break;
    case 6:  // pieds : bottes, pieds nus masqués (2002)
        set(5, g[0]);
        groups[20] = 2 + g[1];
        break;
    case 8: set(4, g[0]); set(23, g[1]); break;  // mains : gants
    case 9: groups[12] = 2 + g[0]; break;        // tabard
    case 10: groups[15] = 1 + g[0]; break;       // cape
    default: break;
    }
}

// Ordre d'application : la robe du torse l'emporte sur les jambes, les bottes sur le pantalon.
int slotOrder(uint32_t slot) {
    static constexpr int order[11] = {9, 10, 0, 2, 5, 1, 3, 8, 4, 6, 7};
    return slot < 11 ? order[slot] : 11;
}

} // namespace

std::optional<NpcAppearances> NpcAppearances::load(const CascStorage& storage, const CreatureDisplays& displays) {
    auto table = [&](uint32_t fdid) -> std::optional<Db2> {
        auto bytes = storage.read(fdid);
        return bytes ? Db2::parse(std::move(*bytes)) : std::nullopt;
    };
    auto extra = table(kCreatureDisplayInfoExtra), options = table(kCreatureDisplayInfoOption);
    auto items = table(kNpcModelItemSlotDisplayInfo), elements = table(kChrCustomizationElement);
    auto geosets = table(kChrCustomizationGeoset), materials = table(kChrCustomizationMaterial);
    auto layers = table(kChrModelTextureLayer), raceModels = table(kChrRaceXChrModel), chrModels = table(kChrModel);
    auto textureFiles = table(kTextureFileData), itemDisplays = table(kItemDisplayInfo);
    auto modelFiles = table(kModelFileData), components = table(kComponentModelFileData);
    auto helmets = table(kHelmetGeosetData);
    if (!extra || !options || !items || !elements || !geosets || !materials || !layers || !raceModels || !chrModels ||
        !textureFiles || !itemDisplays || !modelFiles || !components || !helmets)
        return std::nullopt;

    auto t = std::make_shared<Tables>(Tables{std::move(*extra), std::move(*items), std::move(*elements),
                                             std::move(*geosets), std::move(*materials), std::move(*itemDisplays),
                                             {}, {}, {}, {}, {}, {}});
    // CreatureDisplayInfoOption : 0 ChrCustomizationOptionID, 1 ChrCustomizationChoiceID ; relation : extra.
    for (const auto& row : options->rows()) t->choicesByExtra[options->relation(row)].push_back(options->get(row, 1));
    // NPCModelItemSlotDisplayInfo : 0 ItemDisplayInfoID, 1 ItemSlot ; relation : extra.
    for (const auto& row : t->items.rows())
        t->itemsByExtra[t->items.relation(row)].emplace_back(t->items.get(row, 0), t->items.get(row, 1));
    // ChrCustomizationElement : 0 ChrCustomizationChoiceID.
    for (size_t i = 0; i < t->elements.rows().size(); ++i)
        t->elementsByChoice[t->elements.get(t->elements.rows()[i], 0)].push_back(i);
    // TextureFileData : 0 FileDataID (ID), 1 UsageType, 2 MaterialResourcesID ; usage 0 en priorité.
    for (const auto& row : textureFiles->rows()) {
        const uint32_t material = textureFiles->get(row, 2), usage = textureFiles->get(row, 1);
        auto [it, added] = t->textureOfMaterial.try_emplace(material, row.id);
        if (!added && usage == 0) it->second = row.id;
    }
    // ChrModelTextureLayer : 0 TextureType, 7 ChrModelTextureTargetID[2].
    for (const auto& row : layers->rows())
        for (uint32_t k = 0; k < 2; ++k)
            if (const uint32_t target = layers->get(row, 7, k)) t->typeOfTarget.try_emplace(target, layers->get(row, 0));
    // ChrRaceXChrModel : 0 ChrRacesID, 1 ChrModelID, 2 Sex ; ChrModel : 4 DisplayID.
    for (const auto& row : raceModels->rows()) {
        const Db2::Row* model = chrModels->find(raceModels->get(row, 1));
        if (!model) continue;
        if (const CreatureDisplay* d = displays.find(chrModels->get(*model, 4)))
            t->modelOfRace.try_emplace({raceModels->get(row, 0), raceModels->get(row, 2)}, *d);
    }
    // ModelFileData : 1 FileDataID (ID), 4 ModelResourcesID.
    for (const auto& row : modelFiles->rows()) t->filesOfModel[modelFiles->get(row, 4)].push_back(row.id);
    // ComponentModelFileData (ID = FileDataID) : 0 GenderIndex, 1 ClassID, 2 RaceID, 3 PositionIndex.
    for (const auto& row : components->rows())
        t->components[row.id] = {uint8_t(components->get(row, 0)), uint8_t(components->get(row, 2)),
                                 uint8_t(components->get(row, 3))};
    // HelmetGeosetData : 0 RaceID, 1 HideGeosetGroup ; relation : HelmetGeosetVisDataID.
    for (const auto& row : helmets->rows())
        t->helmetHides[helmets->relation(row)].emplace_back(helmets->get(row, 0), helmets->get(row, 1));
    NpcAppearances result;
    result.tables_ = std::move(t);
    return result;
}

std::optional<NpcLook> NpcAppearances::resolve(uint32_t extraId) const {
    const Tables& t = *tables_;
    const Db2::Row* extra = t.extra.find(extraId);
    if (!extra) return std::nullopt;
    NpcLook npc;
    // CreatureDisplayInfoExtra : 1 DisplayRaceID, 2 DisplaySexID, 5 BakeMaterialResourcesID.
    npc.race = t.extra.get(*extra, 1);
    npc.sex = t.extra.get(*extra, 2);
    const auto model = t.modelOfRace.find({npc.race, npc.sex});
    if (model == t.modelOfRace.end()) return std::nullopt;
    npc.model = model->second.model;
    npc.scale = model->second.scale;
    auto look = std::make_shared<CharacterLook>();
    auto textureOf = [&](uint32_t material) {
        const auto it = t.textureOfMaterial.find(material);
        return it == t.textureOfMaterial.end() ? 0u : it->second;
    };
    // Textures cuites (peau, visage et vêtements) : 5 BakeMaterialResourcesID (ancienne disposition),
    // 6 HDBakeMaterialResourcesID (disposition des modèles HD du client).
    npc.bake = textureOf(t.extra.get(*extra, 5));
    npc.hdBake = textureOf(t.extra.get(*extra, 6));
    look->textures[1] = npc.hdBake ? npc.hdBake : npc.bake;

    GeosetGroups groups;
    for (uint32_t g = 0; g <= 60; ++g) groups[g] = 1;
    groups[7] = 2;   // oreilles visibles
    groups.erase(15);  // pas de cape sans pièce
    groups.erase(17);  // pas de lueur des yeux (1701 : reflets cyan sur les orcs), sauf personnalisation
    // Personnalisation : géosets (coiffure, barbe...) et textures autres que la peau (cheveux...).
    if (auto it = t.choicesByExtra.find(extraId); it != t.choicesByExtra.end()) npc.choices = it->second;
    for (uint32_t choice : npc.choices) {
        const auto elements = t.elementsByChoice.find(choice);
        if (elements == t.elementsByChoice.end()) continue;
        for (size_t index : elements->second) {
            const Db2::Row& e = t.elements.rows()[index];
            // 1 RelatedChrCustomizationChoiceID : l'élément ne vaut qu'avec ce choix (couleur d'une coiffure).
            const uint32_t related = t.elements.get(e, 1);
            if (related && std::find(npc.choices.begin(), npc.choices.end(), related) == npc.choices.end()) continue;
            // 2 ChrCustomizationGeosetID -> 0 GeosetType, 1 GeosetID.
            if (const Db2::Row* g = t.geosets.find(t.elements.get(e, 2)))
                groups[t.geosets.get(*g, 0)] = t.geosets.get(*g, 1);
            // 4 ChrCustomizationMaterialID -> 0 ChrModelTextureTargetID, 1 MaterialResourcesID.
            if (const Db2::Row* m = t.materials.find(t.elements.get(e, 4))) {
                const auto type = t.typeOfTarget.find(t.materials.get(*m, 0));
                const uint32_t fdid = textureOf(t.materials.get(*m, 1));
                if (type != t.typeOfTarget.end() && type->second != 1 && type->second < CharacterLook::kTextureTypes && fdid)
                    look->textures[type->second] = fdid;
            }
        }
    }
    // Équipement : géosets (ItemDisplayInfo 13 GeosetGroup[6]), dans l'ordre de priorité.
    if (auto it = t.itemsByExtra.find(extraId); it != t.itemsByExtra.end()) npc.items = it->second;
    auto items = npc.items;
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return slotOrder(a.second) < slotOrder(b.second); });
    for (const auto& [display, slot] : items) {
        const Db2::Row* item = t.itemDisplays.find(display);
        if (!item) continue;
        uint32_t g[6];
        for (uint32_t k = 0; k < 6; ++k) g[k] = t.itemDisplays.get(*item, 13, k);
        applyItemGeosets(slot, g, groups);
        // Cape : sa texture (type 2), 11 ModelMaterialResourcesID[0].
        if (slot == 10) look->textures[2] = textureOf(t.itemDisplays.get(*item, 11, 0));
        // Casque : modèle sur le point 11 ; 15 HelmetGeosetVis[sexe] masque des groupes (cheveux, oreilles).
        if (slot == 0) {
            if (auto a = this->item(display, 0, npc.race, npc.sex, -1, 11)) npc.attachments.push_back(*a);
            const auto hides = t.helmetHides.find(t.itemDisplays.get(*item, 15, std::min(npc.sex, 1u)));
            if (hides != t.helmetHides.end())
                for (const auto& [race, group] : hides->second)
                    if (race == npc.race) groups[group] = 0;
        }
        // Épaulières : gauche (point 6) et droite (point 5), chacune son modèle.
        if (slot == 1) {
            const bool two = t.itemDisplays.get(*item, 10, 1) != 0;
            if (auto a = this->item(display, 0, npc.race, npc.sex, 0, 6)) npc.attachments.push_back(*a);
            if (auto a = this->item(display, two ? 1 : 0, npc.race, npc.sex, 1, 5)) npc.attachments.push_back(*a);
        }
    }
    // Robe : pas de pantalon ni de genouillères dessous.
    if (groups[13] > 1) {
        groups[9] = 1;
        groups[11] = 1;
    }
    look->geosets.push_back(0);  // corps
    for (const auto& [group, value] : groups) look->geosets.push_back(uint16_t(group * 100 + value));
    std::sort(look->geosets.begin(), look->geosets.end());
    look->geosets.erase(std::unique(look->geosets.begin(), look->geosets.end()), look->geosets.end());
    npc.look = std::move(look);
    return npc;
}

std::optional<NpcAttachment> NpcAppearances::item(uint32_t itemDisplay, uint32_t resource, uint32_t race, uint32_t sex,
                                                  int position, uint32_t attachment) const {
    const Tables& t = *tables_;
    const Db2::Row* item = t.itemDisplays.find(itemDisplay);
    if (!item) return std::nullopt;
    // 10 ModelResourcesID[2], 11 ModelMaterialResourcesID[2].
    const auto files = t.filesOfModel.find(t.itemDisplays.get(*item, 10, resource));
    if (files == t.filesOfModel.end() || files->second.empty()) return std::nullopt;
    // Meilleure variante : race, sexe et côté qui correspondent (les fichiers sans variante conviennent à tous).
    uint32_t best = 0;
    int bestScore = -1;
    for (uint32_t fdid : files->second) {
        int score = 0;
        if (const auto c = t.components.find(fdid); c != t.components.end()) {
            const auto& v = c->second;
            if (position >= 0 && v.position != 255 && v.position != uint8_t(position)) continue;
            if (v.race != 0 && v.race != race) continue;
            if (v.gender < 2 && v.gender != sex) continue;
            score = (v.race == race ? 2 : 0) + (v.gender == sex ? 1 : 0);
        }
        if (score > bestScore) {
            best = fdid;
            bestScore = score;
        }
    }
    if (!best) return std::nullopt;
    NpcAttachment a;
    a.model = best;
    a.texture = t.textureOf(t.itemDisplays.get(*item, 11, resource));
    if (!a.texture) a.texture = t.textureOf(t.itemDisplays.get(*item, 11, 0));
    a.attachment = attachment;
    return a;
}

} // namespace wow
