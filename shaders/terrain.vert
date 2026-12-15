#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec4 inColor;      // MCCV
layout(location = 3) in vec2 inChunkUv;
layout(location = 4) in uvec4 inTextures;  // slot de texture de chaque couche
layout(location = 5) in uvec4 inChunk;     // x = index du chunk, y = nombre de couches
layout(location = 6) in uvec4 inTextures2; // couches 4 à 7

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // x = slot des masques alpha, y = 1 si texturé
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec4 outColor;
layout(location = 3) out vec2 outChunkUv;
layout(location = 4) flat out uvec4 outTextures;
layout(location = 5) flat out uvec4 outChunk;
layout(location = 6) flat out uvec4 outTextures2;

void main() {
    outWorldPos = inPosition;
    outNormal = inNormal;
    outColor = inColor;
    outChunkUv = inChunkUv;
    outTextures = inTextures;
    outChunk = inChunk;
    outTextures2 = inTextures2;
    gl_Position = pc.viewProj * vec4(inPosition, 1.0);
}
