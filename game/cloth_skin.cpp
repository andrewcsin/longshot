/* Native kernel for the block loop of f_81db9a40, Object Space Deform (see cloth_skin.h: what a block computes, the
   ways R, W and A).

   The four paths as the image has them (the registers each leaves are its last vertex's; operand order as written):
     4 bones, 0x81dc0664 (loop 0x81dc0680, x14): x7 = x14 + 4i; d4 = [x27 + 8i]; x6 = x14 + 8i; d5 = [x7 + 0xa0]; x3 += 4;
       idx b0..b3 = [x6 + 0x20..0x26] -> x7, x19, x23, x6 (bone pointers); w19 = [x20+0x24]; p in v4; w = ucvtf * v1 in v5;
       v6 = b0c0 w0, v18 = b1c0 w1, v7 = b0c1 w0, v17 = b0c3 w0, v19 = b1c1 w1, v21 = b1c3 w1, v22 = b2c0 w2, v16 = b0c2 w0,
       v20 = b1c2 w1, v23 = b2c1 w2, v25 = b2c3 w2, v24 = b2c2 w2, v27 = b3c3 w3; v6 += v18; v7 += v19; v17 += v21;
       v16 += v20; v26 = b3c1 w3; v6 += v22; v7 += v23; v17 += v25; v18 = b3c0 w3; v16 += v24; v7 += v26; v17 += v27;
       v6 += v18; v18 = [x6 + 0x20] (b3c2); w6 = out_i; x4++; v7 *= p.y; w6 += w5; v5 = v18 w3; w6 *= w19; v6 *= p.x;
       v5 = v16 + v5; v6 = v6 + v17; v4 = v5 * p.z; v5 = v7 + v6; v4 = v4 + v5; str q4, [x7 = [x20+0x18], w6]; cmp x4, #16
       -> leaves v4 out, v5 s2, v6 s1, v7 M1 p.y, v16 c2 over three bones, v17 M3, v18 b3c2, v19 b1c1 w1, v20 b1c2 w1,
          v21 b1c3 w1, v22 b2c0 w2, v23 b2c1 w2, v24 b2c2 w2, v25 b2c3 w2, v26 b3c1 w3, v27 b3c3 w3; x4 = 16, x6 the offset,
          x7 the base, x19 the stride, x23 = x25 + 64 b2. Tail: x3 = x14 + 0x1a0, x14 += 0xe0.
     3 bones, 0x81dc0aec (loop 0x81dc0b04, x13): v16 = v2; three bytes by ucvtf s into v16's lanes 0-2; idx at x13 + 6i +
       0x20.. (x6, x19, x7); v6 = v16 * v1; v5 = b0c0 w0, v18 = b1c0 w1, v7 = b0c1 w0, v17 = b0c3 w0, v19 = b1c1 w1,
       v21 = b1c3 w1, v22 = b2c0 w2, v16 = b0c2 w0, v20 = b1c2 w1, v23 = b2c1 w2, v24 = b2c3 w2; v5 += v18; v18 = b2c2;
       v7 += v19; v17 += v21; v16 += v20; v5 += v22; v6 = v18 w2; v7 += v23; v17 += v24; v5 *= p.x; v6 = v16 + v6;
       v7 *= p.y; v5 = v5 + v17; v4 = v6 * p.z; v5 = v7 + v5; v4 = v4 + v5
       -> leaves v4 out, v5 s2, v6 M2, v7 M1 p.y, v16 c2 over two bones, v17 M3, v18 b2c2, v19 b1c1 w1, v20 b1c2 w1,
          v21 b1c3 w1, v22 b2c0 w2, v23 b2c1 w2, v24 b2c3 w2; x4 = 16, x6, x7, x19 as above. Tail: x3 = x13 + 0x170, x13 += 0xb0.
     2 bones, 0x81dc07b8 (loop 0x81dc07cc, x12): x5 walks x27; idx at x12 + 4i + 0x20.. (x19, x7); p in v5; w in v4;
       v6 = b0c0 w0, v18 = b1c0 w1, v7 = b0c1 w0, v17 = b0c3 w0, v19 = b1c1 w1, v20 = b1c3 w1, v16 = b0c2 w0; v6 += v18;
       v18 = b1c2; v7 += v19; v17 += v20; v4 = v18 w1; v6 *= p.x; v7 *= p.y; v4 = v16 + v4; v6 = v17 + v6; v6 = v7 + v6;
       v4 *= p.z; v4 = v4 + v6
       -> leaves v4 out, v5 p, v6 s2, v7 M1 p.y, v16 b0c2 w0, v17 M3, v18 b1c2, v19 b1c1 w1, v20 b1c3 w1; x4 = [x21+0x100],
          x5 = x27 + 0x80, x6, x7, x19 as above. Tail: x3 = x12 + 0x140, x12 += 0x80.
     1 bone, 0x81dc0c24 (loop 0x81dc0c40, x11): idx at x11 + 2i + 0x20 (x6); v16 = c2, v7 = c3, v6 = c0, v5 = c1; v5 *= p.y;
       v6 *= p.x; v4 = v16 * p.z; v6 = v7 + v6; v5 = v5 + v6; v4 = v4 + v5
       -> leaves v4 out, v5 s2, v6 s1, v7 c3, v16 c2; x3 = 16, x4 = [x21+0x100], x5 the offset, x6 the base, x7 the stride.
          Tail: x3 = x11 + 0x100, x11 += 0x40.
   (The integer registers are the hook's; the kernel gives the vectors, the last vertex's bone 2 and store offset.) */
#include "cloth_skin.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

using namespace kc;

namespace {
inline uint32_t ld32u(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/* the vertex i's operands, as the paths read them */
struct Vin {
    uint32_t zi[4];          /* zip1's lanes (integers) */
    uint32_t wb[4];          /* the weights' lanes before the scale: integers in lanes the path converts, v2w's bits */
    int wconv[4];            /* 1: wb is an integer to convert; 0: bits as they are */
    const uint8_t *col[4];   /* bone b's matrix (16-byte columns) */
    uint32_t off;
    uint32_t bone2;
};

inline void read_vertex(const ClothSkinCall *k, const ClothSkinBlock *b, int i, Vin &v) {
    const int nb = b->nb;
    for (int q = 0; q < 4; q++) v.zi[q] = (uint32_t)k->v0h[q] | (uint32_t)ld16(b->pos + 8 * i + 2 * q) << 16;
    const uint8_t *st = b->st;
    for (int q = 0; q < 4; q++) v.wconv[q] = 1, v.wb[q] = 0;
    if (nb == 4) for (int q = 0; q < 4; q++) v.wb[q] = st[0xa0 + 4 * i + q];
    else if (nb == 3) {
        for (int q = 0; q < 3; q++) v.wb[q] = st[0x80 + 3 * i + q];
        v.wb[3] = k->v2w, v.wconv[3] = 0;
    } else if (nb == 2) for (int q = 0; q < 4; q++) v.wb[q] = st[0x60 + 2 * i + q];
    for (int j = 0; j < nb; j++) v.col[j] = b->bones + 64 * ((uint32_t)ld16(st + 0x20 + 2 * (nb * i + j)) - b->blo);
    v.off = (uint32_t)(b->base + ld16(st + 2 * i)) * b->stride;
    v.bone2 = nb == 4 ? ld16(st + 0x20 + 2 * (4 * i + 2)) : 0;
}

inline uint32_t cvt_bits(uint32_t u) { return fb((float)(int32_t)u); }   /* SCVTF / UCVTF of a value < 2^31: RNE, IXC only */

/* one vertex by the Arm's operations, lane by lane; its store made; its registers into keep when asked */
void vertex_arm(ClothSkinCall *k, const ClothSkinBlock *b, int i, uint32_t &fl, ClothSkinKeep *keep) {
    using namespace cw;
    const uint32_t fz = k->fz ? 1u : 0u;
    const int nb = b->nb;
    Vin v;
    read_vertex(k, b, i, v);
    uint32_t p[4], w[4] = {0, 0, 0, 0}, sc[4];
    for (int q = 0; q < 4; q++) sc[q] = cvt_bits(v.zi[q]);
    for (int q = 0; q < 4; q++) p[q] = arm_mul(sc[q], v.zi[3], fz, fl);
    if (nb > 1)
        for (int q = 0; q < 4; q++) w[q] = arm_mul(v.wconv[q] ? cvt_bits(v.wb[q]) : v.wb[q], k->v1[q], fz, fl);
    uint32_t col[4][4][4];   /* [bone][column][lane] */
    for (int j = 0; j < nb; j++)
        for (int c = 0; c < 4; c++)
            for (int q = 0; q < 4; q++) col[j][c][q] = ld32u(v.col[j] + 16 * c + 4 * q);
    uint32_t prod[4][4][4], M[4][4], part2[4];
    for (int c = 0; c < 4; c++)
        for (int q = 0; q < 4; q++) {
            if (nb == 1) { M[c][q] = col[0][c][q]; continue; }
            /* (the Arm's order of the products and sums does not change a value: each product and sum is its own
               instruction; the flags are ORed, so the order of evaluation here does not matter either) */
            uint32_t acc = prod[0][c][q] = arm_mul(col[0][c][q], w[0], fz, fl);
            for (int j = 1; j < nb; j++) {
                if (j == nb - 1 && c == 2) part2[q] = acc;
                prod[j][c][q] = arm_mul(col[j][c][q], w[j], fz, fl);
                acc = arm_add(acc, prod[j][c][q], fz, fl);
            }
            M[c][q] = acc;
        }
    uint32_t m0[4], m1[4], m2[4], s1[4], s2[4], out[4];
    for (int q = 0; q < 4; q++) {
        m1[q] = arm_mul(M[1][q], p[1], fz, fl);
        m0[q] = arm_mul(M[0][q], p[0], fz, fl);
        m2[q] = arm_mul(M[2][q], p[2], fz, fl);
        s1[q] = nb >= 3 ? arm_add(m0[q], M[3][q], fz, fl) : arm_add(M[3][q], m0[q], fz, fl);
        s2[q] = arm_add(m1[q], s1[q], fz, fl);
        out[q] = arm_add(m2[q], s2[q], fz, fl);
    }
    memcpy(b->out + (v.off - b->olo), out, 16);
    if (!keep) return;
    keep->off = v.off, keep->bone2 = v.bone2;
    auto put = [&](int slot, const uint32_t *x) { memcpy(keep->v[slot], x, 16); };
    /* slots: 0 v4, 1 v5, 2 v6, 3 v7, 4 v16, 5 v17, ... 15 v27 */
    put(0, out);
    if (nb == 1) {
        put(1, s2), put(2, s1), put(3, col[0][3]), put(4, col[0][2]);
        return;
    }
    put(3, m1), put(5, M[3]), put(6, col[nb - 1][2]), put(7, prod[1][1]);
    if (nb == 4) {
        put(1, s2), put(2, s1), put(4, part2), put(8, prod[1][2]), put(9, prod[1][3]), put(10, prod[2][0]),
            put(11, prod[2][1]), put(12, prod[2][2]), put(13, prod[2][3]), put(14, prod[3][1]), put(15, prod[3][3]);
    } else if (nb == 3) {
        put(1, s2), put(2, M[2]), put(4, part2), put(8, prod[1][2]), put(9, prod[1][3]), put(10, prod[2][0]),
            put(11, prod[2][1]), put(12, prod[2][3]);
    } else {
        put(1, p), put(2, s2), put(4, prod[0][2]), put(8, prod[1][3]);
    }
}
}  // namespace

extern "C" void cloth_skin_scan(const ClothSkinBlock *b, uint32_t *blo, uint32_t *bhi, uint32_t *olo, uint32_t *ohi) {
    const int nb = b->nb;
    uint32_t lo = 0xffff, hi = 0, ol = 0xffffffffu, oh = 0;
    for (int i = 0; i < 16 * nb; i++) {
        const uint32_t x = ld16(b->st + 0x20 + 2 * i);
        lo = x < lo ? x : lo, hi = x > hi ? x : hi;
    }
    for (int i = 0; i < 16; i++) {
        const uint32_t o = (uint32_t)(b->base + ld16(b->st + 2 * i)) * b->stride;
        ol = o < ol ? o : ol, oh = o > oh ? o : oh;
    }
    *blo = lo, *bhi = hi, *olo = ol, *ohi = oh;
}

extern "C" uint32_t cloth_skin_81db9a40_scalar(ClothSkinCall *k, const ClothSkinBlock *b, ClothSkinKeep *keep) {
    uint32_t fl = 0;
    for (int i = 0; i < 16; i++) vertex_arm(k, b, i, fl, i == 15 ? keep : nullptr);
    k->slow += 16;
    return fl & ~k->fpsr_in & ~(uint32_t)cw::IXC;
}

#if KC_SIMD
namespace {
/* the class check (R) over values: unsigned max of |bits| and min of |bits| - 1 (a zero wraps) */
struct Rc {
    __m128i mx, mn;
    inline void reset() { mx = _mm_setzero_si128(), mn = _mm_set1_epi32(-1); }
    inline void val(__m128 v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    inline bool r() const {
        const __m128i hi = _mm_set1_epi32(0x5effffff), lo = _mm_set1_epi32(0x1fffffff);
        return _mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi32(_mm_max_epu32(mx, hi), hi),
                                               _mm_cmpeq_epi32(_mm_min_epu32(mn, lo), lo))) == 0xffff;
    }
    /* under FZ: nothing of magnitude 0 < |v| <= 2^-126 */
    inline bool not_tiny() const {
        const __m128i t = _mm_set1_epi32(0x00800000);
        return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(mn, t), mn)) == 0xffff;
    }
};
/* a NaN read that is not the default NaN */
inline __m128i odd_nan(__m128 v) {
    const __m128i b = _mm_castps_si128(v), a = _mm_and_si128(b, _mm_set1_epi32(0x7fffffff));
    return _mm_andnot_si128(_mm_cmpeq_epi32(b, _mm_set1_epi32((int)cw::DEFAULT_NAN)), _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000)));
}
inline void st16(uint32_t *d, __m128 v) { _mm_storeu_ps((float *)(void *)d, v); }

template <int NB>
struct Vx {   /* one vertex's values on the vector path */
    __m128 p, w, col[NB][4], prod[NB][4], M[4], part2, m0, m1, m2, s1, s2, out;
};

/* one vertex: 0 when neither R nor W holds (nothing stored), else its store made (and its registers kept when asked) */
template <int NB>
inline int vertex_vec(ClothSkinCall *k, const ClothSkinBlock *b, int i, __m128i v0h, __m128 v1, bool wfl, bool fz,
                      bool cst_r, bool cst_w, ClothSkinKeep *keep) {
    const uint8_t *st = b->st;
    Vx<NB> x;
    const __m128i zi = _mm_unpacklo_epi16(v0h, _mm_loadl_epi64((const __m128i *)(const void *)(b->pos + 8 * i)));
    const __m128 sc = _mm_cvtepi32_ps(zi), f = _mm_castsi128_ps(_mm_shuffle_epi32(zi, 0xff));
    x.p = _mm_mul_ps(sc, f);
    Rc rc;
    rc.reset();
    rc.val(f), rc.val(x.p);
    __m128i odd = odd_nan(f);
    if constexpr (NB == 4) x.w = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)ld32u(st + 0xa0 + 4 * i)))), v1);
    if constexpr (NB == 3) {
        const __m128i bt = _mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)(st[0x80 + 3 * i] | st[0x81 + 3 * i] << 8 | st[0x82 + 3 * i] << 16)));
        x.w = _mm_mul_ps(_mm_insert_ps(_mm_cvtepi32_ps(bt), _mm_castsi128_ps(_mm_cvtsi32_si128((int)k->v2w)), 0x30), v1);
    }
    if constexpr (NB == 2) x.w = _mm_mul_ps(_mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128((int)ld32u(st + 0x60 + 2 * i)))), v1);
    if constexpr (NB > 1) rc.val(x.w);
    uint32_t bone2 = 0;
    for (int j = 0; j < NB; j++) {
        const uint32_t idx = ld16(st + 0x20 + 2 * (NB * i + j));
        if (NB == 4 && j == 2) bone2 = idx;
        const uint8_t *m = b->bones + 64 * (idx - b->blo);
        for (int c = 0; c < 4; c++) {
            x.col[j][c] = ld4(m + 16 * c);
            rc.val(x.col[j][c]);
            odd = _mm_or_si128(odd, odd_nan(x.col[j][c]));
        }
    }
    if constexpr (NB == 1) {
        for (int c = 0; c < 4; c++) x.M[c] = x.col[0][c];
    } else {
        __m128 wl[NB];
        wl[0] = KC_SPLAT(x.w, 0), wl[1] = KC_SPLAT(x.w, 1);
        if constexpr (NB > 2) wl[2] = KC_SPLAT(x.w, 2);
        if constexpr (NB > 3) wl[NB - 1] = KC_SPLAT(x.w, 3);
        for (int c = 0; c < 4; c++) {
            __m128 acc = x.prod[0][c] = _mm_mul_ps(x.col[0][c], wl[0]);
            for (int j = 1; j < NB; j++) {
                if (j == NB - 1 && c == 2) x.part2 = acc;
                x.prod[j][c] = _mm_mul_ps(x.col[j][c], wl[j]);
                acc = _mm_add_ps(acc, x.prod[j][c]);
                rc.val(acc);
            }
            x.M[c] = acc;
        }
    }
    x.m1 = _mm_mul_ps(x.M[1], KC_SPLAT(x.p, 1));
    x.m0 = _mm_mul_ps(x.M[0], KC_SPLAT(x.p, 0));
    x.m2 = _mm_mul_ps(x.M[2], KC_SPLAT(x.p, 2));
    x.s1 = NB >= 3 ? _mm_add_ps(x.m0, x.M[3]) : _mm_add_ps(x.M[3], x.m0);
    x.s2 = _mm_add_ps(x.m1, x.s1);
    x.out = _mm_add_ps(x.m2, x.s2);
    rc.val(x.s1), rc.val(x.s2), rc.val(x.out);
    const uint32_t off = (uint32_t)(b->base + ld16(st + 2 * i)) * b->stride;
    bool canon = false;
    if (!(cst_r && rc.r())) {
        /* W: the flags already set, no NaN read but the default one, and under FZ no tiny value: the products too */
        if (!wfl || !cst_w || !_mm_testz_si128(odd, odd)) return 0;
        if (fz) {
            Rc t = rc;
            if constexpr (NB > 1)
                for (int c = 0; c < 4; c++)
                    for (int j = 0; j < NB; j++) t.val(x.prod[j][c]);
            t.val(x.m0), t.val(x.m1), t.val(x.m2), t.val(sc);
            if (!t.not_tiny()) return 0;
        }
        canon = true;
        k->wway++;
    }
    auto cn = [&](__m128 v) { return canon ? cw::w_canon(v) : v; };
    st4(b->out + (off - b->olo), cn(x.out));
    if (!keep) return 1;
    keep->off = off, keep->bone2 = bone2;
    st16(keep->v[0], cn(x.out));
    if constexpr (NB == 1) {
        st16(keep->v[1], cn(x.s2)), st16(keep->v[2], cn(x.s1)), st16(keep->v[3], x.col[0][3]), st16(keep->v[4], x.col[0][2]);
        return 1;
    } else {
    st16(keep->v[3], cn(x.m1)), st16(keep->v[5], cn(x.M[3])), st16(keep->v[6], x.col[NB - 1][2]), st16(keep->v[7], cn(x.prod[1][1]));
    if constexpr (NB == 4) {
        st16(keep->v[1], cn(x.s2)), st16(keep->v[2], cn(x.s1)), st16(keep->v[4], cn(x.part2)), st16(keep->v[8], cn(x.prod[1][2]));
        st16(keep->v[9], cn(x.prod[1][3])), st16(keep->v[10], cn(x.prod[2][0])), st16(keep->v[11], cn(x.prod[2][1]));
        st16(keep->v[12], cn(x.prod[2][2])), st16(keep->v[13], cn(x.prod[2][3])), st16(keep->v[14], cn(x.prod[NB - 1][1]));
        st16(keep->v[15], cn(x.prod[NB - 1][3]));
    } else if constexpr (NB == 3) {
        st16(keep->v[1], cn(x.s2)), st16(keep->v[2], cn(x.M[2])), st16(keep->v[4], cn(x.part2)), st16(keep->v[8], cn(x.prod[1][2]));
        st16(keep->v[9], cn(x.prod[1][3])), st16(keep->v[10], cn(x.prod[2][0])), st16(keep->v[11], cn(x.prod[2][1]));
        st16(keep->v[12], cn(x.prod[NB - 1][3]));
    } else {
        st16(keep->v[1], cn(x.p)), st16(keep->v[2], cn(x.s2)), st16(keep->v[4], cn(x.prod[0][2])), st16(keep->v[8], cn(x.prod[1][3]));
    }
    return 1;
    }
}

template <int NB>
uint32_t block_vec(ClothSkinCall *k, const ClothSkinBlock *b, ClothSkinKeep *keep) {
    const bool fz = k->fz != 0, wfl = (k->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    const __m128i v0h = _mm_loadl_epi64((const __m128i *)(const void *)k->v0h);
    const __m128 v1 = ld4u(k->v1);
    /* the call's constants as operands: v1 (every lane: the weights' factor) and, on the 3-bone path, v2's lane 3 */
    Rc cr;
    cr.reset();
    __m128i odd = _mm_setzero_si128();
    if constexpr (NB > 1) cr.val(v1), odd = odd_nan(v1);
    if constexpr (NB == 3) {
        const __m128 w3 = _mm_castsi128_ps(_mm_cvtsi32_si128((int)k->v2w));
        cr.val(w3), odd = _mm_or_si128(odd, odd_nan(w3));
    }
    const bool cst_r = NB == 1 || cr.r(), cst_w = _mm_testz_si128(odd, odd) && (!fz || NB == 1 || cr.not_tiny());
    uint32_t fl = 0;
    for (int i = 0; i < 16; i++) {
        ClothSkinKeep *kp = i == 15 ? keep : nullptr;
        if (!vertex_vec<NB>(k, b, i, v0h, v1, wfl, fz, cst_r, cst_w, kp)) {
            vertex_arm(k, b, i, fl, kp);
            k->slow++;
        }
    }
    return fl & ~k->fpsr_in & ~(uint32_t)cw::IXC;
}
}  // namespace

extern "C" uint32_t cloth_skin_81db9a40(ClothSkinCall *k, const ClothSkinBlock *b, ClothSkinKeep *keep) {
    switch (b->nb) {
    case 4: return block_vec<4>(k, b, keep);
    case 3: return block_vec<3>(k, b, keep);
    case 2: return block_vec<2>(k, b, keep);
    default: return block_vec<1>(k, b, keep);
    }
}
#else
extern "C" uint32_t cloth_skin_81db9a40(ClothSkinCall *k, const ClothSkinBlock *b, ClothSkinKeep *keep) {
    return cloth_skin_81db9a40_scalar(k, b, keep);
}
#endif
