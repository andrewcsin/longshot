#include "anim_rotations.h"

#if defined(__FAST_MATH__)
#error "Animation kernels require IEEE arithmetic"
#endif

#if defined(__SSE4_1__) && defined(__FMA__)
#include <immintrin.h>
#include <string.h>

typedef __m128 V;
typedef __m128i Bits;
#define INLINE static inline __attribute__((always_inline))
#define SH(a,b,i,j,k,l) __builtin_shufflevector((a),(b),i,j,k,l)
#define SPLAT(a,i) SH(a,a,i,i,i,i)

INLINE V zero(void) { return _mm_setzero_ps(); }
INLINE V one(void) { return _mm_set1_ps(1.0f); }

INLINE V read4(const uint8_t *p)
{
    V v;
    memcpy(&v, p, sizeof(v));
    return v;
}

INLINE V read3(const uint8_t *p)
{
    V v = zero();
    memcpy(&v, p, 3 * sizeof(float));
    return v;
}

INLINE float read1(const uint8_t *p)
{
    float v;
    memcpy(&v, p, sizeof(v));
    return v;
}

// The register barrier also enforces separate rounding with -ffp-contract=fast.
INLINE V rounded_product(V a, V b)
{
    V p = _mm_mul_ps(a, b);
    __asm__("" : "+x"(p));
    return p;
}

INLINE Bits magnitude(V v)
{
    return _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
}

typedef struct {
    Bits bad;
} Check;

INLINE V observe(Check *check, V v)
{
    Bits m = magnitude(v);
    Bits small = _mm_cmpgt_epi32(_mm_set1_epi32(0x01000000), m);
    Bits nonzero = _mm_cmpgt_epi32(m, _mm_setzero_si128());
    Bits large = _mm_cmpgt_epi32(m, _mm_set1_epi32(0x7f7fffff));
    check->bad |= (small & nonzero) | large;
    return v;
}

INLINE int valid(Check *c)
{
    return _mm_testz_si128(c->bad, c->bad);
}

INLINE V product(Check *c, V a, V b, int check_each)
{
    V p = rounded_product(a, b);
    if (check_each) {
        observe(c, p);
        Bits nonzero = _mm_castps_si128(_mm_and_ps(_mm_cmpneq_ps(a, zero()), _mm_cmpneq_ps(b, zero())));
        c->bad |= nonzero & _mm_castps_si128(_mm_cmpeq_ps(p, zero()));
    }
    return p;
}

INLINE V flip(V v) { return _mm_xor_ps(v, _mm_set1_ps(-0.0f)); }

INLINE V fused(Check *c, V a, V b, V add)
{
    V v = _mm_fmadd_ps(a,b,add);
    observe(c, v);
    int zeros = _mm_movemask_ps(_mm_cmpeq_ps(v, zero()));
    if (zeros) {
        __m256d wide = _mm256_fmadd_pd(_mm256_cvtps_pd(a), _mm256_cvtps_pd(b),
                                       _mm256_cvtps_pd(add));
        int nz = _mm256_movemask_pd(_mm256_cmp_pd(wide, _mm256_setzero_pd(), _CMP_NEQ_UQ));
        if (zeros & nz) c->bad = _mm_set1_epi32(-1);
    }
    return v;
}

INLINE V checked(Check *c, V v, int check_each)
{
    if (check_each) observe(c, v);
    return v;
}

typedef struct { V u, v; } Pair;
typedef struct { V a, b, c; } Rows;

// For each lane the argument is the (truncated) fixed point phase.
INLINE V table_entry(const uint8_t *table, uint32_t phase)
{
    return read4(table + (phase >> 24) * 16);
}

INLINE int table_rows(const uint8_t *res, const uint8_t *table, Check *c,
                      Pair *rows)
{
    V angle = observe(c, read3(res + 32));
    V phase = product(c, angle, _mm_set1_ps(683565248.0f), 1);
    V abs_phase = _mm_castsi128_ps(magnitude(phase));
    if (_mm_movemask_ps(_mm_cmplt_ps(abs_phase, _mm_set1_ps(0x1p63f))) != 15)
        return 0;

    uint32_t i = (uint32_t)(int64_t)phase[0];
    uint32_t j = (uint32_t)(int64_t)phase[1];
    uint32_t k = (uint32_t)(int64_t)phase[2];
    Bits low = _mm_setr_epi32(i, j, k, k) & _mm_set1_epi32(0xffffff);
    V frac = _mm_cvtepi32_ps(low) * _mm_set1_ps(0x1p-24f);
    V e0 = observe(c, table_entry(table, i));
    V e1 = observe(c, table_entry(table, j));
    V e2 = observe(c, table_entry(table, k));
    V cs01 = fused(c, SH(e0,e1,2,3,6,7), SH(frac,frac,0,0,1,1),
                   SH(e0,e1,0,1,4,5));
    V cs2 = fused(c, SH(e2,e2,2,3,2,3), SPLAT(frac,2), SH(e2,e2,0,1,0,1));

    V first = product(c, SH(cs01,cs01,2,0,2,1), SH(cs2,cs01,0,0,1,7), 1);
    V second = product(c, SH(cs01,cs01,0,1,1,1), SH(cs2,cs2,1,1,0,0), 1);
    // first = (B,C,E,A), second = (D,F,G,G).
    V left = SH(first,second,3,1,3,4);
    V right = SH(cs2,cs01,0,7,1,7);
    V add = SH(second,first,0,1,5,2);
    add = _mm_xor_ps(add, _mm_setr_ps(-0.0f,0,0,-0.0f));
    V inner = fused(c, left, right, add);
    rows->u = _mm_blend_ps(SH(first,inner,0,4,5,0), zero(), 8);
    rows->v = _mm_blend_ps(SH(first,inner,2,6,7,2), zero(), 8);
    return 1;
}

// Lanes represent (xx,yy,zz), (yx,zy,zx), and (zq,xq,yq), respectively.
// Lane three repeats lane zero to validate exactly the nine live products.
typedef struct { V square, cross, real; } QuatProducts;

INLINE QuatProducts quaternion_products(Check *c, V quat, int double_first, int check_each)
{
    V factors = double_first ? checked(c, quat + quat, check_each) : quat;
    V xyz = SH(quat,quat,0,1,2,0);
    V next = SH(quat,quat,1,2,0,1);
    V previous = SH(quat,quat,2,0,1,2);
    V xyz_factor = SH(factors,factors,0,1,2,0);
    QuatProducts p;
    p.square = product(c, xyz, xyz_factor, check_each);
    // For the blend, zx uses the doubled x (and zy uses doubled y).
    V cross_l = SH(quat,quat,1,2,2,1);
    V cross_r = SH(factors,factors,0,1,0,0);
    p.cross = double_first ? product(c, cross_l, cross_r, check_each)
                           : product(c, next, xyz_factor, check_each);
    p.real = product(c, previous, SPLAT(factors,3), check_each);
    if (!double_first) {
        p.square = checked(c, p.square + p.square, check_each);
        p.cross = checked(c, p.cross + p.cross, check_each);
        p.real = checked(c, p.real + p.real, check_each);
    }
    return p;
}

INLINE Pair quat_pair(Check *c, V quat, int check_each)
{
    QuatProducts p = quaternion_products(c, quat, 1, check_each);
    V t = checked(c, one() - SH(p.square,p.square,1,0,1,0), check_each);
    V diag = checked(c, t - SPLAT(p.square,2), check_each);
    V left = SH(p.cross,p.cross,0,2,0,1);
    V right = SH(p.real,p.real,0,2,0,1);
    right = _mm_xor_ps(right, _mm_setr_ps(-0.0f,0,0,-0.0f));
    V off = checked(c, left + right, check_each);
    Pair pair;
    pair.u = _mm_blend_ps(SH(diag,off,0,4,5,0), zero(), 8);
    pair.v = _mm_blend_ps(SH(off,diag,2,5,3,0), zero(), 8);
    return pair;
}

INLINE Rows quat_rows(Check *c, V quat, int check_each)
{
    QuatProducts p = quaternion_products(c, quat, 0, check_each);
    V sq = p.square;
    V sums = checked(c, SH(sq,sq,2,2,1,2) + SH(sq,sq,1,0,0,1), check_each);
    V d = checked(c, one() - sums, check_each);
    V plus = checked(c, p.cross + p.real, check_each);
    V minus = checked(c, p.cross - p.real, check_each);
    Rows rows;
    rows.a = _mm_blend_ps(SH(d,plus,0,4,0,0), SH(minus,zero(),2,2,2,4), 12);
    rows.b = _mm_blend_ps(SH(minus,d,0,5,0,0), SH(plus,zero(),1,1,1,4), 12);
    rows.c = _mm_blend_ps(SH(plus,minus,2,5,0,0), SH(d,zero(),2,2,2,4), 12);
    return rows;
}

INLINE __m256 join(V a, V b)
{
    return _mm256_insertf128_ps(_mm256_castps128_ps256(a), b, 1);
}

// Return a mask for nonzero magnitudes outside the inclusive bounds.
// Use bits so NaNs are above the upper bound and signed zeros compare alike.
INLINE Bits outside_bounds(V x, int low_exp, int high_exp)
{
    Bits mag = magnitude(x);
    Bits small = _mm_cmpgt_epi32(_mm_set1_epi32((127 + low_exp) << 23), mag);
    Bits large = _mm_cmpgt_epi32(mag, _mm_set1_epi32((127 + high_exp) << 23));
    return (small & _mm_cmpgt_epi32(mag, _mm_setzero_si128())) | large;
}

INLINE __m256i outside_bounds8(__m256 x, int low_exp, int high_exp)
{
#ifdef __AVX2__
    __m256i mag = _mm256_and_si256(_mm256_castps_si256(x), _mm256_set1_epi32(0x7fffffff));
    __m256i small = _mm256_cmpgt_epi32(_mm256_set1_epi32((127 + low_exp) << 23), mag);
    __m256i large = _mm256_cmpgt_epi32(mag, _mm256_set1_epi32((127 + high_exp) << 23));
    return (small & _mm256_cmpgt_epi32(mag, _mm256_setzero_si256())) | large;
#else
    Bits lo = outside_bounds(_mm256_castps256_ps128(x), low_exp, high_exp);
    Bits hi = outside_bounds(_mm256_extractf128_ps(x, 1), low_exp, high_exp);
    return _mm256_castps_si256(join(_mm_castsi128_ps(lo), _mm_castsi128_ps(hi)));
#endif
}

INLINE int common_quat(V quat)
{
    // Two factors of at least 2^-45 give a rounded product on the
    // 2^-113 grid or coarser. Adding, doubling and subtracting these
    // products (or 1) cannot make a nonzero result smaller than this.
    Bits bad = outside_bounds(quat, -45, 40);
    return _mm_testz_si128(bad, bad);
}

INLINE Rows assemble_rows(Check *c, V sin, V cos, int check_each)
{
    V last_cs = SH(cos,sin,2,6,2,6);
    V first = product(c, last_cs, SH(cos,sin,1,1,5,5), check_each);
    V primary = SH(first,cos,2,3,5,0);
    primary = _mm_blend_ps(primary, zero(), 8);
    V secondary = SH(last_cs,zero(),1,0,4,4);
    V u_left = product(c, primary, SPLAT(sin,0), check_each);
    V v_left = product(c, primary, SPLAT(cos,0), check_each);
    V u_right = product(c, secondary, SPLAT(cos,0), check_each);
    V v_right = product(c, secondary, SPLAT(sin,0), check_each);
    Rows rows;
    rows.a = _mm_blend_ps(SH(first,flip(sin),0,1,5,0), zero(), 8);
    rows.b = checked(c, u_left + _mm_xor_ps(u_right, _mm_setr_ps(-0.0f,0,0,0)), check_each);
    rows.c = checked(c, v_left + _mm_xor_ps(v_right, _mm_setr_ps(0,-0.0f,0,0)), check_each);
    return rows;
}

INLINE V polynomial(Check *c, V sq, const uint8_t *coef)
{
    V coeff = observe(c, read4(coef));
    V last = observe(c, _mm_set1_ps(read1(coef + 16)));
    V v = fused(c, flip(sq), SPLAT(coeff,0), SPLAT(coeff,1));
    v = fused(c, sq, v, flip(SPLAT(coeff,2)));
    v = fused(c, sq, v, SPLAT(coeff,3));
    v = fused(c, sq, v, flip(last));
    return fused(c, sq, v, one());
}

INLINE Rows angle_rows(Check *c, V angles, const uint8_t *sc, const uint8_t *cc)
{
    // Replicate a live lane for the fourth polynomial evaluation.
    V a = SH(angles,angles,0,1,2,2);
    V t = product(c, a, _mm_set1_ps(0x1.45f306p-3f), 1);
    V m = observe(c, _mm_round_ps(t, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
    V r = fused(c, _mm_set1_ps(-0x1.921fb6p+2f), m, a);
    V f1 = observe(c, _mm_set1_ps(0x1.921fb6p+1f) - r);
    V hi = _mm_cmpgt_ps(r, _mm_set1_ps(0x1.921fb6p+0f));
    r = _mm_blendv_ps(r, f1, hi);
    V f2 = observe(c, _mm_set1_ps(-0x1.921fb6p+1f) - r);
    V lo = _mm_cmplt_ps(r, _mm_set1_ps(-0x1.921fb6p+0f));
    r = _mm_blendv_ps(r, f2, lo);
    V sq = product(c, r, r, 1);
    V sin = product(c, r, polynomial(c, sq, sc), 1);
    V cos = polynomial(c, sq, cc);
    cos = _mm_xor_ps(cos, _mm_and_ps(_mm_or_ps(hi, lo), _mm_set1_ps(-0.0f)));

    // At most three factors per term. Under these bounds the smallest
    // nonzero product is at least 2^-102; its ulp is at least 2^-125.
    // Each row sum is thus on the acceptable grid and below 2^104.
    __m256i bad = outside_bounds8(join(sin, cos), -34, 34);
    if (__builtin_expect(_mm256_testz_si256(bad, bad), 1))
        return assemble_rows(c, sin, cos, 0);
    return assemble_rows(c, sin, cos, 1);
}

INLINE __m256i outside_tail_bounds(__m256 x)
{
    // Nonzero products of two such inputs are at least 2^-100. Even
    // after cancellation, all nonzero sums are multiples of 2^-123.
    return outside_bounds8(x, -50, 50);
}

INLINE void observe_wide(Check *c, __m256 value)
{
    observe(c, _mm256_castps256_ps128(value));
    observe(c, _mm256_extractf128_ps(value, 1));
}

INLINE __m256 lost_product(__m256 value, __m256 weighted)
{
    __m256 z = _mm256_setzero_ps();
    return _mm256_and_ps(_mm256_cmp_ps(value, z, _CMP_NEQ_UQ),
                         _mm256_cmp_ps(weighted, z, _CMP_EQ_OQ));
}

INLINE int blend_tail(const uint8_t *res, uint8_t *rec, float weight, Pair rows)
{
    __m256 params = join(read3(res + 4), read3(res + 16));
    __m256 rotation = join(rows.u, rows.v);
    __m256 old0, old1;
    memcpy(&old0, rec, 32);
    memcpy(&old1, rec + 32, 32);
    float old_weight = read1(rec + 68);
    __m256 weights = join(_mm_set1_ps(weight), _mm_set1_ps(old_weight));
    __m256i bad = (outside_tail_bounds(params) | outside_tail_bounds(rotation)) |
                  (outside_tail_bounds(old0) | outside_tail_bounds(old1)) | outside_tail_bounds(weights);
    __m256 w = _mm256_set1_ps(weight);
    __m256 delta0 = _mm256_mul_ps(params, w);
    __m256 delta1 = _mm256_mul_ps(rotation, w);
    __asm__("" : "+x"(delta0), "+x"(delta1));
    __m256 sum0 = _mm256_add_ps(old0, delta0);
    __m256 sum1 = _mm256_add_ps(old1, delta1);
    V total = _mm_set1_ps(weight) + _mm_set1_ps(old_weight);

    if (__builtin_expect(!_mm256_testz_si256(bad, bad), 0)) {
        Check c = {_mm_setzero_si128()};
        observe_wide(&c, params);
        observe_wide(&c, weights);
        observe(&c, total);
        observe_wide(&c, old0);
        observe_wide(&c, old1);
        observe_wide(&c, sum0);
        observe_wide(&c, sum1);
        observe_wide(&c, delta0);
        observe_wide(&c, delta1);
        if (weight != 0.0f) {
            __m256 underflow = _mm256_or_ps(lost_product(params, delta0),
                                            lost_product(rotation, delta1));
            if (_mm256_movemask_ps(underflow)) return 0;
        }
        if (!valid(&c)) return 0;
    }
    uint32_t flags, source;
    memcpy(&flags, rec + 64, 4);
    memcpy(&source, res, 4);
    flags |= ~source;
    memcpy(rec, &sum0, 32);
    memcpy(rec + 32, &sum1, 32);
    memcpy(rec + 64, &flags, 4);
    memcpy(rec + 68, &total, 4);
    return 1;
}

INLINE int blend_impl(const uint8_t *res, uint8_t *rec, const uint8_t *table,
                      float weight, int quat_path)
{
    Check c = {_mm_setzero_si128()};
    Pair rows;
    if (quat_path) {
        V quat = read4(res + 32);
        if (__builtin_expect(common_quat(quat), 1))
            rows = quat_pair(&c, quat, 0);
        else {
            observe(&c, quat);
            rows = quat_pair(&c, quat, 1);
        }
    } else if (!table_rows(res, table, &c, &rows)) {
        return 0;
    }
    if (!valid(&c)) return 0;
    return blend_tail(res, rec, weight, rows);
}

INLINE int rows_impl(const uint8_t *res, uint8_t *out,
                     const uint8_t *sc, const uint8_t *cc)
{
    Check c = {_mm_setzero_si128()};
    Rows rows;
    if (res[2] & 0x30) {
        V quat = read4(res + 32);
        if (__builtin_expect(common_quat(quat), 1))
            rows = quat_rows(&c, quat, 0);
        else {
            observe(&c, quat);
            rows = quat_rows(&c, quat, 1);
        }
    } else {
        V angles = observe(&c, read3(res + 32));
        rows = angle_rows(&c, angles, sc, cc);
    }
    if (!valid(&c)) return 0;
    memcpy(out, &rows, sizeof(rows));
    return 1;
}

// Restore host sticky exceptions as well as the control bits.
int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w)
{
    unsigned saved = _mm_getcsr();
    int done = blend_impl(res, rec, sincos, w, 0);
    _mm_setcsr(saved);
    return done;
}

int anim_blend_quat(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w)
{
    unsigned saved = _mm_getcsr();
    int done = blend_impl(res, rec, sincos, w, (res[2] & 0x30) != 0);
    _mm_setcsr(saved);
    return done;
}

int anim_rot_rows(const uint8_t *res, uint8_t *out, const uint8_t *sc, const uint8_t *cc)
{
    unsigned saved = _mm_getcsr();
    int done = rows_impl(res, out, sc, cc);
    _mm_setcsr(saved);
    return done;
}

#else

int anim_blend_euler(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w)
{
    (void)res; (void)rec; (void)sincos; (void)w;
    return 0;
}

int anim_blend_quat(const uint8_t *res, uint8_t *rec, const uint8_t *sincos, float w)
{
    (void)res; (void)rec; (void)sincos; (void)w;
    return 0;
}

int anim_rot_rows(const uint8_t *res, uint8_t *out, const uint8_t *sc, const uint8_t *cc)
{
    (void)res; (void)out; (void)sc; (void)cc;
    return 0;
}
#endif
