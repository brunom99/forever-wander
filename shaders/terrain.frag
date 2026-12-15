#version 450
#extension GL_EXT_nonuniform_qualifier : require
#extension GL_GOOGLE_include_directive : require

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;
layout(location = 3) in vec2 inChunkUv;
layout(location = 4) flat in uvec4 inTextures;
layout(location = 5) flat in uvec4 inChunk;
layout(location = 6) flat in uvec4 inTextures2;  // couches 4 à 7

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // x = slot des masques alpha, y = 1 si texturé, z = slot des ombres (~0 : aucune), w = tuile
    vec4 sunColor;
    vec4 ambient;
} pc;
#include "fog.glsl"

layout(set = 0, binding = 0) uniform sampler2D textures[];
layout(set = 0, binding = 1) uniform sampler2DArray alphaMaps[];

#include "shadow.glsl"

layout(location = 0) out vec4 outColor;

// Palette "carte topographique" (mode altitude, pour le diagnostic).
vec3 heightColor(float h) {
    const vec3 deep  = vec3(0.05, 0.12, 0.25);
    const vec3 shore = vec3(0.20, 0.35, 0.45);
    const vec3 sand  = vec3(0.76, 0.70, 0.50);
    const vec3 grass = vec3(0.30, 0.50, 0.18);
    const vec3 hills = vec3(0.42, 0.45, 0.22);
    const vec3 rock  = vec3(0.45, 0.38, 0.30);
    const vec3 snow  = vec3(0.92, 0.94, 0.97);
    if (h < 0.0)   return mix(shore, deep, clamp(-h / 60.0, 0.0, 1.0));
    if (h < 6.0)   return mix(sand, grass, smoothstep(2.0, 6.0, h));
    if (h < 150.0) return mix(grass, hills, smoothstep(40.0, 150.0, h));
    if (h < 350.0) return mix(hills, rock, smoothstep(150.0, 350.0, h));
    return mix(rock, snow, smoothstep(350.0, 450.0, h));
}

vec3 altitudeColor(vec3 n) {
    vec3 base = heightColor(inWorldPos.y);
    float slope = 1.0 - n.y;
    base = mix(base, vec3(0.38, 0.33, 0.28), smoothstep(0.35, 0.6, slope) * step(0.0, inWorldPos.y));
    float h = inWorldPos.y / 25.0;
    float line = abs(fract(h - 0.5) - 0.5) / max(fwidth(h), 1e-4);
    return base * mix(0.82, 1.0, clamp(line, 0.0, 1.0));
}

// Mélange des couches du chunk (jusqu'à 8) : la couche 0 remplit ce que les autres ne couvrent pas.
vec3 texturedColor() {
    vec3 alpha = texture(alphaMaps[nonuniformEXT(pc.params.x)], vec3(inChunkUv, float(inChunk.x))).rgb;
    uint layers = inChunk.y;
    vec4 weights = vec4(0.0, alpha.r, layers > 2u ? alpha.g : 0.0, layers > 3u ? alpha.b : 0.0);
    if (layers < 2u) weights.y = 0.0;
    // Couches 4 à 7 (clients récents) : second jeu de masques, couche chunk + 256.
    vec4 weights2 = vec4(0.0);
    if (layers > 4u) {
        vec4 alpha2 = texture(alphaMaps[nonuniformEXT(pc.params.x)], vec3(inChunkUv, float(inChunk.x + 256u)));
        weights2 = alpha2 * vec4(1.0, layers > 5u ? 1.0 : 0.0, layers > 6u ? 1.0 : 0.0, layers > 7u ? 1.0 : 0.0);
    }
    float covered = weights.y + weights.z + weights.w + dot(weights2, vec4(1.0));
    weights.x = 1.0 - clamp(covered, 0.0, 1.0);
    float total = max(weights.x + covered, 1e-4);
    weights /= total;
    weights2 /= total;

    // La texture se répète 8 fois par chunk (une fois par carré de 4,17 yards).
    vec2 uv = inChunkUv * 8.0;
    vec2 du = dFdx(uv), dv = dFdy(uv);
    // Échantillonnage hors de toute condition (dérivées valides pour le choix des mips) ;
    // les couches absentes pointent sur la texture par défaut, avec un poids nul.
    vec3 color = texture(textures[nonuniformEXT(inTextures.x)], uv).rgb * weights.x
               + texture(textures[nonuniformEXT(inTextures.y)], uv).rgb * weights.y
               + texture(textures[nonuniformEXT(inTextures.z)], uv).rgb * weights.z
               + texture(textures[nonuniformEXT(inTextures.w)], uv).rgb * weights.w;
    if (layers > 4u) {  // dérivées calculées hors de la condition
        color += textureGrad(textures[nonuniformEXT(inTextures2.x)], uv, du, dv).rgb * weights2.x
               + textureGrad(textures[nonuniformEXT(inTextures2.y)], uv, du, dv).rgb * weights2.y
               + textureGrad(textures[nonuniformEXT(inTextures2.z)], uv, du, dv).rgb * weights2.z
               + textureGrad(textures[nonuniformEXT(inTextures2.w)], uv, du, dv).rgb * weights2.w;
    }

    // Teinte par sommet (MCCV) : 0x7F = neutre.
    return color * inColor.rgb * 2.0;
}

// Éclairage du jeu, calculé comme lui en espace gamma : ambiante (0,7 à 1,1 selon l'orientation vers
// le soleil) + soleil x N.L. Rendu en facteur linéaire : texture_lin * facteur = (texture_g * lumière_g)^2,2.
vec3 wowLight(float ndl, float sunShadow, float occlusion, vec3 local) {
    vec3 ambient = pow(pc.ambient.rgb, vec3(1.0 / 2.2));
    vec3 direct = pow(pc.sunColor.rgb, vec3(1.0 / 2.2));
    vec3 g = ambient * mix(0.7, 1.1, 0.5 + 0.5 * ndl) * occlusion + direct * ndl * sunShadow + local;
    return pow(g, vec3(2.2));
}

void main() {
    vec3 n = normalize(inNormal);
    vec3 base = pc.params.y != 0u ? texturedColor() : altitudeColor(n);

    // Ombres du relief (calculées par le viewer) : R = soleil reçu, G = occlusion ambiante.
    vec2 shadow = vec2(1.0);
    if (pc.params.z != 0xFFFFFFFFu) {
        const float tileSize = 1600.0 / 3.0;
        vec2 origin = vec2(float(pc.params.w % 64u), float(pc.params.w / 64u)) * tileSize;
        vec2 uv = clamp((inWorldPos.xz - origin) / tileSize, 0.0, 1.0);
        shadow = texture(alphaMaps[nonuniformEXT(pc.params.z)], vec3(uv, 0.0)).rg;
    }

    // Éclairage du jeu (LightData) : lumière directe du soleil + ambiante.
    vec3 sun = normalize(pc.sunDir.xyz);
    float ndl = max(dot(n, sun), 0.0);
    // Ombre du relief (précalculée, à toute distance) et ombres portées des objets (cascades).
    float sunLight = min(shadow.r, sunShadow(inWorldPos, n, ndl));
    // Saturé à 1 comme dans le jeu : une surface au soleil ne devient pas une source de bloom.
    vec3 lit = min(base * wowLight(ndl, sunLight, mix(0.35, 1.0, shadow.g) * skyAmbient(inWorldPos, n), localLights(inWorldPos, n)),
                   vec3(1.0));

    // Brouillard linéaire vers la couleur du ciel.
    float dist = distance(inWorldPos, pc.cameraPos.xyz);
    float fog = fogAmount(inWorldPos);
    vec3 fogCol = fogTint(inWorldPos);
    vec3 color = mix(lit, fogCol, fog);

    // La swapchain est en UNORM : on encode le gamma ici.
    outColor = vec4(pow(color, vec3(1.0 / 2.2)), 1.0);
}
