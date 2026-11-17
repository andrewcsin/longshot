#version 450
// A stand-in for a water program of the game (tests/test_rt_water_spirv.py): the blocks and inputs by the names the translator gives them, and the four light terms the patch takes out, in the shapes the real
// programs have (the draw's diffuse scale at word 106 of c5, the sun's colour at words 20 to 22 of c6, the cluster's light count at ((x + (y + 8)) - z) >> 2 of ssbo0, the baked ambient in the inputs 13 to 15).
// Not game data: written for the test, compiled with glslang.
layout(set = 0, binding = 11) uniform C5 { float f[512]; } c5;
layout(set = 0, binding = 12) uniform C6 { float f[512]; } c6;
layout(set = 0, binding = 14) buffer S0 { uint u[]; } ssbo0;
layout(location = 13) in vec4 in_attr13;
layout(location = 14) in vec4 in_attr14;
layout(location = 15) in vec4 in_attr15;
layout(location = 0) out vec4 frag_color0;
void main() {
    const uint x = uint(c5.f[1]), y = uint(c5.f[2]), z = uint(c5.f[3]);
    const uint count = ssbo0.u[((x + (y + 8u)) - z) >> 2u];
    vec3 diffuse = vec3(0.0);
    for (uint i = 0u; i < count; i++) diffuse += vec3(float(ssbo0.u[i + 16u]) * 0.001);
    const vec3 sun = vec3(c6.f[20], c6.f[21], c6.f[22]);
    const vec3 ambient = in_attr13.xyz + in_attr14.xyz + vec3(in_attr15.w);
    const float tint = c5.f[7];   // (stays: a term of the game's that is not a light)
    frag_color0 = vec4((diffuse + sun + ambient) * c5.f[106] + vec3(tint), 1.0);
}
