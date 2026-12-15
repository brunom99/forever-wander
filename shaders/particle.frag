#version 450
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;
layout(location = 3) flat in uint inSlotFlags;
layout(location = 4) in vec4 inUv23;
layout(location = 5) flat in uint inSlots23;
layout(location = 6) flat in vec3 inCutoffMult;  // x : seuil d'alpha, y : x couleur, z : x alpha

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // x = 1 si texturé, y = mode de mélange
    vec4 sunColor;
    vec4 ambient;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 batchColor;
} pc;
#include "fog.glsl"

layout(set = 0, binding = 0) uniform sampler2D textures[];

layout(location = 0) out vec4 outColor;

const uint kLit = 2u;

void main() {
    vec4 tex = pc.params.x != 0u ? texture(textures[nonuniformEXT(inSlotFlags >> 16)], inUv) : vec4(1.0);
    // Couleur du jeu (gamma) appliquée à la texture comme lui : produit en espace gamma, rendu linéaire.
    // Multi-texture : combinaisons du jeu (1 : couleur t0 x t1, alpha t0 x t1 x t2 ; 2 : tout x t0 x t1 x t2).
    uint multi = (inSlotFlags >> 2) & 3u;
    if (multi != 0u && pc.params.x != 0u) {
        vec4 t1 = texture(textures[nonuniformEXT(inSlots23 & 0xFFFFu)], inUv23.xy);
        vec4 t2 = texture(textures[nonuniformEXT(inSlots23 >> 16)], inUv23.zw);
        if (multi == 1u) tex = vec4(tex.rgb * t1.rgb, tex.a * t1.a * t2.a);
        else tex *= t1 * t2;
    }
    vec3 color = tex.rgb * pow(inColor.rgb * inCutoffMult.y, vec3(2.2));
    float alpha = tex.a * inColor.a * inCutoffMult.z;
    if (alpha < inCutoffMult.x) discard;
    uint blend = pc.params.y;
    if ((inSlotFlags & kLit) != 0u && blend != 3u && blend != 4u) {
        // Fumées : éclairées par l'ambiance et le soleil (sans orientation).
        vec3 g = pow(pc.ambient.rgb, vec3(1.0 / 2.2)) + pow(pc.sunColor.rgb, vec3(1.0 / 2.2)) * 0.5;
        color *= pow(g, vec3(2.2));
    }

    float dist = distance(inWorldPos, pc.cameraPos.xyz);
    float fog = fogAmount(inWorldPos);
    vec3 fogCol = fogTint(inWorldPos);

    if (blend <= 1u) {
        // Opaque, alpha testé.
        if (alpha < 0.5) discard;
        outColor = vec4(pow(mix(color, fogCol, fog), vec3(1.0 / 2.2)), 1.0);
    } else if (blend == 5u || blend == 6u) {
        vec3 neutral = blend == 6u ? vec3(0.5) : vec3(1.0);
        outColor = vec4(mix(neutral, mix(neutral, pow(color, vec3(1.0 / 2.2)), alpha), 1.0 - fog), 1.0);
    } else if (blend == 3u || blend == 4u) {
        if (alpha < 1.0 / 255.0 && blend == 4u) discard;
        outColor = vec4(pow(color, vec3(1.0 / 2.2)) * (1.0 - fog), alpha);
    } else if (blend == 7u) {
        outColor = vec4(pow(mix(color, fogCol, fog), vec3(1.0 / 2.2)) * alpha, alpha);
    } else {
        if (alpha < 1.0 / 255.0) discard;
        outColor = vec4(pow(mix(color, fogCol, fog), vec3(1.0 / 2.2)), alpha);
    }
}
