#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inColor;
layout(location = 4) flat in uint inFlags;

layout(push_constant) uniform Push {
    mat4 viewProj;
    mat4 model;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    vec4 ambient;
    uvec4 params;    // x = 1 si texturé
    vec4 sunColor;
    vec4 lightAmbient;
} pc;
#include "fog.glsl"

layout(set = 0, binding = 0) uniform sampler2D textures[];

#include "shadow.glsl"

layout(location = 0) out vec4 outColor;

const uint kVertexInterior = 1u;
const uint kVertexHasColor = 2u;
const uint kVertexUnlit = 4u;
const uint kVertexAlphaTest = 8u;

// Éclairage du jeu, calculé comme lui en espace gamma : ambiante (0,7 à 1,1 selon l'orientation vers
// le soleil) + soleil x N.L. Rendu en facteur linéaire : texture_lin * facteur = (texture_g * lumière_g)^2,2.
vec3 wowLight(float ndl, float sunShadow, float occlusion, vec3 local) {
    vec3 ambient = pow(pc.lightAmbient.rgb, vec3(1.0 / 2.2));
    vec3 direct = pow(pc.sunColor.rgb, vec3(1.0 / 2.2));
    vec3 g = ambient * mix(0.7, 1.1, 0.5 + 0.5 * ndl) * occlusion + direct * ndl * sunShadow + local;
    return pow(g, vec3(2.2));
}

void main() {
    vec4 tex = texture(textures[nonuniformEXT(inFlags >> 16)], inUv);
    // Mélange non opaque : traité en alpha testé (pas de tri des surfaces transparentes).
    if ((inFlags & kVertexAlphaTest) != 0u && tex.a < 0.5) discard;
    vec3 base = pc.params.x != 0u ? tex.rgb : vec3(0.65);

    vec3 n = normalize(inNormal);
    // Faces vues de dos (rendu sans élimination) : on éclaire le côté visible.
    if (!gl_FrontFacing) n = -n;
    vec3 light;
    if ((inFlags & kVertexUnlit) != 0u) {
        light = vec3(1.0);
    } else if ((inFlags & kVertexInterior) != 0u) {
        // Intérieur, comme le jeu en espace gamma : (couleurs de sommets MOCV x 2 + ambiance du WMO), de 0,7 à
        // 1,1 selon l'orientation vers le « soleil intérieur » fixe du client, plus les lumières du bâtiment.
        vec3 baked = (inFlags & kVertexHasColor) != 0u ? inColor.rgb * 2.0 : vec3(0.5);
        const vec3 kInteriorSun = normalize(vec3(-0.30822, 0.9, -0.30822));
        float shade = mix(0.7, 1.1, 0.5 + 0.5 * dot(n, kInteriorSun));
        vec3 g = (baked + pow(pc.ambient.rgb, vec3(1.0 / 2.2))) * shade + localLights(inWorldPos, n);
        light = pow(g, vec3(2.2));
    } else {
        // Extérieur : même éclairage que le terrain.
        vec3 sun = normalize(pc.sunDir.xyz);
        float ndl = max(dot(n, sun), 0.0);
        light = wowLight(ndl, sunShadow(inWorldPos, n, ndl), skyAmbient(inWorldPos, n), localLights(inWorldPos, n));
    }
    // Saturé à 1 comme dans le jeu : une surface au soleil ne devient pas une source de bloom.
    vec3 lit = min(base * light, vec3(1.0));

    float dist = distance(inWorldPos, pc.cameraPos.xyz);
    float fog = fogAmount(inWorldPos);
    vec3 fogCol = fogTint(inWorldPos);
    vec3 color = mix(lit, fogCol, fog);
    outColor = vec4(pow(color, vec3(1.0 / 2.2)), 1.0);
}
