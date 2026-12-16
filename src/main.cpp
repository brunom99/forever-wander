// Forever Wander : viewer expérimental du monde de WoW, en lecture seule sur l'installation locale.
//
// Options :
//   --wow <dossier>        dossier du jeu (défaut : détection automatique par le registre et Battle.net)
//   --product <code>       produit CASC (défaut : wowf s'il est installé, sinon le premier trouvé)
//   --map <id|dossier>     carte (ID de Map.db2 ou dossier) : 0 = Royaumes de l'Est, 1 = Kalimdor,
//                          209 ou tanarisinstance = Zul'Farrak... (wowcli maps : la liste)
//   --pos <x> <y> <z>      position de départ en coordonnées du jeu
//   --yaw <deg> --pitch <deg>
//   --time <heures>                  heure du jour (0 à 24, 12 par défaut)
//   --radius <tuiles>      distance de vue
//   --size <largeur> <hauteur>
//   --validation / --no-validation   validation layers Vulkan (inactives par défaut : elles coûtent
//                                    ~0,1 ms par appel de dessin, soit 20 FPS en forêt)
//   --novsync / --nofog
//   --capture <fichier.png>          capture une fois la vue chargée, puis quitte
//   --capturedelay <images>          images calmes avant la capture (90 ; créatures en mouvement : plus)
//   --fresh                          ignore l'état sauvegardé (%APPDATA%\ForeverWander\save.ini)
//   --noshadows --noglows --nobloom  désactive les ombres du relief, les lueurs, le bloom (comparaisons)
//   --nocastshadows                  désactive les ombres portées (bâtiments, doodads)
//   --noanim                         désactive les animations des doodads (arbres, drapeaux, roues)
//   --noparticles                    désactive les particules des doodads (flammes, fumées)
//   --noclouds                       désactive les nuages
//   --nolights                       sans les lumières des bâtiments (torches, lanternes)
//   --noskyocclusion                 sans l'assombrissement de l'ambiance sous les toits (tunnels)
//   --nogodrays                      sans les rayons du soleil
//   --noatmosphere                   sans la brume ni le brouillard éclairé vers le soleil
//   --nograding                      sans l'étalonnage des couleurs du jeu
//   --nograss                        sans les herbes du sol (ground effects)
//   --nosound                        sans musique ni ambiance (aussi pendant --capture, sauf --sound)
//   --nogui                          masque l'interface (captures)
//   --nosave                         n'écrit pas l'état à la fermeture
//   --save / --restore               tests : sauvegarde / restaure même avec --capture
//   Sans --fresh, l'état de la dernière session est restauré ; les options données ici priment.
//   --names                          nom, niveau et rang (élite) au-dessus des créatures proches
//   --character                      mode personnage, posé au sol sous la position de départ
//   --mount <n>                      test : monture (0 drake rouge… 5 griffon, 6 hippogriffe, 7 corbeau)
//   --flying                         premier lancement : la monture apparaît en vol (par défaut : au sol)
//   --gui                            panneau des réglages ouvert au lancement
//   --autowalk                       test : le personnage avance tout seul et son état est affiché
//   --autosprint                     idem, en courant 4 fois plus vite
#include <algorithm>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_messagebox.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "app/Viewer.hpp"

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    wow::ViewerOptions options;
    using G = wow::ViewerOptions;
    bool forceSave = false, forceRestore = false;  // tests : sauvegarde / restauration même avec --capture
    bool forceSound = false;                        // tests : son même avec --capture
    auto need = [&](int i, int n) {
        if (i + n >= argc) {
            std::fprintf(stderr, "Argument manquant après %s\n", argv[i]);
            std::exit(2);
        }
    };
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        if (!std::strcmp(a, "--wow")) { need(i, 1); options.installPath = argv[++i]; }
        else if (!std::strcmp(a, "--product")) { need(i, 1); options.product = argv[++i]; }
        else if (!std::strcmp(a, "--map")) { need(i, 1); options.map = argv[++i]; options.given |= G::kGivenMap; }
        else if (!std::strcmp(a, "--pos")) {
            need(i, 3);
            options.startPosition = glm::vec3(std::stof(argv[i + 1]), std::stof(argv[i + 2]), std::stof(argv[i + 3]));
            options.given |= G::kGivenPos;
            i += 3;
        }
        else if (!std::strcmp(a, "--time")) { need(i, 1); options.timeOfDay = std::stof(argv[++i]); options.given |= G::kGivenTime; }
        else if (!std::strcmp(a, "--yaw")) { need(i, 1); options.startYawDegrees = std::stof(argv[++i]); options.given |= G::kGivenYaw; }
        else if (!std::strcmp(a, "--pitch")) { need(i, 1); options.startPitchDegrees = std::stof(argv[++i]); options.given |= G::kGivenPitch; }
        else if (!std::strcmp(a, "--radius")) { need(i, 1); options.viewRadius = std::stoi(argv[++i]); options.given |= G::kGivenRadius; }
        else if (!std::strcmp(a, "--size")) {
            need(i, 2);
            options.width = std::stoi(argv[i + 1]);
            options.height = std::stoi(argv[i + 2]);
            options.given |= G::kGivenSize;
            i += 2;
        }
        else if (!std::strcmp(a, "--validation")) options.validation = true;
        else if (!std::strcmp(a, "--no-validation")) options.validation = false;
        else if (!std::strcmp(a, "--novsync")) { options.vsync = false; options.given |= G::kGivenVsync; }
        else if (!std::strcmp(a, "--nofog")) { options.fog = false; options.given |= G::kGivenFog; }
        else if (!std::strcmp(a, "--capture")) { need(i, 1); options.capturePath = argv[++i]; options.restoreState = options.saveState = options.sound = false; }
        else if (!std::strcmp(a, "--capturedelay")) { need(i, 1); options.captureFrames = std::max(1, std::stoi(argv[++i])); }
        else if (!std::strcmp(a, "--nosound")) options.sound = false;
        else if (!std::strcmp(a, "--sound")) forceSound = true;
        else if (!std::strcmp(a, "--names")) options.creatureLabels = true;
        else if (!std::strcmp(a, "--character")) { options.characterMode = true; options.given |= G::kGivenCharacter; }
        else if (!std::strcmp(a, "--fresh")) options.restoreState = false;
        else if (!std::strcmp(a, "--noshadows")) options.ambianceOff |= 1;
        else if (!std::strcmp(a, "--noglows")) options.ambianceOff |= 2;
        else if (!std::strcmp(a, "--nobloom")) options.ambianceOff |= 4;
        else if (!std::strcmp(a, "--nogui")) options.ambianceOff |= 8;
        else if (!std::strcmp(a, "--nocastshadows")) options.ambianceOff |= 16;
        else if (!std::strcmp(a, "--noanim")) options.ambianceOff |= 32;
        else if (!std::strcmp(a, "--noparticles")) options.ambianceOff |= 64;
        else if (!std::strcmp(a, "--noclouds")) options.ambianceOff |= 128;
        else if (!std::strcmp(a, "--nolights")) options.ambianceOff |= 256;
        else if (!std::strcmp(a, "--noskyocclusion")) options.ambianceOff |= 512;
        else if (!std::strcmp(a, "--nograss")) options.ambianceOff |= 1024;
        else if (!std::strcmp(a, "--nogodrays")) options.ambianceOff |= 2048;
        else if (!std::strcmp(a, "--noatmosphere")) options.ambianceOff |= 4096;
        else if (!std::strcmp(a, "--nograding")) options.ambianceOff |= 8192;
        else if (!std::strcmp(a, "--nosave")) options.saveState = false;
        else if (!std::strcmp(a, "--save")) forceSave = true;
        else if (!std::strcmp(a, "--restore")) forceRestore = true;
        else if (!std::strcmp(a, "--landed")) options.landed = true;
        else if (!std::strcmp(a, "--flying")) options.landed = false;
        else if (!std::strcmp(a, "--gui")) options.showGui = true;
        else if (!std::strcmp(a, "--mount")) { need(i, 1); options.mount = std::stoi(argv[++i]); }
        else if (!std::strcmp(a, "--autowalk")) options.autoWalk = true;
        else if (!std::strcmp(a, "--autosprint")) options.autoWalk = options.autoWalkSprint = true;
        else {
            std::fprintf(stderr, "Option inconnue : %s\n", a);
            return 2;
        }
    }

    if (forceSave) options.saveState = true;
    if (forceRestore) options.restoreState = true;
    if (forceSound) options.sound = true;

    try {
        wow::Viewer viewer(options);
        return viewer.run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Erreur : %s\n", e.what());
        if (options.capturePath.empty())  // lancé à la main (F5, double-clic) : la console peut être invisible
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Forever Wander", e.what(), nullptr);
        return 1;
    }
}
