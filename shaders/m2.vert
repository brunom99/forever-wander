#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in uint inFlags;   // bits 0-7 : kM2Vertex* ; bits 16-31 : slot de texture
layout(location = 4) in mat4 inModel;   // par instance (emplacements 4 à 7)
layout(location = 8) in vec4 inLight;   // par instance : éclairage imposé si a = 1
layout(location = 9) in vec3 inPivot;   // centre du billboard (repère du modèle)
layout(location = 10) in uvec4 inBones;
layout(location = 11) in vec4 inWeights;
layout(location = 12) in uint inBoneOffset;  // par instance : première matrice de sa pose (~0 : statique)
layout(location = 13) in uint inUvOffset;    // par instance : matrices des animations de texture (~0 : aucune)

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 cameraPos;  // w = début du brouillard
    vec4 sunDir;     // w = fin du brouillard
    vec4 fogColor;
    uvec4 params;    // x = 1 si texturé, y = mode de mélange (effets)
    vec4 sunColor;
    vec4 ambient;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 batchColor;
} pc;

// Poses des modèles animés de la frame (matrices des os, repère du modèle).
layout(std430, set = 2, binding = 0) readonly buffer Bones {
    mat4 bones[];
};

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;
layout(location = 3) flat out uint outFlags;
layout(location = 4) out vec4 outLight;

const uint kBillboard = 4u;
const uint kBillboardCylinder = 8u;

void main() {
    // Animation : mélange des matrices des os du sommet.
    mat4 skin = mat4(1.0);
    float total = dot(inWeights, vec4(1.0));
    if (inBoneOffset != 0xFFFFFFFFu && total > 0.01) {
        skin = bones[inBoneOffset + inBones.x] * inWeights.x;
        if (inWeights.y > 0.0) skin += bones[inBoneOffset + inBones.y] * inWeights.y;
        if (inWeights.z > 0.0) skin += bones[inBoneOffset + inBones.z] * inWeights.z;
        if (inWeights.w > 0.0) skin += bones[inBoneOffset + inBones.w] * inWeights.w;
        skin *= 1.0 / total;
    }

    vec3 world;
    vec3 normal;
    if ((inFlags & (kBillboard | kBillboardCylinder)) != 0u) {
        // Billboard : le plan du sprite (axes y et z du modèle) fait face à la caméra.
        // Repère réordonné : x = avant (vers la caméra), y = haut, z = droite du modèle vue de face.
        // L'animation déplace et met à l'échelle le sprite, sans le tourner.
        vec3 pivot = (inModel * (skin * vec4(inPivot, 1.0))).xyz;
        float boneScale = (length(skin[0].xyz) + length(skin[1].xyz) + length(skin[2].xyz)) / 3.0;
        float scale = length(inModel[0].xyz) * boneScale;
        vec3 toCamera = pc.cameraPos.xyz - pivot;
        vec3 forward, up, right;
        if ((inFlags & kBillboard) != 0u) {
            forward = normalize(toCamera);
            up = pc.cameraUp.xyz;
            right = pc.cameraRight.xyz;
        } else {
            up = normalize(mat3(inModel) * vec3(0.0, 1.0, 0.0));
            forward = toCamera - dot(toCamera, up) * up;
            forward = length(forward) > 1e-4 ? normalize(forward) : pc.cameraRight.xyz;
            right = cross(-forward, up);
        }
        vec3 d = (inPosition - inPivot) * scale;
        world = pivot + forward * d.x + up * d.y - right * d.z;
        normal = forward;
    } else {
        world = (inModel * (skin * vec4(inPosition, 1.0))).xyz;
        normal = mat3(inModel) * (mat3(skin) * inNormal);  // rotation + échelle uniforme
    }
    outWorldPos = world;
    outNormal = normal;
    // Animation de texture (cascades, eau, lave) : coordonnées transformées par la matrice de la frame.
    uint uvAnim = (inFlags >> 8) & 0xFFu;
    outUv = (uvAnim != 0u && inUvOffset != 0xFFFFFFFFu) ? (bones[inUvOffset + uvAnim - 1u] * vec4(inUv, 0.0, 1.0)).xy
                                                         : inUv;
    outFlags = inFlags;
    outLight = inLight;
    gl_Position = pc.viewProj * vec4(world, 1.0);
}
