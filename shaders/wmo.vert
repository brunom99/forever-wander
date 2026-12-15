#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inColor;   // MOCV
layout(location = 4) in uint inFlags;   // bits 0-7 : kWmoVertex* ; bits 16-31 : slot de texture

layout(push_constant) uniform Push {
    mat4 viewProj;
    mat4 model;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    vec4 ambient;
    uvec4 params;    // x = 1 si texturé
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;
layout(location = 3) out vec4 outColor;
layout(location = 4) flat out uint outFlags;

void main() {
    vec4 world = pc.model * vec4(inPosition, 1.0);
    outWorldPos = world.xyz;
    outNormal = mat3(pc.model) * inNormal;  // rotation + échelle uniforme
    outUv = inUv;
    outColor = inColor;
    outFlags = inFlags;
    gl_Position = pc.viewProj * world;
}
