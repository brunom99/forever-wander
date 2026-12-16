#pragma once
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <array>

#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include "app/Camera.hpp"
#include "app/Character.hpp"
#include "formats/Adt.hpp"
#include "render/M2Renderer.hpp"
#include "render/ShadowMap.hpp"
#include "world/LiquidTextures.hpp"
#include "world/CreatureMovement.hpp"
#include "world/Creatures.hpp"
#include "world/Maps.hpp"
#include "world/RiverFlow.hpp"

struct SDL_Window;
struct SDL_Gamepad;
union SDL_Event;

namespace wow {

class CascStorage;
struct Wdt;
class TerrainStreamer;
class VulkanContext;
class Gui;
class TerrainRenderer;
class WmoRenderer;
class M2Renderer;
class SkyRenderer;
class PostProcess;
class ColorGrading;
class ShadowMap;
class CollisionWorld;
class TerrainShadows;
class SavedState;
class Lighting;
class TextureManager;
class AudioPlayer;
class ZoneSoundTable;
class SoundScene;

struct ViewerOptions {
    std::string installPath;  // vide : détection automatique (voir GameLocator)
    std::string product;      // vide : produit préféré parmi ceux installés
    std::string map = "0";  // carte de départ : ID (Map.db2) ou dossier ; 0 = Royaumes de l'Est
    std::optional<glm::vec3> startPosition;  // coordonnées du jeu (nord, ouest, haut)
    float startYawDegrees = 0.0f;
    float timeOfDay = 12.0f;                 // heures (0 à 24)
    float startPitchDegrees = -20.0f;
    int viewRadius = 4;                      // en tuiles
    int width = 1600, height = 900;
    bool validation = false;
    bool vsync = true;
    bool fog = true;
    std::string capturePath;                 // capture automatique une fois la vue chargée, puis quitte
    int captureFrames = 90;                  // images calmes (tout chargé) avant la capture (--capturedelay)
    bool sound = true;                       // musique et ambiance (coupées pendant les captures)
    bool creatureLabels = false;              // --names : nom et niveau au-dessus des créatures
    bool characterMode = false;              // démarre en mode personnage, posé au sol sous la position
    bool autoWalk = false;                   // test : le personnage avance tout seul (avec --character)
    bool autoWalkSprint = false;
    int mount = -1;       // test : monture (index de kMounts), sinon celle de l'état sauvegardé
    bool landed = true;   // premier lancement (sans sauvegarde) : monture posée au sol (--flying : en vol)
    bool showGui = false; // --gui : panneau des réglages ouvert au lancement (fermé par défaut)
    uint32_t ambianceOff = 0;                // tests : 1 = sans ombres du relief, 2 = sans lueurs, 4 = sans bloom, 8 = sans interface, 16 = sans ombres portées, 32 = sans animations, 64 = sans particules, 128 = sans nuages, 256 = sans lumières des bâtiments             // --autosprint : idem, 4 fois plus vite

    // Sauvegarde de l'état (%APPDATA%\ForeverWander\save.ini) : relu au lancement, écrit à la fermeture.
    bool restoreState = true;   // --fresh : ignorer la sauvegarde (elle sera écrite quand même)
    bool saveState = true;      // faux pendant les captures automatiques (tests)
    // Options données explicitement en ligne de commande : elles priment sur la sauvegarde.
    enum : uint32_t {
        kGivenMap = 1, kGivenPos = 2, kGivenYaw = 4, kGivenPitch = 8, kGivenTime = 16, kGivenRadius = 32,
        kGivenSize = 64, kGivenVsync = 128, kGivenFog = 256, kGivenCharacter = 512,
    };
    uint32_t given = 0;
};

class Viewer {
public:
    explicit Viewer(const ViewerOptions& options);
    ~Viewer();
    Viewer(const Viewer&) = delete;
    Viewer& operator=(const Viewer&) = delete;

    int run();

private:
    void loadMap(int index, std::optional<glm::vec3> wowPosition);
    void handleEvent(const SDL_Event& event);
    void updateCamera(float dt);
    void updateStreaming();
    bool finalizeTile(int key, TerrainTile& tile);
    void drawGui();
    // Écran de chargement : recouvre tout jusqu'à ce que le monde autour de la caméra soit prêt.
    size_t loadingRemaining() const;
    void updateLoading(float dt);
    void drawLoadingScreen();
    void setMouseLook(bool enabled);
    // Manette (SDL3) : sticks avec zone morte, gâchettes de 0 à 1 ; tout à zéro sans manette.
    struct PadInput {
        float lx = 0.0f, ly = 0.0f;  // stick gauche (ly > 0 : vers le haut)
        float rx = 0.0f, ry = 0.0f;  // stick droit (ry > 0 : vers le haut)
        float lt = 0.0f, rt = 0.0f;
        bool lb = false, rb = false;
        bool a = false;  // bouton A (bas)
        bool b = false;  // bouton B (droite)
    };
    PadInput readGamepad() const;
    void openGamepad();
    void setCharacterMode(bool enabled);
    void changeSpeed(float factor);
    void restoreView(const SavedState& state);
    void saveViewerState() const;
    void rememberWindowRect();
    void updateCharacter(float dt);
    // Oiseau du mode personnage : instance M2 déplacée à chaque image (retirée hors du mode).
    void updateBird();
    // Créatures d'une tuile chargée (spawns VMaNGOS de la carte), ajoutées aux doodads ; retirées avec
    // la tuile. setCreaturesShown les ajoute ou retire pour toutes les tuiles chargées.
    void addCreatures(int key);
    void setCreaturesShown(bool shown);
    // Modèles virtuels (repos, marche) d'une apparence, déclarés au premier usage ; faux si elle n'est
    // pas affichable.
    bool prepareCreatureModels(uint32_t display, bool moving);
    // Fait marcher les créatures mobiles proches de la caméra.
    void updateCreatures(float dt);
    // Pose l'oiseau devant la caméra (là où elle le regarderait en orbite) : la vue ne saute pas.
    void placeBirdAtCamera();
    // Touche R / bouton Back de la manette : téléporte l'oiseau kUnstuckLift yards plus haut, en vol,
    // pour le sortir d'une position bloquée (coincé dans un mur, sous le relief...).
    void unstuckCharacter();
    static constexpr float kUnstuckLift = 30.0f;

    ViewerOptions options_;
    SDL_Window* window_ = nullptr;
    SDL_Gamepad* gamepad_ = nullptr;
    std::unique_ptr<VulkanContext> context_;
    std::unique_ptr<Gui> gui_;
    std::unique_ptr<TextureManager> textures_;
    std::unique_ptr<TerrainRenderer> terrain_;
    std::unique_ptr<SkyRenderer> sky_;
    std::unique_ptr<PostProcess> post_;
    std::unique_ptr<ShadowMap> shadowMap_;  // ombres portées du soleil
    std::unique_ptr<Lighting> lighting_;
    std::unique_ptr<ColorGrading> grading_;  // tables d'étalonnage des couleurs (LightData)
    LiquidFrames liquidFrames_;          // animation de surface des liquides (FileDataIDs)
    uint32_t liquidSlots_[4] = {0, 0, 0, 0};  // dernière image chargée de chaque liquide
    std::unique_ptr<M2Renderer> doodads_;
    std::unique_ptr<WmoRenderer> wmos_;
    std::unique_ptr<CollisionWorld> collision_;
    std::unique_ptr<TerrainShadows> shadows_;

    std::unique_ptr<CascStorage> storage_;
    std::unique_ptr<Wdt> wdt_;
    std::unique_ptr<TerrainStreamer> streamer_;
    // Courant des rivières de la carte (calcul en arrière-plan) ; appliqué aux tuiles déjà chargées
    // dès qu'il est prêt, puis à chaque nouvelle tuile.
    std::unique_ptr<RiverFlow> riverFlow_;
    bool riverFlowApplied_ = false;
    // Tuiles chargées dont les textures ne sont pas encore toutes prêtes.
    std::vector<std::pair<int, TerrainTile>> pendingTiles_;
    // Herbes : de quoi semer chaque tuile chargée ; seules les tuiles à portée sont semées.
    std::unique_ptr<GroundEffectTable> groundEffects_;
    std::unique_ptr<GroundSeeder> groundSeeder_;
    std::unordered_map<int, std::shared_ptr<const GroundSource>> groundSources_;
    std::unordered_map<int, int> groundState_;  // 1 : demandée, 2 : semée
    // Herbes du sol (équivalents de groundEffectDensity / Dist / Fade du jeu).
    bool ground_ = true;
    int groundDensity_ = 160;       // 16 à 256
    float groundDistance_ = 500.0f; // yards
    float groundFade_ = 370.0f;
    std::unordered_map<int, std::array<uint32_t, 256>> tileAreas_;  // zone (AreaTable) de chaque chunk chargé
    // Son : musique et ambiance de la zone de la caméra.
    std::unique_ptr<ZoneSoundTable> zoneSounds_;
    std::unique_ptr<AudioPlayer> audio_;
    // Sons placés : émetteurs du monde et doodads autour de la caméra.
    std::unique_ptr<SoundScene> soundScene_;
    std::vector<M2Renderer::DoodadSound> doodadSounds_;
    bool sound_ = true;
    float volumeMaster_ = 0.8f, volumeMusic_ = 0.6f, volumeAmbience_ = 0.8f, volumeEffects_ = 1.0f;
    uint32_t currentArea_ = 0;
    uint32_t areaAt(const glm::vec3& position) const;
    void updateSound();
    std::vector<MapInfo> maps_;  // catalogue (Map.db2)
    int mapIndex_ = -1;
    // Dernière position connue sur chaque carte (clé : dossier de la carte), coordonnées du jeu :
    // en revenant sur une carte, caméra et personnage reprennent là où on l'a quittée.
    struct MapPlace {
        glm::vec3 camera{0.0f};
        float yaw = 0.0f, pitch = 0.0f;  // radians
        bool hasCharacter = false;
        glm::vec3 character{0.0f};
        float facing = 0.0f, altitude = 0.0f;
        bool flying = true;
    };
    std::unordered_map<std::string, MapPlace> mapPlaces_;
    MapPlace currentPlace() const;
    void readMapPlaces(const SavedState& state);

    Camera camera_;
    float speed_ = 80.0f;  // yards par seconde
    bool mouseLook_ = false;
    bool running_ = true;
    bool showGui_ = false;  // panneau des réglages : fermé au lancement (Échap / F2)
    bool wireframe_ = false;
    bool fog_ = true;
    bool textured_ = true;
    bool water_ = true;
    bool buildings_ = true;
    bool showDoodads_ = true;
    // Créatures (data/creatures.bin) et leurs apparences (tables du client).
    std::optional<CreatureSpawns> creatures_;
    std::optional<CreatureDisplays> creatureDisplays_;
    std::optional<NpcAppearances> npcAppearances_;  // PNJ humanoïdes
    bool showCreatures_ = true;
    bool creaturesShown_ = true;  // état appliqué aux tuiles chargées
    std::unordered_map<uint32_t, bool> creatureModels_;  // apparence -> modèle virtuel déclaré (faux : non affichable)
    std::unordered_map<uint32_t, bool> creatureWalkModels_;
    std::unordered_map<uint32_t, NpcLook> npcLooks_;  // apparence -> PNJ résolu
    // Objets attachés (casques, épaulières, armes) : modèle virtuel par (fichier, texture).
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> itemModels_;
    uint32_t itemModel(const NpcAttachment& item);
    // Objets portés par un spawn (casque et épaulières des PNJ, armes de tous).
    void creatureItems(const CreatureSpawn& spawn, std::vector<NpcAttachment>& out) const;  // apparence -> modèle de marche gardé chargé
    struct MovingCreature {
        uint64_t key;
        uint32_t standModel, walkModel;
        float scale;
        CreatureMotion motion;
        bool walkShown = false;  // modèle de marche affiché
        float lightTimer = 0.0f; // s avant de revoir l'éclairage (intérieur ou dehors)
    };
    struct CreatureTile {
        int count = 0;  // créatures ajoutées
        std::vector<MovingCreature> moving;
        // Créatures dont l'éclairage (intérieur d'un bâtiment ?) reste à décider, une fois les bâtiments
        // chargés : clé d'instance, position.
        std::vector<std::pair<uint64_t, glm::vec3>> unlit;
        // Toutes les créatures de la tuile : clé d'instance, index du spawn (étiquettes nom et niveau).
        std::vector<std::pair<uint64_t, uint32_t>> labeled;
    };
    std::unordered_map<int, CreatureTile> creatureTiles_;  // tuiles chargées
    bool creatureMotion_ = true;  // les créatures errent et patrouillent
    bool creatureLabels_ = false; // nom, niveau et rang (élite) au-dessus des créatures proches
    void drawCreatureLabels();
    int creaturesWalking_ = 0;    // de la dernière image
    bool terrainShadows_ = true;  // ombres et occlusion du relief
    bool glows_ = true;           // effets additifs des M2 (lueurs, halos)
    bool godRays_ = true;         // rayons du soleil (post-traitement)
    float rayIntensity_ = 1.0f;
    float fogAltitude_ = -1.0f;   // hauteur lissée de la caméra au-dessus du relief (brouillard de hauteur)
    bool colorGrading_ = true;    // étalonnage des couleurs du jeu (post-traitement)
    bool atmosphere_ = true;      // brume au sol et brouillard éclairé vers le soleil (fog.glsl)
    bool bloom_ = true;           // halo autour des zones très lumineuses
    bool castShadows_ = true;     // ombres portées (bâtiments, doodads, relief)
    float shadowDistance_ = 600.0f;  // portée des ombres portées (fin de la 4e cascade), yards
    bool animations_ = true;      // animations au repos des doodads (arbres, drapeaux, roues)
    bool particles_ = true;       // particules des doodads (flammes, fumées)
    bool clouds_ = true;          // nuages du ciel
    bool localLights_ = true;     // lumières des bâtiments (torches, lanternes)
    bool skyOcclusion_ = true;    // ambiance réduite sous les toits (tunnels, arches)
    static constexpr float kLightRadius = 150.0f;
    std::vector<PointLight> frameLights_;
    float bloomIntensity_ = 0.8f;
    float hours_ = 12.0f;      // heure du jour
    bool dayCycle_ = false;    // fait avancer l'heure (24 h en 6 minutes)
    int viewRadius_ = 4;
    std::string pendingScreenshot_;
    int idleFrames_ = 0;
    float teleport_[3] = {0, 0, 0};
    float timings_[5] = {};  // ms : streaming, modèles, attente GPU, rendu, présentation
    float creatureMs_ = 0.0f;  // ms : déplacement et éclairage des créatures (compris dans le rendu)

    // Mode personnage : oiseau posé d'un clic, qui vole à une hauteur réglable au-dessus du sol ;
    // caméra à la troisième personne.
    bool characterMode_ = false;
    bool characterPlaced_ = false;
    bool autoPlace_ = false;          // oiseau à poser devant la caméra dès que le monde y est chargé
    bool autoPlaceWait_ = false;      // au lancement : attendre tout le chargement (bâtiments compris)
    Character character_;
    float orbitDistance_ = 10.0f;     // yards
    bool birdShown_ = false;
    int mount_ = 7;                   // kMounts (Viewer.cpp) ; 7 = seigneur corbeau
    int shownMount_ = -1;             // monture des instances affichées
    float birdBank_ = 0.0f;           // roulis de l'oiseau dans les virages (radians, lissé)
    float birdTurn_ = 0.0f;           // rotation demandée à l'image (-1 à 1)
    bool birdGliding_ = false;        // vol plané (sinon battements d'ailes)
    bool birdDiving_ = false;         // Ctrl en vol : piqué
    bool birdLanding_ = false;        // bouton B : descend jusqu'à se poser (annulé en montant)
    float birdPlunge_ = 0.0f;         // gâchette gauche en vol : piqué violent (0 à 1)
    bool birdRunning_ = false;        // Maj au sol : course
    float birdPitch_ = 0.0f;          // tangage affiché (radians, lissé)
    glm::vec3 birdLastPosition_{0.0f};  // pour savoir s'il marche
    float birdPhaseLeft_ = 0.0f;      // en avançant : temps restant avant de changer d'allure
    // Fondu de pose entre deux allures (battements -> vol plané...) : de birdFadeFrom_ vers birdFadeTo_.
    int birdFadeFrom_ = -1, birdFadeTo_ = -1;
    float birdFade_ = 1.0f;           // avancement du fondu (1 : terminé)
    float birdClock_ = -1.0f;         // secondes, image précédente de updateBird
    float birdStepOffset_ = 0.0f;     // yards : marche montée d'un coup, rattrapée en douceur à l'affichage
    uint32_t birdRandom_ = 12345u;
    glm::mat4 lastViewProj_{1.0f};
    std::string characterMessage_;
    bool waitForWorld_ = false;       // personnage restauré : attend le chargement de son sol
    // Écran de chargement (lancement, changement de carte) : commandes bloquées tant qu'il est affiché.
    bool loading_ = true;
    float loadingTime_ = 0.0f;        // secondes depuis le début du chargement
    float loadingShown_ = 0.0f;       // progression affichée (0 à 1, ne recule pas)
    int loadingReadyFrames_ = 0;      // images consécutives où tout est prêt
    float revealFade_ = 0.0f;         // fondu de l'écran de chargement à l'apparition du monde (1 à 0)
    int lastNormalWindow_[4] = {0, 0, 0, 0};  // x, y, largeur, hauteur hors plein écran / agrandie
};

} // namespace wow
