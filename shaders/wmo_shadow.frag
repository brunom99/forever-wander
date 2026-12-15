#version 450
#extension GL_EXT_nonuniform_qualifier : require

// Cartes d'ombres des bâtiments : profondeur seule, test alpha (grilles, feuillages, toiles).
layout(location = 2) in vec2 inUv;
layout(location = 4) flat in uint inFlags;

layout(push_constant) uniform Push {
    mat4 viewProj;
    mat4 model;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    vec4 ambient;
    uvec4 params;  // x = 1 si texturé
} pc;

layout(set = 0, binding = 0) uniform sampler2D textures[];

const uint kVertexAlphaTest = 8u;

void main() {
    if (pc.params.x == 0u || (inFlags & kVertexAlphaTest) == 0u) return;
    if (texture(textures[nonuniformEXT(inFlags >> 16)], inUv).a < 0.5) discard;
}
