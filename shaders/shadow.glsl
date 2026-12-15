// Ombres portées du soleil (ShadowMap) : set 1 des shaders du relief, des bâtiments et des doodads.

layout(set = 1, binding = 0) uniform ShadowData {
    mat4 cascades[4];
    vec4 splits;         // fin de chaque cascade (profondeur de vue, yards)
    vec4 cameraForward;  // xyz ; w : 1 si les ombres sont actives
    vec4 cameraPos;      // xyz
    vec4 texelWorld;     // taille d'un texel en yards, par cascade
    mat4 sky;            // couche 4 : occlusion du ciel, profondeur vue d'en haut
    vec4 skyInfo;        // x : 1 si active ; y : 1 yard en coordonnées de texture ; z : 1 / taille de la carte
    uvec4 lightCount;    // x : lumières locales de la frame
    vec4 lights[128];    // par lumière : position + début d'atténuation, couleur (gamma) + fin
} shadowData;
layout(set = 1, binding = 1) uniform sampler2DArrayShadow shadowMap;

// 1 = éclairé, 0 = à l'ombre, dans une cascade ; filtrage 3 x 3 (chaque lecture compare déjà 2 x 2).
float shadowCascade(int c, vec3 worldPos, vec3 normal, float ndl) {
    // Décalage le long de la normale (plus fort en lumière rasante) contre l'acné d'ombre.
    float offset = shadowData.texelWorld[c] * (1.0 + 2.0 * (1.0 - ndl));
    vec4 clip = shadowData.cascades[c] * vec4(worldPos + normal * offset, 1.0);
    vec3 p = clip.xyz / clip.w;
    vec2 uv = p.xy * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))) || p.z > 1.0) return 1.0;
    float texel = shadowData.skyInfo.z;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
            sum += texture(shadowMap, vec4(uv + vec2(x, y) * texel, float(c), p.z));
    return sum / 9.0;
}

// Lumière directe reçue (0 à 1) en un point : cascade selon la profondeur de vue, fondu vers la
// suivante en fin de tranche, et vers « éclairé » au bout de la dernière.
float sunShadow(vec3 worldPos, vec3 normal, float ndl) {
    if (shadowData.cameraForward.w < 0.5 || ndl <= 0.0) return 1.0;
    float depth = dot(worldPos - shadowData.cameraPos.xyz, shadowData.cameraForward.xyz);
    int c = depth < shadowData.splits.x ? 0 : depth < shadowData.splits.y ? 1 : depth < shadowData.splits.z ? 2
          : depth < shadowData.splits.w ? 3 : 4;
    if (c > 3) return 1.0;
    float shadow = shadowCascade(c, worldPos, normal, ndl);
    float end = shadowData.splits[c];
    float begin = c == 0 ? 0.0 : shadowData.splits[c - 1];
    float fade = clamp((end - depth) / ((end - begin) * 0.15), 0.0, 1.0);
    if (fade < 1.0) {
        float next = c < 3 ? shadowCascade(c + 1, worldPos, normal, ndl) : 1.0;
        shadow = mix(next, shadow, fade);
    }
    return shadow;
}

// Lumières locales (torches, lanternes des bâtiments) reçues en un point, en espace gamma : couleur x
// N.L, pleine jusqu'au début de l'atténuation puis décroissante jusqu'à sa fin.
vec3 localLights(vec3 worldPos, vec3 normal) {
    vec3 sum = vec3(0.0);
    uint count = shadowData.lightCount.x;
    for (uint i = 0u; i < count; ++i) {
        vec4 a = shadowData.lights[i * 2u], b = shadowData.lights[i * 2u + 1u];
        vec3 d = a.xyz - worldPos;
        float dist = length(d);
        if (dist >= b.w) continue;
        float att = 1.0 - smoothstep(a.w, b.w, dist);
        float ndl = max(dot(normal, d / max(dist, 1e-3)), 0.0);
        sum += b.rgb * att * ndl;
    }
    return sum;
}

// Part du ciel visible (0 à 1) au-dessus d'un point de la couche du ciel, lue sur un petit disque.
float skyTaps(vec3 p, float r) {
    vec4 clip = shadowData.sky * vec4(p, 1.0);
    float edge = max(abs(clip.x), abs(clip.y));
    if (edge >= 1.0 || clip.z < 0.0) return 1.0;
    vec2 uv = clip.xy * 0.5 + 0.5;
    float z = min(clip.z, 1.0);
    float sum = texture(shadowMap, vec4(uv, 4.0, z));
    sum += texture(shadowMap, vec4(uv + vec2(r, 0.0), 4.0, z));
    sum += texture(shadowMap, vec4(uv - vec2(r, 0.0), 4.0, z));
    sum += texture(shadowMap, vec4(uv + vec2(0.0, r), 4.0, z));
    sum += texture(shadowMap, vec4(uv - vec2(0.0, r), 4.0, z));
    return mix(sum / 5.0, 1.0, smoothstep(0.85, 1.0, edge));
}

// Part du ciel visible (0 à 1) depuis une surface : 0 sous un toit (tunnel, arche, pont), 1 à ciel
// ouvert. Lue à 1, 3 et 5,5 yards devant la surface (le long de sa normale, un peu relevée) : une
// façade sous un avant-toit voit le ciel devant elle, pas le mur d'un tunnel.
float skyVisibility(vec3 worldPos, vec3 normal) {
    if (shadowData.skyInfo.x < 0.5) return 1.0;
    float r = 1.2 * shadowData.skyInfo.y;
    vec3 up = vec3(0.0, 0.4, 0.0);
    float v = skyTaps(worldPos + normal * 1.0 + up, r);
    v = max(v, skyTaps(worldPos + normal * 3.0 + up, r));
    v = max(v, skyTaps(worldPos + normal * 5.5 + up, r));
    return v;
}

// Ambiance reçue sous un toit, relativement au ciel ouvert.
const float kCoveredAmbient = 0.5;
float skyAmbient(vec3 worldPos, vec3 normal) {
    return mix(kCoveredAmbient, 1.0, skyVisibility(worldPos, normal));
}
