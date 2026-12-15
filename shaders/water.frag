#version 450
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in float inDepth;
layout(location = 2) flat in uint inKind;
layout(location = 3) in vec2 inFlow;  // courant des rivières (fraction de kRiverSpeed), x et z

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // z = temps (float) ; x, w : slots des textures (liquidSlot)
    vec4 sunColor;   // w = plan proche
    vec4 ambient;    // w = plan lointain
    vec4 skyColor;
    vec4 riverClose, riverFar, oceanClose, oceanFar;
} pc;
#include "fog.glsl"

layout(set = 0, binding = 0) uniform sampler2D textures[];
// Scène déjà dessinée sous les liquides (couleur encodée gamma, profondeur inversée).
layout(set = 2, binding = 0) uniform sampler2D sceneColor;
layout(set = 2, binding = 1) uniform sampler2D sceneDepth;

layout(location = 0) out vec4 outColor;

// Image courante de l'animation de surface du liquide (0 : aucune, rendu procédural).
uint liquidSlot(uint kind) {
    uint packed = kind < 2u ? pc.params.x : pc.params.w;
    return (kind & 1u) == 0u ? (packed & 0xFFFFu) : (packed >> 16);
}

const uint kWater = 0u;
const uint kOcean = 1u;
const uint kMagma = 2u;

// Atténuation d'une vague de fréquence f quand un pixel couvre plus d'une demi-période
// (sinon : moiré au loin).
float waveFilter(float f, float footprint) { return clamp(1.5 - f * footprint, 0.0, 1.0); }

// Bruit de valeur 2D, pour la lave et l'écume.
// Hash entier (pcg2d) d'une cellule à coordonnées entières : exact. Un hash flottant chaotique
// donnait des valeurs différentes pour une même cellule vue de ses deux voisines (le compilateur
// réassocie i + 1), d'où des coutures droites dans l'écume.
float hash(vec2 p, uint seed) {
    uvec2 v = uvec2(ivec2(floor(p + 0.5))) + uvec2(seed, seed * 7919u);
    v = v * 1664525u + 1013904223u;
    v.x += v.y * 1664525u; v.y += v.x * 1664525u;
    v ^= v >> 16u;
    v.x += v.y * 1664525u; v.y += v.x * 1664525u;
    v ^= v >> 16u;
    return float(v.x ^ v.y) * (1.0 / 4294967296.0);
}
float hash(vec2 p) { return hash(p, 0u); }
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), u.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), u.x), u.y);
}

// Bruit de gradient périodique (période entière en cellules) avec ses dérivées analytiques :
// x = valeur, yz = gradient. Pas de motif répété visible, contrairement à une somme de sinus.
// spin : rotation des gradients au fil du temps (radians), sens et vitesse propres à chaque cellule :
// le motif bouillonne sur place, comme une eau vivante.
vec2 gradientAt(vec2 cell, float period, float spin) {
    vec2 c = mod(cell, period);
    float a = hash(c) * 6.2831853 + spin * (hash(c, 1u) * 2.0 - 1.0);
    return vec2(cos(a), sin(a));
}
vec3 noised(vec2 p, float period, float spin) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    vec2 ga = gradientAt(i, period, spin), gb = gradientAt(i + vec2(1, 0), period, spin);
    vec2 gc = gradientAt(i + vec2(0, 1), period, spin), gd = gradientAt(i + vec2(1, 1), period, spin);
    float va = dot(ga, f), vb = dot(gb, f - vec2(1, 0)), vc = dot(gc, f - vec2(0, 1)), vd = dot(gd, f - vec2(1, 1));
    float k = va - vb - vc + vd;
    float value = va + u.x * (vb - va) + u.y * (vc - va) + u.x * u.y * k;
    vec2 deriv = ga + u.x * (gb - ga) + u.y * (gc - ga) + u.x * u.y * (ga - gb - gc + gd) +
                 du * (u.yx * k + vec2(vb, vc) - va);
    return vec3(value, deriv);
}

// Coordonnées ramenées sur une période de 2048 yards (précision) : les fréquences ci-dessous en
// font un nombre entier de cellules, sans couture.
const float kWrap = 2048.0;

// Courant des rivières : vitesse à plein courant (yards par seconde) et période des deux phases (s).
const float kRiverSpeed = 1.1;
const float kFlowPeriod = 3.0;

// Pente de la surface : vaguelettes en bruit de gradient sur cinq échelles (rides de 20 cm à ondulations
// de 5 yards, les petites dominantes) ; chaque échelle mêle deux couches qui dérivent en sens opposés
// à des vitesses de vraies rides, et dont les gradients tournent : la surface vit sans motif. La mer
// y ajoute une houle de directions non alignées.
// fp : empreinte d'un pixel (yards), calculée hors des branches.
vec2 waveSlope(vec2 p, float t, uint kind, float fp) {
    vec2 q = mod(p, kWrap);
    const float freq[5] = float[](0.1875, 0.4375, 0.9375, 2.125, 4.5);  // cellules par yard (x 2048 : entier)
    const float slope[5] = float[](0.03, 0.045, 0.045, 0.038, 0.026);
    const float speed[5] = float[](0.45, 0.38, 0.32, 0.26, 0.22);       // yards par seconde
    const float spin[5] = float[](0.35, 0.55, 0.85, 1.3, 1.9);          // radians par seconde
    const vec2 dir[5] = vec2[](vec2(0.88, 0.47), vec2(-0.49, 0.87), vec2(0.87, -0.49), vec2(-0.61, -0.79), vec2(0.21, 0.98));
    vec2 s = vec2(0.0);
    for (int k = 0; k < 5; ++k) {
        float w = waveFilter(freq[k], fp);
        if (w <= 0.0) continue;
        float period = kWrap * freq[k];
        vec2 c = q * freq[k];
        vec2 d = dir[k] * (speed[k] * freq[k] * t);
        float a = spin[k] * t;
        vec2 g = noised(c + d, period, a).yz +
                 noised(c.yx * vec2(1.0, -1.0) + vec2(17.3, 5.1) - d * 0.7, period, -a * 0.8).zy * vec2(-1.0, 1.0);
        s += g * (slope[k] * w * 0.5);
    }
    if (kind == kOcean) {
        // Houle : trois trains de vagues longs (12 à 31 yards), directions non alignées.
        const vec3 swell[3] = vec3[](vec3(0.83, 0.56, 0.20), vec3(-0.35, 0.94, 0.33), vec3(0.97, -0.24, 0.52));
        for (int k = 0; k < 3; ++k) {
            vec2 dir = swell[k].xy;
            float f = swell[k].z;
            float w = waveFilter(f, fp);
            s += dir * (0.05 * w * cos(dot(p, dir) * f - t * sqrt(9.8 * f)));  // p : sans couture
        }
    }
    return s;
}

// Distance à la caméra le long de son axe, depuis une profondeur inversée (1 = proche, 0 = loin).
float linearDepth(float d) {
    float n = pc.sunColor.w, f = pc.ambient.w;
    return n * f / (d * (f - n) + n);
}

vec3 sceneAt(vec2 uv) { return pow(texture(sceneColor, uv).rgb, vec3(2.2)); }
// Scène floutée (disque de 7 échantillons, rayon en pixels) : reflet légèrement troublé, sans grain.
vec3 sceneBlurred(vec2 uv, float radius) {
    vec2 px = radius / vec2(textureSize(sceneColor, 0));
    vec3 sum = sceneAt(uv) * 2.0;
    for (int k = 0; k < 6; ++k) {
        float a = float(k) * 1.0471976 + 0.5;
        sum += sceneAt(uv + vec2(cos(a), sin(a)) * px);
    }
    return sum / 8.0;
}

vec3 project(vec3 world) {
    vec4 clip = pc.viewProj * vec4(world, 1.0);
    return vec3(clip.xy / clip.w * 0.5 + 0.5, clip.z / clip.w);
}

// Reflet de la scène visible à l'écran : marche le long du rayon réfléchi jusqu'à passer derrière
// la profondeur de la scène. a = confiance (0 : rien trouvé, bords de l'écran).
vec4 screenReflection(vec3 origin, vec3 dir, float viewDist) {
    float stepLen = clamp(viewDist * 0.02, 0.4, 6.0);
    vec3 p = origin;
    vec3 prev = origin;
    for (int i = 0; i < 40; ++i) {
        prev = p;
        p += dir * stepLen;
        stepLen *= 1.12;
        vec3 s = project(p);
        if (any(lessThan(s.xy, vec2(0.0))) || any(greaterThan(s.xy, vec2(1.0))) || s.z <= 0.0) break;
        float scene = texture(sceneDepth, s.xy).r;
        if (scene <= 0.0) continue;  // ciel
        float behind = linearDepth(s.z) - linearDepth(scene);
        if (behind > 0.0) {
            if (behind > stepLen * 2.5 + 1.0) continue;  // objet devant le rayon, pas touché
            // Affinage par dichotomie entre les deux derniers points.
            vec3 a = prev, b = p;
            for (int j = 0; j < 5; ++j) {
                vec3 m = (a + b) * 0.5;
                vec3 sm = project(m);
                if (linearDepth(sm.z) > linearDepth(texture(sceneDepth, sm.xy).r)) b = m; else a = m;
            }
            vec3 hit = project(b);
            vec2 edge = smoothstep(vec2(0.0), vec2(0.08), hit.xy) * smoothstep(vec2(0.0), vec2(0.08), 1.0 - hit.xy);
            float fade = edge.x * edge.y * (1.0 - smoothstep(20.0, 40.0, float(i)));
            // Flou croissant avec la longueur du rayon réfléchi : net au contact, trouble au loin.
            float blur = clamp(length(b - origin) * 0.8, 2.5, 9.0);
            return vec4(sceneBlurred(hit.xy, blur), fade);
        }
    }
    return vec4(0.0);
}

vec3 applyFog(vec3 color) {
    return mix(color, fogTint(inWorldPos), fogAmount(inWorldPos));
}

void main() {
    float t = uintBitsToFloat(pc.params.z);
    vec2 p = inWorldPos.xz;

    uint slot = liquidSlot(min(inKind, 3u));
    if (inKind == kMagma && slot != 0u) {
        // Lave : texture animée du jeu (une répétition tous les 8 yards), émissive.
        vec3 lava = texture(textures[nonuniformEXT(slot)], mod(p, 4096.0) / 8.0).rgb;
        outColor = vec4(pow(applyFog(lava * 1.15), vec3(1.0 / 2.2)), 1.0);
        return;
    }
    if (inKind == kMagma) {
        // Lave : émissive, deux couches de bruit qui dérivent (coordonnées ramenées près de 0).
        vec2 q = mod(p, 2048.0);
        float fp = length(fwidth(q));
        float n = noise(q * 0.05 + vec2(t * 0.020, t * 0.012)) * 0.55
                + noise(q * 0.13 - vec2(t * 0.045, 0.0)) * 0.30
                + mix(0.5, noise(q * 0.31 + vec2(0.0, t * 0.08)), waveFilter(0.31, fp)) * 0.15;
        vec3 color = mix(vec3(0.55, 0.06, 0.01), vec3(1.0, 0.55, 0.08), smoothstep(0.35, 0.8, n));
        color += vec3(1.0, 0.85, 0.4) * pow(n, 6.0) * 1.5;
        outColor = vec4(pow(applyFog(color), vec3(1.0 / 2.2)), 1.0);
        return;
    }

    // Courant des rivières : le motif (rides, texture) glisse dans le sens du courant. Deux phases
    // décalées d'une demi-période se relaient (chacune repart de zéro quand son poids est nul) : le
    // motif ne s'étire jamais, même quand le courant varie d'un endroit à l'autre.
    float fp = length(fwidth(p));
    vec2 flowVel = inFlow * kRiverSpeed;
    float ph0 = fract(t / kFlowPeriod), ph1 = fract(t / kFlowPeriod + 0.5);
    float w0 = 1.0 - abs(2.0 * ph0 - 1.0), w1 = 1.0 - w0;
    vec2 off0 = flowVel * (ph0 * kFlowPeriod), off1 = flowVel * (ph1 * kFlowPeriod);
    // Deux motifs indépendants mélangés perdent du contraste (x 0,71 à mi-chemin) : compensé.
    float flowNorm = inversesqrt(w0 * w0 + w1 * w1);
    vec2 slope;
    if (dot(inFlow, inFlow) > 1e-4)
        slope = (waveSlope(p - off0, t, inKind, fp) * w0 + waveSlope(p - off1, t, inKind, fp) * w1) * flowNorm;
    else
        slope = waveSlope(p, t, inKind, fp);
    vec3 n = normalize(vec3(-slope.x, 1.0, -slope.y));
    vec3 toCamera = pc.cameraPos.xyz - inWorldPos;
    float viewDist = length(toCamera);
    vec3 v = toCamera / viewDist;
    vec3 sun = normalize(pc.sunDir.xyz);
    bool below = v.y < 0.0;
    if (below) n = -n;  // vue depuis le dessous

    // Couleur propre du liquide et distance d'absorption.
    vec3 shallow, deep;
    float depthScale;
    if (inKind == kOcean) {
        shallow = pc.oceanClose.rgb; deep = pc.oceanFar.rgb; depthScale = 25.0;
    } else if (inKind == kWater) {
        shallow = pc.riverClose.rgb; deep = pc.riverFar.rgb; depthScale = 10.0;
    } else {  // slime
        shallow = vec3(0.25, 0.45, 0.06); deep = vec3(0.10, 0.25, 0.02); depthScale = 4.0;
    }

    // Épaisseur d'eau traversée jusqu'au fond (profondeur de la scène derrière la surface).
    vec2 screenUv = gl_FragCoord.xy / vec2(textureSize(sceneDepth, 0));
    float surfaceLinear = linearDepth(gl_FragCoord.z);
    float behindLinear = linearDepth(texture(sceneDepth, screenUv).r);
    float rayScale = viewDist / max(surfaceLinear, 1e-3);  // distance le long du rayon / profondeur
    float alongRay = max(behindLinear - surfaceLinear, 0.0) * rayScale;
    float thickness = below ? 2.0 : alongRay * max(v.y, 0.05);  // hauteur d'eau au-dessus du fond
    thickness = min(thickness, max(inDepth, 0.0) + 50.0);

    // Réfraction : le fond déformé par les vagues (sauf si l'échantillon déformé est devant l'eau).
    float distortion = 0.035 * clamp(alongRay / 3.0, 0.0, 1.0) / (1.0 + viewDist * 0.02);
    vec2 refrUv = screenUv + slope * distortion * 4.0;
    if (linearDepth(texture(sceneDepth, refrUv).r) < surfaceLinear) refrUv = screenUv;
    vec3 refracted = sceneAt(refrUv);

    // Absorption le long du trajet dans l'eau : le fond s'efface vers la couleur du liquide.
    float d = clamp(thickness / depthScale, 0.0, 1.0);
    vec3 body = mix(shallow, deep, d);
    float detail = 1.0;
    if (slot != 0u) {
        // Texture animée du jeu : motif de la surface (une répétition tous les 8 yards), déformé par
        // les vagues ; module la couleur du liquide autour de sa luminance moyenne.
        // Deux échelles (8 yards, puis 13,7 yards tournée de 37°) mêlées selon un bruit lent : la
        // répétition de la texture ne se voit plus.
        // Emportée par le courant comme les rides (mêmes phases).
        vec2 q = mod(p, 4096.0);
        mat2 turn = mat2(0.7986, 0.6018, -0.6018, 0.7986);
        vec4 tex = texture(textures[nonuniformEXT(slot)], (q - off0) / 8.0 + slope * 0.6) * w0 +
                   texture(textures[nonuniformEXT(slot)], (q - off1) / 8.0 + slope * 0.6) * w1;
        vec4 tex2 = texture(textures[nonuniformEXT(slot)], turn * (q - off0) / 13.7 + slope * 0.4 + vec2(0.37, 0.61)) * w0 +
                    texture(textures[nonuniformEXT(slot)], turn * (q - off1) / 13.7 + slope * 0.4 + vec2(0.37, 0.61)) * w1;
        float m = smoothstep(0.3, 0.7, noise(mod(p, 2048.0) * 0.04 + vec2(t * 0.01, 0.0)));
        tex = mix(tex, tex2, m);
        detail = mix(1.0, dot(tex.rgb, vec3(0.299, 0.587, 0.114)) * 2.6, 0.35);
        if (inKind > kMagma) body = mix(body, tex.rgb, 0.5);  // slime : sa propre couleur
    }
    // Lumière diffusée dans la masse d'eau : indépendante des rides (sinon la surface paraît bosselée
    // et mate, comme un sol).
    vec3 lit = body * detail * (pc.ambient.rgb + pc.sunColor.rgb * clamp(sun.y, 0.0, 1.0) * 0.6) * 1.2;
    // Vu du dessous, le trajet dans l'eau est en deçà de la surface (déjà dans le brouillard) : la
    // surface laisse voir le ciel et les berges, légèrement teintés.
    // Surtout selon la hauteur d'eau : près des berges et vu de haut, le fond reste visible.
    float absorbed = below ? 0.2 : 1.0 - exp(-(alongRay * 0.25 + thickness) / (depthScale * 0.6));
    vec3 transmitted = mix(refracted * mix(vec3(1.0), shallow * 2.5, 0.35), lit, absorbed);

    // Reflet : la scène visible (arbres, berges, bâtiments), sinon le ciel ; Fresnel.
    // Reflet et Fresnel avec des rides adoucies : un miroir légèrement troublé, pas des plaques
    // martelées ; les rides complètes ne servent qu'aux éclats du soleil.
    vec3 nr = below ? n : normalize(vec3(-slope.x * 0.45, 1.0, -slope.y * 0.45));
    float cosTheta = max(dot(nr, v), 0.0);
    float fresnel = 0.03 + 0.97 * pow(1.0 - cosTheta, 4.0);
    vec3 r = reflect(-v, nr);
    vec3 skyColor = mix(pc.fogColor.rgb, pc.skyColor.rgb, clamp(r.y * 1.5, 0.0, 1.0));
    vec3 reflected = skyColor;
    if (!below) {
        // Rayon du reflet de la scène avec des vagues adoucies : image cohérente des berges.
        vec3 rs = reflect(-v, normalize(vec3(-slope.x * 0.7, 1.0, -slope.y * 0.7)));
        vec4 ssr = screenReflection(inWorldPos + vec3(0.0, 0.05, 0.0), rs, viewDist);
        reflected = mix(skyColor, ssr.rgb, ssr.a);
    }
    // Eau de rivière : reflet atténué (pas un miroir), un peu absorbé par la teinte de l'eau.
    fresnel = clamp(fresnel, 0.0, 0.7);
    if (!below) reflected *= mix(vec3(1.0), shallow * 2.5, 0.2);
    // Vu du dessous : au-delà de l'angle critique (~49°), réflexion totale (fenêtre de Snell).
    if (below) fresnel = 1.0 - smoothstep(0.62, 0.72, cosTheta);
    vec3 color = mix(transmitted, reflected, fresnel);
    // Soleil : une traînée lumineuse douce (rides adoucies, lobe large) et quelques éclats fins sur les
    // rides complètes ; plus de plaques granuleuses.
    // Soleil dessiné dans le ciel (pas la lumière du jeu, fixe au nord-ouest) ; éteint sous l'horizon.
    vec3 skySun = normalize(vec3(pc.riverClose.w, pc.riverFar.w, pc.oceanClose.w));
    float sunUp = smoothstep(-0.02, 0.06, skySun.y);
    vec3 rSheen = reflect(-v, below ? n : normalize(vec3(-slope.x * 0.45, 1.0, -slope.y * 0.45)));
    float sheen = pow(max(dot(rSheen, skySun), 0.0), 160.0) * 1.6;
    float sparkle = pow(max(dot(reflect(-v, n), skySun), 0.0), 1000.0) * 3.0;
    float specular = below ? 0.0 : (sheen + sparkle) * sunUp;
    color += pc.sunColor.rgb * specular;

    // Écume des berges : là où l'eau est très peu profonde, motif mouvant.
    if (!below && inKind != kMagma) {
        float shore = 1.0 - smoothstep(0.0, 0.15, thickness);
        vec2 q = mod(p, 2048.0);
        float foamNoise = noise(q * 1.7 + vec2(t * 0.35, -t * 0.25)) * 0.6 + noise(q * 4.3 - vec2(0.0, t * 0.6)) * 0.4;
        // Par plaques le long de la berge (bruit lent qui dérive), pas en liseré continu.
        float patches = smoothstep(0.35, 0.7, noise(q * 0.12 + vec2(t * 0.03, t * 0.02)));
        float foam = shore * patches * smoothstep(0.35, 0.75, foamNoise + shore * 0.35);
        foam *= 1.0 - smoothstep(60.0, 150.0, viewDist);
        // Discrète : surtout là où l'eau court (une eau calme n'écume presque pas), teinte de l'eau
        // éclairée plutôt qu'un blanc pur (sinon liserés blancs le long des berges ombragées).
        foam *= 0.25 + 0.75 * clamp(length(inFlow), 0.0, 1.0);
        color = mix(color, mix(lit, pc.ambient.rgb + pc.sunColor.rgb * 0.5, 0.5) * 1.3, foam * 0.3);
    }
    // Bord net avec le sol : l'épaisseur s'annule au contact, sans ligne visible.
    float edge = below ? 1.0 : smoothstep(0.0, 0.08, alongRay);

    outColor = vec4(pow(applyFog(color), vec3(1.0 / 2.2)), edge);
}
