#version 450
#extension GL_EXT_nonuniform_qualifier : require

// Cartes d'ombres des doodads : profondeur seule, test alpha du feuillage.
layout(location = 2) in vec2 inUv;
layout(location = 3) flat in uint inFlags;

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 fogColor;
    uvec4 params;  // x = 1 si texturé
} pc;

layout(set = 0, binding = 0) uniform sampler2D textures[];

const uint kVertexAlphaTest = 2u;
const uint kVertexDistanceAlpha = 64u;  // alpha en champ de distance : sans renfort

void main() {
    if (pc.params.x == 0u || (inFlags & kVertexAlphaTest) == 0u) return;
    uint slot = inFlags >> 16;
    float alpha = texture(textures[nonuniformEXT(slot)], inUv).a;
    float lod = textureQueryLod(textures[nonuniformEXT(slot)], inUv).x;
    float boost = (inFlags & kVertexDistanceAlpha) != 0u ? 1.0 : 1.0 + max(lod, 0.0) * 0.25;
    if (alpha * boost < 0.5) discard;
}
