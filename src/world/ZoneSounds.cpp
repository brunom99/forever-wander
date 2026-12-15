#include "world/ZoneSounds.hpp"

#include <algorithm>
#include <optional>
#include <utility>

#include "casc/CascStorage.hpp"
#include "formats/Db2.hpp"

namespace wow {
namespace {

constexpr uint32_t kAreaTableDb2 = 1353545;
constexpr uint32_t kZoneMusicDb2 = 1310254;
constexpr uint32_t kSoundAmbienceDb2 = 1310628;
constexpr uint32_t kSoundKitDb2 = 1237434;
constexpr uint32_t kSoundKitEntryDb2 = 1237435;
constexpr uint32_t kSoundEmittersDb2 = 1092316;
constexpr uint32_t kSoundKitAdvancedDb2 = 1237436;

// Rangs des champs (WoWDBDefs, layouts du client 1.60).
enum AreaField : uint32_t { kAreaContinent = 2, kAreaParent = 3, kAreaAmbience = 7, kAreaMusic = 9 };  // 9995B797
enum MusicField : uint32_t { kSilenceMin = 1, kSilenceMax = 2, kMusicSounds = 3 };     // 72572D05
enum AmbienceField : uint32_t { kAmbienceKits = 3 };                                   // 6E25D515
enum KitField : uint32_t { kKitType = 0, kKitVolume = 1, kKitFlags = 2, kKitMinDistance = 3, kKitCutoff = 4 };  // A7FB0451
// SoundKitAdvanced (1.60 : 57 champs, ID hors ligne ; rangs vérifiés sur les valeurs).
enum AdvancedField : uint32_t { kAdvKit = 0, kAdvTimeA = 3, kAdvIntervalMin = 9, kAdvIntervalMax = 10, kAdvDelayMin = 11,
                                kAdvDelayMax = 12 };
enum EmitterField : uint32_t { kEmitterPosition = 1, kEmitterKit = 4 };                // B09CDD89 (carte : relation)
enum KitEntryField : uint32_t { kEntryKit = 0, kEntryFile = 1 };                       // 8F82FF7D

std::optional<Db2> open(const CascStorage& storage, uint32_t fileDataId) {
    auto bytes = storage.read(fileDataId);
    if (!bytes) return std::nullopt;
    return Db2::parse(std::move(*bytes));
}

} // namespace

std::unique_ptr<ZoneSoundTable> ZoneSoundTable::load(const CascStorage& storage) {
    auto areas = open(storage, kAreaTableDb2);
    auto music = open(storage, kZoneMusicDb2);
    auto ambience = open(storage, kSoundAmbienceDb2);
    auto kits = open(storage, kSoundKitDb2);
    auto entries = open(storage, kSoundKitEntryDb2);
    if (!areas || !music || !ambience || !kits || !entries) return nullptr;

    auto table = std::make_unique<ZoneSoundTable>();
    for (const auto& row : areas->rows()) {
        table->areas_[row.id] = {areas->get(row, kAreaParent) & 0xFFFF, areas->get(row, kAreaAmbience) & 0xFFFF,
                                 areas->get(row, kAreaMusic) & 0xFFFF};
        // Zone principale de la carte (la première) : pour les cartes sans terrain (donjons).
        if ((areas->get(row, kAreaParent) & 0xFFFF) == 0)
            table->mapAreas_.try_emplace(areas->get(row, kAreaContinent) & 0xFFFF, row.id);
    }
    for (const auto& row : music->rows()) {
        Music m;
        for (uint32_t i = 0; i < 2; ++i) {
            m.silenceMin[i] = music->get(row, kSilenceMin, i);
            m.silenceMax[i] = music->get(row, kSilenceMax, i);
            m.kits[i] = music->get(row, kMusicSounds, i);
        }
        table->music_[row.id] = m;
    }
    for (const auto& row : ambience->rows())
        table->ambience_[row.id] = {ambience->get(row, kAmbienceKits, 0), ambience->get(row, kAmbienceKits, 1)};
    for (const auto& row : kits->rows()) {
        SoundKitInfo& k = table->kits_[row.id];
        const float volume = kits->getFloat(row, kKitVolume);
        k.volume = volume > 0.0f ? std::min(volume, 1.0f) : 1.0f;
        k.flags = kits->get(row, kKitFlags);
        k.minDistance = std::max(0.0f, kits->getFloat(row, kKitMinDistance));
        k.distanceCutoff = std::max(0.0f, kits->getFloat(row, kKitCutoff));
        k.soundType = kits->get(row, kKitType);
    }
    for (const auto& row : entries->rows()) {
        uint32_t kit = entries->get(row, kEntryKit);
        if (kit == 0) kit = entries->relation(row);
        const uint32_t file = entries->get(row, kEntryFile);
        if (kit && file) table->kits_[kit].files.push_back(file);
    }
    if (auto advanced = open(storage, kSoundKitAdvancedDb2)) {
        for (const auto& row : advanced->rows()) {
            auto it = table->kits_.find(advanced->get(row, kAdvKit));
            if (it == table->kits_.end()) continue;
            SoundKitInfo& k = it->second;
            k.intervalMin = advanced->get(row, kAdvIntervalMin);
            k.intervalMax = std::max(k.intervalMin, advanced->get(row, kAdvIntervalMax));
            k.delayMin = advanced->get(row, kAdvDelayMin);
            k.delayMax = std::max(k.delayMin, advanced->get(row, kAdvDelayMax));
            for (uint32_t i = 0; i < 4; ++i) k.hours[i] = std::min(advanced->get(row, kAdvTimeA + i), 86400000u);
        }
    }
    // Émetteurs du monde (facultatifs : le viewer garde la musique sans eux).
    if (auto emitters = open(storage, kSoundEmittersDb2)) {
        for (const auto& row : emitters->rows()) {
            WorldSoundEmitter e;
            e.id = row.id;
            e.mapId = emitters->relation(row);
            e.soundKit = emitters->get(row, kEmitterKit);
            for (uint32_t i = 0; i < 3; ++i) e.position[i] = emitters->getFloat(row, kEmitterPosition, i);
            if (e.soundKit) table->emitters_.push_back(e);
        }
    }
    return table;
}

uint32_t ZoneSoundTable::parentArea(uint32_t areaId) const {
    for (int depth = 0; depth < 8; ++depth) {
        auto it = areas_.find(areaId);
        if (it == areas_.end() || it->second.parent == 0) return areaId;
        areaId = it->second.parent;
    }
    return areaId;
}

ZoneSounds ZoneSoundTable::lookup(uint32_t areaId) const {
    ZoneSounds result;
    // Une sous-zone sans musique ou sans ambiance propre reprend celle de sa zone parente.
    uint32_t musicSet = 0, ambienceSet = 0;
    for (uint32_t id = areaId, depth = 0; id && depth < 8 && (!musicSet || !ambienceSet); ++depth) {
        auto it = areas_.find(id);
        if (it == areas_.end()) break;
        if (!musicSet) musicSet = it->second.music;
        if (!ambienceSet) ambienceSet = it->second.ambience;
        id = it->second.parent;
    }
    auto volumeOf = [&](uint32_t id) {
        auto it = kits_.find(id);
        return it != kits_.end() ? it->second.volume : 1.0f;
    };
    auto filesOf = [&](uint32_t id) {
        auto it = kits_.find(id);
        return it != kits_.end() ? it->second.files : std::vector<uint32_t>{};
    };
    if (auto it = music_.find(musicSet); it != music_.end()) {
        result.musicSet = musicSet;
        for (size_t i = 0; i < 2; ++i) {
            const uint32_t kit = it->second.kits[i] ? it->second.kits[i] : it->second.kits[0];  // nuit : sinon jour
            result.music[i] = filesOf(kit);
            result.musicVolume[i] = volumeOf(kit);
            result.silenceMin[i] = it->second.silenceMin[i];
            result.silenceMax[i] = std::max(it->second.silenceMax[i], it->second.silenceMin[i]);
        }
    }
    if (auto it = ambience_.find(ambienceSet); it != ambience_.end()) {
        result.ambienceSet = ambienceSet;
        for (size_t i = 0; i < 2; ++i) {
            const uint32_t kit = it->second[i] ? it->second[i] : it->second[0];
            result.ambience[i] = filesOf(kit);
            result.ambienceVolume[i] = volumeOf(kit);
        }
    }
    return result;
}

} // namespace wow
