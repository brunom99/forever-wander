#version 450

layout(location = 0) in vec2 inNdc;

layout(push_constant) uniform Push {
    mat4 inverseViewProj;
    vec4 cameraPos;
    vec4 sunDir;     // w = 1 si le soleil est levé
    vec4 sunColor;
    vec4 colors[6];  // zénith, milieu, bande 1, bande 2, brume, horizon
    vec4 cloudSun;      // face éclairée ; w = couverture (0 : pas de nuages)
    vec4 cloudEmissive; // lumière propre ; w = temps (s)
    vec4 cloudAmbient;  // face à l'ombre
} pc;

layout(location = 0) out vec4 outColor;

// Bruit de valeur 2D (hash sans sin(), stable).
float hash(vec2 p) {
    vec3 p3 = fract(vec3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return fract((p3.x + p3.y) * p3.z);
}
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), u.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), u.x), u.y);
}
float fbm(vec2 p) {
    float sum = 0.0, amplitude = 0.5;
    for (int i = 0; i < 5; ++i) {
        sum += noise(p) * amplitude;
        p = mat2(1.6, 1.2, -1.2, 1.6) * p + vec2(3.1, 1.7);
        amplitude *= 0.5;
    }
    return sum / 0.97;
}

void main() {
    vec4 p = pc.inverseViewProj * vec4(inNdc, 0.5, 1.0);
    vec3 dir = normalize(p.xyz / p.w - pc.cameraPos.xyz);
    float e = dir.y;  // sinus de la hauteur au-dessus de l'horizon

    // Dégradé par paliers, comme le dôme du jeu : de l'horizon (brouillard) au zénith. Le passage du
    // brouillard à la brume commence un peu sous l'horizon et s'étale sur ~7° : le relief lointain,
    // fondu dans la couleur du brouillard, rejoint le ciel sans ligne nette.
    const float stops[6] = float[6](1.0, 0.5, 0.3, 0.18, 0.08, -0.03);  // chaque fondu sur 6° au moins
    vec3 color = pc.colors[5].rgb;
    for (int i = 4; i >= 0; --i)
        color = mix(color, pc.colors[i].rgb, smoothstep(stops[i + 1], stops[i], e));

    // Soleil : disque et halo.
    vec3 sunLight = vec3(0.0);
    if (pc.sunDir.w > 0.0) {
        float s = max(dot(dir, normalize(pc.sunDir.xyz)), 0.0);
        float disc = smoothstep(0.99955, 0.9998, s);
        float glow = pow(s, 400.0) * 0.6 + pow(s, 24.0) * 0.15;
        sunLight = pc.sunColor.rgb * (disc * 3.0 + glow) * smoothstep(-0.05, 0.02, e);
    }

    // Nuages : couche plane en altitude (projection de la direction), bruit fractal qui dérive avec le
    // temps. Couverture, couleurs éclairée / à l'ombre et lumière propre : LightData, selon le lieu et l'heure.
    float cover = pc.cloudSun.w;
    float clouds = 0.0;
    if (cover > 0.0 && e > 0.0) {
        float t = pc.cloudEmissive.w;
        vec2 uv = dir.xz / (e + 0.12) * 1.6 + vec2(t * 0.006, t * 0.0025);
        float n = fbm(uv);
        clouds = smoothstep(1.0 - cover - 0.05, 1.0 - cover + 0.3, n);
        // Relief : plus clair du côté du soleil (le bruit décroît vers lui).
        vec2 toSun = pc.sunDir.xz;
        toSun = length(toSun) > 1e-3 ? normalize(toSun) : vec2(1.0, 0.0);
        float towardSun = fbm(uv + toSun * 0.12);
        float lit = clamp(0.55 + (n - towardSun) * 4.0, 0.0, 1.0);
        vec3 cloudColor = mix(pc.cloudAmbient.rgb, pc.cloudSun.rgb, lit) + pc.cloudEmissive.rgb;
        // Fondus près de l'horizon (dans la brume) et sur les bords des nuages.
        clouds *= smoothstep(0.0, 0.25, e) * 0.92;
        color = mix(color, cloudColor, clouds);
    }
    color += sunLight * (1.0 - clouds);
    outColor = vec4(pow(color, vec3(1.0 / 2.2)), 1.0);
}
