#version 450
// A stand-in for a ground program of the game that lights by spherical harmonics (tests/test_rt_guide_sh.py): no cube, no loop; a unit vector (a product with 1 / sqrt) turned by the 3x3 of the bank's words
// 44 to 54 in rows of four, three albedo factors that both terms of each channel share, and the harmonics' L0 constant. Not game data: written for the test, compiled with glslang.
layout(set = 0, binding = 6) uniform C3 { float f[512]; } c3;
layout(location = 2) in vec4 in_attr2;
layout(location = 3) in vec4 in_attr3;
layout(location = 0) out vec4 frag_color0;
void main() {
    float inv = inversesqrt(dot(in_attr3.xyz, in_attr3.xyz));
    float x = in_attr3.x * inv, y = in_attr3.y * inv, z = in_attr3.z * inv;
    float nx = fma(z, c3.f[46], fma(y, c3.f[44], x * c3.f[45]));
    float ny = fma(z, c3.f[50], fma(y, c3.f[48], x * c3.f[49]));
    float nz = fma(z, c3.f[54], fma(y, c3.f[52], x * c3.f[53]));
    float ar = in_attr2.x * c3.f[1], ag = in_attr2.y * c3.f[2], ab = in_attr2.z * c3.f[3];
    float sh = 0.282094985 + nx * c3.f[60] + ny * c3.f[61] + nz * c3.f[62];
    float s0 = c3.f[20] * max(nz, 0.0), s1 = c3.f[21] * max(nz, 0.0), s2 = c3.f[22] * max(nz, 0.0);
    frag_color0.x = max(ar * s0, 0.0) + max(ar * sh, 0.0);
    frag_color0.y = max(ag * s1, 0.0) + max(ag * sh, 0.0);
    frag_color0.z = max(ab * s2, 0.0) + max(ab * sh, 0.0);
    frag_color0.w = 1.0;
}
