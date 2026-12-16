cmake_minimum_required(VERSION 3.24)
project(ForeverWander LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(cmake/Dependencies.cmake)
include(cmake/Shaders.cmake)

# Lecture des données WoW (CASC + formats), sans aucune dépendance graphique.
add_library(wowdata STATIC
    src/casc/CascStorage.cpp
    src/casc/GameLocator.cpp
    src/formats/Wdt.cpp
    src/formats/Adt.cpp
    src/formats/Wmo.cpp
    src/formats/M2.cpp
    src/formats/Db2.cpp
    src/formats/CollisionMesh.cpp
    src/formats/Blp.cpp
    src/world/Creatures.cpp
    src/world/CreatureMovement.cpp
    src/world/Maps.cpp
)
target_include_directories(wowdata PUBLIC src)
target_link_libraries(wowdata PUBLIC casc_static glm::glm)
if(WIN32)
    target_link_libraries(wowdata PUBLIC ws2_32 advapi32)  # CascLib (mode en ligne, inutilisé mais lié)
endif()
target_compile_options(wowdata PRIVATE -Wall -Wextra)

# Outil en ligne de commande pour inspecter le stockage (diagnostic).
add_executable(wowcli src/tools/wowcli.cpp src/render/ParticleSystem.cpp src/world/Lighting.cpp src/world/RiverFlow.cpp src/world/ZoneSounds.cpp src/audio/AudioDecoder.cpp)
target_link_libraries(wowcli PRIVATE wowdata stb)

# Le viewer.
add_executable(forever-wander
    src/main.cpp
    src/app/Viewer.cpp
    src/render/VulkanContext.cpp
    src/render/TerrainRenderer.cpp
    src/render/WmoRenderer.cpp
    src/render/M2Renderer.cpp
    src/render/SkyRenderer.cpp
    src/render/TextureManager.cpp
    src/render/Gui.cpp
    src/render/Screenshot.cpp
    src/world/TerrainStreamer.cpp
    src/world/Lighting.cpp
    src/world/ColorGrading.cpp
    src/world/LiquidTextures.cpp
    src/world/RiverFlow.cpp
    src/world/ZoneSounds.cpp
    src/world/TerrainShadows.cpp
    src/world/TerrainCollision.cpp
    src/world/CollisionWorld.cpp
    src/world/GroundEffects.cpp
    src/app/Character.cpp
    src/app/SavedState.cpp
    src/render/CapsuleRenderer.cpp
    src/render/PostProcess.cpp
    src/render/ShadowMap.cpp
    src/render/ParticleSystem.cpp
    src/audio/AudioDecoder.cpp
    src/audio/AudioPlayer.cpp
    src/audio/SoundScene.cpp
)
target_link_libraries(forever-wander PRIVATE wowdata Vulkan::Vulkan SDL3::SDL3 imgui vma stb)
target_compile_options(forever-wander PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_compile_definitions(forever-wander PRIVATE FOREVERWANDER_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders"
                                             FOREVERWANDER_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
add_dependencies(forever-wander shaders)
if(WIN32)
    # Les DLL de MinGW (libstdc++, etc.) sont liées statiquement pour lancer l'exe sans PATH.
    target_link_options(forever-wander PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(wowcli PRIVATE -static-libgcc -static-libstdc++)
endif()
# Décodeurs audio tiers (stb_vorbis, dr_mp3) : leurs avertissements ne nous concernent pas.
set_source_files_properties(src/audio/AudioDecoder.cpp PROPERTIES COMPILE_OPTIONS "-w")
