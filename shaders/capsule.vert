#version 450

// Capsule procédurale (aucun tampon de sommets) : une sphère UV coupée à l'équateur, dont les deux
// hémisphères sont écartés de la longueur du cylindre. kRings rangées par hémisphère, kSegments autour.
const int kSegments = 24;
const int kRings = 8;  // par hémisphère

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 base;      // xyz = pieds, w = rayon
    vec4 shape;     // x = hauteur totale, y = orientation (yaw), z = 1 si au sol
    vec4 color;
    vec4 cameraPos; // w = début du brouillard
    vec4 sunDir;    // w = fin du brouillard
    vec4 sunColor;
    vec4 ambient;
    vec4 fogColor;
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec3 outLocalNormal;

void main() {
    // 6 sommets par quadrilatère ; (2 * kRings + 1) rangées de quadrilatères (dont le cylindre).
    int quad = gl_VertexIndex / 6;
    int corner = gl_VertexIndex % 6;
    const int du[6] = int[6](0, 1, 1, 0, 1, 0);
    const int dv[6] = int[6](0, 0, 1, 0, 1, 1);
    int seg = quad % kSegments + du[corner];
    int ring = quad / kSegments + dv[corner];  // 0 .. 2 * kRings + 1

    // Anneau 0..kRings : hémisphère du haut ; kRings+1..2*kRings+1 : celui du bas (équateur dédoublé).
    bool top = ring <= kRings;
    float theta = 3.14159265 * float(top ? ring : ring - 1) / float(2 * kRings);
    float phi = 6.28318531 * float(seg) / float(kSegments);
    vec3 n = vec3(sin(theta) * cos(phi), cos(theta), sin(theta) * sin(phi));

    float r = pc.base.w;
    float halfCylinder = max(pc.shape.x * 0.5 - r, 0.0);
    vec3 center = pc.base.xyz + vec3(0.0, pc.shape.x * 0.5, 0.0);
    vec3 p = center + n * r + vec3(0.0, top ? halfCylinder : -halfCylinder, 0.0);

    outWorldPos = p;
    outNormal = n;
    // Normale dans le repère du personnage (avant = -Z local) pour marquer sa face avant.
    float c = cos(pc.shape.y), s = sin(pc.shape.y);
    outLocalNormal = vec3(c * n.x + s * n.z, n.y, -s * n.x + c * n.z);
    gl_Position = pc.viewProj * vec4(p, 1.0);
}
