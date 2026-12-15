#version 450

// Sprite de particule : 4 sommets (bande de triangles) par instance.
layout(location = 0) in vec3 inPosition;
layout(location = 1) in float inRotation;
layout(location = 2) in vec2 inSize;     // demi-taille
layout(location = 3) in vec4 inColor;    // espace gamma
layout(location = 4) in uint inSlotFlags;
layout(location = 5) in vec4 inUv;       // u0, v0, u1, v1
layout(location = 6) in uint inSlots23;  // multi-texture : slots des textures 2 et 3
layout(location = 7) in float inAlphaCutoff;
layout(location = 8) in vec2 inMult;     // multiplicateurs de couleur et d'alpha (EXP2)
layout(location = 9) in vec4 inTexPos;   // origine des textures 2 (xy) et 3 (zw)
layout(location = 10) in vec2 inTexScale;
layout(location = 11) in vec3 inAxis;      // sprites étirés : axe dans le monde (opposé à la vitesse)

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // x = 1 si texturé, y = mode de mélange
    vec4 sunColor;
    vec4 ambient;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 batchColor;
} pc;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec2 outUv;
layout(location = 2) out vec4 outColor;
layout(location = 3) flat out uint outSlotFlags;
layout(location = 4) out vec4 outUv23;   // textures 2 (xy) et 3 (zw)
layout(location = 5) flat out uint outSlots23;
layout(location = 6) flat out vec3 outCutoffMult;

const uint kHorizontal = 1u;

void main() {
    vec2 corner = vec2((gl_VertexIndex & 1) != 0 ? 1.0 : -1.0, (gl_VertexIndex & 2) != 0 ? 1.0 : -1.0);
    float c = cos(inRotation), s = sin(inRotation);
    vec2 r = vec2(c * corner.x - s * corner.y, s * corner.x + c * corner.y) * inSize;
    vec3 right = pc.cameraRight.xyz, up = pc.cameraUp.xyz;
    if ((inSlotFlags & kHorizontal) != 0u) {
        right = vec3(1.0, 0.0, 0.0);
        up = vec3(0.0, 0.0, -1.0);
    }
    vec3 world = inPosition + right * r.x + up * r.y;
    // Traînée (1) ou tête orientée selon la vitesse (2) : un côté le long de l'axe, l'autre perpendiculaire
    // à l'axe et à la direction de vue (ruban tourné vers la caméra).
    uint stretch = (inSlotFlags >> 4) & 3u;
    float axisLength = length(inAxis);
    if (stretch != 0u && axisLength > 1e-4) {
        vec3 dir = inAxis / axisLength;
        vec3 side = cross(dir, normalize(inPosition - pc.cameraPos.xyz));
        float sideLength = length(side);
        if (sideLength > 1e-3) {
            vec3 along = stretch == 1u ? inAxis * 0.5 : dir * inSize.x;
            world = inPosition + along * corner.x + side / sideLength * inSize.y * corner.y;
        }
    }
    outWorldPos = world;
    outUv = vec2(mix(inUv.x, inUv.z, corner.x * 0.5 + 0.5), mix(inUv.w, inUv.y, corner.y * 0.5 + 0.5));
    outColor = inColor;
    outSlotFlags = inSlotFlags;
    // Coin dans [0, 1] (v vers le bas, comme la case de l'atlas), répété puis décalé par particule.
    vec2 local = vec2(corner.x * 0.5 + 0.5, 0.5 - corner.y * 0.5);
    outUv23 = vec4(local * inTexScale.x + inTexPos.xy, local * inTexScale.y + inTexPos.zw);
    outSlots23 = inSlots23;
    outCutoffMult = vec3(inAlphaCutoff, inMult);
    gl_Position = pc.viewProj * vec4(world, 1.0);
}
