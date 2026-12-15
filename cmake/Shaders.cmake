find_program(GLSLC NAMES glslc HINTS "$ENV{VULKAN_SDK}/Bin" REQUIRED)

set(SHADER_OUTPUTS)
foreach(SHADER terrain.vert terrain.frag water.vert water.frag wmo.vert wmo.frag m2.vert m2.frag sky.vert sky.frag capsule.vert capsule.frag post.vert bloom.frag m2_shadow.frag wmo_shadow.frag particle.vert particle.frag grass.vert)
    set(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/${SHADER}.spv")
    add_custom_command(OUTPUT "${OUTPUT}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND "${GLSLC}" --target-env=vulkan1.3 "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${SHADER}" -o "${OUTPUT}"
        DEPENDS "shaders/${SHADER}" "shaders/shadow.glsl" "shaders/fog.glsl"
        VERBATIM)
    list(APPEND SHADER_OUTPUTS "${OUTPUT}")
endforeach()
# Variante des effets M2 (fondu doux contre la profondeur de la scène, set 3).
set(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/shaders/m2_effect.frag.spv")
add_custom_command(OUTPUT "${OUTPUT}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
    COMMAND "${GLSLC}" --target-env=vulkan1.3 -DSOFT_EFFECTS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/m2.frag" -o "${OUTPUT}"
    DEPENDS "shaders/m2.frag" "shaders/shadow.glsl" "shaders/fog.glsl"
    VERBATIM)
list(APPEND SHADER_OUTPUTS "${OUTPUT}")
add_custom_target(shaders ALL DEPENDS ${SHADER_OUTPUTS})
