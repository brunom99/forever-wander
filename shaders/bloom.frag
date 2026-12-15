#version 450

// Bloom : extraction des zones lumineuses, chaîne de réductions puis d'agrandissements
// (flou large et peu coûteux), et composition avec la scène.
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D source;
layout(set = 1, binding = 0) uniform sampler2D bloom;  // rayons (mode 4) : profondeur de la scène
layout(set = 2, binding = 0) uniform sampler2D rays;
layout(set = 3, binding = 0) uniform sampler3D grading;  // étalonnage des couleurs du jeu (32^3)

layout(push_constant) uniform Push {
    vec2 texel;       // taille d'un texel de la source
    uint mode;        // 0 = extraction, 1 = réduction, 2 = agrandissement, 3 = composition, 4 = rayons
    float threshold;  // seuil de luminosité (couleurs encodées en gamma)
    float intensity;
    float rayIntensity;
    vec2 sun;         // position du soleil à l'écran (UV)
    vec4 sunColor;    // w : visibilité du soleil
    vec4 gradingOn;   // x : 1 avec l'étalonnage des couleurs
} pc;

// Rayons du soleil (diffusion de la lumière en post-traitement, GPU Gems 3 ch. 13) : on marche de chaque
// pixel vers le soleil en accumulant le ciel visible (profondeur nulle), pondéré par sa luminosité ;
// feuillages, reliefs, bâtiments et nuages sombres découpent les faisceaux.
vec3 sunRays(vec2 uv) {
    const int kSamples = 64;
    vec2 aspect = vec2(pc.texel.y / pc.texel.x, 1.0);
    vec2 toSun = pc.sun - uv;
    // Longueur parcourue bornée : les rayons ne traversent pas tout l'écran.
    float len = length(toSun * aspect);
    vec2 stepUv = toSun * min(1.0, 0.75 / max(len, 1e-4)) / float(kSamples);
    // Décalage par pixel (motif de Bayer) : pas de bandes, le flou de la composition lisse le bruit.
    ivec2 p = ivec2(gl_FragCoord.xy) & 3;
    float dither = float((p.x * 4 + p.y) * 7 % 16) / 16.0;
    vec2 s = uv + stepUv * dither;
    float sum = 0.0, weight = 1.0, total = 0.0;
    for (int i = 0; i < kSamples; ++i) {
        s += stepUv;
        float sky = texture(bloom, s).r <= 0.0 ? 1.0 : 0.0;
        if (any(lessThan(s, vec2(0.0))) || any(greaterThan(s, vec2(1.0)))) sky = 0.6;  // hors écran : ciel supposé
        vec3 c = texture(source, clamp(s, 0.0, 1.0)).rgb;
        float lum = dot(c, vec3(0.299, 0.587, 0.114));
        // Source : le ciel, surtout autour du disque du soleil et là où il est très clair.
        float nearSun = exp(-length((s - pc.sun) * aspect) * 7.0);
        sum += sky * (0.15 + 2.5 * nearSun + smoothstep(0.6, 1.0, lum)) * weight;
        total += weight;
        weight *= 0.975;
    }
    float shafts = sum / total;
    // Plus fort près du soleil.
    float falloff = exp(-len * 1.8);
    return pc.sunColor.rgb * shafts * falloff * pc.sunColor.w * 1.6;
}

// Réduction : 13 échantillons (motif de Jimenez, Call of Duty AW), sans scintillement.
vec3 downsample(vec2 uv) {
    vec2 t = pc.texel;
    vec3 a = texture(source, uv + t * vec2(-2, -2)).rgb;
    vec3 b = texture(source, uv + t * vec2( 0, -2)).rgb;
    vec3 c = texture(source, uv + t * vec2( 2, -2)).rgb;
    vec3 d = texture(source, uv + t * vec2(-2,  0)).rgb;
    vec3 e = texture(source, uv).rgb;
    vec3 f = texture(source, uv + t * vec2( 2,  0)).rgb;
    vec3 g = texture(source, uv + t * vec2(-2,  2)).rgb;
    vec3 h = texture(source, uv + t * vec2( 0,  2)).rgb;
    vec3 i = texture(source, uv + t * vec2( 2,  2)).rgb;
    vec3 j = texture(source, uv + t * vec2(-1, -1)).rgb;
    vec3 k = texture(source, uv + t * vec2( 1, -1)).rgb;
    vec3 l = texture(source, uv + t * vec2(-1,  1)).rgb;
    vec3 m = texture(source, uv + t * vec2( 1,  1)).rgb;
    return e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
}

// Agrandissement : filtre en tente 3 x 3.
vec3 upsample(vec2 uv) {
    vec2 t = pc.texel;
    vec3 sum = texture(source, uv).rgb * 4.0;
    sum += (texture(source, uv + vec2(-t.x, 0)).rgb + texture(source, uv + vec2(t.x, 0)).rgb +
            texture(source, uv + vec2(0, -t.y)).rgb + texture(source, uv + vec2(0, t.y)).rgb) * 2.0;
    sum += texture(source, uv + vec2(-t.x, -t.y)).rgb + texture(source, uv + vec2(t.x, -t.y)).rgb +
           texture(source, uv + vec2(-t.x, t.y)).rgb + texture(source, uv + vec2(t.x, t.y)).rgb;
    return sum / 16.0;
}

void main() {
    if (pc.mode == 0u) {
        // Seuil avec un genou doux : seules les couleurs très claires débordent.
        vec3 color = downsample(inUv);
        float bright = max(color.r, max(color.g, color.b));
        float knee = pc.threshold * 0.25;
        float soft = clamp(bright - pc.threshold + knee, 0.0, 2.0 * knee);
        soft = soft * soft / (4.0 * knee + 1e-4);
        float weight = max(soft, bright - pc.threshold) / max(bright, 1e-4);
        outColor = vec4(min(color * weight, vec3(8.0)), 1.0);
    } else if (pc.mode == 1u) {
        outColor = vec4(downsample(inUv), 1.0);
    } else if (pc.mode == 2u) {
        outColor = vec4(upsample(inUv), 1.0);
    } else if (pc.mode == 4u) {
        outColor = vec4(sunRays(inUv), 1.0);
    } else {
        vec3 scene = texture(source, inUv).rgb;
        vec3 glow = texture(bloom, inUv).rgb * pc.intensity;
        // Addition douce : les zones déjà claires ne saturent pas d'un coup.
        vec3 color = scene + glow * (1.0 - clamp(scene, 0.0, 1.0) * 0.5);
        if (pc.rayIntensity > 0.0) {
            vec3 shafts = texture(rays, inUv).rgb * pc.rayIntensity;
            color += shafts * (1.0 - clamp(color, 0.0, 1.0) * 0.6);
        }
        color = clamp(color, 0.0, 1.0);
        // Étalonnage du jeu (couleurs encodées en gamma) : centres des texels de la table 32^3.
        if (pc.gradingOn.x > 0.5) color = texture(grading, color * (31.0 / 32.0) + 0.5 / 32.0).rgb;
        outColor = vec4(color, 1.0);
    }
}
