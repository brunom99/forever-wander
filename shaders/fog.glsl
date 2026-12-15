// Brouillard des scènes, à inclure après le bloc de push constants (pc.cameraPos : position et début du
// brouillard en w ; pc.sunDir : direction du soleil et fin du brouillard en w ; pc.fogColor : couleur et,
// en w, ambiance (0 ou 1) + 2 x hauteur de la caméra au-dessus du sol en 1/16 de yard, TerrainDrawParams::fogPacked).
// Brouillard du jeu (LightData : fin et début par zone et par heure) rendu en brouillard de hauteur :
// à sa distance nominale au sol, il s'éclaircit en altitude (sinon, vu d'en haut, tout est noyé).
// Avec l'ambiance s'y ajoutent une brume qui s'épaissit vers le bas et un brouillard éclairé du côté
// du soleil.

const float kFogHeight = 60.0;   // yards : épaisseur de la couche de brouillard (Viewer.cpp, même valeur)
const float kMistHeight = 40.0;  // yards : épaisseur caractéristique de la brume

float fogAltitudeUnits() { return floor(pc.fogColor.w * 0.5); }  // 1/16 de yard
float fogAltitude() { return fogAltitudeUnits() / 16.0; }
float fogAtmosphere() { return pc.fogColor.w - 2.0 * fogAltitudeUnits(); }

// Primitive de la densité relative min(1, exp(-u)) (u : hauteur au-dessus du sol / kFogHeight).
float fogColumn(float u) { return u <= 0.0 ? u : 1.0 - exp(-u); }

float fogAmount(vec3 worldPos) {
    vec3 d = worldPos - pc.cameraPos.xyz;
    float dist = length(d);
    // Densité moyenne le long du rayon : distance « vue à travers le brouillard du sol ».
    float uc = fogAltitude() / kFogHeight;
    float up = uc + d.y / kFogHeight;
    float density = abs(up - uc) > 1e-3 ? (fogColumn(up) - fogColumn(uc)) / (up - uc)
                                        : (uc <= 0.0 ? 1.0 : exp(-uc));
    float fogDist = dist * density;
    float fog = clamp((fogDist - pc.cameraPos.w) / max(pc.sunDir.w - pc.cameraPos.w, 1.0), 0.0, 1.0);
    float a = fogAtmosphere();
    if (a <= 0.0) return fog;
    // Densité ρ(h) = ρ0 exp(-(h - caméra) / H), intégrée le long du rayon (forme exacte).
    // Plus dense vers le bas, sans excès vu d'en haut ; rien dans les 30 premiers yards.
    float k = clamp(d.y / kMistHeight, -1.2, 20.0);
    float along = abs(k) > 1e-3 ? (1.0 - exp(-k)) / k : 1.0;
    float rho0 = a * 0.16 / max(pc.sunDir.w, 100.0);
    float mist = 1.0 - exp(-rho0 * max(dist - 30.0, 0.0) * along);
    return 1.0 - (1.0 - fog) * (1.0 - mist);
}

vec3 fogTint(vec3 worldPos) {
    float a = fogAtmosphere();
    if (a <= 0.0) return pc.fogColor.rgb;
    vec3 v = normalize(worldPos - pc.cameraPos.xyz);
    vec3 sun = normalize(pc.sunDir.xyz);
    float s = max(dot(v, sun), 0.0);
    // Diffusion vers l'avant (Mie) : halo large et cœur serré, seulement le soleil levé.
    float glow = (0.45 * pow(s, 5.0) + 0.8 * pow(s, 32.0)) * smoothstep(-0.05, 0.2, sun.y);
    return pc.fogColor.rgb * (1.0 + a * glow * vec3(1.2, 1.0, 0.75));
}
