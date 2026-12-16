# Forever Wander

Wander through the world of your own **WoW Forever** installation: fly over Azeroth on a mount, land
and run on the ground, walk into cities and dungeons, at any time of day, among the creatures and NPCs.

Forever Wander is an unofficial, experimental, read-only world viewer written in C++20 and Vulkan 1.3. It
was developed against WoW Forever (CASC product `wowf`, client 1.60.x). It reads the game's local CASC
storage directly. It does not connect to any server, does not extract files to disk, does not decrypt
protected content and never modifies the installation.

> **Disclaimer.** This is an unofficial fan project. It is not affiliated with, endorsed by or supported by
> Blizzard Entertainment. World of Warcraft and its assets are trademarks and copyrighted material of
> Blizzard Entertainment. **This repository contains no game data**: you need your own legitimate
> installation of the game, and you must not redistribute files extracted from it.

<table>
  <tr><td><a href="docs/screenshots/01.jpg"><img src="docs/screenshots/01.jpg" alt="City streets, the raven lord mount in flight"></a></td><td><a href="docs/screenshots/02.jpg"><img src="docs/screenshots/02.jpg" alt="Interior with NPCs, the mount landed"></a></td></tr>
  <tr><td><a href="docs/screenshots/03.jpg"><img src="docs/screenshots/03.jpg" alt="Flying over the hills"></a></td><td><a href="docs/screenshots/04.jpg"><img src="docs/screenshots/04.jpg" alt="River with its current, the mount skimming the water"></a></td></tr>
  <tr><td><a href="docs/screenshots/05.jpg"><img src="docs/screenshots/05.jpg" alt="Desert village with an NPC"></a></td><td><a href="docs/screenshots/06.jpg"><img src="docs/screenshots/06.jpg" alt="Dusky forest at the edge of the canyons"></a></td></tr>
</table>

## Download and run

1. Download `ForeverWander-<version>-windows-x64.zip` from the
   [Releases](https://github.com/brunom99/forever-wander/releases) page.
2. Unzip it anywhere and run `forever-wander.exe`.

You need Windows 10/11, a GPU with a Vulkan 1.3 driver and WoW Forever installed: the game is found
automatically (see [Pointing the viewer at the game](#pointing-the-viewer-at-the-game)). The archive
already contains the creature data; nothing else is required. **Esc** shows or hides the settings panel
(it starts closed); the controls are listed under [Controls](#controls).

## Features

- **Terrain** streamed tile by tile (ADT height maps, holes), with texture layers, alpha maps and vertex
  tints, terrain shadows and ambient occlusion computed from the height maps.
- **Water** from terrain (MH2O) and buildings (MLIQ): fresh water, ocean, lava and slime, with the game's
  animated textures. The water reads the scene already drawn: refraction of the bottom, colour by real
  water thickness, screen-space reflections of banks, trees and buildings, shore foam, and Snell's
  window when seen from below.
- **Waterfalls and other M2 texture animations** (scrolling UVs).
- **Buildings (WMO)**, including dungeon maps made of a single global WMO; their baked interior lighting,
  point lights (torches, lanterns) and doodad sets.
- **Doodads (M2)**, instanced: idle animations (skeletal, GPU skinned), glow effects and billboards,
  particle emitters (flames, smoke, halos, trails, multi-texture, twinkle) and sound events.
- **Lighting from the game's tables** (Light / LightData): sky gradient, sun and moon, fog, water colours
  and clouds depending on place and time of day, with a day/night cycle. Each zone keeps its own fog
  distance (LightData values in inches, e.g. ~180 yards in Duskwood, ~500 in Elwynn), rendered as a
  height fog: dense near the ground, clearing with altitude. The game's colour grading tables
  (32³ LUTs referenced per zone and hour) are blended and applied to the final image.
- **Cascaded shadow maps** (buildings, doodads, terrain), sky occlusion (tunnels and covered passages
  are dark and lit by their torches), bloom.
- **Atmosphere**: god rays (the sky around the sun blurred towards it, cut by foliage, relief and
  clouds), a haze that thickens lower down and fog lit on the sun's side; each can be turned off.
- **Ground effects**: grass and small flowers seeded on the terrain from each texture layer's ground
  effect (GroundEffectTexture / GroundEffectDoodad), swaying in the wind, with adjustable density,
  distance and fade (the game's `groundEffectDensity` / `groundEffectDist` / `groundEffectFade`;
  defaults 160 / 500 / 370 yards).
- **Character mode**: ride a mount chosen in the UI (drake in five colours, gryphon,
  hippogryph, raven lord — the default; the game's models skinned with their creature textures from
  CreatureDisplayInfo) that flies and lands to run on its legs, colliding with terrain,
  buildings (their collision BSP) and doodads (their collision meshes). Its wing beats are heard,
  in time with the animation ($WNG / $WGG events, CreatureSoundData wing sounds).
- **Creatures and NPCs** (optional, see [Creatures](#creatures)) placed where the game's servers spawn them, with their models, skins and scales
  from the client's CreatureDisplayInfo / CreatureModelData. The client does not hold spawn positions:
  they come from the open-source [VMaNGOS](https://github.com/vmangos/core) world database (patch
  1.12), converted once into `data/creatures.bin` (see [Creatures](#creatures)).
  - They **move** like on the server: wandering creatures walk to random points within their wander
    radius and pause; patrolling ones follow their waypoints with their waits and facings. They walk
    on the ground, buildings and bridges (collision world), in their walk animation, and stand still
    beyond 350 yards from the camera.
  - **Humanoid NPCs** (CreatureDisplayInfoExtra) are dressed like in the game: the character model of
    their race and sex, the client's baked texture (skin, face and clothes; the HD layout), hair style,
    beard and hair colour from their customization choices, and the geosets of their equipment
    (sleeves, robes, boots, gloves, tabards, capes).
  - **Attached items**: helmets (hiding hair and ears as the game does) and shoulder pads of NPCs, and
    weapons and shields of all creatures (VMaNGOS equipment), held in hand or sheathed, following the
    animated attachment bones.
  - Inside buildings they take the room's lighting, like the furniture around them.
  - Bone poses are shared by all models made from the same file and animation (every NPC of a race
    and sex), which keeps cities with hundreds of NPCs cheap.
- **Sound**: zone music and ambience, world sound emitters and doodad sounds, positioned in stereo.
- State (camera, options, window) saved between sessions.

Not implemented: ranged weapons, mounted NPCs, creature emotes and other animations than stand and
walk, characters, spell effects, texture/colour animations, particle
models (no emitter on either continent of the tested client uses them).

## Requirements

- Windows 10/11 and a GPU with Vulkan 1.3.
- [MSYS2](https://www.msys2.org/) with the **UCRT64** environment, installed in `C:/msys64` (the paths
  are set in `CMakePresets.json`; edit them if MSYS2 lives elsewhere). Packages:

  ```
  pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja \
            mingw-w64-ucrt-x86_64-shaderc mingw-w64-ucrt-x86_64-glm mingw-w64-ucrt-x86_64-zlib \
            mingw-w64-ucrt-x86_64-vulkan-loader mingw-w64-ucrt-x86_64-vulkan-headers \
            mingw-w64-ucrt-x86_64-vulkan-validation-layers
  ```

- A local installation of the game client.

SDL3, CascLib, Dear ImGui and the Vulkan Memory Allocator are downloaded by CMake at configure time.
stb_vorbis, stb_image_write and dr_mp3 are bundled in `third_party/`.

## Building

```
cmake --preset release      # or: debug
cmake --build --preset release
```

The executables are written to `build/release/` (or `build/debug/`): `forever-wander.exe` and the
command-line diagnostic tool `wowcli.exe`.

The executables need `zlib1.dll` and `libwinpthread-1.dll` from MSYS2: run them with `C:/msys64/ucrt64/bin`
in `PATH`, or copy those two DLLs next to them. The validation layers also need
`VK_LAYER_PATH=C:/msys64/ucrt64/bin`.

### Standalone build

`_build-release.bat` (double click) builds the Release and gathers into `dist\ForeverWander` everything
needed to run it elsewhere: `forever-wander.exe`, `wowcli.exe`, the compiled shaders (`shaders\`, looked for
next to the executable), the MSYS2 runtime DLLs, `data\creatures.bin` when it has been generated (see
[Creatures](#creatures)) and the licence notices. It then zips the folder into
`dist\ForeverWander-<version>-windows-x64.zip`, the archive attached to a GitHub release. It holds no game
files and runs on any Windows machine with a Vulkan driver and WoW Forever installed.

In VS Code, **F5 builds and starts the Release configuration**. The other launch configurations are
"Debug" (-Og), "Debug + validation" (Vulkan validation layers) and "Debug + gdb".

## Pointing the viewer at the game

The viewer finds the game by itself: no option is needed. It looks, in order, at:

1. the Windows registry: `InstallPath` under `HKLM\SOFTWARE\WOW6432Node\Blizzard Entertainment\World of Warcraft*`
   (and the same keys under `HKCU` and without `WOW6432Node`), then the uninstall entries whose name
   contains "Warcraft";
2. the Battle.net agent database, `%ProgramData%\Battle.net\Agent\product.db`, which lists the install
   folder of every Blizzard game;
3. the usual folders on each local drive (`X:\World of Warcraft`, `X:\Program Files (x86)\World of Warcraft`,
   `X:\Games\World of Warcraft`, ...).

Each path found is walked up to the folder that contains `.build.info` (the registry often points at a
subfolder such as `_retail_`), and the active products listed in that file are read. When several are
installed, WoW Forever (`wowf`) is preferred, then the other clients. The folder and product in use are
printed at start-up; `wowcli locate` lists every installation found.

If the game cannot be found (copied by hand, never launched through Battle.net), or to pick another
client, override the detection:

```
build/release/forever-wander.exe --wow "D:/Games/World of Warcraft" --product wow_classic_era
```

- `--wow <folder>`: the game folder (the one with `.build.info`, or one of its subfolders).
- `--product <code>`: a product code listed in `.build.info` (`wowf` for WoW Forever, `wow` for retail,
  `wow_classic_era` for Classic Era...).

Only WoW Forever has been tested. Other modern clients use the same formats, but map lists, database
layouts and file IDs may differ.

## Usage

```
build/release/forever-wander.exe [options]
```

| Option | Effect |
|---|---|
| `--wow <folder>` / `--product <code>` | override the game folder and CASC product (see above) |
| `--map <id>` | start map, by Map.db2 ID or folder name: 0 = Eastern Kingdoms, 1 = Kalimdor, 209 or `tanarisinstance` = Zul'Farrak... (`wowcli maps` lists them) |
| `--pos <x> <y> <z>` | start position in game coordinates |
| `--yaw <deg>` / `--pitch <deg>` | start orientation (yaw 0 = north) |
| `--radius <n>` | view distance in tiles (default 4) |
| `--time <h>` | time of day, 0 to 24 (default 12); also in the UI, with a day/night cycle |
| `--names` | show creature names and levels from the start (the **Names** check box) |
| `--character` | start in character mode (the default when there is no saved state), the mount in front of the camera |
| `--mount <n>` | mount: 0–4 drake (red, black, blue, bronze, green), 5 gryphon, 6 hippogryph, 7 raven lord (default) |
| `--flying` | first start: the mount appears in flight rather than on the ground (later starts resume it as it was left) |
| `--capture <png>` | take a screenshot once the view is loaded, then quit |
| `--capturedelay <frames>` | quiet frames before that screenshot (90; more to let creatures move) |
| `--novsync` / `--nofog` | no vertical sync / no fog |
| `--validation` | enable the Vulkan validation layers (off by default, they are costly) |
| `--fresh` / `--nosave` | ignore the saved state / do not write it on exit |
| `--gui` / `--nogui` | open the settings panel at start (it starts closed) / hide all UI |
| `--nosound` / `--sound` | no music or ambience / sound even with `--capture` |
| `--noshadows`, `--nocastshadows`, `--noglows`, `--nobloom`, `--noanim`, `--noparticles`, `--noclouds`, `--nolights`, `--noskyocclusion`, `--nograss`, `--nogodrays`, `--noatmosphere`, `--nograding` | turn off one rendering feature (for comparisons) |

### Controls

Movement uses physical key positions: **W A S D** on a QWERTY keyboard (Z Q S D on AZERTY).

| Key | Action |
|---|---|
| W A S D | move (free camera); forward, back, strafe (character) |
| Q / E | turn left / right (character; A / E on AZERTY) |
| Space / Ctrl | up / down (free camera); character: climb (takes off from the ground) / descend gliding, a little faster; near the ground (under 3 yards) the mount comes down, lands and runs on its legs; Space or right-click towards the sky takes off |
| Right mouse button (hold) | look around; the bird turns with the camera (character) |
| Left mouse button (hold) | look around; orbit the camera around the bird without turning it (character) |
| Shift | faster (x5 free camera, x4 character in flight; on the ground the mount always runs) |
| Mouse wheel, + / - | speed (free camera); zoom (character) |
| R | unstuck: teleport the mount 30 yards up, in flight (character) |
| F1 | toggle free camera / character mode |
| Esc (or F2) | show / hide the settings panel |
| F11 | toggle fullscreen |
| F12 | screenshot (saved in `screenshots/`) |

### Gamepad

An Xbox-style controller is detected when plugged in, in character and free camera modes.

| Control | Action |
|---|---|
| Left stick | move forward, back and sideways (the mount turns towards the camera) |
| Right stick | orbit the camera |
| A / B | take off / land |
| RB / LB | climb fast / descend |
| RT | speed up (analog) |
| LT | dive |
| Back | unstuck: teleport the mount 30 yards up, in flight |

The UI panel has toggles for every feature, the time of day, view distance and sound volumes. The full
state is saved to `%APPDATA%\ForeverWander\save.ini` on exit and restored on the next start; command-line
options take precedence.

## Creatures

The release archive already contains `data/creatures.bin`: this section is only for builds from source.
The step is **optional**: without the file the world is shown without creatures and NPCs.

Creature positions are server data, absent from the client. They can be taken from the open-source
VMaNGOS world database, published as SQLite with each snapshot (`db-sqlite-*.zip` at
[vmangos/core releases, db_latest](https://github.com/vmangos/core/releases/tag/db_latest)), and
converted with Python 3 (standard library only):

```
python tools/vmangos_creatures.py <path to sqlite-dump/mangos.sqlite>
```

This writes `data/creatures.bin` (about 5 MB: 63,000 spawns on all maps, their creature names, levels and
patrol paths). The viewer reads it from a `data` folder next to the executable, or else from the source
tree's `data` folder; without it the viewer runs without creatures. The file is not in the repository.

Kept: spawns present at patch 1.12, outside world events (holidays, invasions), one of each pool's
alternatives, without invisible triggers. When a spawn has several possible entries, displays or
equipment sets, one is chosen deterministically from its GUID. The **Creatures** check box shows or hides
them, **Movement** stops or resumes their wandering and patrols, **Names** writes the name, level and
rank (Elite, Rare, Boss) above the creatures within 60 yards that the camera can see. The file's format changed with the
weapons: run the script again after updating the viewer.

## Diagnostic tool

`wowcli.exe` inspects the storage without opening a window. It accepts the same `--wow` and `--product`
options. A few commands:

| Command | Output |
|---|---|
| `wowcli locate` | game installations found on this machine |
| `wowcli info` | storage summary |
| `wowcli maps` | the map catalog (continents, dungeons, raids, battlegrounds) and where each one starts |
| `wowcli mapdb` | raw rows of Map.db2 |
| `wowcli map <id>` | tiles present on a map (Map.db2 ID or folder name, as for every `<n>` below) |
| `wowcli adt <n> <x> <y>`, `wowcli doodads <n> <x> <y>`, `wowcli wmos <n> <x> <y>` | content of a tile |
| `wowcli wmo <fdid>`, `wowcli m2 <fdid>...` | load a building or models and print what was parsed |
| `wowcli blp <fdid> <out.png>` | decode a texture |
| `wowcli db2 <fdid> [rows]` | dump a database table (WDC5) |
| `wowcli creature <model fdid>` | creature displays using a model, with their textures |
| `wowcli creatures <map id> [<x> <y> [radius]]` | creature spawns around a point (game coordinates), with their resolved model; without a point, a summary of the map |
| `wowcli npc <display id>` | a humanoid NPC resolved: model, baked textures, customization choices, equipment, geosets, attached items |
| `wowcli groundfx <n> <x> <y>` | ground effects (grass) of a tile's texture layers |
| `wowcli particles <fdid>` | simulate a model's emitters for 3 seconds |
| `wowcli scanparticles <n>` | list particle emitters with trails or models on a whole map |
| `wowcli zone <id>`, `wowcli sound <fdid>`, `wowcli kit <id>` | music, ambience and sound data |

The local storage carries no file names. File data IDs (maps, dungeons) come from the community
listfile ([wowdev/wow-listfile](https://github.com/wowdev/wow-listfile)), and table layouts from
[WoWDBDefs](https://github.com/wowdev/WoWDBDefs).

The map menu is built from the client's Map.db2: every continent, dungeon, raid and battleground whose
WDT can be read, test maps left out. Map.db2 does not say where to stand inside an instance: the entrances
of the original dungeons and raids come from the `areatrigger_teleport` table of the server emulators
([AzerothCore](https://github.com/azerothcore/azerothcore-wotlk)). Other maps start above the middle of
their tiles, or of their single building.

## Project layout

| Folder | Content |
|---|---|
| `src/casc` | CASC storage access (CascLib) |
| `src/formats` | game formats: WDT, ADT, BLP, WMO, M2, DB2 (WDC5) |
| `src/world` | known maps, background tile streaming, lighting tables, terrain shadows, collisions, zone sounds |
| `src/render` | Vulkan renderer: terrain, water, WMO, instanced M2, particles, sky and clouds, shadows, bloom, UI |
| `src/audio` | Ogg Vorbis / MP3 decoding and playback (SDL3) |
| `src/app` | camera, character, main loop |
| `src/tools` | `wowcli` |
| `tools` | `vmangos_creatures.py`: creature spawns from the VMaNGOS database |
| `shaders` | GLSL shaders, compiled to SPIR-V at build time |
| `cmake` | dependencies, shader build, CascLib patch |
| `packaging` | third-party notices and licence texts added to the release archive |

Viewer space: X = east, Y = up, Z = south, origin at the north-west corner of the map
(see `src/formats/Adt.hpp` for the conversion to game coordinates).

### CascLib patch

CascLib is patched when it is downloaded (`cmake/patches/casclib_prefer_local.cmake`). When the same
file data ID has several variants in the ROOT manifest, CascLib kept the first one even if it was not
installed locally; on WoW Forever every ground texture was then unreadable. The patch prefers the
variant that is present on disk.

## Legal

Forever Wander is an independent fan project, not affiliated with or endorsed by Blizzard Entertainment.
World of Warcraft, WoW Forever and Blizzard Entertainment are trademarks of Blizzard Entertainment, Inc.

- The repository and its releases contain **no game files**: no models, textures, sounds, maps or
  database tables. Everything is read at run time from the user's own installation.
- The viewer only reads the local storage. It never connects to Blizzard's servers, never runs alongside
  or interacts with the game client, and ships no decryption keys: encrypted content is skipped.
- `data/creatures.bin`, shipped in the release archive only (not in the repository), holds creature
  spawn data derived from the [VMaNGOS](https://github.com/vmangos/core) database and is distributed
  under that project's licence, the GNU GPL v2 (see `THIRD-PARTY-NOTICES.txt` in the archive). Delete
  the archive's `data` folder to use the viewer without it.

Please do not open issues or pull requests that add extracted game files.

## License

The source code is released under the [MIT License](LICENSE). This licence covers this project's code
only, not the game or its content.

### Third-party components

| Component | License | How it is used |
|---|---|---|
| [CascLib](https://github.com/ladislav-zezula/CascLib) | MIT | downloaded at configure time, patched |
| [SDL3](https://libsdl.org) | zlib | downloaded at configure time |
| [Dear ImGui](https://github.com/ocornut/imgui) | MIT | downloaded at configure time |
| [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator) | MIT | downloaded at configure time |
| [GLM](https://github.com/g-truc/glm) | MIT | MSYS2 package |
| [stb_vorbis, stb_image_write](https://github.com/nothings/stb) | MIT or public domain | bundled in `third_party/` |
| [dr_mp3](https://github.com/mackron/dr_libs) | MIT-0 or public domain | bundled in `third_party/` |

The bundled files keep their original licence notices.

## Acknowledgements

- [CascLib](https://github.com/ladislav-zezula/CascLib) by Ladislav Zezula
- [SDL3](https://libsdl.org), [Dear ImGui](https://github.com/ocornut/imgui),
  [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator),
  [stb](https://github.com/nothings/stb), [dr_libs](https://github.com/mackron/dr_libs), [GLM](https://github.com/g-truc/glm)
- The [wowdev wiki](https://wowdev.wiki) and the [WoWDBDefs](https://github.com/wowdev/WoWDBDefs) project for the
  file format documentation
- [VMaNGOS](https://github.com/vmangos/core) for the creature spawn database
- [WebWowViewerCpp](https://github.com/Deamon87/WebWowViewerCpp) by Deamon87, used as a reference for
  lighting and particles
