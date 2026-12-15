#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in float inDepth;
layout(location = 2) in uint inKind;

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // z = temps (float)
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out float outDepth;
layout(location = 2) flat out uint outKind;
layout(location = 3) out vec2 outFlow;  // courant des rivières (fraction de la vitesse), x et z

void main() {
    outWorldPos = inPosition;
    outDepth = inDepth;
    outKind = inKind & 0xFFu;
    // Bits 8 à 23 : courant (deux int8), world/RiverFlow.
    outFlow = vec2(float(int(inKind << 16) >> 24), float(int(inKind << 8) >> 24)) / 127.0;
    gl_Position = pc.viewProj * vec4(inPosition, 1.0);
}
