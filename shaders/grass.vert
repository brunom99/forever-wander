#version 450

// Herbes du sol (ground effects) : un modèle M2 statique par appel, une instance par brin.
// Sorties identiques à m2.vert (même shader de fragments).

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in uint inFlags;
layout(location = 4) in vec3 inOrigin;  // par instance : pied du brin (repère du viewer)
layout(location = 5) in uint inPacked;  // par instance : lacet (bits 0-7), échelle x 100 (bits 8-15)

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;    // w = début du brouillard
    vec4 sunDir;       // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;
    vec4 sunColor;
    vec4 ambient;
    vec4 cameraRight;  // w = distance où les brins commencent à rapetisser
    vec4 cameraUp;     // w = distance où ils ont disparu
    vec4 batchColor;   // x = temps (s), y = amplitude du vent
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;
layout(location = 3) flat out uint outFlags;
layout(location = 4) out vec4 outLight;

void main() {
    float yaw = float(inPacked & 0xFFu) * (6.2831853 / 256.0);
    float scale = float((inPacked >> 8) & 0xFFu) * 0.01;
    // Au loin, les brins rapetissent jusqu'à disparaître dans le sol (pas de bord net).
    float distance = length(inOrigin.xz - pc.cameraPos.xz);
    scale *= clamp((pc.cameraUp.w - distance) / max(pc.cameraUp.w - pc.cameraRight.w, 1.0), 0.0, 1.0);

    float c = cos(yaw), s = sin(yaw);
    vec3 p = inPosition * scale;
    vec3 world = inOrigin + vec3(c * p.x + s * p.z, p.y, -s * p.x + c * p.z);
    // Vent : le haut des brins oscille, en phase avec ses voisins (ondes qui traversent le pré).
    float phase = dot(inOrigin.xz, vec2(0.21, 0.13));
    float sway = max(p.y, 0.0) * pc.batchColor.y;
    world.x += sway * sin(pc.batchColor.x * 1.7 + phase);
    world.z += sway * 0.6 * sin(pc.batchColor.x * 1.3 + phase * 1.3);

    outWorldPos = world;
    outNormal = vec3(0.0, 1.0, 0.0);  // éclairés comme le sol qui les porte
    outUv = inUv;
    outFlags = inFlags;
    outLight = vec4(0.0);
    gl_Position = pc.viewProj * vec4(world, 1.0);
}
