// SPDX-License-Identifier: GPL-3.0-or-later
// The residual's evaluator: the ops of a draw's folded base colour (rt_recipe_fold.h makes the residual), written once. This file is GLSL and, through
// rt_recipe_shim.h, C++ as well: shaders/rt_hit_debug.comp includes it (GL_GOOGLE_include_directive) and gpu/vk/tests/rt_recipe_test.cpp, the CPU's fold
// and the census compile the very same text, so the GPU and the reference evaluator cannot disagree on what an op is. Nothing here but scalar arithmetic,
// uints and arrays: no resource of the shader is named.
//
// An op is two words: word 0 = op | a << 8 | b << 16 | c << 24, word 1 the literal's bits (RR_LIT only). The ops run in order, op k's value is register k,
// its operands are registers below k. RR_SAMPLE reads sample a, channel b (smp[a * 4 + b]); RR_VERT stream a, component b (vtx[a * 4 + b]). `outs` names the
// registers of the colour's three channels, 8 bits each.
const uint RR_LIT = 1u, RR_SAMPLE = 2u, RR_VERT = 3u;
const uint RR_ADD = 4u, RR_SUB = 5u, RR_MUL = 6u, RR_FMA = 7u, RR_MIN = 8u, RR_MAX = 9u, RR_NEG = 10u, RR_ABS = 11u, RR_SQRT = 12u, RR_RSQRT = 13u;
const uint RR_EXP2 = 14u, RR_LOG2 = 15u, RR_RCP = 16u, RR_DIV = 17u, RR_POW = 18u, RR_FLOOR = 19u, RR_FRACT = 20u;
const uint RR_SELECT = 21u;   // (a != 0 ? b : c)
const uint RR_LERP = 22u;     // (a + c * (b - a): fma(c, b - a, a), the weight is the third operand)
const uint RR_CLAMP = 23u;    // (clamp(a, 0, 1))
const uint RR_LT = 24u, RR_LE = 25u, RR_GT = 26u, RR_GE = 27u, RR_EQ = 28u, RR_NE = 29u;   // (1.0 or 0.0)
const uint RR_AND = 30u, RR_OR = 31u, RR_NOT = 32u;
const uint RR_CEIL = 33u;
const uint RR_LAST = 33u;
const uint RR_MAX_OPS = 24u;

#ifndef RR_INLINE
#define RR_INLINE   // (rt_recipe_shim.h: `inline`, for the C++ side's headers)
#endif

/// The ops' NaN rules are the analyser's (rt_roles_lift.h's apply): a NaN operand of min / max gives the other
RR_INLINE float rr_min(float a, float b) { return a != a ? b : (b != b ? a : (b < a ? b : a)); }
RR_INLINE float rr_max(float a, float b) { return a != a ? b : (b != b ? a : (b > a ? b : a)); }

/// The value of an op on its operands (not the leaves)
RR_INLINE float rr_op(uint op, float a, float b, float c) {
    switch (op) {
    case RR_ADD: return a + b;
    case RR_SUB: return a - b;
    case RR_MUL: return a * b;
    case RR_FMA: return fma(a, b, c);
    case RR_MIN: return rr_min(a, b);
    case RR_MAX: return rr_max(a, b);
    case RR_NEG: return -a;
    case RR_ABS: return abs(a);
    case RR_SQRT: return sqrt(a);
    case RR_RSQRT: return 1.0 / sqrt(a);
    case RR_EXP2: return exp2(a);
    case RR_LOG2: return log2(a);
    case RR_RCP: return 1.0 / a;
    case RR_DIV: return a / b;
    case RR_POW: return pow(a, b);
    case RR_FLOOR: return floor(a);
    case RR_FRACT: return a - floor(a);
    case RR_CEIL: return ceil(a);
    case RR_SELECT: return a != 0.0 ? b : c;
    case RR_LERP: return fma(c, b - a, a);
    case RR_CLAMP: return rr_min(rr_max(a, 0.0), 1.0);
    case RR_LT: return a < b ? 1.0 : 0.0;
    case RR_LE: return a <= b ? 1.0 : 0.0;
    case RR_GT: return a > b ? 1.0 : 0.0;
    case RR_GE: return a >= b ? 1.0 : 0.0;
    case RR_EQ: return a == b ? 1.0 : 0.0;
    case RR_NE: return a != b ? 1.0 : 0.0;
    case RR_AND: return (a != 0.0 && b != 0.0) ? 1.0 : 0.0;
    case RR_OR: return (a != 0.0 || b != 0.0) ? 1.0 : 0.0;
    case RR_NOT: return a == 0.0 ? 1.0 : 0.0;
    default: return 0.0;
    }
}

/// Runs n ops (at most RR_MAX_OPS; an operand that is not a register below the op's own reads 0) and returns the three channels the `outs` word names
RR_INLINE vec3 rr_run(uvec2 ops[24], uint n, uint outs, float smp[16], float vtx[16]) {
    float r[24];
    for (uint k = 0u; k < RR_MAX_OPS; k++) r[k] = 0.0;
    for (uint k = 0u; k < n && k < RR_MAX_OPS; k++) {
        const uint w = ops[k].x, op = w & 255u, a = (w >> 8u) & 255u, b = (w >> 16u) & 255u, c = w >> 24u;
        float v = 0.0;
        if (op == RR_LIT) v = uintBitsToFloat(ops[k].y);
        else if (op == RR_SAMPLE) v = smp[(a & 3u) * 4u + (b & 3u)];
        else if (op == RR_VERT) v = vtx[(a & 3u) * 4u + (b & 3u)];
        else v = rr_op(op, a < k ? r[a] : 0.0, b < k ? r[b] : 0.0, c < k ? r[c] : 0.0);
        r[k] = v;
    }
    return vec3(r[(outs & 255u) % RR_MAX_OPS], r[((outs >> 8u) & 255u) % RR_MAX_OPS], r[((outs >> 16u) & 255u) % RR_MAX_OPS]);
}
