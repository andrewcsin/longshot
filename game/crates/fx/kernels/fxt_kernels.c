#include "fxt_kernels.h"

#include <immintrin.h>
#include <limits.h>
#include <math.h>
#include <string.h>

#define INLINE static inline __attribute__((always_inline))
#define NOINLINE static __attribute__((noinline))
#define SHUFFLE(v, x, y, z, w) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(w, z, y, x))

static inline float float_from_bits(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static inline uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static inline __m128 load_row(const uint8_t *bytes)
{
    __m128 row;
    memcpy(&row, bytes, sizeof(row));
    return row;
}

static inline void store_row(uint8_t *bytes, __m128 row)
{
    memcpy(bytes, &row, sizeof(row));
}

static inline float lane0(__m128 v)
{
    return _mm_cvtss_f32(v);
}

static inline float lane1(__m128 v)
{
    return lane0(SHUFFLE(v, 1, 1, 1, 1));
}

static inline float lane2(__m128 v)
{
    return lane0(_mm_movehl_ps(v, v));
}

static inline float lane3(__m128 v)
{
    return lane1(_mm_movehl_ps(v, v));
}

static inline __m128 vneg(__m128 v)
{
    return _mm_xor_ps(v, _mm_set1_ps(-0.0f));
}

static inline __m128 vabs(__m128 v)
{
    return _mm_andnot_ps(_mm_set1_ps(-0.0f), v);
}

/* Include both signed zeros. Shift the exclusive upper endpoint to INT_MIN
   so one signed comparison detects either end of the magnitude interval. */
INLINE __m128i outside_range(__m128 v, int low_exp, int high_exp)
{
    const int low = (127 + low_exp) << 23;
    const int high = (127 + high_exp) << 23;
    const int offset = INT_MAX - high + 1;
    __m128i magnitude = _mm_castps_si128(vabs(v));
    __m128i shifted = _mm_add_epi32(magnitude, _mm_set1_epi32(offset));
    __m128i outside = _mm_cmpgt_epi32(_mm_set1_epi32(low + offset), shifted);
    return _mm_andnot_si128(_mm_cmpeq_epi32(magnitude, _mm_setzero_si128()), outside);
}

static inline int any_lane(__m128i mask)
{
    return _mm_movemask_ps(_mm_castsi128_ps(mask)) != 0;
}

/* The three-lane form is used when lane 3 is unused or repeats lane 2. */
static inline __m128 fused3(__m128 a, __m128 b, __m128 c)
{
#ifdef __FMA__
    return _mm_fmadd_ps(a, b, c);
#else
    float x = fmaf(lane0(a), lane0(b), lane0(c));
    float y = fmaf(lane1(a), lane1(b), lane1(c));
    float z = fmaf(lane2(a), lane2(b), lane2(c));
    return _mm_set_ps(z, z, y, x);
#endif
}

static inline __m128 fused4(__m128 a, __m128 b, __m128 c)
{
#ifdef __FMA__
    return _mm_fmadd_ps(a, b, c);
#else
    __m128 lower = fused3(a, b, c);
    float w = fmaf(lane3(a), lane3(b), lane3(c));
    return _mm_movelh_ps(lower, _mm_unpacklo_ps(_mm_movehl_ps(lower, lower), _mm_set_ss(w)));
#endif
}

static inline float square_root(float x)
{
    return lane0(_mm_sqrt_ss(_mm_set_ss(x)));
}

/* SPEC 3.1. The index concatenates E's low bit and F's high seven bits.
   The even-E formula discards F's eighth bit when forming a. Each entry
   is the low eight bits of (b + 1) / 2, with b chosen by a*b*b < 2^28. */
static const uint8_t estimate_fraction[256] = {
    105, 104, 103, 101, 100,  99,  97,  96,  95,  93,  92,  91,  90,  88,  87,  86,
     85,  84,  82,  81,  80,  79,  78,  77,  76,  75,  74,  72,  71,  70,  69,  68,
     67,  66,  65,  64,  63,  62,  61,  60,  60,  59,  58,  57,  56,  55,  54,  53,
     52,  51,  51,  50,  49,  48,  47,  46,  46,  45,  44,  43,  42,  42,  41,  40,
     39,  38,  38,  37,  36,  35,  35,  34,  33,  33,  32,  31,  30,  30,  29,  28,
     28,  27,  26,  26,  25,  24,  24,  23,  22,  22,  21,  20,  20,  19,  19,  18,
     17,  17,  16,  16,  15,  14,  14,  13,  13,  12,  11,  11,  10,  10,   9,   9,
      8,   8,   7,   6,   6,   5,   5,   4,   4,   3,   3,   2,   2,   1,   1,   0,
    255, 253, 251, 249, 247, 245, 243, 242, 240, 238, 236, 234, 233, 231, 229, 228,
    226, 224, 223, 221, 219, 218, 216, 215, 213, 212, 210, 209, 207, 206, 204, 203,
    201, 200, 198, 197, 196, 194, 193, 192, 190, 189, 188, 186, 185, 184, 183, 181,
    180, 179, 178, 176, 175, 174, 173, 172, 170, 169, 168, 167, 166, 165, 164, 163,
    162, 160, 159, 158, 157, 156, 155, 154, 153, 152, 151, 150, 149, 148, 147, 146,
    145, 144, 143, 142, 141, 140, 140, 139, 138, 137, 136, 135, 134, 133, 132, 131,
    131, 130, 129, 128, 127, 126, 126, 125, 124, 123, 122, 121, 121, 120, 119, 118,
    118, 117, 116, 115, 114, 114, 113, 112, 111, 111, 110, 109, 109, 108, 107, 106,
};

static inline __m128 estimate_rsqrt(__m128 lengths2)
{
    __m128i bits = _mm_castps_si128(lengths2);
    __m128i index = _mm_srli_epi32(bits, 16);
    int f0 = estimate_fraction[(uint8_t)_mm_cvtsi128_si32(index)];
    int f1 = estimate_fraction[(uint8_t)_mm_cvtsi128_si32(_mm_srli_si128(index, 4))];
    int f2 = estimate_fraction[(uint8_t)_mm_cvtsi128_si32(_mm_srli_si128(index, 8))];
    __m128i exp = _mm_sub_epi32(_mm_set1_epi32(380), _mm_srli_epi32(bits, 23));
    exp = _mm_slli_epi32(_mm_srli_epi32(exp, 1), 23);
    __m128i fraction = _mm_slli_epi32(_mm_set_epi32(0, f2, f1, f0), 15);
    return _mm_castsi128_ps(_mm_or_si128(exp, fraction));
}

static inline __m128 refine_rsqrt(__m128 lengths2, __m128 estimate)
{
    __m128 half = _mm_mul_ps(estimate, _mm_set1_ps(0.5f));
    __m128 product = _mm_mul_ps(lengths2, estimate);
    /* Scaling the estimate by 1/2 is exact throughout the accepted range. */
#ifdef __FMA__
    __m128 step = _mm_fnmadd_ps(half, product, _mm_set1_ps(1.5f));
#else
    __m128 step = fused3(vneg(half), product, _mm_set1_ps(1.5f));
#endif
    return _mm_mul_ps(estimate, step);
}

NOINLINE int calculate_emitter_axes(const uint8_t matrix[64], uint8_t out[80])
{
    __m128 a0 = load_row(matrix);
    __m128 a1 = load_row(matrix + 16);
    __m128 a2 = load_row(matrix + 32);
    /* Squares and normalized lanes stay normal whenever they are nonzero. */
    __m128i bad = _mm_or_si128(outside_range(a0, -60, 60), outside_range(a1, -60, 60));
    if (any_lane(_mm_or_si128(bad, outside_range(a2, -60, 60))))
        return 0;

    __m128 q0 = _mm_mul_ps(a0, a0);
    __m128 q1 = _mm_mul_ps(a1, a1);
    __m128 q2 = _mm_mul_ps(a2, a2);
    __m128 zero = _mm_setzero_ps();
    __m128 pairs01 = _mm_add_ps(_mm_unpackhi_ps(q0, q1), _mm_unpacklo_ps(q0, q1));
    __m128 pairs2 = _mm_add_ps(_mm_unpackhi_ps(q2, zero), _mm_unpacklo_ps(q2, zero));
    __m128 lengths2 = _mm_add_ps(_mm_movelh_ps(pairs01, pairs2),
                                  _mm_movehl_ps(pairs2, pairs01));
    __m128 lengths = _mm_sqrt_ps(lengths2);
    __m128 estimate = estimate_rsqrt(lengths2);
    estimate = refine_rsqrt(lengths2, refine_rsqrt(lengths2, estimate));
    __m128 nonzero = _mm_cmpneq_ps(lengths2, zero);
    __m128 x = _mm_mul_ps(a0, SHUFFLE(estimate, 0, 0, 0, 0));
    __m128 y = _mm_mul_ps(a1, SHUFFLE(estimate, 1, 1, 1, 1));
    __m128 z = _mm_mul_ps(a2, SHUFFLE(estimate, 2, 2, 2, 2));
    __m128 position = load_row(matrix + 48);
    store_row(out, _mm_and_ps(x, SHUFFLE(nonzero, 0, 0, 0, 0)));
    store_row(out + 16, _mm_and_ps(y, SHUFFLE(nonzero, 1, 1, 1, 1)));
    store_row(out + 32, _mm_and_ps(z, SHUFFLE(nonzero, 2, 2, 2, 2)));
    store_row(out + 48, position);
    store_row(out + 64, lengths);
    return 1;
}

int fxt_emitter_axes(const uint8_t matrix[64], int fz, uint8_t out[80], uint32_t *fpsr)
{
    (void)fz;
    /* Keep the calculation between the save and restore, including its
       incidental host exception flags. The angle entry point does likewise. */
    unsigned mxcsr = _mm_getcsr();
    int done = calculate_emitter_axes(matrix, out);
    _mm_setcsr(mxcsr);
    if (done)
        *fpsr = 0;
    return done;
}

/* The wider path checks the SPEC 2.6 interval after every operation.
   Products and quotients of nonzero operands in that interval cannot be
   tiny. An FMA that nearly cancels a nonzero addend has a 48-bit product
   of magnitude at least 2^-64, so its nonzero residual is normal too. */
INLINE __m128 checked_vec(__m128 value, int check, __m128i *bad)
{
    if (check)
        *bad = _mm_or_si128(*bad, outside_range(value, -63, 63));
    return value;
}

INLINE float checked_float(float value, int check, __m128i *bad)
{
    checked_vec(_mm_set_ss(value), check, bad);
    return value;
}

#define V(expr) checked_vec((expr), check, &bad)
#define F(expr) checked_float((expr), check, &bad)

#if defined(__AVX__)
static const int local_order[3][4] = {
    {0, 1, 2, 2}, {1, 0, 2, 2}, {2, 1, 0, 0},
};
#endif

INLINE int calculate_angle(const FxtAngleCall *call, unsigned axis, unsigned side,
                           uint32_t *result, int check)
{
    const uint8_t *matrix = call->matrix;
    __m128 m0 = load_row(matrix);
    __m128 m1 = load_row(matrix + 16);
    __m128 m2 = load_row(matrix + 32);
    int bound = check ? 63 : 26;
    __m128i bad = _mm_or_si128(outside_range(m0, -bound, bound),
                              outside_range(m1, -bound, bound));
    bad = _mm_or_si128(bad, outside_range(m2, -bound, bound));
    if (any_lane(bad))
        return 0;

    /* The determinant's C1 goes in lane 3. The inverse uses a separate
       cofactor with the other product rounded before the FMA. */
    __m128 col0 = V(fused4(SHUFFLE(m1, 1, 0, 0, 2), SHUFFLE(m2, 2, 2, 1, 0),
                          vneg(V(_mm_mul_ps(SHUFFLE(m1, 2, 2, 1, 0),
                                             SHUFFLE(m2, 1, 0, 0, 2))))));
    __m128 m0_yxx = SHUFFLE(m0, 1, 0, 0, 0);
    __m128 m0_zzy = SHUFFLE(m0, 2, 2, 1, 1);
    __m128 col1 = V(fused3(m0_yxx, SHUFFLE(m2, 2, 2, 1, 1),
                          vneg(V(_mm_mul_ps(m0_zzy, SHUFFLE(m2, 1, 0, 0, 0))))));
    __m128 col2 = V(fused3(m0_yxx, SHUFFLE(m1, 2, 2, 1, 1),
                          vneg(V(_mm_mul_ps(m0_zzy, SHUFFLE(m1, 1, 0, 0, 0))))));

    /* Fast bounds cover whole groups of operations. With these cofactor
       and determinant bounds, the inverse entries reach down to 2^-52.
       Products with translations and points are multiples of 2^-124,
       so even cancellation in a local coordinate cannot make it tiny. */
    if (!check) {
        bad = _mm_or_si128(outside_range(col0, -26, 26), outside_range(col1, -26, 26));
        if (any_lane(_mm_or_si128(bad, outside_range(col2, -26, 26))))
            return 0;
        bad = _mm_setzero_si128();
    }

    float middle = F(lane1(m0) * lane3(col0));
    float inner = F(fmaf(lane0(m0), lane0(col0), middle));
    float det = F(fmaf(lane2(m0), lane2(col0), inner));
    if (det == 0.0f || (!check && any_lane(outside_range(_mm_set_ss(det), -26, 26))))
        return 0;
    __m128 inv = _mm_set1_ps(F(1.0f / det));
    col0 = _mm_xor_ps(V(_mm_mul_ps(SHUFFLE(col0, 0, 1, 2, 2), inv)),
                      _mm_set_ps(0, 0, -0.0f, 0));
    col1 = _mm_xor_ps(V(_mm_mul_ps(col1, inv)), _mm_set_ps(-0.0f, -0.0f, 0, -0.0f));
    col2 = _mm_xor_ps(V(_mm_mul_ps(col2, inv)), _mm_set_ps(0, 0, -0.0f, 0));

    float p[3];
    memcpy(p, call->position, sizeof(p));
    float spread = float_from_bits(call->spread);
    __m128 point = _mm_set_ps(spread, p[2], p[1], p[0]);
    if (any_lane(_mm_or_si128(bad, outside_range(point, -bound, bound))))
        return 0;

    __m128 translated_y = vneg(V(_mm_mul_ps(col1, SHUFFLE(m1, 3, 3, 3, 3))));
    __m128 translated_x = V(fused3(vneg(col0), SHUFFLE(m0, 3, 3, 3, 3), translated_y));
    __m128 translation = V(fused3(vneg(col2), SHUFFLE(m2, 3, 3, 3, 3), translated_x));
    __m128 py = V(_mm_mul_ps(col1, SHUFFLE(point, 1, 1, 1, 1)));
    __m128 px = V(fused3(col0, SHUFFLE(point, 0, 0, 0, 0), py));
    __m128 pz = V(fused3(col2, SHUFFLE(point, 2, 2, 2, 2), px));
    __m128 local = V(_mm_add_ps(translation, pz));
    if (any_lane(check ? bad : outside_range(local, -37, 37)))
        return 0;

    unsigned inner_axis = axis == 2 ? 0 : 2;
#if defined(__AVX__)
    __m128i order;
    memcpy(&order, local_order[axis], sizeof(order));
    __m128 components = _mm_permutevar_ps(local, order);
    float x = lane0(components);
    float outer_component = lane1(components);
    float inner_component = lane2(components);
#else
    float components[4];
    memcpy(components, &local, sizeof(components));
    float x = components[axis];
    float outer_component = components[axis == 1 ? 0 : 1];
    float inner_component = components[inner_axis];
#endif

    /* The selected coordinate supplies x. Of the two surviving cross
       components, inner is squared first and outer enters the FMA. */
    float inner_square = F(inner_component * inner_component);
    float yy = F(fmaf(outer_component, outer_component, inner_square));
    float y = F(square_root(yy));
    uint32_t angle = 0;
    if (yy != 0.0f || x != 0.0f) {
        float abs_x = float_from_bits(float_bits(x) & 0x7fffffffu);
        int far = abs_x < y;
        float num = lane0(_mm_min_ss(_mm_set_ss(abs_x), _mm_set_ss(y)));
        float den = lane0(_mm_max_ss(_mm_set_ss(abs_x), _mm_set_ss(y)));
        float rho = F(num / den);
        if (check && any_lane(bad))
            return 0;
        float tt = F(rho * 128.0f);
        unsigned row = (unsigned)(int)tt;
        float frac = F(tt - (float)(int)row);
        const uint8_t *entry = call->table + 8 * row;
        float slope;
        uint32_t base;
        memcpy(&base, entry, sizeof(base));
        memcpy(&slope, entry + 4, sizeof(slope));
        int slope_bound = check ? 63 : 37;
        if (any_lane(outside_range(_mm_set_ss(slope), -slope_bound, slope_bound)))
            return 0;
        float part = F(slope * frac);
        if (!(part >= 0.0f && part < 0x1p32f))
            return 0;
        angle = base + (uint32_t)part;
        if (far)
            angle = 0x40000000u - angle;
        if (x < 0.0f)
            angle = 0x80000000u - angle;
        if (angle > 0x80000000u)
            angle = 0u - angle;
    }

    if (spread < 1.0f && side != axis) {
        float near_limit = float_from_bits(call->near_limit);
        if (any_lane(outside_range(_mm_set_ss(near_limit), -bound, bound)))
            return 0;
        float radius = y;
        float sa = inner_component;
        if (side != inner_axis) {
            sa = outer_component;
            float sa2 = F(sa * sa);
            float hh = F(fmaf(inner_component, inner_component, sa2));
            radius = F(square_root(hh));
        }
        float ratio = 0.0f;
        if (radius > near_limit) {
            if (radius == 0.0f)
                return 0;
            if (sa < 0.0f)
                sa = -sa;
            float reciprocal = F(1.0f / radius);
            ratio = F(sa * reciprocal);
        }
        float width = F(1.0f - spread);
        float remainder = F(1.0f - ratio);
        /* A nonzero difference from 1 has magnitude at least 2^-24.
           The fused result is a multiple of 2^-94 on the fast path. */
        float divisor = F(fmaf(width, remainder, spread));
        if (divisor == 0.0f) {
            if (check && any_lane(bad))
                return 0;
            *result = 0;
            return 1;
        }
        float q = F((float)angle / divisor);
        if (!(q >= 0.0f))
            return 0;
        if (q > 0x1p31f)
            q = 0x1p31f;
        angle = (uint32_t)q;
    }
    if (check && any_lane(bad))
        return 0;
    if (angle <= call->lo)
        *result = 0;
    else if (angle >= call->hi)
        *result = 0x3f800000u;
    else
        *result = float_bits((float)(angle - call->lo) / (float)(call->hi - call->lo));
    return 1;
}

#undef V
#undef F

NOINLINE int calculate_angle_fraction(const FxtAngleCall *call, unsigned axis, unsigned side,
                                      uint32_t *result)
{
    return calculate_angle(call, axis, side, result, 0) ||
           calculate_angle(call, axis, side, result, 1);
}

int fxt_angle_fraction(const FxtAngleCall *call, uint32_t *answer, uint32_t *fpsr)
{
    unsigned axis = call->axis;
    unsigned side = call->side_axis;
    if (axis > 2 || side > 2)
        return 0;

    uint32_t result;
    unsigned mxcsr = _mm_getcsr();
    int done = calculate_angle_fraction(call, axis, side, &result);
    _mm_setcsr(mxcsr);
    if (done) {
        *answer = result;
        *fpsr = 0;
    }
    return done;
}
