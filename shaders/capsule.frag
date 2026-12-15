#version 450

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inLocalNormal;

layout(push_constant) uniform Push {
    mat4 viewProj;
    vec4 base;
    vec4 shape;
    vec4 color;
    vec4 cameraPos;
    vec4 sunDir;
    vec4 sunColor;
    vec4 ambient;
    vec4 fogColor;
} pc;

layout(location = 0) out vec4 outColor;

void main() {
    vec3 n = normalize(inNormal);
    vec3 base = pc.color.rgb;
    // Face avant : bande claire, pour voir où regarde le personnage.
    if (-inLocalNormal.z > 0.8 && abs(inLocalNormal.y) < 0.6) base = mix(base, vec3(1.0, 0.85, 0.3), 0.8);

    vec3 sun = normalize(pc.sunDir.xyz);
    float diffuse = max(dot(n, sun), 0.0);
    vec3 light = pc.sunColor.rgb * diffuse + pc.ambient.rgb * (0.75 + 0.25 * n.y) + vec3(0.08);
    // Liseré pour rester lisible de nuit ou dans l'ombre.
    vec3 view = normalize(pc.cameraPos.xyz - inWorldPos);
    float rim = pow(1.0 - max(dot(n, view), 0.0), 3.0);
    vec3 lit = base * light + base * rim * 0.6;

    float dist = distance(inWorldPos, pc.cameraPos.xyz);
    float fog = clamp((dist - pc.cameraPos.w) / max(pc.sunDir.w - pc.cameraPos.w, 1.0), 0.0, 1.0);
    outColor = vec4(pow(mix(lit, pc.fogColor.rgb, fog), vec3(1.0 / 2.2)), 1.0);
}
