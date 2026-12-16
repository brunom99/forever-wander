#include "app/Viewer.hpp"

#include "app/SavedState.hpp"
#include <SDL3/SDL.h>
#include <imgui.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <stdexcept>
#include <thread>
#include <utility>

#include "audio/AudioPlayer.hpp"
#include "audio/SoundScene.hpp"
#include "casc/CascStorage.hpp"
#include "casc/GameLocator.hpp"
#include "formats/Wdt.hpp"
#include "render/Gui.hpp"
#include "render/M2Renderer.hpp"
#include "render/PostProcess.hpp"
#include "render/ShadowMap.hpp"
#include "render/SkyRenderer.hpp"
#include "render/TerrainRenderer.hpp"
#include "render/TextureManager.hpp"
#include "render/VulkanContext.hpp"
#include "render/WmoRenderer.hpp"
#include "world/ColorGrading.hpp"
#include "world/Lighting.hpp"
#include "world/ZoneSounds.hpp"
#include "world/Maps.hpp"
#include "world/CollisionWorld.hpp"
#include "world/TerrainShadows.hpp"
#include "world/TerrainStreamer.hpp"

#ifndef FOREVERWANDER_SHADER_DIR
#define FOREVERWANDER_SHADER_DIR "shaders"
#endif

namespace wow {
namespace {

// Shaders compilés : le dossier « shaders » à côté de l'exécutable (version autonome, dist\ForeverWander),
// sinon celui du dossier de compilation.
const std::string& shaderDir() {
    static const std::string dir = [] {
        if (const char* base = SDL_GetBasePath()) {
            const std::filesystem::path local = std::filesystem::path(base) / "shaders";
            if (std::filesystem::exists(local / "m2.vert.spv")) return local.string();
        }
        return std::string(FOREVERWANDER_SHADER_DIR);
    }();
    return dir;
}

// Montures du mode personnage : créatures qui marchent et courent sur leurs pattes (ailes repliées) et
// volent. Leurs textures ne sont pas dans le modèle (textures remplaçables de créature) : elles viennent
// d'une apparence CreatureDisplayInfo ; le son des ailes vient de son CreatureSoundData (champs
// SoundWingFlap / SoundWingGlide), joué aux événements $WNG / $WGG de l'animation. Une instance par
// allure (modèles virtuels du même fichier, chacun avec sa séquence), une seule affichée à la fois.
enum BirdGait : int { kBirdFlap, kBirdGlide, kBirdStand, kBirdWalk, kBirdRun, kBirdGaits };
struct MountSequence {
    uint16_t animation;  // AnimationData : 135 vol, 234 vol (variante 1 : plané), 0 repos, 4 marche, 5 course
    uint16_t variation;
};
struct MountInfo {
    const char* name;
    uint32_t model;
    CreatureSkins skins;        // 0 : textures du modèle
    CreatureWingSounds wings;   // SoundKits battement, vol plané
    float scale;                // les créatures du jeu sont grandes : réduites pour les rues
    float body;                 // hauteur du corps au-dessus de la position (point visé par la caméra)
    float flightLift;           // yards : modèle abaissé en vol (négatif : relevé, vol centré sur l'origine)
    MountSequence gaits[kBirdGaits];  // dans l'ordre de BirdGait
};
// Drake (creature/drake/drake.m2) : apparences 6371 rouge, 6369 noir, 6373 bleu, 6370 bronze, 6375 vert ;
// son 191 (hugewingflap). Vol plané : variante 1 du vol. En vol, le corps est centré sur l'origine.
constexpr MountInfo kMounts[] = {
    {"Drake (red)", 123636, {123655, 123656, 123657}, {{5059, 0}, 0.35f}, 0.6f, 2.7f, -3.0f,
     {{135, 0}, {135, 1}, {0, 0}, {4, 0}, {5, 0}}},
    {"Drake (black)", 123636, {123640, 123641, 123642}, {{5059, 0}, 0.35f}, 0.6f, 2.7f, -3.0f,
     {{135, 0}, {135, 1}, {0, 0}, {4, 0}, {5, 0}}},
    {"Drake (blue)", 123636, {123643, 123644, 123645}, {{5059, 0}, 0.35f}, 0.6f, 2.7f, -3.0f,
     {{135, 0}, {135, 1}, {0, 0}, {4, 0}, {5, 0}}},
    {"Drake (bronze)", 123636, {123649, 123650, 123651}, {{5059, 0}, 0.35f}, 0.6f, 2.7f, -3.0f,
     {{135, 0}, {135, 1}, {0, 0}, {4, 0}, {5, 0}}},
    {"Drake (green)", 123636, {123652, 123653, 123654}, {{5059, 0}, 0.35f}, 0.6f, 2.7f, -3.0f,
     {{135, 0}, {135, 1}, {0, 0}, {4, 0}, {5, 0}}},
    // Griffon-monture (creature/gryphon/gryphon_mount.m2), apparence 146762 ; sans son propre : celui du
    // griffon des maîtres de vol (145 : giantwingflap, wingflutter). La marche du griffon des maîtres
    // de vol bat des ailes, pas celle de la monture.
    {"Gryphon", 124298, {124303, 124306, 124296}, {1103, 1274}, 0.6f, 1.2f, 0.0f,
     {{135, 0}, {234, 1}, {0, 0}, {4, 0}, {5, 0}}},
    // Hippogriffe-monture (creature/hippogryphmount), apparence 140324, son 10558 ; pas de vol plané.
    {"Hippogryph", 124410, {124406, 124407, 124404}, {1103, 0}, 1.0f, 1.2f, 0.0f,
     {{135, 0}, {135, 0}, {0, 0}, {4, 0}, {5, 0}}},
    // Seigneur corbeau (creature/ravenlord), apparence 142089 (textures du modèle), sans son : celui du
    // griffon.
    {"Raven Lord", 948417, {}, {1103, 1274}, 0.165f, 0.65f, 0.0f,
     {{234, 0}, {234, 1}, {0, 0}, {4, 0}, {5, 0}}},
};
constexpr int kMountCount = int(std::size(kMounts));
// Modèle virtuel d'une allure d'une monture.
constexpr uint32_t mountModel(int mount, int gait) { return 0xF000'0000u + uint32_t(mount) * 16u + uint32_t(gait); }
constexpr uint64_t kBirdOwner = 0xB1D0'0000'0000'0000ull;
// Créatures : propriétaire = tuile, instance = guid du spawn, modèle virtuel = apparence (Stand).
constexpr uint64_t kCreatureOwner = 0xC7EA'0000'0000'0000ull;
constexpr uint64_t kCreatureKey = 0xC7EB'0000'0000'0000ull;
constexpr uint32_t creatureModel(uint32_t display) { return 0xE000'0000u | display; }
constexpr uint32_t creatureWalkModel(uint32_t display) { return 0xD000'0000u | display; }
constexpr uint32_t kItemModelBase = 0xC000'0000u;            // + n : objets attachés
constexpr uint64_t kCreatureItemKey = 0xC7EC'0000'0000'0000ull;  // | (rang << 32) | guid
// Points d'attache des armes : en main (droite 1, gauche 2, bouclier 0) ou rengainées (26, 27, 28).
constexpr uint32_t kAttachHand[2][3] = {{26, 27, 28}, {1, 2, 0}};
constexpr float kCreatureBaseWalk = 2.5f;  // yards / s : marche du jeu (multipliée par speed_walk)
constexpr float kCreatureMotionRange = 350.0f;  // yards : au-delà, les créatures restent sur place
// Créatures placées sur les tuiles proches seulement (distance caméra - centre de tuile, en tuiles) : sur
// tout le rayon de vue, leurs milliers de modèles et de textures passeraient devant le décor et les
// bâtiments dans la file de lecture du stockage.
constexpr float kCreatureTileAdd = 1.3f;
constexpr float kCreatureTileRemove = 1.8f;
constexpr uint64_t birdKey(int gait) { return kBirdOwner + 1 + uint64_t(gait); }
constexpr float kBirdWalkSpeed = 2.0f;  // yards / s
constexpr float kBirdRunSpeed = 9.0f;   // au sol : toujours la course
constexpr float kBirdStepHeight = 1.1f; // yards : trottoirs et marches franchis en marchant
constexpr float kBirdMaxSlope = 65.0f;  // degrés : pente maximale gravie à pied
// Fondu entre deux allures (s) : battements <-> vol plané plus lent que les autres changements.
constexpr float kBirdGlideFade = 0.7f;
constexpr float kBirdGaitFade = 0.25f;
// Tangage de base en vol (positif : le nez plonge) ; Ctrl le fait piquer davantage.
constexpr float kBirdNoseDown = 0.0f;
constexpr float kBirdDive = 0.55f;
constexpr float kBirdTakeoffPitch = 0.17f;  // clic droit : caméra levée d'au moins 10° pour décoller
constexpr float kBirdPlunge = 0.4f;         // gâchette gauche : piqué violent, en plus de kBirdDive
// Manette : rotation de la caméra au stick droit (rad/s), alignement de l'oiseau sur la caméra (1/s).
constexpr float kPadLookSpeed = 3.0f;
constexpr float kPadAlignRate = 6.0f;
constexpr float kPadClimbFactor = 3.0f;  // RB : montée 3 fois plus rapide que la touche Espace

// Repère du viewer <-> coordonnées du jeu (voir Adt.hpp).
glm::vec3 toWow(const glm::vec3& p) { return {kMapHalfSize - p.z, kMapHalfSize - p.x, p.y}; }
glm::vec3 fromWow(const glm::vec3& w) { return {kMapHalfSize - w.y, w.z, kMapHalfSize - w.x}; }

// Le point est-il sur l'un des écrans (une fenêtre restaurée ne doit pas apparaître hors champ) ?
bool pointOnScreen(int x, int y) {
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    bool inside = false;
    for (int i = 0; displays && i < count && !inside; ++i) {
        SDL_Rect r;
        if (SDL_GetDisplayUsableBounds(displays[i], &r))
            inside = x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
    }
    SDL_free(displays);
    return inside;
}

std::string timestampedScreenshotPath() {
    std::filesystem::create_directories("screenshots");
    char name[64];
    const std::time_t now = std::time(nullptr);
    std::strftime(name, sizeof(name), "screenshots/forever-wander_%Y%m%d_%H%M%S.png", std::localtime(&now));
    return name;
}

} // namespace

Viewer::Viewer(const ViewerOptions& options) : options_(options), viewRadius_(options.viewRadius) {
    fog_ = options.fog;
    {
        std::string error;
        const auto game = locateGame(options_.installPath, options_.product, error);
        if (!game) throw std::runtime_error(error);
        std::printf("Jeu : %s (%s %s)\n", game->path.c_str(), game->product.c_str(), game->version.c_str());
        options_.installPath = game->path;
        options_.product = game->product;
    }
    storage_ = std::make_unique<CascStorage>(options_.installPath, options_.product);
    maps_ = loadMapCatalog(*storage_);
    std::printf("%zu cartes\n", maps_.size());

    // État de la dernière session : les options absentes de la ligne de commande sont reprises.
    SavedState saved;
    const bool restored = options_.restoreState && saved.load(SavedState::defaultPath());
    if (restored) readMapPlaces(saved);
    if (restored) {
        using O = ViewerOptions;
        const uint32_t given = options_.given;
        const bool placeGiven = given & (O::kGivenMap | O::kGivenPos);
        if (!placeGiven) {
            if (auto id = saved.getInt("mapId"); id && *id >= 0) {
                options_.map = std::to_string(*id);
            } else if (auto m = saved.getInt("map"); m && *m >= 0 && *m < 7) {
                // Anciennes sauvegardes : index dans la liste fixe d'avant le catalogue.
                constexpr int kLegacyIds[] = {0, 1, 36, 43, 34, 409, 230};
                options_.map = std::to_string(kLegacyIds[*m]);
            }
            auto x = saved.getFloat("camera.x"), y = saved.getFloat("camera.y"), z = saved.getFloat("camera.z");
            if (x && y && z) options_.startPosition = glm::vec3(*x, *y, *z);
        }
        if (!(given & O::kGivenYaw) && !placeGiven) saved.read("camera.yaw", options_.startYawDegrees);
        if (!(given & O::kGivenPitch) && !placeGiven) saved.read("camera.pitch", options_.startPitchDegrees);
        if (!(given & O::kGivenTime)) saved.read("hours", options_.timeOfDay);
        if (!(given & O::kGivenRadius)) saved.read("radius", options_.viewRadius);
        if (!(given & O::kGivenVsync)) saved.read("vsync", options_.vsync);
        if (!(given & O::kGivenFog)) saved.read("fog", options_.fog);
        if (!(given & O::kGivenSize)) {
            saved.read("window.width", options_.width);
            saved.read("window.height", options_.height);
            options_.width = std::clamp(options_.width, 320, 16384);
            options_.height = std::clamp(options_.height, 240, 16384);
        }
        viewRadius_ = std::clamp(options_.viewRadius, 1, 12);
        fog_ = options_.fog;
        std::printf("État restauré : %s\n", SavedState::defaultPath().string().c_str());
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(std::string("SDL_Init : ") + SDL_GetError());
    // Manette facultative : ouverte à son branchement (SDL envoie aussi l'événement pour celles déjà là).
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) std::printf("Manette indisponible : %s\n", SDL_GetError());
    window_ = SDL_CreateWindow("Forever Wander", options_.width, options_.height, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!window_) throw std::runtime_error(std::string("SDL_CreateWindow : ") + SDL_GetError());
    if (restored && !(options_.given & ViewerOptions::kGivenSize)) {
        int x = 0, y = 0;
        if (saved.getInt("window.x") && saved.getInt("window.y")) {
            x = *saved.getInt("window.x");
            y = *saved.getInt("window.y");
            if (pointOnScreen(x + 40, y + 20)) SDL_SetWindowPosition(window_, x, y);
            SDL_SyncWindow(window_);
        }
    }
    rememberWindowRect();
    if (restored && !(options_.given & ViewerOptions::kGivenSize) && saved.getBool("window.maximized").value_or(false))
        SDL_MaximizeWindow(window_);
    if (restored && !(options_.given & ViewerOptions::kGivenSize) && saved.getBool("window.fullscreen").value_or(false))
        SDL_SetWindowFullscreen(window_, true);

    context_ = std::make_unique<VulkanContext>(window_, VulkanOptions{options_.validation, options_.vsync});
    gui_ = std::make_unique<Gui>(window_, *context_);
    textures_ = std::make_unique<TextureManager>(*context_, *storage_);
    shadowMap_ = std::make_unique<ShadowMap>(*context_);
    terrain_ = std::make_unique<TerrainRenderer>(*context_, *textures_, shadowMap_->layout(), shaderDir());
    sky_ = std::make_unique<SkyRenderer>(*context_, shaderDir());
    post_ = std::make_unique<PostProcess>(*context_, shaderDir());
    lighting_ = Lighting::load(*storage_);
    grading_ = std::make_unique<ColorGrading>(*storage_);
    liquidFrames_ = loadLiquidFrames(*storage_);
    groundEffects_ = std::make_unique<GroundEffectTable>(*storage_);
    if (options_.sound) {
        zoneSounds_ = ZoneSoundTable::load(*storage_);
        if (zoneSounds_) {
            audio_ = std::make_unique<AudioPlayer>(*storage_);
            soundScene_ = std::make_unique<SoundScene>(*zoneSounds_, *audio_);
        }
    }
    if (!lighting_) std::printf("Tables d'éclairage illisibles : éclairage fixe\n");
    hours_ = options_.timeOfDay;
    doodads_ = std::make_unique<M2Renderer>(*context_, *textures_, *storage_, shadowMap_->layout(),
                                            terrain_->sceneLayout(), shaderDir());
    for (int m = 0; m < kMountCount; ++m)
        for (int g = 0; g < kBirdGaits; ++g)
            doodads_->addModelVariant(mountModel(m, g), kMounts[m].model, kMounts[m].gaits[g].animation,
                                      kMounts[m].gaits[g].variation, kMounts[m].skins, kMounts[m].wings);
    creatureDisplays_ = CreatureDisplays::load(*storage_);
    if (creatureDisplays_) npcAppearances_ = NpcAppearances::load(*storage_, *creatureDisplays_);
    if (creatureDisplays_ && !npcAppearances_) std::printf("Tables des personnages illisibles : PNJ humanoïdes absents\n");
    {
        const char* base = SDL_GetBasePath();
        const auto path = CreatureSpawns::locate(base ? base : ".", FOREVERWANDER_DATA_DIR);
        std::string error;
        creatures_ = CreatureSpawns::load(path, error);
        if (creatures_ && creatureDisplays_)
            std::printf("Créatures : %zu spawns (%s)\n", creatures_->spawns().size(), path.string().c_str());
        else
            std::printf("Créatures absentes : %s (voir tools/vmangos_creatures.py)\n",
                        creatures_ ? "tables d'apparence illisibles" : error.c_str());
    }
    character_.walkSpeed = kBirdWalkSpeed;
    character_.runFactor = kBirdRunSpeed / kBirdWalkSpeed;
    // Au sol : monte les trottoirs et les grosses marches, gravit des pentes jusqu'à 65°.
    character_.stepHeight = kBirdStepHeight;
    character_.maxSlopeCos = std::cos(glm::radians(kBirdMaxSlope));
    wmos_ = std::make_unique<WmoRenderer>(*context_, *textures_, *storage_, *doodads_, shadowMap_->layout(),
                                          shaderDir());
    collision_ = std::make_unique<CollisionWorld>();
    shadows_ = std::make_unique<TerrainShadows>();
    doodads_->setCollision(collision_.get());
    wmos_->setCollision(collision_.get());
    wmos_->setWaterRenderer(terrain_.get());
    std::printf("GPU : %s\n", context_->deviceName().c_str());

    camera_.yaw = glm::radians(options_.startYawDegrees);
    camera_.pitch = glm::radians(options_.startPitchDegrees);
    int startMap = findMap(maps_, options_.map);
    if (startMap < 0) {
        std::fprintf(stderr, "Carte inconnue : %s (Royaumes de l'Est à la place)\n", options_.map.c_str());
        startMap = std::max(findMapById(maps_, 0), 0);
    }
    loadMap(startMap, options_.startPosition);
    // Mode oiseau : demandé, ou par défaut sans sauvegarde (sauf captures de test, en vol libre).
    if (options_.characterMode || (!restored && options_.capturePath.empty())) {
        characterMode_ = true;
        autoPlace_ = autoPlaceWait_ = true;
    }
    if (restored) restoreView(saved);
    if (options_.creatureLabels) creatureLabels_ = true;
    if (options_.mount >= 0) mount_ = std::min(options_.mount, kMountCount - 1);
    if (options_.ambianceOff & 1) terrainShadows_ = false;
    if (options_.ambianceOff & 2) glows_ = false;
    if (options_.ambianceOff & 4) bloom_ = false;
    if (options_.ambianceOff & 2048) godRays_ = false;
    if (options_.ambianceOff & 4096) atmosphere_ = false;
    if (options_.ambianceOff & 8192) colorGrading_ = false;
    if (options_.showGui) showGui_ = true;
    if (options_.ambianceOff & 8) showGui_ = false;
    if (options_.ambianceOff & 16) castShadows_ = false;
    if (options_.ambianceOff & 32) animations_ = false;
    if (options_.ambianceOff & 64) particles_ = false;
    if (options_.ambianceOff & 128) clouds_ = false;
    if (options_.ambianceOff & 256) localLights_ = false;
    if (options_.ambianceOff & 512) skyOcclusion_ = false;
    if (options_.ambianceOff & 1024) ground_ = false;
}

Viewer::~Viewer() {
    soundScene_.reset();
    audio_.reset();  // le thread audio lit le stockage
    streamer_.reset();
    if (context_) context_->waitIdle();
    wmos_.reset();
    doodads_.reset();
    sky_.reset();
    post_.reset();
    terrain_.reset();
    shadowMap_.reset();
    textures_.reset();
    gui_.reset();
    context_.reset();
    if (gamepad_) SDL_CloseGamepad(gamepad_);
    if (window_) SDL_DestroyWindow(window_);
    SDL_Quit();
}

void Viewer::loadMap(int index, std::optional<glm::vec3> wowPosition) {
    const auto& maps = maps_;
    if (index < 0 || index >= int(maps.size())) throw std::runtime_error("Index de carte invalide");
    const MapInfo& map = maps[size_t(index)];

    auto wdt = loadWdt(*storage_, map);
    if (!wdt) throw std::runtime_error(std::string("WDT introuvable pour ") + map.name);
    if (mapIndex_ >= 0) mapPlaces_[maps[size_t(mapIndex_)].directory] = currentPlace();

    streamer_.reset();  // attend la fin des chargements en cours de l'ancienne carte
    riverFlow_.reset();
    terrain_->clear();
    wmos_->clear();
    doodads_->clear();
    creatureTiles_.clear();
    pendingTiles_.clear();
    groundSeeder_ = std::make_unique<GroundSeeder>(*groundEffects_);  // oublie les semis en cours
    groundSources_.clear();
    groundState_.clear();
    tileAreas_.clear();
    if (soundScene_) soundScene_->setMap(map.mapId);
    currentArea_ = 0;  // la musique de l'ancienne carte ne doit pas continuer dans la nouvelle
    collision_->clear();
    shadows_->clear();
    // L'oiseau (instance supprimée avec les doodads) est reposé devant la caméra une fois la nouvelle
    // carte chargée, bâtiments compris.
    characterPlaced_ = false;
    birdShown_ = false;
    autoPlace_ = autoPlaceWait_ = characterMode_;
    loading_ = true;  // écran de chargement jusqu'à ce que la nouvelle carte soit prête
    loadingTime_ = 0.0f;
    loadingShown_ = 0.0f;
    loadingReadyFrames_ = 0;
    revealFade_ = 0.0f;
    setMouseLook(false);
    wdt_ = std::make_unique<Wdt>(*wdt);
    const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u);
    streamer_ = std::make_unique<TerrainStreamer>(*storage_, *wdt_, threads);
    riverFlow_ = std::make_unique<RiverFlow>(*storage_, *wdt_);
    riverFlowApplied_ = false;
    mapIndex_ = index;
    if (wdt_->globalWmo) wmos_->addTile(-1, {*wdt_->globalWmo});  // donjon : un seul bâtiment, sans terrain

    camera_.position = fromWow(wowPosition ? *wowPosition : defaultStart(*storage_, map, *wdt_));
    // Carte déjà visitée (sans position imposée) : on reprend là où on l'avait quittée.
    if (auto it = mapPlaces_.find(map.directory); !wowPosition && it != mapPlaces_.end()) {
        const MapPlace& place = it->second;
        camera_.position = fromWow(place.camera);
        camera_.yaw = place.yaw;
        camera_.pitch = place.pitch;
        if (characterMode_ && place.hasCharacter) {
            character_.place(fromWow(place.character));
            character_.flying = place.flying;
            character_.grounded = !place.flying;
            character_.altitude = place.altitude;
            character_.facing = place.facing;
            characterPlaced_ = true;
            autoPlace_ = autoPlaceWait_ = false;
            waitForWorld_ = true;  // immobile tant que le sol (bâtiments compris) n'est pas chargé
        }
    }
    const glm::vec3 w = toWow(camera_.position);
    teleport_[0] = w.x;
    teleport_[1] = w.y;
    teleport_[2] = w.z;
    std::printf("Carte : %s [%u] (%d tuiles)\n", map.name.c_str(), map.mapId, wdt_->tileCount());
}

uint32_t Viewer::areaAt(const glm::vec3& position) const {
    if (position.x < 0.0f || position.z < 0.0f) return 0;
    const int tx = int(position.x / kTileSize), ty = int(position.z / kTileSize);
    auto it = tileAreas_.find(tileKey(tx, ty));
    if (it == tileAreas_.end()) return 0;
    const float chunk = kTileSize / 16.0f;
    const int cx = std::clamp(int((position.x - float(tx) * kTileSize) / chunk), 0, 15);
    const int cy = std::clamp(int((position.z - float(ty) * kTileSize) / chunk), 0, 15);
    return it->second[size_t(cy * 16 + cx)];
}

void Viewer::updateSound() {
    if (!audio_ || !zoneSounds_) return;
    if (loading_) {
        // Silence pendant le chargement : la musique et l'ambiance partent avec le monde montré.
        audio_->setVolumes(false, volumeMaster_, volumeMusic_, volumeAmbience_, volumeEffects_);
        soundScene_->clear();
        return;
    }
    // Zone sous la caméra ; une carte sans terrain (donjon), ou une zone pas encore connue sur cette
    // carte, prend la zone principale de la carte.
    uint32_t area = areaAt(camera_.position);
    if (area == 0 && ((wdt_ && wdt_->globalWmo) || currentArea_ == 0))
        area = zoneSounds_->mapArea(maps_[size_t(mapIndex_)].mapId);
    // Hors des tuiles chargées : on garde la dernière zone de la carte. currentArea_ est remis à 0 à
    // chaque changement de carte : sans zone trouvée, silence plutôt que la musique de l'ancienne carte.
    if (area != 0) currentArea_ = area;
    const bool night = hours_ < 6.0f || hours_ >= 21.0f;
    audio_->setZone(zoneSounds_->lookup(currentArea_), night);
    audio_->setVolumes(sound_, volumeMaster_, volumeMusic_, volumeAmbience_, volumeEffects_);
    // Sons placés autour de la caméra.
    if (sound_ && volumeMaster_ > 0.0f && volumeEffects_ > 0.0f) {
        doodadSounds_.clear();
        doodads_->collectSounds(camera_.position, SoundScene::kRadius, doodadSounds_);
        soundScene_->update(camera_.position, camera_.right(), float(SDL_GetTicks()) / 1000.0f, hours_, doodadSounds_);
    } else {
        soundScene_->clear();
    }
}

void Viewer::setMouseLook(bool enabled) {
    mouseLook_ = enabled;
    SDL_SetWindowRelativeMouseMode(window_, enabled);
}

void Viewer::openGamepad() {
    if (gamepad_) return;
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids && count > 0) {
        gamepad_ = SDL_OpenGamepad(ids[0]);
        if (gamepad_) std::printf("Manette : %s\n", SDL_GetGamepadName(gamepad_));
    }
    SDL_free(ids);
}

Viewer::PadInput Viewer::readGamepad() const {
    PadInput pad;
    if (!gamepad_ || loading_) return pad;
    auto axis = [&](SDL_GamepadAxis a) { return std::max(-1.0f, SDL_GetGamepadAxis(gamepad_, a) / 32767.0f); };
    // Zone morte radiale, puis course remise de 0 à 1.
    auto stick = [](float x, float y, float& ox, float& oy) {
        constexpr float kDead = 0.18f;
        const float m = std::sqrt(x * x + y * y);
        if (m <= kDead) return;
        const float s = std::min(1.0f, (m - kDead) / (1.0f - kDead)) / m;
        ox = x * s;
        oy = y * s;
    };
    auto trigger = [](float t) { return t < 0.08f ? 0.0f : std::min(1.0f, (t - 0.08f) / 0.92f); };
    stick(axis(SDL_GAMEPAD_AXIS_LEFTX), -axis(SDL_GAMEPAD_AXIS_LEFTY), pad.lx, pad.ly);
    stick(axis(SDL_GAMEPAD_AXIS_RIGHTX), -axis(SDL_GAMEPAD_AXIS_RIGHTY), pad.rx, pad.ry);
    pad.lt = trigger(axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
    pad.rt = trigger(axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
    pad.lb = SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    pad.rb = SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    pad.a = SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_SOUTH);
    pad.b = SDL_GetGamepadButton(gamepad_, SDL_GAMEPAD_BUTTON_EAST);
    return pad;
}

void Viewer::handleEvent(const SDL_Event& event) {
    gui_->processEvent(event);
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        openGamepad();
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (gamepad_ && event.gdevice.which == SDL_GetGamepadID(gamepad_)) {
            SDL_CloseGamepad(gamepad_);
            gamepad_ = nullptr;
            openGamepad();  // une autre encore branchée ?
        }
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        // Back (View) : déblocage, l'oiseau est téléporté plus haut.
        if (event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) unstuckCharacter();
        break;
    case SDL_EVENT_QUIT:
        running_ = false;
        break;
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        context_->notifyResized();
        break;
    case SDL_EVENT_WINDOW_MOVED:
    case SDL_EVENT_WINDOW_RESIZED:
        rememberWindowRect();
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        // Clic droit : regarder (en mode oiseau, il tourne avec la caméra) ; clic gauche : tourner la
        // caméra autour de l'oiseau sans le tourner.
        if ((event.button.button == SDL_BUTTON_RIGHT || event.button.button == SDL_BUTTON_LEFT) && !gui_->wantsMouse() &&
            !loading_)
            setMouseLook(true);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if ((event.button.button == SDL_BUTTON_RIGHT || event.button.button == SDL_BUTTON_LEFT) &&
            !(SDL_GetMouseState(nullptr, nullptr) & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)))
            setMouseLook(false);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (mouseLook_) {
            const float sensitivity = 0.0025f;
            camera_.yaw += event.motion.xrel * sensitivity;
            camera_.pitch = std::clamp(camera_.pitch - event.motion.yrel * sensitivity, -1.55f, 1.55f);
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (gui_->wantsMouse() || loading_) break;
        if (characterMode_ && characterPlaced_)
            orbitDistance_ = std::clamp(orbitDistance_ * std::pow(0.85f, event.wheel.y), 1.5f, 60.0f);
        else
            speed_ = std::clamp(speed_ * std::pow(1.25f, event.wheel.y), 2.0f, 5000.0f);
        break;
    case SDL_EVENT_KEY_DOWN:
        // Touches globales, même quand le panneau a le focus (sauf saisie de texte en cours).
        if (!event.key.repeat && !ImGui::GetIO().WantTextInput) {
            // Échap (ou F2) : affiche / masque le panneau des réglages, sans changer de vue.
            if (!loading_ && (event.key.scancode == SDL_SCANCODE_ESCAPE || event.key.scancode == SDL_SCANCODE_F2)) {
                showGui_ = !showGui_;
                break;
            }
            // F11 : plein écran (fenêtré sans bordure, à la résolution du bureau).
            if (event.key.scancode == SDL_SCANCODE_F11) {
                SDL_SetWindowFullscreen(window_, !(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN));
                break;
            }
        }
        if (loading_ || (gui_->wantsKeyboard() && !mouseLook_)) break;  // F11 seul pendant le chargement
        // F1 : vol libre / mode personnage (Tab ne fait rien : Alt+Tab ne doit pas changer de vue).
        if (event.key.scancode == SDL_SCANCODE_F1 && !event.key.repeat) setCharacterMode(!characterMode_);
        // R : déblocage, l'oiseau est téléporté plus haut (comme Back sur la manette).
        if (event.key.scancode == SDL_SCANCODE_R && !event.key.repeat) unstuckCharacter();
        // + et - (pavé numérique, ou touches du clavier principal quelle que soit la disposition) : vitesse
        // du personnage en mode personnage, sinon de la caméra libre.
        if (event.key.key == SDLK_KP_PLUS || event.key.key == SDLK_PLUS || event.key.key == SDLK_EQUALS)
            changeSpeed(1.25f);
        if (event.key.key == SDLK_KP_MINUS || event.key.key == SDLK_MINUS) changeSpeed(1.0f / 1.25f);
        if (event.key.scancode == SDL_SCANCODE_F12) pendingScreenshot_ = timestampedScreenshotPath();
        break;
    default:
        break;
    }
}

void Viewer::restoreView(const SavedState& s) {
    s.read("speed", speed_);
    speed_ = std::clamp(speed_, 2.0f, 5000.0f);
    s.read("cycle", dayCycle_);
    s.read("textures", textured_);
    s.read("water", water_);
    s.read("buildings", buildings_);
    s.read("doodads", showDoodads_);
    s.read("creatures", showCreatures_);
    s.read("creatureLabels", creatureLabels_);
    s.read("creatures.motion", creatureMotion_);
    s.read("wireframe", wireframe_);
    s.read("shadows", terrainShadows_);
    s.read("glows", glows_);
    s.read("bloom", bloom_);
    s.read("shadows.cast", castShadows_);
    s.read("shadows.distance", shadowDistance_);
    shadowDistance_ = std::clamp(shadowDistance_, 300.0f, 1200.0f);
    s.read("animations", animations_);
    s.read("particles", particles_);
    s.read("ground", ground_);
    s.read("ground.density2", groundDensity_);  // nouvelle clé : défaut abaissé de 256 à 160
    s.read("ground.distance", groundDistance_);
    s.read("ground.fade", groundFade_);
    groundDensity_ = std::clamp(groundDensity_, 16, 256);
    groundDistance_ = std::clamp(groundDistance_, 20.0f, 500.0f);
    groundFade_ = std::clamp(groundFade_, 10.0f, groundDistance_);
    s.read("clouds", clouds_);
    s.read("lights", localLights_);
    s.read("skyocclusion", skyOcclusion_);
    s.read("sound", sound_);
    s.read("sound.master", volumeMaster_);
    s.read("sound.music", volumeMusic_);
    s.read("sound.ambience", volumeAmbience_);
    s.read("sound.effects", volumeEffects_);
    s.read("bloom.intensity", bloomIntensity_);
    s.read("atmosphere", atmosphere_);
    s.read("godrays", godRays_);
    s.read("grading", colorGrading_);
    s.read("godrays.intensity", rayIntensity_);
    rayIntensity_ = std::clamp(rayIntensity_, 0.0f, 3.0f);
    bloomIntensity_ = std::clamp(bloomIntensity_, 0.0f, 2.0f);
    s.read("character.mount2", mount_);
    mount_ = std::clamp(mount_, 0, kMountCount - 1);
    s.read("character.speed3", character_.speedFactor);
    character_.speedFactor = std::clamp(character_.speedFactor, 0.25f, 16.0f);
    s.read("character.orbit", orbitDistance_);
    orbitDistance_ = std::clamp(orbitDistance_, 1.5f, 60.0f);

    // Personnage : repris seulement si la ligne de commande n'impose ni carte, ni position, ni mode.
    using O = ViewerOptions;
    if (options_.given & (O::kGivenMap | O::kGivenPos | O::kGivenCharacter)) return;
    if (!s.getBool("character.mode").value_or(false)) return;
    characterMode_ = true;
    autoPlace_ = autoPlaceWait_ = true;
    auto x = s.getFloat("character.x"), y = s.getFloat("character.y"), z = s.getFloat("character.z");
    if (!s.getBool("character.placed").value_or(false) || !x || !y || !z) return;
    autoPlace_ = autoPlaceWait_ = false;
    character_.place(fromWow(glm::vec3(*x, *y, *z)));
    character_.flying = s.getBool("character.flying").value_or(true);
    character_.grounded = !character_.flying;
    character_.altitude = std::clamp(s.getFloat("character.altitude").value_or(character_.altitude),
                                     Character::kMinAltitude, Character::kMaxAltitude);
    character_.facing = glm::radians(s.getFloat("character.facing").value_or(0.0f));
    characterPlaced_ = true;
    waitForWorld_ = true;  // immobile tant que le sol (bâtiments compris) n'est pas chargé
}

void Viewer::rememberWindowRect() {
    if (SDL_GetWindowFlags(window_) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN)) return;
    SDL_GetWindowPosition(window_, &lastNormalWindow_[0], &lastNormalWindow_[1]);
    SDL_GetWindowSize(window_, &lastNormalWindow_[2], &lastNormalWindow_[3]);
}

Viewer::MapPlace Viewer::currentPlace() const {
    MapPlace place;
    place.camera = toWow(camera_.position);
    place.yaw = camera_.yaw;
    place.pitch = camera_.pitch;
    place.hasCharacter = characterMode_ && characterPlaced_;
    if (place.hasCharacter) {
        place.character = toWow(character_.position);
        place.facing = character_.facing;
        place.altitude = character_.altitude;
        place.flying = character_.flying;
    }
    return place;
}

void Viewer::readMapPlaces(const SavedState& s) {
    for (const MapInfo& map : maps_) {
        const std::string k = std::string("place.") + map.directory + ".";
        auto x = s.getFloat(k + "x"), y = s.getFloat(k + "y"), z = s.getFloat(k + "z");
        if (!x || !y || !z) continue;
        MapPlace place;
        place.camera = glm::vec3(*x, *y, *z);
        place.yaw = glm::radians(s.getFloat(k + "yaw").value_or(0.0f));
        place.pitch = glm::radians(s.getFloat(k + "pitch").value_or(0.0f));
        auto cx = s.getFloat(k + "char.x"), cy = s.getFloat(k + "char.y"), cz = s.getFloat(k + "char.z");
        if (cx && cy && cz) {
            place.hasCharacter = true;
            place.character = glm::vec3(*cx, *cy, *cz);
            place.facing = glm::radians(s.getFloat(k + "char.facing").value_or(0.0f));
            place.altitude = std::clamp(s.getFloat(k + "char.altitude").value_or(Character::kMinAltitude),
                                        Character::kMinAltitude, Character::kMaxAltitude);
            place.flying = s.getBool(k + "char.flying").value_or(true);
        }
        mapPlaces_[map.directory] = place;
    }
}

void Viewer::saveViewerState() const {
    SavedState s;
    // Position sur chaque carte visitée (la carte courante : position actuelle).
    auto places = mapPlaces_;
    if (mapIndex_ >= 0) places[maps_[size_t(mapIndex_)].directory] = currentPlace();
    for (const auto& [directory, place] : places) {
        const std::string k = "place." + directory + ".";
        s.set(k + "x", place.camera.x);
        s.set(k + "y", place.camera.y);
        s.set(k + "z", place.camera.z);
        s.set(k + "yaw", glm::degrees(place.yaw));
        s.set(k + "pitch", glm::degrees(place.pitch));
        if (place.hasCharacter) {
            s.set(k + "char.x", place.character.x);
            s.set(k + "char.y", place.character.y);
            s.set(k + "char.z", place.character.z);
            s.set(k + "char.facing", glm::degrees(place.facing));
            s.set(k + "char.altitude", place.altitude);
            s.set(k + "char.flying", place.flying);
        }
    }
    const glm::vec3 cam = toWow(camera_.position);
    if (mapIndex_ >= 0) s.set("mapId", int(maps_[size_t(mapIndex_)].mapId));
    s.set("camera.x", cam.x);
    s.set("camera.y", cam.y);
    s.set("camera.z", cam.z);
    s.set("camera.yaw", glm::degrees(camera_.yaw));
    s.set("camera.pitch", glm::degrees(camera_.pitch));
    s.set("speed", speed_);
    s.set("radius", viewRadius_);
    s.set("hours", hours_);
    s.set("cycle", dayCycle_);
    s.set("fog", fog_);
    s.set("textures", textured_);
    s.set("water", water_);
    s.set("buildings", buildings_);
    s.set("doodads", showDoodads_);
    s.set("creatures", showCreatures_);
    s.set("creatureLabels", creatureLabels_);
    s.set("creatures.motion", creatureMotion_);
    s.set("wireframe", wireframe_);
    s.set("shadows", terrainShadows_);
    s.set("glows", glows_);
    s.set("bloom", bloom_);
    s.set("shadows.cast", castShadows_);
    s.set("shadows.distance", shadowDistance_);
    s.set("animations", animations_);
    s.set("particles", particles_);
    s.set("ground", ground_);
    s.set("ground.density2", groundDensity_);
    s.set("ground.distance", groundDistance_);
    s.set("ground.fade", groundFade_);
    s.set("clouds", clouds_);
    s.set("lights", localLights_);
    s.set("skyocclusion", skyOcclusion_);
    s.set("sound", sound_);
    s.set("sound.master", volumeMaster_);
    s.set("sound.music", volumeMusic_);
    s.set("sound.ambience", volumeAmbience_);
    s.set("sound.effects", volumeEffects_);
    s.set("bloom.intensity", bloomIntensity_);
    s.set("atmosphere", atmosphere_);
    s.set("godrays", godRays_);
    s.set("grading", colorGrading_);
    s.set("godrays.intensity", rayIntensity_);
    s.set("vsync", options_.vsync);
    s.set("character.mode", characterMode_);
    s.set("character.placed", characterMode_ && characterPlaced_);
    if (characterMode_ && characterPlaced_) {
        const glm::vec3 c = toWow(character_.position);
        s.set("character.x", c.x);
        s.set("character.y", c.y);
        s.set("character.z", c.z);
        s.set("character.facing", glm::degrees(character_.facing));
        s.set("character.altitude", character_.altitude);
        s.set("character.flying", character_.flying);
    }
    s.set("character.mount2", mount_);
    s.set("character.speed3", character_.speedFactor);
    s.set("character.orbit", orbitDistance_);

    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    const bool maximized = flags & SDL_WINDOW_MAXIMIZED;
    s.set("window.maximized", maximized);
    s.set("window.fullscreen", bool(flags & SDL_WINDOW_FULLSCREEN));
    if (!maximized && !(flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_FULLSCREEN))) {  // taille et place de la fenêtre normale
        int x = 0, y = 0, w = 0, h = 0;
        SDL_GetWindowPosition(window_, &x, &y);
        SDL_GetWindowSize(window_, &w, &h);
        s.set("window.x", x);
        s.set("window.y", y);
        s.set("window.width", w);
        s.set("window.height", h);
    } else if (lastNormalWindow_[2] > 0) {
        s.set("window.x", lastNormalWindow_[0]);
        s.set("window.y", lastNormalWindow_[1]);
        s.set("window.width", lastNormalWindow_[2]);
        s.set("window.height", lastNormalWindow_[3]);
    }
    const auto path = SavedState::defaultPath();
    if (s.save(path)) std::printf("État sauvegardé : %s\n", path.string().c_str());
    else std::fprintf(stderr, "Impossible d'écrire %s\n", path.string().c_str());
}

void Viewer::changeSpeed(float factor) {
    if (characterMode_ && characterPlaced_)
        character_.speedFactor = std::clamp(character_.speedFactor * factor, 0.25f, 16.0f);
    else
        speed_ = std::clamp(speed_ * factor, 2.0f, 5000.0f);
}

void Viewer::setCharacterMode(bool enabled) {
    characterMode_ = enabled;
    characterMessage_.clear();
    // Vol libre depuis la position actuelle de la caméra ; en revenant au mode oiseau, il apparaît
    // devant la caméra.
    characterPlaced_ = false;
    autoPlace_ = enabled;
}

void Viewer::placeBirdAtCamera() {
    // Là où le cadrage de l'orbite (updateCharacter) le montrerait : à la distance d'orbite (moins si un
    // obstacle est plus près), dans le tiers bas de l'écran.
    const glm::vec3 forward = camera_.forward();
    const glm::vec3 up = glm::normalize(glm::cross(camera_.right(), forward));
    const float lift = std::tan(camera_.fovY * 0.5f) * 0.4f;
    float distance = orbitDistance_;
    if (auto hit = collision_->raycast(camera_.position, forward, distance + 1.0f))
        distance = std::max(hit->distance - 1.0f, 0.5f);
    glm::vec3 position = camera_.position + forward * distance - up * (lift * distance) - glm::vec3(0.0f, kMounts[mount_].body, 0.0f);
    character_.place(position);
    character_.flying = true;
    character_.facing = camera_.yaw;
    if (auto surface = character_.surfaceBelow(*collision_)) {
        character_.position.y = std::max(position.y, *surface + Character::kMinAltitude);
        character_.altitude =
            std::clamp(character_.position.y - *surface, Character::kMinAltitude, Character::kMaxAltitude);
        if (options_.landed) {
            character_.position.y = *surface;
            character_.flying = false;
            character_.grounded = true;
        }
    }
    characterPlaced_ = true;
    autoPlace_ = false;
}

void Viewer::unstuckCharacter() {
    if (!characterMode_ || !characterPlaced_ || loading_) return;
    // Repart de la surface la plus haute connue sous lui (relief compris : s'il est passé dessous).
    float base = character_.position.y;
    if (auto surface = character_.surfaceBelow(*collision_)) base = std::max(base, *surface);
    character_.position.y = base + kUnstuckLift;
    character_.velocity = glm::vec3(0.0f);
    character_.flying = true;
    character_.grounded = false;
    character_.swimming = false;
    character_.steep = false;
    character_.takingOff = false;
    character_.landingReady = false;
    character_.altitude = kUnstuckLift;
    birdLanding_ = false;
    std::printf("Déblocage : oiseau téléporté %.0f yards plus haut\n", kUnstuckLift);
}

void Viewer::updateCharacter(float dt) {
    // Oiseau posé devant la caméra dès que le sol y est connu. Au lancement, on attend aussi les
    // bâtiments : sinon son altitude serait mesurée depuis le relief sous une ville.
    if (autoPlace_ && !characterPlaced_ && collision_->covers(camera_.position.x, camera_.position.z) &&
        (!autoPlaceWait_ || (streamer_->idle() && pendingTiles_.empty() && wmos_->collisionReady() && doodads_->collisionReady()))) {
        placeBirdAtCamera();
        autoPlaceWait_ = false;
    }
    if (!characterPlaced_) return;

    CharacterInput input;
    bool keyDescend = false;
    if (!loading_ && !(gui_->wantsKeyboard() && !mouseLook_)) {
        // Touches par position (comme dans le jeu) : sur AZERTY, Z / S avancer et reculer, Q / D pas de
        // côté, A / E tourner ; Espace / Ctrl monter et descendre.
        const bool* keys = SDL_GetKeyboardState(nullptr);
        const SDL_MouseButtonFlags buttons = SDL_GetMouseState(nullptr, nullptr);
        const bool bothButtons = (buttons & SDL_BUTTON_LMASK) && (buttons & SDL_BUTTON_RMASK);
        if (keys[SDL_SCANCODE_W] || bothButtons) input.move.z += 1.0f;
        if (keys[SDL_SCANCODE_S]) input.move.z -= 1.0f;
        if (keys[SDL_SCANCODE_D]) input.move.x += 1.0f;
        if (keys[SDL_SCANCODE_A]) input.move.x -= 1.0f;
        if (keys[SDL_SCANCODE_E]) input.turn += 1.0f;
        if (keys[SDL_SCANCODE_Q]) input.turn -= 1.0f;
        input.jump = keys[SDL_SCANCODE_SPACE];
        input.descend = keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL] || keys[SDL_SCANCODE_X];
        keyDescend = input.descend;
        // Au sol, toujours la course (pas de marche ni de Maj) ; Maj n'accélère que le vol.
        input.sprint = character_.flying ? keys[SDL_SCANCODE_LSHIFT] : true;
        // Clic droit maintenu : l'oiseau prend la direction de la caméra (comme le personnage du jeu) et,
        // en vol, monte ou pique selon son inclinaison.
        if (mouseLook_ && (buttons & SDL_BUTTON_RMASK)) {
            character_.facing = camera_.yaw;
            input.turn = 0.0f;
            input.aim = true;
            input.aimPitch = camera_.pitch;
        }
    }
    // Manette : stick gauche avancer / reculer / pas de côté (l'oiseau s'aligne en douceur sur la caméra,
    // que le stick droit fait tourner autour de lui) ; RB monter, LB descendre, RT accélérer, LT piqué.
    float padTurn = 0.0f;
    {
        const PadInput pad = readGamepad();
        if (pad.lx != 0.0f || pad.ly != 0.0f) {
            input.move.x += pad.lx;
            input.move.z += pad.ly;
            const float length = std::sqrt(input.move.x * input.move.x + input.move.z * input.move.z);
            if (length > 1.0f) input.move /= length;
            if (!input.aim) {
                const float diff = std::remainder(camera_.yaw - character_.facing, glm::two_pi<float>());
                character_.facing += diff * std::min(1.0f, dt * kPadAlignRate);
                padTurn = std::clamp(diff * 1.5f, -1.0f, 1.0f);
            }
        }
        // A : décoller (comme Espace ; en vol, il monte à la vitesse normale).
        input.jump = input.jump || pad.rb || pad.a;
        if (pad.rb) input.climbFactor = kPadClimbFactor;
        input.descend = input.descend || pad.lb;
        if (character_.flying) {
            input.plunge = pad.lt;
            input.sprintAmount = pad.rt;
        }
        // B : se poser (descente automatique jusqu'au sol).
        if (pad.b && character_.flying) birdLanding_ = true;
    }
    if (!character_.flying || input.jump) birdLanding_ = false;
    if (options_.autoWalk) {
        character_.facing = camera_.yaw;
        input.move = glm::vec3(0.0f, 0.0f, 1.0f);
        input.turn = 0.0f;
        input.sprint = character_.flying ? options_.autoWalkSprint : true;
        static float logTimer = 0.0f;
        if ((logTimer += dt) > 0.5f) {
            logTimer = 0.0f;
            const glm::vec3 c = toWow(character_.position);
            std::printf("Personnage : %.1f %.1f %.1f altitude %.1f %s%s\n", c.x, c.y, c.z, character_.altitude,
                        character_.flying ? "vol" : "sol", character_.blocked ? " (mur)" : "");
        }
    }
    input.keepFacing = true;
    birdTurn_ = input.turn != 0.0f ? input.turn : padTurn;
    birdDiving_ = keyDescend;
    birdPlunge_ = input.plunge;
    if (birdLanding_) {
        // Descente rapide quand il est haut, ralentie près du sol ; sans la pose du piqué.
        input.descend = true;
        input.plunge = std::max(input.plunge, std::clamp((character_.altitude - 6.0f) / 60.0f, 0.0f, 0.6f));
    }
    birdRunning_ = input.sprint;
    // Allure en vol : Espace = battements forcés, Ctrl = vol plané forcé (plus rapide) ; immobile, il bat
    // des ailes ; en avançant, battements et vol plané alternent.
    const bool moving = glm::dot(input.move, input.move) > 0.0f;
    if (input.jump) {
        birdGliding_ = false;
        birdPhaseLeft_ = 0.5f;
    } else if (input.descend || input.plunge > 0.2f) {
        birdGliding_ = true;
        birdPhaseLeft_ = 0.5f;
    } else if (!moving) {
        birdGliding_ = false;
        birdPhaseLeft_ = 0.0f;
    } else if ((birdPhaseLeft_ -= dt) <= 0.0f) {
        birdGliding_ = !birdGliding_;
        birdRandom_ = birdRandom_ * 1664525u + 1013904223u;
        const float r = float(birdRandom_ >> 8) / float(1u << 24);
        birdPhaseLeft_ = birdGliding_ ? 1.5f + r * 2.5f : 1.3f + r * 1.5f;
    }
    // Personnage restauré : immobile jusqu'au chargement complet du sol (sinon il tomberait sur le relief
    // sous une ville pas encore chargée).
    // (Au premier frame rien n'est encore demandé : le sol sous le personnage doit aussi être connu.)
    if (waitForWorld_ && collision_->covers(character_.position.x, character_.position.z) && streamer_->idle() &&
        pendingTiles_.empty() && wmos_->collisionReady() && doodads_->collisionReady())
        waitForWorld_ = false;
    // Pas fixes courts : la physique reste stable même quand une image prend du temps.
    // Posé : décolle avec Espace, ou en avançant clic droit maintenu, caméra pointée vers le ciel.
    if (!character_.flying && !waitForWorld_ &&
        (input.jump || (input.aim && input.move.z > 0.0f && input.aimPitch > kBirdTakeoffPitch))) {
        character_.flying = true;
        character_.takingOff = true;
        character_.altitude = 0.0f;
    }
    // Au sol, déplacement dans le repère de l'oiseau, sans saut (Espace sert à décoller).
    CharacterInput walk = input;
    walk.jump = walk.descend = false;
    {
        const glm::vec3 forward(std::sin(character_.facing), 0.0f, -std::cos(character_.facing));
        const glm::vec3 right(std::cos(character_.facing), 0.0f, std::sin(character_.facing));
        walk.move = forward * input.move.z + right * input.move.x;
        if (glm::length(walk.move) > 1.0f) walk.move = glm::normalize(walk.move);  // stick : allure analogique
    }
    for (float remaining = dt; remaining > 1e-5f;) {
        if (waitForWorld_ || loading_) break;  // rien ne bouge avant l'apparition du monde
        const float step = std::min(remaining, 1.0f / 120.0f);
        const float facing = character_.facing;
        if (character_.flying) {
            character_.fly(step, input, *collision_);
            if (character_.landingReady) {  // touche le sol en descendant : se pose
                if (auto g = collision_->groundBelow(character_.position.x, character_.position.z,
                                                     character_.position.y + 0.5f))
                    character_.position.y = g->height;
                character_.flying = false;
                character_.grounded = true;
                character_.velocity = glm::vec3(0.0f);
            }
        } else {
            character_.update(step, walk, *collision_);
            if (character_.swimming) {  // tombé à l'eau : reprend son vol
                character_.swimming = false;
                character_.flying = true;
            }
        }
        camera_.yaw += character_.facing - facing;  // la caméra suit les rotations au clavier
        remaining -= step;
    }

    // Caméra en orbite autour de l'oiseau, visée un peu au-dessus de lui pour qu'il apparaisse dans le
    // tiers bas de l'écran ; rapprochée quand un mur ou le sol est entre elle et lui.
    const glm::vec3 head = character_.position + glm::vec3(0.0f, kMounts[mount_].body, 0.0f);
    const glm::vec3 forward = camera_.forward();
    const glm::vec3 up = glm::normalize(glm::cross(camera_.right(), forward));
    const float lift = std::tan(camera_.fovY * 0.5f) * 0.4f;  // 40 % de la demi-hauteur de l'écran
    auto eyeAt = [&](float d) { return head + up * (lift * d) - forward * d; };
    float distance = orbitDistance_;
    glm::vec3 eye = eyeAt(distance);
    const glm::vec3 toEye = eye - head;
    const float length = glm::length(toEye);
    if (auto hit = collision_->raycast(head, toEye / length, length + 0.3f)) {
        distance *= std::max(hit->distance - 0.3f, 0.2f) / length;
        eye = eyeAt(distance);
    }
    camera_.position = eye;
}

void Viewer::updateBird() {
    const bool show = characterMode_ && characterPlaced_;
    if (!show || shownMount_ != mount_) {  // changement de monture : instances refaites
        if (birdShown_) doodads_->removeOwner(kBirdOwner);
        birdShown_ = false;
        shownMount_ = mount_;
        if (!show) return;
    }
    const MountInfo& mount = kMounts[mount_];
    const bool flying = character_.flying;
    const float now = float(SDL_GetTicks()) / 1000.0f;
    const float dt = birdClock_ < 0.0f ? 0.0f : std::clamp(now - birdClock_, 0.0f, 0.1f);
    birdClock_ = now;
    const bool moving = glm::length(character_.position - birdLastPosition_) > 0.002f;
    // Marche (trottoir) montée d'un coup au sol : le modèle la rattrape en douceur.
    const float rise = character_.position.y - birdLastPosition_.y;
    if (flying || !birdShown_ || rise > 3.0f) birdStepOffset_ = 0.0f;
    else if (rise > 0.05f) birdStepOffset_ -= rise;
    birdStepOffset_ *= std::exp(-dt * 14.0f);
    birdLastPosition_ = character_.position;
    const int gait = flying ? (birdGliding_ ? kBirdGlide : kBirdFlap) : (moving ? (birdRunning_ ? kBirdRun : kBirdWalk) : kBirdStand);
    // Fondu de pose vers la nouvelle allure (os interpolés) au lieu d'un changement net.
    auto glidePair = [](int a, int b) { return (a == kBirdFlap && b == kBirdGlide) || (a == kBirdGlide && b == kBirdFlap); };
    if (!birdShown_ || birdFadeTo_ < 0) {
        birdFadeFrom_ = birdFadeTo_ = gait;
        birdFade_ = 1.0f;
    } else if (gait != birdFadeTo_) {
        if (gait == birdFadeFrom_) birdFade_ = 1.0f - birdFade_;  // demi-tour en plein fondu
        else {
            if (birdFade_ >= 0.5f) birdFadeFrom_ = birdFadeTo_;
            birdFade_ = 0.0f;
        }
        birdFadeTo_ = gait;
        if (birdFadeFrom_ == gait) birdFade_ = 1.0f;
    }
    birdFade_ = std::min(1.0f, birdFade_ + dt / (glidePair(birdFadeFrom_, birdFadeTo_) ? kBirdGlideFade : kBirdGaitFade));
    const float blend = glm::smoothstep(0.0f, 1.0f, birdFade_);
    // Allure affichée : la dominante, mélangée avec l'autre.
    const int shown = blend < 0.5f ? birdFadeFrom_ : birdFadeTo_;
    const int other = blend < 0.5f ? birdFadeTo_ : birdFadeFrom_;
    const float otherWeight = birdFadeFrom_ == birdFadeTo_ ? 0.0f : (blend < 0.5f ? blend : 1.0f - blend);
    // Modèle : avant en +X, haut en +Y. Lacet vers la direction du regard ; en vol, tangage selon la
    // montée (piqué avec Ctrl) et roulis dans les virages, lissés.
    const float pitchTarget =
        flying ? std::clamp(character_.climb * 0.06f, -0.6f, 0.6f) - kBirdNoseDown - (birdDiving_ ? kBirdDive : 0.0f) -
                     birdPlunge_ * (kBirdDive + kBirdPlunge)
               : 0.0f;
    birdPitch_ += (pitchTarget - birdPitch_) * 0.15f;
    birdBank_ += ((flying ? birdTurn_ * 0.45f : 0.0f) - birdBank_) * 0.15f;
    glm::mat4 m = glm::translate(glm::mat4(1.0f), character_.position + glm::vec3(0.0f, birdStepOffset_, 0.0f));
    m = glm::rotate(m, glm::half_pi<float>() - character_.facing, glm::vec3(0.0f, 1.0f, 0.0f));
    m = glm::rotate(m, birdPitch_, glm::vec3(0.0f, 0.0f, 1.0f));
    m = glm::rotate(m, birdBank_, glm::vec3(1.0f, 0.0f, 0.0f));
    const glm::mat4 ground = glm::scale(m, glm::vec3(mount.scale));
    const glm::mat4 air = glm::scale(glm::translate(m, glm::vec3(0.0f, -mount.flightLift, 0.0f)), glm::vec3(mount.scale));
    auto flight = [](int g) { return g == kBirdFlap || g == kBirdGlide; };
    // Toutes les allures suivent l'oiseau ; une seule est affichée.
    bool missing = false;
    for (int g = 0; g < kBirdGaits; ++g)
        missing |= !doodads_->moveInstance(birdKey(g), flight(g) ? air : ground);
    if (missing) {
        std::vector<M2Instance> list;
        for (int g = 0; g < kBirdGaits; ++g) {
            M2Instance bird;
            bird.fileDataId = mountModel(mount_, g);
            bird.key = birdKey(g);
            bird.matrix = flight(g) ? air : ground;
            bird.collision = false;
            list.push_back(bird);
        }
        doodads_->addOwner(kBirdOwner, list);
    }
    for (int g = 0; g < kBirdGaits; ++g) {
        doodads_->setInstanceHidden(birdKey(g), g != shown);
        doodads_->setInstanceBlend(birdKey(g), mountModel(mount_, other), g == shown ? otherWeight : 0.0f);
    }
    birdShown_ = true;
}

void Viewer::updateCamera(float dt) {
    // Stick droit : regarder (vol libre) ou tourner la caméra autour de l'oiseau ; réponse progressive.
    {
        const PadInput pad = readGamepad();
        const float m = std::sqrt(pad.rx * pad.rx + pad.ry * pad.ry);
        if (m > 0.0f) {
            camera_.yaw += pad.rx * m * kPadLookSpeed * dt;
            camera_.pitch = std::clamp(camera_.pitch + pad.ry * m * kPadLookSpeed * 0.7f * dt, -1.55f, 1.55f);
        }
    }
    if (characterMode_) {
        updateCharacter(dt);
        if (characterPlaced_) return;
    }
    glm::vec3 move(0.0f);
    float boost = 1.0f;
    if (!loading_ && !(gui_->wantsKeyboard() && !mouseLook_)) {
        // Codes physiques des touches : ZQSD sur AZERTY = WASD sur QWERTY.
        const bool* keys = SDL_GetKeyboardState(nullptr);
        if (keys[SDL_SCANCODE_W]) move += camera_.forward();
        if (keys[SDL_SCANCODE_S]) move -= camera_.forward();
        if (keys[SDL_SCANCODE_D]) move += camera_.right();
        if (keys[SDL_SCANCODE_A]) move -= camera_.right();
        if (keys[SDL_SCANCODE_SPACE]) move.y += 1.0f;
        if (keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_C]) move.y -= 1.0f;
        if (keys[SDL_SCANCODE_LSHIFT]) boost = 5.0f;
    }
    if (glm::length(move) > 1.0f) move = glm::normalize(move);
    // Manette : stick gauche, RB / LB monter et descendre, RT jusqu'à x5.
    const PadInput pad = readGamepad();
    move += camera_.forward() * pad.ly + camera_.right() * pad.lx;
    move.y += (pad.rb ? 1.0f : 0.0f) - (pad.lb || pad.lt > 0.0f ? 1.0f : 0.0f);
    boost = std::max(boost, 1.0f + 4.0f * pad.rt);
    if (glm::length(move) > 1.0f) move = glm::normalize(move);
    camera_.position += move * speed_ * boost * dt;
}

bool Viewer::finalizeTile(int key, TerrainTile& tile) {
    // Toutes les textures de la tuile doivent être sur le GPU (sinon : leur chargement est lancé).
    std::vector<uint32_t> slots(tile.diffuseTextures.size(), TextureManager::kDefaultTexture);
    bool ready = true;
    for (size_t i = 0; i < slots.size(); ++i) {
        if (auto slot = textures_->diffuse(tile.diffuseTextures[i])) slots[i] = *slot;
        else ready = false;
    }
    if (!ready) return false;

    // Index de texture locaux à la tuile -> slots GPU (couches absentes : texture par défaut).
    for (auto& v : tile.mesh.vertices)
        for (int l = 0; l < 8; ++l) {
            const uint16_t local = v.textures[l];
            v.textures[l] = uint16_t(l < v.layerCount && local < slots.size() ? slots[local]
                                                                             : TextureManager::kDefaultTexture);
        }
    // 256 masques, ou 512 si des chunks ont plus de 4 couches.
    const uint32_t alphaSlot = textures_->createAlphaArray(tile.alphaMaps, uint32_t(tile.alphaMaps.size() / (64 * 64 * 4)));
    if (auto flow = riverFlow_ ? riverFlow_->field() : nullptr) flow->apply(tile.water.vertices);
    terrain_->upload(key, tile.mesh, tile.water, alphaSlot);
    wmos_->addTile(key, tile.wmos);
    std::vector<M2Instance> doodads;
    doodads.reserve(tile.doodads.size());
    for (const auto& d : tile.doodads)
        doodads.push_back({d.fileDataId, d.uniqueId, placementMatrix(d.position, d.rotation, d.scale)});
    doodads_->addOwner(uint64_t(key), doodads);
    if (!tile.groundEffects.empty()) {
        auto source = std::make_shared<GroundSource>();
        source->tileX = tile.mesh.tileX;
        source->tileY = tile.mesh.tileY;
        source->chunks = std::move(tile.groundEffects);
        source->heights = tile.heights;  // copie : l'original part aux collisions
        groundSources_[key] = std::move(source);
    }
    tileAreas_[key] = tile.areaIds;
    shadows_->add(key, tile.mesh.tileX, tile.mesh.tileY, tile.heights);
    collision_->terrain().add(key, tile.mesh.tileX, tile.mesh.tileY, std::move(tile.heights));
    if (tile.waterCollision)
        collision_->add(CollisionWorld::kWaterKey | uint64_t(key), tile.waterCollision, glm::mat4(1.0f), CollisionLayer::Water);
    return true;
}

void Viewer::addCreatures(int key) {
    if (!creatures_ || !creatureDisplays_ || mapIndex_ < 0) return;
    const uint32_t map = maps_[size_t(mapIndex_)].mapId;
    CreatureTile& tile = creatureTiles_[key];  // aussi sans créature : la tuile est traitée
    tile = {};
    std::vector<uint32_t> spawns = creatures_->inTile(map, key);
    if (spawns.empty()) return;
    // Les plus proches de la caméra d'abord : leurs modèles sont demandés (et chargés) en premier.
    const glm::vec3 eye = camera_.position;
    auto distance = [&](uint32_t i) { return glm::distance(fromWow(creatures_->spawns()[i].position), eye); };
    std::sort(spawns.begin(), spawns.end(), [&](uint32_t a, uint32_t b) { return distance(a) < distance(b); });
    std::vector<M2Instance> list;
    list.reserve(spawns.size());
    std::vector<NpcAttachment> items;
    for (uint32_t index : spawns) {
        const CreatureSpawn& s = creatures_->spawns()[index];
        const bool moving = (s.movement == 1 && s.wander > 0.5f) || (s.movement == 2 && s.waypointCount > 0);
        if (!prepareCreatureModels(s.display, moving)) continue;
        const float scale = creatureDisplays_->find(s.display)->scale * s.scale;
        // Orientation du jeu : 0 = nord (+wowX), sens trigonométrique ; modèle : avant en +X.
        glm::mat4 m = glm::translate(glm::mat4(1.0f), fromWow(s.position));
        m = glm::rotate(m, yawFromOrientation(s.orientation), glm::vec3(0.0f, 1.0f, 0.0f));
        m = glm::scale(m, glm::vec3(scale));
        M2Instance instance;
        instance.fileDataId = creatureModel(s.display);
        instance.key = kCreatureKey | s.guid;
        instance.matrix = m;
        instance.collision = false;
        list.push_back(instance);
        tile.unlit.emplace_back(instance.key, glm::vec3(m[3]));
        tile.labeled.emplace_back(instance.key, index);
        // Objets portés : suivent un point d'attache de la créature.
        items.clear();
        creatureItems(s, items);
        for (size_t i = 0; i < items.size(); ++i) {
            M2Instance item;
            item.fileDataId = itemModel(items[i]);
            item.key = kCreatureItemKey | (uint64_t(i) << 32) | s.guid;
            item.collision = false;
            item.parent = instance.key;
            item.attachment = items[i].attachment;
            list.push_back(item);
        }
        if (moving) {
            const CreatureTemplate* t = creatures_->findTemplate(s.entry);
            const float speed = kCreatureBaseWalk * std::clamp(t ? t->walkSpeed : 1.0f, 0.3f, 3.0f);
            tile.moving.push_back({instance.key, creatureModel(s.display), creatureWalkModel(s.display), scale,
                                   CreatureMotion(s, creatures_->waypoints(s), speed)});
        }
    }
    tile.count = int(list.size());
    doodads_->addOwner(kCreatureOwner | uint64_t(key), list);
}

bool Viewer::prepareCreatureModels(uint32_t displayId, bool moving) {
    auto [known, added] = creatureModels_.try_emplace(displayId, false);
    const CreatureDisplay* display = creatureDisplays_->find(displayId);
    if (!display) return false;
    if (added) {
        if (!display->extended && display->model) {
            doodads_->addModelVariant(creatureModel(displayId), display->model, 0, 0, display->skins);  // Stand
            known->second = true;
        } else if (display->extended && npcAppearances_) {
            // PNJ humanoïde : modèle de personnage habillé (texture cuite, coiffure, géosets d'équipement).
            if (auto npc = npcAppearances_->resolve(display->extended)) {
                npcLooks_[displayId] = *npc;
                doodads_->addModelVariant(creatureModel(displayId), npc->model, 0, 0, {}, {}, npc->look);
                known->second = true;
            }
        }
    }
    if (!known->second) return false;
    if (moving && creatureWalkModels_.try_emplace(displayId, true).second) {
        // Marche (4) : chargée tout de suite et gardée, pour que le premier pas ne fasse pas disparaître
        // la créature le temps du chargement.
        if (const auto npc = npcLooks_.find(displayId); npc != npcLooks_.end())
            doodads_->addModelVariant(creatureWalkModel(displayId), npc->second.model, 4, 0, {}, {}, npc->second.look);
        else
            doodads_->addModelVariant(creatureWalkModel(displayId), display->model, 4, 0, display->skins);
        doodads_->retainModel(creatureWalkModel(displayId));
    }
    return true;
}

void Viewer::updateCreatures(float dt) {
    creaturesWalking_ = 0;
    if (!creaturesShown_ || creatureTiles_.empty()) return;
    // Éclairage : dans une pièce, celui du bâtiment (comme ses doodads), sinon soleil et ciel. Décidé une
    // fois les bâtiments chargés.
    auto lightAt = [&](uint64_t key, const glm::vec3& p) {
        doodads_->setInstanceLight(key, wmos_->interiorLight(p + glm::vec3(0.0f, 1.0f, 0.0f)).value_or(glm::vec4(0.0f)));
    };
    const bool buildingsReady = wmos_->idle();
    if (buildingsReady)
        for (auto& [key, tile] : creatureTiles_) {
            for (const auto& [instance, position] : tile.unlit) lightAt(instance, position);
            tile.unlit.clear();
        }
    if (!creatureMotion_) return;
    const glm::vec3 eye = camera_.position;
    const CreatureMotion::GroundQuery ground = [&](float x, float z, float fromY) -> std::optional<float> {
        if (auto hit = collision_->groundBelow(x, z, fromY, 30.0f)) return hit->height;
        return std::nullopt;
    };
    for (auto& [key, tile] : creatureTiles_)
        for (MovingCreature& c : tile.moving) {
            const glm::vec3& p = c.motion.position();
            const float dx = p.x - eye.x, dz = p.z - eye.z;
            if (dx * dx + dz * dz > kCreatureMotionRange * kCreatureMotionRange) continue;
            const bool walking = c.motion.update(dt, ground);
            creaturesWalking_ += walking;
            c.lightTimer -= dt;
            if (buildingsReady && ((walking != c.walkShown) || (walking && c.lightTimer <= 0.0f))) {
                lightAt(c.key, c.motion.position());
                c.lightTimer = 1.0f;
            }
            if (walking != c.walkShown && doodads_->setInstanceModel(c.key, walking ? c.walkModel : c.standModel))
                c.walkShown = walking;
            glm::mat4 m = glm::translate(glm::mat4(1.0f), c.motion.position());
            m = glm::rotate(m, c.motion.yaw(), glm::vec3(0.0f, 1.0f, 0.0f));
            doodads_->moveInstance(c.key, glm::scale(m, glm::vec3(c.scale)));
        }
}

uint32_t Viewer::itemModel(const NpcAttachment& item) {
    auto [it, added] = itemModels_.try_emplace({item.model, item.texture}, kItemModelBase + uint32_t(itemModels_.size()));
    if (added) {
        auto look = std::make_shared<CharacterLook>();
        look->textures[2] = item.texture;  // texture de l'objet (type 2)
        doodads_->addModelVariant(it->second, item.model, 0, 0, {}, {}, std::move(look));
    }
    return it->second;
}

void Viewer::creatureItems(const CreatureSpawn& s, std::vector<NpcAttachment>& out) const {
    const CreatureDisplay* display = creatureDisplays_->find(s.display);
    uint32_t race = 0, sex = 0;
    if (const auto npc = npcLooks_.find(s.display); npc != npcLooks_.end()) {
        out = npc->second.attachments;
        race = npc->second.race;
        sex = npc->second.sex;
    }
    if (!npcAppearances_ || !display || s.sheath > 1) return;  // arme à distance en main : non gérée
    const auto* hands = kAttachHand[s.sheath];
    if (s.weapons[0])
        if (auto a = npcAppearances_->item(s.weapons[0], 0, race, sex, -1, hands[0])) out.push_back(*a);
    if (const uint32_t off = s.weapons[1] & ~CreatureSpawn::kShield) {
        const bool shield = (s.weapons[1] & CreatureSpawn::kShield) != 0;
        if (auto a = npcAppearances_->item(off, 0, race, sex, -1, shield ? hands[2] : hands[1])) out.push_back(*a);
    }
}

void Viewer::setCreaturesShown(bool shown) {
    if (shown == creaturesShown_) return;
    creaturesShown_ = shown;
    // Retirées ici ; replacées par updateStreaming() autour de la caméra.
    for (const auto& [key, tile] : creatureTiles_) doodads_->removeOwner(kCreatureOwner | uint64_t(key));
    creatureTiles_.clear();
}

void Viewer::updateStreaming() {
    setCreaturesShown(showCreatures_);
    const glm::vec2 cam(camera_.position.x, camera_.position.z);
    auto tileDistance = [&](int key) {
        const glm::vec2 center((float(key % kMapTiles) + 0.5f) * kTileSize, (float(key / kMapTiles) + 0.5f) * kTileSize);
        return glm::distance(cam, center);
    };
    const float unloadDistance = (float(viewRadius_) + 1.5f) * kTileSize;

    for (auto& loaded : streamer_->takeReady())
        if (loaded.tile) pendingTiles_.emplace_back(loaded.key, std::move(*loaded.tile));
    if (!riverFlowApplied_ && riverFlow_)
        if (auto flow = riverFlow_->field()) {
            terrain_->applyRiverFlow(*flow);
            riverFlowApplied_ = true;
            std::printf("Courant des rivières : %d nappes courantes sur %d, %.1f s\n", flow->stats.flowingRegions,
                        flow->stats.regions, flow->stats.seconds);
        }

    // Les plus proches d'abord, et un nombre limité par frame (chaque tuile = 4 Mo de masques).
    std::sort(pendingTiles_.begin(), pendingTiles_.end(),
              [&](const auto& a, const auto& b) { return tileDistance(a.first) < tileDistance(b.first); });
    int budget = 8;
    std::erase_if(pendingTiles_, [&](auto& pending) {
        if (tileDistance(pending.first) > unloadDistance) {
            streamer_->forget(pending.first);
            return true;
        }
        if (budget <= 0) {
            // Pas finalisée cette frame, mais ses textures sont déjà demandées.
            for (uint32_t id : pending.second.diffuseTextures) textures_->diffuse(id);
            return false;
        }
        if (!finalizeTile(pending.first, pending.second)) return false;
        --budget;
        return true;
    });

    // Décharge les tuiles trop lointaines (avec une marge pour éviter les allers-retours).
    for (int key : terrain_->residentKeys())
        if (tileDistance(key) > unloadDistance) {
            terrain_->remove(key);
            wmos_->removeTile(key);
            doodads_->removeOwner(uint64_t(key));
            doodads_->removeOwner(kCreatureOwner | uint64_t(key));
            creatureTiles_.erase(key);
            doodads_->removeGroundLayer(uint64_t(key));
            groundSources_.erase(key);
            groundState_.erase(key);
            collision_->terrain().remove(key);
            collision_->remove(CollisionWorld::kWaterKey | uint64_t(key));
            tileAreas_.erase(key);
            shadows_->remove(key);
            streamer_->forget(key);
        }

    // Créatures des tuiles chargées proches de la caméra (une tuile par frame), retirées en s'éloignant.
    std::erase_if(creatureTiles_, [&](const auto& entry) {
        if (tileDistance(entry.first) <= kCreatureTileRemove * kTileSize) return false;
        doodads_->removeOwner(kCreatureOwner | uint64_t(entry.first));
        return true;
    });
    // Seulement une fois le monde montré (le chargement n'attend pas leurs modèles), la tuile la plus
    // proche d'abord.
    if (creaturesShown_ && !loading_) {
        int nearest = -1;
        auto consider = [&](int key) {
            if (tileDistance(key) < kCreatureTileAdd * kTileSize && !creatureTiles_.contains(key) &&
                (nearest < 0 || tileDistance(key) < tileDistance(nearest)))
                nearest = key;
        };
        if (wdt_ && wdt_->globalWmo) {
            // Donjon sans terrain (un seul bâtiment, chargé d'emblée) : les tuiles autour de la caméra,
            // découpage dans lequel les créatures sont rangées.
            const int cx = int(std::floor(cam.x / kTileSize)), cy = int(std::floor(cam.y / kTileSize));
            for (int y = cy - 2; y <= cy + 2; ++y)
                for (int x = cx - 2; x <= cx + 2; ++x)
                    if (x >= 0 && y >= 0 && x < kMapTiles && y < kMapTiles) consider(tileKey(x, y));
        } else {
            for (int key : terrain_->residentKeys()) consider(key);
        }
        if (nearest >= 0) addCreatures(nearest);
    }

    // Herbes : semées pour les tuiles à portée (distance des herbes + demi-diagonale d'une tuile),
    // libérées au-delà (avec une marge).
    for (auto& [key, layer] : groundSeeder_->takeReady())
        if (groundState_[key] == 1 && groundSources_.contains(key)) {
            doodads_->addGroundLayer(uint64_t(key), std::move(layer));
            groundState_[key] = 2;
        }
    const float groundReach = groundDistance_ + kTileSize * 0.71f;
    for (const auto& [key, source] : groundSources_) {
        int& state = groundState_[key];
        const float d = tileDistance(key);
        if (ground_ && state == 0 && d < groundReach) {
            groundSeeder_->request(key, source);
            state = 1;
        } else if (state != 0 && (!ground_ || d > groundReach + 100.0f)) {
            doodads_->removeGroundLayer(uint64_t(key));
            state = 0;  // un semis encore en cours sera ignoré
        }
    }

    // Demande les tuiles du disque de vue, les plus proches d'abord.
    const int cx = int(std::floor(cam.x / kTileSize)), cy = int(std::floor(cam.y / kTileSize));
    std::vector<std::pair<float, int>> wanted;
    for (int y = cy - viewRadius_; y <= cy + viewRadius_; ++y)
        for (int x = cx - viewRadius_; x <= cx + viewRadius_; ++x) {
            if (x < 0 || y < 0 || x >= kMapTiles || y >= kMapTiles || !wdt_->tile(x, y).present) continue;
            const int key = tileKey(x, y);
            const float d = tileDistance(key);
            if (d <= (float(viewRadius_) + 0.5f) * kTileSize) wanted.emplace_back(d, key);
        }
    std::sort(wanted.begin(), wanted.end());
    std::vector<int> keys;
    keys.reserve(wanted.size());
    for (const auto& [d, key] : wanted) keys.push_back(key);
    streamer_->setWanted(keys);
}

void Viewer::drawCreatureLabels() {
    if (!creatureLabels_ || !creaturesShown_ || !creatures_ || (options_.ambianceOff & 8)) return;
    constexpr float kRange = 60.0f;  // yards
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    if (screen.x <= 0.0f || screen.y <= 0.0f) return;
    const glm::mat4 viewProj = camera_.projection(screen.x / screen.y, 1000.0f) * camera_.view();

    struct Label {
        float x, y, distance, alpha;
        const char* name;
        std::string level;
        ImU32 levelColor;
        ImVec2 nameSize, levelSize;
        float left, right, top, bottom;  // rectangle à l'écran, une fois placé
    };
    std::vector<Label> labels;
    // Police vectorielle agrandie (la police de l'interface, en pixels, devient floue à l'échelle).
    ImFont* font = gui_->scalableFont() ? gui_->scalableFont() : ImGui::GetFont();
    constexpr float kNameSize = 18.0f, kLevelSize = 16.0f;
    static const char* const kRanks[] = {"", " Elite", " Rare Elite", " Boss", " Rare"};
    for (const auto& [key, tile] : creatureTiles_)
        for (const auto& [instance, index] : tile.labeled) {
            const auto top = doodads_->instanceTop(instance);
            if (!top) continue;
            const glm::vec3 anchor = *top + glm::vec3(0.0f, 0.4f, 0.0f);
            const glm::vec3 toLabel = anchor - camera_.position;
            const float distance = glm::length(toLabel);
            if (distance > kRange || distance < 0.5f) continue;
            const glm::vec4 clip = viewProj * glm::vec4(anchor, 1.0f);
            if (clip.w <= 0.0f) continue;
            const glm::vec2 ndc = glm::vec2(clip) / clip.w;
            if (std::abs(ndc.x) > 1.1f || std::abs(ndc.y) > 1.1f) continue;
            // Caché derrière un mur, le sol ou un bâtiment.
            if (auto hit = collision_->raycast(camera_.position, toLabel / distance, distance);
                hit && hit->distance < distance - 0.5f)
                continue;
            const CreatureSpawn& s = creatures_->spawns()[index];
            const CreatureTemplate* t = creatures_->findTemplate(s.entry);
            if (!t) continue;
            // Niveau tiré dans la plage du modèle, comme le serveur, mais stable pour un même spawn.
            const int span = std::max(int(t->levelMax) - int(t->levelMin), 0);
            const int lvl = int(t->levelMin) + int(s.guid % uint32_t(span + 1));
            Label l;
            l.x = (ndc.x * 0.5f + 0.5f) * screen.x;
            l.y = (ndc.y * 0.5f + 0.5f) * screen.y;
            l.distance = distance;
            l.alpha = 1.0f - glm::smoothstep(kRange * 0.75f, kRange, distance);
            l.name = t->name;
            l.level = std::string("Level ") + (t->rank == 3 ? std::string("??") : std::to_string(lvl)) +
                      (t->rank < 5 ? kRanks[t->rank] : "");
            l.levelColor = t->rank == 3   ? IM_COL32(255, 110, 90, 255)
                           : t->rank != 0 ? IM_COL32(255, 205, 70, 255)
                                          : IM_COL32(200, 200, 200, 255);
            l.nameSize = font->CalcTextSizeA(kNameSize, FLT_MAX, 0.0f, l.name);
            l.levelSize = font->CalcTextSizeA(kLevelSize, FLT_MAX, 0.0f, l.level.c_str());
            labels.push_back(std::move(l));
        }

    // Placement : les plus proches d'abord ; une étiquette qui en chevauche une déjà placée remonte
    // au-dessus d'elle (groupes serrés).
    std::sort(labels.begin(), labels.end(), [](const Label& a, const Label& b) { return a.distance < b.distance; });
    for (size_t i = 0; i < labels.size(); ++i) {
        Label& l = labels[i];
        const float w = std::max(l.nameSize.x, l.levelSize.x) + 4.0f, h = l.nameSize.y + l.levelSize.y + 1.0f;
        l.left = l.x - w * 0.5f;
        l.right = l.x + w * 0.5f;
        l.bottom = l.y;
        l.top = l.y - h;
        for (bool moved = true; moved;) {
            moved = false;
            for (size_t j = 0; j < i; ++j) {
                const Label& o = labels[j];
                if (l.right <= o.left || l.left >= o.right || l.bottom <= o.top || l.top >= o.bottom) continue;
                l.bottom = o.top;
                l.top = l.bottom - h;
                moved = true;
            }
        }
    }

    // Dessin : les plus lointaines d'abord, les proches par-dessus.
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    auto text = [&](float fontSize, float cx, float y, ImU32 color, float alpha, const char* s, ImVec2 size) {
        const ImVec2 p(std::round(cx - size.x * 0.5f), std::round(y));
        const ImU32 shadow = IM_COL32(0, 0, 0, int(220 * alpha));
        draw->AddText(font, fontSize, ImVec2(p.x + 1.0f, p.y + 1.0f), shadow, s);
        draw->AddText(font, fontSize, ImVec2(p.x + 1.5f, p.y + 1.5f), shadow, s);
        draw->AddText(font, fontSize, p, (color & ~IM_COL32_A_MASK) | (ImU32(255 * alpha) << IM_COL32_A_SHIFT), s);
    };
    for (auto it = labels.rbegin(); it != labels.rend(); ++it) {
        text(kNameSize, it->x, it->top, IM_COL32(255, 255, 255, 255), it->alpha, it->name, it->nameSize);
        text(kLevelSize, it->x, it->top + it->nameSize.y + 1.0f, it->levelColor, it->alpha, it->level.c_str(),
             it->levelSize);
    }
}

void Viewer::drawGui() {
    if (!showGui_) return;
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(10, 10), ImGuiCond_FirstUseEver);
    ImGui::Begin("Forever Wander", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::Text("%s", context_->deviceName().c_str());
    ImGui::Text("%.0f FPS (%.2f ms)", io.Framerate, 1000.0f / std::max(io.Framerate, 1.0f));
    ImGui::Separator();

    if (ImGui::BeginCombo("Map", maps_[size_t(mapIndex_)].name.c_str(), ImGuiComboFlags_HeightLarge)) {
        // Groupées par catégorie (le catalogue est trié ainsi) : continents, donjons, raids, champs de bataille.
        for (int i = 0; i < int(maps_.size()); ++i) {
            const MapInfo& m = maps_[size_t(i)];
            if (i == 0 || maps_[size_t(i - 1)].kind != m.kind) ImGui::SeparatorText(mapKindLabel(m.kind));
            ImGui::PushID(i);
            if (ImGui::Selectable(m.name.c_str(), i == mapIndex_) && i != mapIndex_) loadMap(i, std::nullopt);
            if (i == mapIndex_) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }

    const glm::vec3 w = toWow(camera_.position);
    const int tx = int(std::floor(camera_.position.x / kTileSize));
    const int ty = int(std::floor(camera_.position.z / kTileSize));
    ImGui::Text("Position: %.1f  %.1f  %.1f", w.x, w.y, w.z);
    ImGui::Text("Tile: %d_%d", tx, ty);
    ImGui::InputFloat3("##teleport", teleport_, "%.1f");
    ImGui::SameLine();
    if (ImGui::Button("Go")) camera_.position = fromWow(glm::vec3(teleport_[0], teleport_[1], teleport_[2]));
    ImGui::Separator();

    bool characterMode = characterMode_;
    if (ImGui::Checkbox("Character mode (F1)", &characterMode)) setCharacterMode(characterMode);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(150.0f);
    if (ImGui::BeginCombo("Mount", kMounts[mount_].name)) {
        for (int i = 0; i < kMountCount; ++i)
            if (ImGui::Selectable(kMounts[i].name, i == mount_)) mount_ = i;
        ImGui::EndCombo();
    }
    if (characterMode_) {
        if (!characterPlaced_) {
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Mount: waiting for the world to load");
        } else {
            const glm::vec3 c = toWow(character_.position);
            if (character_.flying)
                ImGui::Text("Mount: %.1f  %.1f  %.1f (flying, altitude %.1f yd%s)", c.x, c.y, c.z,
                            character_.altitude, character_.blocked ? ", wall" : "");
            else
                ImGui::Text("Mount: %.1f  %.1f  %.1f (on the ground%s)", c.x, c.y, c.z, character_.blocked ? ", wall" : "");
            char label[48];
            std::snprintf(label, sizeof(label), "x%.2f (%.1f yd/s)", character_.speedFactor,
                          Character::kFlySpeed * character_.speedFactor);
            ImGui::SliderFloat("Character speed (+/-)", &character_.speedFactor, 0.25f, 16.0f, label,
                               ImGuiSliderFlags_Logarithmic);
        }
        if (!characterMessage_.empty()) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "%s", characterMessage_.c_str());
    }
    ImGui::Separator();

    ImGui::SliderInt("View distance (tiles)", &viewRadius_, 1, 12);
    ImGui::SliderFloat("Camera speed", &speed_, 2.0f, 5000.0f, "%.0f yd/s", ImGuiSliderFlags_Logarithmic);
    ImGui::Checkbox("Textures", &textured_);
    ImGui::SameLine();
    ImGui::Checkbox("Fog", &fog_);
    ImGui::SameLine();
    ImGui::Checkbox("Water", &water_);
    ImGui::SameLine();
    ImGui::Checkbox("Buildings", &buildings_);
    ImGui::SameLine();
    ImGui::Checkbox("Doodads", &showDoodads_);
    if (creatures_ && creatureDisplays_) {
        ImGui::SameLine();
        ImGui::Checkbox("Creatures", &showCreatures_);
        if (ImGui::IsItemHovered()) {
            int count = 0, moving = 0;
            for (const auto& [key, tile] : creatureTiles_) {
                count += tile.count;
                moving += int(tile.moving.size());
            }
            ImGui::SetTooltip("%d creatures around (VMaNGOS spawns), %d of them wander or patrol, %d walking now",
                              count, moving, creaturesWalking_);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Movement", &creatureMotion_);
        ImGui::SameLine();
        ImGui::Checkbox("Names", &creatureLabels_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Name, level and rank (elite, rare, boss) above nearby creatures");
    }
    ImGui::SliderFloat("Time", &hours_, 0.0f, 24.0f, "%.1f h");
    ImGui::SameLine();
    ImGui::Checkbox("Cycle", &dayCycle_);
    if (context_->wireframeSupported()) {
        ImGui::SameLine();
        ImGui::Checkbox("Wireframe", &wireframe_);
    }
    ImGui::Checkbox("Terrain shadows", &terrainShadows_);
    ImGui::SameLine();
    ImGui::Checkbox("Cast shadows", &castShadows_);
    ImGui::SameLine();
    ImGui::Checkbox("Glows", &glows_);
    ImGui::SameLine();
    ImGui::Checkbox("Bloom", &bloom_);
    if (bloom_) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        ImGui::SliderFloat("Intensity", &bloomIntensity_, 0.0f, 2.0f, "%.2f");
    }
    if (castShadows_) {
        ImGui::SetNextItemWidth(200.0f);
        ImGui::SliderFloat("Shadow distance", &shadowDistance_, 300.0f, 1200.0f, "%.0f yd");
    }
    ImGui::Checkbox("God rays", &godRays_);
    if (godRays_) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        ImGui::SliderFloat("Rays", &rayIntensity_, 0.0f, 3.0f, "%.2f");
    }
    ImGui::SameLine();
    ImGui::Checkbox("Atmosphere (haze, sun glow)", &atmosphere_);
    ImGui::SameLine();
    ImGui::Checkbox("Color grading", &colorGrading_);
    ImGui::Checkbox("Animations", &animations_);
    ImGui::SameLine();
    ImGui::Checkbox("Particles", &particles_);
    ImGui::SameLine();
    ImGui::Checkbox("Clouds", &clouds_);
    ImGui::SameLine();
    ImGui::Checkbox("Lights", &localLights_);
    ImGui::SameLine();
    ImGui::Checkbox("Roofs", &skyOcclusion_);
    ImGui::Checkbox("Grass", &ground_);
    if (ground_) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        ImGui::SliderInt("Density", &groundDensity_, 16, 256);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        if (ImGui::SliderFloat("Range", &groundDistance_, 20.0f, 500.0f, "%.0f yd"))
            groundFade_ = std::min(groundFade_, groundDistance_);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        ImGui::SliderFloat("Fade", &groundFade_, 10.0f, groundDistance_, "%.0f yd");
    }
    if (audio_ && audio_->ok()) {
        ImGui::Checkbox("Sound", &sound_);
        for (auto [label, value] : {std::pair{"Master", &volumeMaster_}, std::pair{"Music", &volumeMusic_},
                                    std::pair{"Ambience", &volumeAmbience_}, std::pair{"Effects", &volumeEffects_}}) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(60.0f);
            ImGui::SliderFloat(label, value, 0.0f, 1.0f, "%.2f");
        }
        const AudioPlayer::Status st = audio_->status();
        if (st.musicFile)
            ImGui::Text("Area %u: music %u, ambience %u", currentArea_, st.musicFile, st.ambienceFile);
        else
            ImGui::Text("Area %u: silence (%.0f s until the next track), ambience %u", currentArea_,
                        double(st.silenceLeft), st.ambienceFile);
        ImGui::Text("Positional sounds: %d sources in range, %d loops, %d one-shots", soundScene_->audibleSources(),
                    st.loops, st.oneShots);
        if (st.failedFiles) {
            ImGui::SameLine();
            ImGui::Text("(%d unreadable files)", st.failedFiles);
        }
    }
    const TerrainStats& stats = terrain_->stats();
    ImGui::Text("Tiles: %d loaded, %d visible (%d with liquid), %zu queued", stats.residentTiles,
                stats.drawnTiles, stats.drawnWaterTiles, streamer_->queuedCount());
    ImGui::Text("Triangles: %.2f M", double(stats.drawnTriangles) / 1e6);
    const WmoStats& wmoStats = wmos_->stats();
    ImGui::Text("Buildings: %d visible / %d, %d models (%d loading), %.2f M triangles",
                wmoStats.drawnInstances, wmoStats.instances, wmoStats.models, wmoStats.loadingModels,
                double(wmoStats.drawnTriangles) / 1e6);
    const M2Stats& m2Stats = doodads_->stats();
    ImGui::Text("Doodads: %d visible / %d, %d models (%d loading)", m2Stats.drawnInstances,
                m2Stats.instances, m2Stats.models, m2Stats.loadingModels);
    ImGui::Text("         %d draw calls (+%d effects), %.2f M triangles, CPU %.2f ms", m2Stats.drawCalls,
                m2Stats.drawnEffects, double(m2Stats.drawnTriangles) / 1e6, m2Stats.cpuMs);
    if (ground_)
        ImGui::Text("Grass: %.2f M drawn / %.2f M seeded, %d draw calls", m2Stats.groundInstances / 1e6,
                    double(m2Stats.groundStored) / 1e6, m2Stats.groundDrawCalls);
    if (castShadows_ && shadowMap_->enabled())
        ImGui::Text("Cast shadows: %d doodads, %.2f M building triangles (4 cascades), CPU %.2f ms",
                    m2Stats.shadowInstances, double(wmos_->stats().shadowTriangles) / 1e6, m2Stats.shadowCpuMs);
    ImGui::Text("Animation: %d models, %d bone matrices; particles: %d (%d emitters), CPU %.2f ms",
                m2Stats.animatedModels, m2Stats.bones, m2Stats.particles, m2Stats.particleSystems, m2Stats.particleCpuMs);
    ImGui::Text("CPU (ms): streaming %.2f, models %.2f, GPU wait %.2f, render %.2f (creatures %.2f), present %.2f",
                timings_[0], timings_[1], timings_[2], timings_[3], creatureMs_, timings_[4]);
    ImGui::Text("Textures: %zu loaded, %zu pending", textures_->loadedCount(), textures_->pendingCount());
    if (options_.validation) ImGui::Text("Validation messages: %u", context_->validationMessages());
    ImGui::Separator();
    if (characterMode_ && characterPlaced_) {
        ImGui::TextDisabled("Z / S: forward, back   Q / D: strafe   A / E: turn   Space / Ctrl: up, down   Shift: x4 in flight");
        ImGui::TextDisabled("Hold right mouse: turn the camera   Both buttons: move forward   Wheel: zoom");
        ImGui::TextDisabled("Gamepad: left stick move   right stick camera   A / B: take off, land   RB / LB: up, down   RT: faster   LT: dive");
        ImGui::TextDisabled("F1: back to free camera   Esc: settings   F11: fullscreen   F12: screenshot");
    } else {
        ImGui::TextDisabled("ZQSD: move   Space / Ctrl: up / down");
        ImGui::TextDisabled("Hold right mouse: look around   Shift: x5   Wheel or + / -: speed");
        ImGui::TextDisabled(characterMode_ ? "F1: leave character mode   Esc: settings   F11: fullscreen   F12: screenshot"
                                           : "F1: character mode   Esc: settings   F11: fullscreen   F12: screenshot");
    }
    ImGui::Separator();
    if (ImGui::Button("Exit", ImVec2(80.0f, 0.0f))) running_ = false;
    ImGui::End();
}

size_t Viewer::loadingRemaining() const {
    // Travail en attente, pondéré grossièrement par son coût : une tuile (relief, textures du sol,
    // placements) vaut bien plus qu'un modèle ou une texture.
    return (streamer_->pendingCount() + pendingTiles_.size()) * 20 + wmos_->pendingCount() * 5 +
           doodads_->pendingCount() + textures_->pendingCount();
}

void Viewer::updateLoading(float dt) {
    if (!loading_) {
        revealFade_ = std::max(0.0f, revealFade_ - dt * 2.5f);
        return;
    }
    loadingTime_ += dt;
    const size_t remaining = loadingRemaining();
    // Avancement de chaque étape (fait / demandé), pondéré par sa durée habituelle.
    auto part = [](size_t pending, size_t done) { return pending + done > 0 ? float(done) / float(pending + done) : 0.0f; };
    const size_t tilesPending = streamer_->pendingCount() + pendingTiles_.size();
    const size_t wmoPending = wmos_->pendingCount(), m2Pending = doodads_->pendingCount();
    const float target = 0.35f * part(tilesPending, terrain_->residentKeys().size()) +
                         0.20f * part(wmoPending, wmos_->modelCount() - wmoPending) +
                         0.30f * part(m2Pending, doodads_->modelCount() - m2Pending) +
                         0.15f * part(textures_->pendingCount(), textures_->loadedCount());
    // Progression lissée, qui ne recule pas quand de nouvelles demandes arrivent (décor d'un bâtiment
    // chargé, textures d'un modèle lu).
    loadingShown_ = std::max(loadingShown_, loadingShown_ + (target - loadingShown_) * std::min(1.0f, dt * 4.0f));
    // Tout est prêt : tuiles, bâtiments, modèles et textures, ombres du relief, et l'oiseau posé et libre.
    // (Au premier frame rien n'est encore demandé : le sol sous la caméra doit aussi être connu.)
    const bool ground = (wdt_ && wdt_->globalWmo) || collision_->covers(camera_.position.x, camera_.position.z);
    const bool character = !characterMode_ || (characterPlaced_ && !waitForWorld_);
    const bool ready = ground && remaining == 0 && streamer_->idle() && (!terrainShadows_ || shadows_->idle()) && character;
    loadingReadyFrames_ = ready ? loadingReadyFrames_ + 1 : 0;
    // Quelques images de suite (une demande peut arriver juste après) ; au pire, le monde est montré
    // au bout de kLoadingTimeout même si quelque chose traîne.
    constexpr float kLoadingTimeout = 120.0f;
    if (loadingReadyFrames_ >= 5 || loadingTime_ > kLoadingTimeout) {
        loading_ = false;
        revealFade_ = 1.0f;
        std::printf("Monde chargé en %.1f s%s\n", loadingTime_, ready ? "" : " (délai dépassé)");
    }
}

void Viewer::drawLoadingScreen() {
    if (!loading_ && revealFade_ <= 0.0f) return;
    const float alpha = loading_ ? 1.0f : revealFade_;
    // Couleurs directes : GetColorU32 appliquerait la transparence du panneau (style.Alpha).
    auto color = [&](float r, float g, float b) { return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, alpha)); };
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(ImVec2(0.0f, 0.0f), size, color(0.0f, 0.0f, 0.0f));

    // Barre centrée, proportionnée à la fenêtre ; texte agrandi en conséquence.
    const float width = std::clamp(size.x * 0.32f, 240.0f, 900.0f);
    const float height = std::max(8.0f, size.y * 0.012f);
    const ImVec2 min((size.x - width) * 0.5f, (size.y - height) * 0.5f);
    const ImVec2 max(min.x + width, min.y + height);
    const float rounding = height * 0.5f;
    const float progress = loading_ ? loadingShown_ : 1.0f;
    draw->AddRectFilled(min, max, color(0.12f, 0.12f, 0.14f), rounding);
    if (progress > 0.0f)
        draw->AddRectFilled(min, ImVec2(min.x + std::max(width * progress, height), max.y), color(0.86f, 0.66f, 0.28f), rounding);
    draw->AddRect(min, max, color(0.35f, 0.32f, 0.28f), rounding);

    ImFont* font = ImGui::GetFont();
    const float titleSize = std::max(ImGui::GetFontSize(), size.y * 0.022f);
    const float detailSize = std::max(ImGui::GetFontSize(), size.y * 0.014f);
    auto centered = [&](float fontSize, float y, ImU32 c, const char* text) {
        const ImVec2 extent = font->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, text);
        draw->AddText(font, fontSize, ImVec2((size.x - extent.x) * 0.5f, y), c, text);
    };
    char title[64];
    std::snprintf(title, sizeof(title), "Loading world  %d %%", int(progress * 100.0f + 0.5f));
    centered(titleSize, min.y - titleSize * 1.8f, color(0.92f, 0.90f, 0.86f), title);
    if (loading_) {
        char detail[160];
        std::snprintf(detail, sizeof(detail), "Terrain %zu   Buildings %zu   Models %zu   Textures %zu",
                      streamer_->pendingCount() + pendingTiles_.size(), wmos_->pendingCount(), doodads_->pendingCount(),
                      textures_->pendingCount());
        centered(detailSize, max.y + detailSize * 1.2f, color(0.55f, 0.55f, 0.58f), detail);
    }
}

int Viewer::run() {
    auto last = std::chrono::steady_clock::now();
    while (running_) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) handleEvent(event);

        const auto now = std::chrono::steady_clock::now();
        const float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
        last = now;

        using Clock = std::chrono::steady_clock;
        auto ms = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<float, std::milli>(b - a).count(); };
        const auto t0 = Clock::now();
        updateCamera(dt);
        if (dayCycle_) hours_ = std::fmod(hours_ + dt * 24.0f / 360.0f, 24.0f);
        updateStreaming();
        updateSound();
        const auto t1 = Clock::now();
        wmos_->update();
        doodads_->update();
        const auto t2 = Clock::now();
        timings_[0] = ms(t0, t1);
        timings_[1] = ms(t1, t2);
        updateLoading(dt);

        // Capture automatique (--capture) : une fois toutes les tuiles visibles chargées.
        if (!options_.capturePath.empty() && pendingScreenshot_.empty()) {
            const bool idle = streamer_->idle() && pendingTiles_.empty() && wmos_->idle() && doodads_->idle() &&
                              textures_->pendingCount() == 0 && (!terrainShadows_ || shadows_->idle());
            idleFrames_ = idle ? idleFrames_ + 1 : 0;
            // 90 images : le compteur de FPS (moyenne glissante) ne reflète plus le chargement.
            // --autowalk : on laisse marcher 10 s de plus.
            if (idleFrames_ == (options_.autoWalk ? 600 : options_.captureFrames)) pendingScreenshot_ = options_.capturePath;
        }

        gui_->newFrame();
        if (!loading_) drawCreatureLabels();
        if (!loading_) drawGui();
        drawLoadingScreen();

        const auto t3 = Clock::now();
        auto frame = context_->beginFrame();
        const auto t4 = Clock::now();
        timings_[2] = ms(t3, t4);
        if (!frame) {
            ImGui::EndFrame();
            SDL_Delay(10);
            continue;
        }

        const float aspect = float(frame->extent.width) / float(frame->extent.height);
        const float viewEnd = (float(viewRadius_) - 0.25f) * kTileSize;

        // Éclairage du lieu et de l'heure (tables du jeu), soleil, brouillard.
        const MapInfo& map = maps_[size_t(mapIndex_)];
        const LightingState light =
            lighting_ ? lighting_->sample(map.mapId, toWow(camera_.position), hours_) : LightingState{};
        const glm::vec3 sun = sunDirection(hours_);
        float fogEnd = viewEnd;
        if (light.fogEnd > 10.0f) fogEnd = std::min(fogEnd, light.fogEnd);
        // Début = fin x FogScaler ; négatif (forêts sombres, marais) : voile dès la caméra.
        const float fogStart = fogEnd * std::clamp(light.fogScaler, -1.0f, 0.9f);

        TerrainDrawParams params;
        params.viewProj = camera_.projection(aspect, viewEnd + 4000.0f) * camera_.view();
        params.nearPlane = camera_.nearPlane;
        params.farPlane = viewEnd + 4000.0f;
        {
            const glm::mat4 view = camera_.view();
            params.cameraRight = glm::vec3(view[0][0], view[1][0], view[2][0]);
            params.cameraUp = glm::vec3(view[0][1], view[1][1], view[2][1]);
        }
        lastViewProj_ = params.viewProj;
        params.cameraPos = camera_.position;
        params.sunDirection = lightDirection(hours_);  // lumière du jeu, distincte du soleil visible
        params.visibleSun = sun;                        // reflet du soleil sur l'eau
        params.fogColor = light.skyFog;
        params.fogStart = fog_ ? fogStart : 1e9f;
        params.fogEnd = fog_ ? fogEnd : 2e9f;
        params.atmosphere = fog_ && atmosphere_ ? 1.0f : 0.0f;
        // Caméra sous un liquide : brouillard court, couleur du liquide.
        bool underwater = false;
        if (auto under = collision_->waterSurface(camera_.position.x, camera_.position.z, camera_.position.y);
            under && under->height > camera_.position.y) {
            switch (under->kind) {
            case LiquidKind::Magma: params.fogColor = {0.55f, 0.12f, 0.02f}; params.fogEnd = 8.0f; break;
            case LiquidKind::Slime: params.fogColor = {0.10f, 0.25f, 0.02f}; params.fogEnd = 15.0f; break;
            case LiquidKind::Ocean: params.fogColor = light.oceanFar; params.fogEnd = 45.0f; break;
            default: params.fogColor = light.riverFar; params.fogEnd = 35.0f; break;
            }
            params.fogStart = 0.0f;
            params.atmosphere = 0.0f;
            underwater = true;
        }
        // Brouillard de hauteur (fog.glsl, kFogHeight) : dense au sol ou sur l'eau sous la caméra, il
        // s'éclaircit en altitude ; les objets restent visibles d'autant plus loin.
        params.cullDistance = params.fogEnd;
        if (!underwater && fog_) {
            const glm::vec3& c = camera_.position;
            // Relief seul (la cime des arbres ou un toit sous la caméra feraient sauter le brouillard),
            // altitude lissée sur une seconde environ : ni scintillement ni objets qui clignotent au loin.
            if (auto ground = collision_->terrainHeight(c.x, c.z)) {
                float floor = *ground;
                if (auto water = collision_->waterSurface(c.x, c.z, floor); water && water->height < c.y)
                    floor = std::max(floor, water->height);
                const float target = std::max(c.y - floor, 0.0f);
                fogAltitude_ = fogAltitude_ < 0.0f ? target : fogAltitude_ + (target - fogAltitude_) * std::min(dt * 1.5f, 1.0f);
            }
            params.fogAltitude = std::max(fogAltitude_, 0.0f);
            constexpr float kFogHeight = 60.0f;
            params.cullDistance = std::min(viewEnd, params.fogEnd / std::max(std::exp(-params.fogAltitude / kFogHeight), 1e-3f));
        }
        params.sunColor = light.direct;
        params.ambientColor = light.ambient;
        params.skyColor = light.skyMiddle;
        params.riverClose = light.riverClose;
        params.riverFar = light.riverFar;
        params.oceanClose = light.oceanClose;
        params.oceanFar = light.oceanFar;
        params.wireframe = wireframe_;
        params.terrainShadows = terrainShadows_;
        // Ombres du relief : recalculées en fond quand la lumière a tourné.
        shadows_->update(params.sunDirection, camera_.position);
        for (auto& result : shadows_->takeResults()) {
            const uint32_t slot = textures_->createTerrainShadow(result.rg, TerrainShadows::kSize);
            if (!terrain_->setShadow(result.key, slot)) textures_->releaseAlphaArray(slot);
        }
        params.textured = textured_;
        params.water = water_;
        // Ombres portées : cascades autour de la caméra, jusqu'au brouillard au plus.
        ShadowMap::View shadowView{camera_.position, camera_.forward(), camera_.fovY, aspect, params.sunDirection,
                                   std::min(params.cullDistance, viewEnd), shadowDistance_, castShadows_ && !wireframe_,
                                   skyOcclusion_ && !wireframe_};
        // Lumières des bâtiments (torches, lanternes) : les plus proches de la caméra.
        frameLights_.clear();
        if (localLights_ && buildings_) {
            wmos_->collectLights(camera_.position, kLightRadius, frameLights_);
            if (frameLights_.size() > ShadowMap::kMaxLights) {
                std::partial_sort(frameLights_.begin(), frameLights_.begin() + ShadowMap::kMaxLights, frameLights_.end(),
                                  [&](const PointLight& a, const PointLight& b) {
                                      return glm::distance(a.position, camera_.position) - a.attenEnd <
                                             glm::distance(b.position, camera_.position) - b.attenEnd;
                                  });
                frameLights_.resize(ShadowMap::kMaxLights);
            }
        }
        shadowMap_->setLights(frameLights_);
        shadowMap_->update(shadowView);
        params.shadowSet = shadowMap_->descriptorSet();
        params.time = float(SDL_GetTicks()) / 1000.0f;
        // Surface des liquides : image courante de l'animation du jeu (15 par seconde). Toutes les images
        // sont demandées d'avance ; tant que la courante n'est pas prête, la précédente reste affichée.
        for (size_t k = 0; k < 4; ++k) {
            const auto& frames = liquidFrames_[k];
            if (frames.empty() || !textured_) continue;
            for (uint32_t fdid : frames) (void)textures_->diffuse(fdid);
            if (auto slot = textures_->diffuse(frames[size_t(params.time * 15.0f) % frames.size()]))
                liquidSlots_[k] = *slot;
            params.liquidSlots[k] = liquidSlots_[k];
        }
        doodads_->setFeatures(animations_, glows_, particles_);
        doodads_->setGroundEffects(ground_, float(groundDensity_) / float(kGroundDensityMax), groundDistance_, groundFade_);
        updateBird();
        {
            const auto c0 = Clock::now();
            updateCreatures(dt);
            creatureMs_ = ms(c0, Clock::now());
        }

        const float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};  // recouvert par le ciel
        textures_->recordUploads(frame->cmd);
        shadowMap_->record(frame->cmd, [&](VkCommandBuffer cmd, const ShadowCascade& cascade) {
            terrain_->drawShadow(cmd, cascade);
            if (cascade.index == ShadowMap::kSkyLayer) {  // ciel : relief et bâtiments seulement
                if (buildings_) wmos_->drawShadow(cmd, cascade, textured_);
                return;
            }
            if (buildings_) wmos_->drawShadow(cmd, cascade, textured_);
            if (showDoodads_) doodads_->drawShadow(cmd, cascade, params);
        });
        context_->beginRendering(*frame, clear);
        // Ciel : rotation seule de la caméra (avec la position, à ~20 000 yards de l'origine, les
        // directions reconstruites en flottants 32 bits tremblaient de quelques pixels en se déplaçant).
        const glm::mat4 skyViewProj = camera_.projection(aspect, viewEnd + 4000.0f) *
                                      glm::lookAtRH(glm::vec3(0.0f), camera_.forward(), glm::vec3(0, 1, 0));
        sky_->draw(frame->cmd, skyViewProj, glm::vec3(0.0f), sun, light, params.time, clouds_ && !wireframe_);
        terrain_->draw(frame->cmd, params);
        if (buildings_) wmos_->draw(frame->cmd, params);
        if (showDoodads_) doodads_->draw(frame->cmd, params);
        if (showDoodads_) doodads_->drawGround(frame->cmd, params);
        // Copie de la scène : les liquides la lisent (réfraction, reflets, berges), les rayons du soleil
        // sa profondeur (ciel).
        if (params.water || godRays_) {
            context_->endRendering(*frame);
            context_->copyScene(*frame);
            context_->resumeRendering(*frame);
        }
        terrain_->drawWater(frame->cmd, params);
        // Effets (cascades, lueurs) fondus dans ce qu'ils touchent : profondeur recopiée avec l'eau.
        const bool softEffects = showDoodads_ && (params.water || godRays_);
        if (softEffects && params.water) {
            context_->endRendering(*frame);
            context_->copyScene(*frame);
            context_->resumeRendering(*frame);
        }
        if (showDoodads_) doodads_->drawEffects(frame->cmd, params, terrain_->sceneSet(), softEffects);
        context_->endRendering(*frame);

        // Bloom et composition dans la swapchain, puis l'interface par-dessus.
        PostProcess::Settings post;
        post.bloom = bloom_;
        post.intensity = bloomIntensity_;
        // Rayons du soleil : position du soleil visible à l'écran ; ils s'éteignent quand il passe
        // derrière la caméra, sous l'horizon, ou loin hors de l'écran, et sous l'eau.
        post.godRays = godRays_ && !underwater;
        if (post.godRays) {
            const glm::vec4 clip = params.viewProj * glm::vec4(camera_.position + sun * 1000.0f, 1.0f);
            if (clip.w > 0.0f) {
                const glm::vec2 uv = glm::vec2(clip) / clip.w * 0.5f + 0.5f;
                const float offscreen = glm::length(glm::max(glm::abs(uv - 0.5f) - 0.5f, 0.0f));
                post.sunU = uv.x;
                post.sunV = uv.y;
                post.sunVisible = glm::smoothstep(-0.02f, 0.12f, sun.y) * (1.0f - glm::smoothstep(0.0f, 0.6f, offscreen)) *
                                  glm::smoothstep(0.0f, 0.3f, clip.w / glm::length(glm::vec3(clip)));
            }
            const glm::vec3 c = light.direct * 0.9f + glm::vec3(0.1f);
            post.sunR = c.r;
            post.sunG = c.g;
            post.sunB = c.b;
            post.rayIntensity = rayIntensity_;
        }
        // Étalonnage des couleurs de la zone et de l'heure (tables du jeu), mélangé sur le CPU quand il change.
        post.grading = colorGrading_;
        if (colorGrading_) {
            std::vector<uint8_t> table;
            if (grading_->build(underwater ? LightingState{}.grading : light.grading, table)) post_->setGradingTable(table);
        }
        post_->record(*frame, post);
        gui_->render(frame->cmd);
        context_->endRendering(*frame);

        const auto t5 = Clock::now();
        timings_[3] = ms(t4, t5);
        const std::string screenshot = std::exchange(pendingScreenshot_, {});
        context_->endFrame(*frame, screenshot);
        timings_[4] = ms(t5, Clock::now());
        if (!screenshot.empty() && screenshot == options_.capturePath) running_ = false;
    }
    if (options_.saveState) saveViewerState();
    return 0;
}

} // namespace wow
