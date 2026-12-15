#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) flat in uint inFlags;
layout(location = 4) in vec4 inLight;

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // x = 1 si texturé, y = mode de mélange de l'effet (0 : opaque)
    vec4 sunColor;
    vec4 ambient;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 batchColor; // effets : couleur et transparence au repos
} pc;
#include "fog.glsl"

layout(set = 0, binding = 0) uniform sampler2D textures[];

#include "shadow.glsl"

#ifdef SOFT_EFFECTS
// Profondeur de la scène, eau comprise (copiée avant les effets ; profondeur inversée).
layout(set = 3, binding = 1) uniform sampler2D sceneDepth;
#endif

layout(location = 0) out vec4 outColor;

const uint kVertexUnlit = 1u;
const uint kVertexAlphaTest = 2u;
const uint kVertexCullBack = 32u;
const uint kVertexDistanceAlpha = 64u;

// Éclairage du jeu, calculé comme lui en espace gamma : ambiante (0,7 à 1,1 selon l'orientation vers
// le soleil) + soleil x N.L. Rendu en facteur linéaire : texture_lin * facteur = (texture_g * lumière_g)^2,2.
vec3 wowLight(float ndl, float sunShadow, float occlusion, vec3 local) {
    vec3 ambient = pow(pc.ambient.rgb, vec3(1.0 / 2.2));
    vec3 direct = pow(pc.sunColor.rgb, vec3(1.0 / 2.2));
    vec3 g = ambient * mix(0.7, 1.1, 0.5 + 0.5 * ndl) * occlusion + direct * ndl * sunShadow + local;
    return pow(g, vec3(2.2));
}

void main() {
    if (!gl_FrontFacing && (inFlags & kVertexCullBack) != 0u) discard;
    uint slot = inFlags >> 16;
    vec4 tex = texture(textures[nonuniformEXT(slot)], inUv);
    uint blend = pc.params.y;
    if (blend == 0u && (inFlags & kVertexAlphaTest) != 0u) {
        // Les mips moyennent l'alpha : sans correction, le feuillage fond avec la distance.
        // Les textures à alpha en champ de distance restent nettes à 0,5 dans toutes les mips.
        float lod = textureQueryLod(textures[nonuniformEXT(slot)], inUv).x;
        float boost = (inFlags & kVertexDistanceAlpha) != 0u ? 1.0 : 1.0 + max(lod, 0.0) * 0.25;
        if (tex.a * boost < 0.5) discard;
    }
    vec3 base = pc.params.x != 0u ? tex.rgb : vec3(0.6, 0.55, 0.45);

    vec3 n = normalize(inNormal);
    if (!gl_FrontFacing) n = -n;
    vec3 light;
    if ((inFlags & kVertexUnlit) != 0u) {
        light = vec3(1.0);
    } else if (inLight.a > 0.5) {
        // Intérieur : éclairage local du bâtiment, modulé par l'orientation vers le « soleil intérieur »
        // fixe du client (vers la lumière : (0,31 ; 0,31 ; 0,9) dans le repère du jeu, surtout d'en haut),
        // de 0,7 (face opposée) à 1,1 (face éclairée) en espace gamma comme le jeu, plus ses lumières.
        const vec3 kInteriorSun = normalize(vec3(-0.30822, 0.9, -0.30822));
        float shade = mix(0.7, 1.1, 0.5 + 0.5 * dot(n, kInteriorSun));
        light = pow(pow(inLight.rgb, vec3(1.0 / 2.2)) * shade + (blend == 0u ? localLights(inWorldPos, n) : vec3(0.0)),
                    vec3(2.2));
    } else {
        vec3 sun = normalize(pc.sunDir.xyz);
        // Éclairage adouci : les normales des feuillages sont peu fiables.
        float ndl = max(dot(n, sun), 0.0) * 0.75 + 0.25;
        // Les effets (lueurs) ne reçoivent pas d'ombre.
        float shadow = blend == 0u ? sunShadow(inWorldPos, n, ndl) : 1.0;
        light = wowLight(ndl, shadow, skyAmbient(inWorldPos, n), blend == 0u ? localLights(inWorldPos, n) : vec3(0.0));
    }

    float dist = distance(inWorldPos, pc.cameraPos.xyz);
    float fog = fogAmount(inWorldPos);
    vec3 fogCol = fogTint(inWorldPos);

    if (blend == 0u) {
        // Saturé à 1 comme dans le jeu : une surface au soleil ne devient pas une source de bloom.
        vec3 lit = min(base * light, vec3(1.0));
        outColor = vec4(pow(mix(lit, fogCol, fog), vec3(1.0 / 2.2)), 1.0);
        return;
    }

    // Effets : couleur du batch, mélange selon le mode du jeu (en espace gamma, comme le jeu).
    vec3 color = base * pc.batchColor.rgb;
    float alpha = (pc.params.x != 0u ? tex.a : 1.0) * pc.batchColor.a;
    float soft = 1.0;
#ifdef SOFT_EFFECTS
    if (pc.params.z != 0u) {
        // Fondu doux (comme des particules douces) : l'effet s'efface à l'approche de ce qu'il touche
        // (rochers, berges, surface de l'eau) au lieu d'y tracer une arête nette.
        float n = uintBitsToFloat(pc.params.z), f = uintBitsToFloat(pc.params.w);
        float scene = texelFetch(sceneDepth, ivec2(gl_FragCoord.xy), 0).r;
        float sceneLinear = n * f / (scene * (f - n) + n);
        float selfLinear = n * f / (gl_FragCoord.z * (f - n) + n);
        // Nappes presque horizontales (l'eau qui coule vers la chute, posée au-dessus de la rivière) :
        // fondu plus long, leur contour se perd dans l'eau ; les rideaux verticaux restent nets.
        float level = smoothstep(0.5, 0.9, abs(normalize(inNormal).y));
        soft = smoothstep(0.0, mix(0.6, 3.0, level), sceneLinear - selfLinear);
        alpha *= soft;
    }
#endif
    if (alpha < 1.0 / 255.0 && blend != 3u) discard;
    if (blend == 5u || blend == 6u) {
        // Modulé : la couleur multiplie l'image ; le brouillard ramène au neutre.
        vec3 encoded = pow(color, vec3(1.0 / 2.2));
        vec3 neutral = blend == 6u ? vec3(0.5) : vec3(1.0);
        outColor = vec4(mix(neutral, mix(neutral, encoded, alpha), 1.0 - fog), 1.0);
        return;
    }
    color *= light;
    if (blend == 3u || blend == 4u) {
        // Additif : s'efface dans le brouillard.
        outColor = vec4(pow(color, vec3(1.0 / 2.2)) * (1.0 - fog) * (blend == 3u ? soft : 1.0), alpha);
    } else if (blend == 7u) {
        // Alpha prémultiplié.
        outColor = vec4(pow(mix(color, fogCol, fog), vec3(1.0 / 2.2)) * alpha, alpha);
    } else {
        outColor = vec4(pow(mix(color, fogCol, fog), vec3(1.0 / 2.2)), alpha);
    }
}
