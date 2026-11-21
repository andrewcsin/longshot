/* Native kernel for f_81cdff40, "Prepare Matrices" (see cloth_matrices.h).

   One entry's 54 nodes (the rest loop's order: 0x81ce1920..0x81ce1a04): 0-3 the entry's columns c0..c3, 4-7 the bone's
   B0..B3, 8-11 M0..M3, then (n_a * n_b[l]: FMUL Vd.4S, Va.4S, Vb.S[l]; n_a + n_b: FADD Vd.4S, Va.4S, Vb.4S, operands in
   that order) as PM_DEF; the outputs O0..O3 are nodes 21, 31, 41, 53. In the block's entries 0..14 node 51 is n50 + n11
   (the operands the other way round), elsewhere n11 + n50.

   Exactness, per entry (each way the Arm's bits; the flags the gate's IXC and, for A, the ones it computes):
   R  every input lane that is an operand (c_j lanes 0..2: the columns' lane 3 is never one; B and M whole) and every sum
      (all lanes) is zero or of magnitude in [2^-63, 2^63). Then every product has operands in that class (inputs, or the
      sums T_j), so it is zero or in [2^-126, 2^126): never subnormal, infinite or NaN, rounded once as IEEE does; every sum
      has plain operands (inputs in the class, products as above, sums in the class) and a result in the class, so it was
      not tiny before rounding and did not overflow: IEEE's bits, nothing flushed (FZ), no flag but IXC.
   W  the guest FPSR already holds IOC, OFC and UFC, every input lane that is an operand is the default NaN if it is a NaN,
      and under FZ no node lane (inputs that are operands, every product and sum) is a nonzero of magnitude at most 2^-126:
      cloth_wlane.hpp's fast way for every lane; the computed nodes' NaNs made the default NaN.
   A  otherwise the entry lane by lane by the Arm's operations (cloth_wlane.hpp), with their flags.

   The exit state (the tables below, read from the routine's instructions by nx2/cloth_gen.py): the block spills every value
   it computes and leaves its 0xbe0-byte frame and v0-v7, v16-v31 holding nodes of its last 16 entries (or M's columns);
   the rest loop leaves v0-v7, v16-v21 holding its last entry's nodes. */
#include "cloth_matrices.h"
#include "cloth_common.hpp"
#include "cloth_wlane.hpp"

using namespace kc;

namespace {
enum { NODES = 54, SWAPPED = 51 };
/* nodes 12..53: {0 mul / 1 add, a, b, lane} */
constexpr uint8_t PM_DEF[NODES][4] = {
    {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {},
    {0, 4, 0, 0}, {0, 5, 0, 1}, {1, 12, 13, 0}, {0, 6, 0, 2}, {1, 14, 15, 0},
    {0, 8, 16, 0}, {0, 9, 16, 1}, {1, 17, 18, 0}, {0, 10, 16, 2}, {1, 19, 20, 0},
    {0, 6, 1, 2}, {0, 4, 1, 0}, {0, 5, 1, 1}, {1, 23, 24, 0}, {1, 22, 25, 0},
    {0, 10, 26, 2}, {0, 8, 26, 0}, {0, 9, 26, 1}, {1, 28, 29, 0}, {1, 27, 30, 0},
    {0, 6, 2, 2}, {0, 4, 2, 0}, {0, 5, 2, 1}, {1, 33, 34, 0}, {1, 32, 35, 0},
    {0, 10, 36, 2}, {0, 8, 36, 0}, {0, 9, 36, 1}, {1, 38, 39, 0}, {1, 37, 40, 0},
    {0, 6, 3, 2}, {0, 5, 3, 1}, {0, 4, 3, 0}, {1, 7, 44, 0}, {1, 43, 45, 0}, {1, 42, 46, 0},
    {0, 10, 47, 2}, {0, 9, 47, 1}, {0, 8, 47, 0}, {1, 11, 50, 0}, {1, 49, 51, 0}, {1, 48, 52, 0},
};
constexpr int OUT_NODE[4] = {21, 31, 41, 53};

/* where the block leaves each value: {entry 0..15, node}, entry 16: M's column; {255, 255}: the register not written. The
   tables the build reads from the routine's instructions in the game's image (nx2/cloth_gen.py: cloth/cloth_pm_tables.h in
   the lifted code's folder, not in the source tree: PM_BLOCK_REG, PM_BLOCK_STACK, PM_REST_REG). A build that made none
   (cloth/cloth_gen.h: CLOTH_GEN_PM 0) has the hook decline every call (host/oot_cloth.c): the routine runs lifted. */
#include "cloth/cloth_gen.h"
#if CLOTH_GEN_PM
#include "cloth/cloth_pm_tables.h"
#else
const uint8_t PM_BLOCK_REG[32][2] = {};
const uint16_t PM_BLOCK_STACK[1][3] = {};
const uint8_t PM_REST_REG[32][2] = {};
#endif

typedef uint32_t Lanes[4];

/* one entry's inputs (nodes 0..7) loaded, M's (8..11) copied */
inline void load_entry(const ClothPm *a, size_t i, const Lanes M[4], Lanes *nd) {
    const uint8_t *c = a->in + 64 * i;
    uint16_t k;
    memcpy(&k, a->idx + 2 * i, 2);
    const uint8_t *b = a->bones + 64 * (size_t)k;
    memcpy(nd[0], c, 64), memcpy(nd[4], b, 64), memcpy(nd[8], M, 64);
}

/* nodes 12..53 by the Arm's operations (A) */
inline void entry_arm(Lanes *nd, bool swap, uint32_t fz, uint32_t &fl) {
    for (int k = 12; k < NODES; k++) {
        const uint8_t *d = PM_DEF[k];
        if (!d[0]) {
            const uint32_t s = nd[d[2]][d[3]];
            for (int q = 0; q < 4; q++) nd[k][q] = cw::arm_mul(nd[d[1]][q], s, fz, fl);
        } else if (k == SWAPPED && swap) {
            for (int q = 0; q < 4; q++) nd[k][q] = cw::arm_add(nd[d[2]][q], nd[d[1]][q], fz, fl);
        } else {
            for (int q = 0; q < 4; q++) nd[k][q] = cw::arm_add(nd[d[1]][q], nd[d[2]][q], fz, fl);
        }
    }
}

/* the exit state from the last block's nodes (blocks > 0) and the last rest entry's (rest > 0) */
inline void exit_state(ClothPm *a, const Lanes M[4], Lanes (*blk)[NODES], const Lanes *rst) {
    a->set = 0;
    if (a->blocks) {
        for (int r = 0; r < 32; r++) {
            const uint8_t e = PM_BLOCK_REG[r][0], n = PM_BLOCK_REG[r][1];
            if (e == 255) continue;
            memcpy(a->reg[r], e == 16 ? M[n] : blk[e][n], 16), a->set |= 1u << r;
        }
        for (const auto &s : PM_BLOCK_STACK) memcpy(a->frame + s[0], s[1] == 16 ? M[s[2]] : blk[s[1]][s[2]], 16);
    }
    if (a->rest) {
        for (int r = 0; r < 32; r++) {
            const uint8_t e = PM_REST_REG[r][0], n = PM_REST_REG[r][1];
            if (e == 255) continue;
            memcpy(a->reg[r], e == 16 ? M[n] : rst[n], 16), a->set |= 1u << r;
        }
    }
}
}  // namespace

extern "C" void cloth_pm_81cdff40_scalar(ClothPm *a) {
    const uint32_t fz = a->fz ? 1u : 0u;
    uint32_t fl = 0;
    Lanes M[4];
    memcpy(M, a->m, 64);
    static_assert(sizeof(Lanes) == 16, "");
    Lanes blk[16][NODES], rst[NODES];
    a->slow = a->wway = 0;
    const size_t n = 16 * (size_t)a->blocks + a->rest;
    for (size_t i = 0; i < n; i++) {
        const bool in_block = i < 16 * (size_t)a->blocks, last_block = in_block && i >= 16 * ((size_t)a->blocks - 1);
        Lanes *nd = last_block ? blk[i & 15] : rst;
        load_entry(a, i, M, nd);
        entry_arm(nd, in_block && (i & 15) != 15, fz, fl);
        for (int j = 0; j < 4; j++) memcpy(a->out + 64 * i + 16 * j, nd[OUT_NODE[j]], 16);
        a->slow++;
    }
    exit_state(a, M, blk, rst);
    a->fpsr = fl & ~a->fpsr_in & ~(uint32_t)cw::IXC;
}

#if KC_SIMD
namespace {
/* the values' accumulators (cloth_verlet.cpp's): |bits| max, |bits| - 1 min, a NaN read that is not the default NaN */
struct Acc {
    __m128i mx, mn, odd;
    inline void reset() { mx = _mm_setzero_si128(), mn = _mm_set1_epi32(-1), odd = _mm_setzero_si128(); }
    inline void val(__m128 v) {
        const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
    }
    inline void in(__m128 v) {
        const __m128i b = _mm_castps_si128(v), a = _mm_and_si128(b, _mm_set1_epi32(0x7fffffff));
        mx = _mm_max_epu32(mx, a);
        mn = _mm_min_epu32(mn, _mm_sub_epi32(a, _mm_set1_epi32(1)));
        odd = _mm_or_si128(odd, _mm_andnot_si128(_mm_cmpeq_epi32(b, _mm_set1_epi32((int)cw::DEFAULT_NAN)),
                                                 _mm_cmpgt_epi32(a, _mm_set1_epi32(0x7f800000))));
    }
    inline void merge(const Acc &o) { mx = _mm_max_epu32(mx, o.mx), mn = _mm_min_epu32(mn, o.mn), odd = _mm_or_si128(odd, o.odd); }
    inline bool r() const {
        const __m128i hi = _mm_set1_epi32(0x5effffff), lo = _mm_set1_epi32(0x1fffffff);
        return _mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi32(_mm_max_epu32(mx, hi), hi),
                                               _mm_cmpeq_epi32(_mm_min_epu32(mn, lo), lo))) == 0xffff;
    }
    inline bool w(bool fz) const {
        if (!_mm_testz_si128(odd, odd)) return false;
        if (!fz) return true;
        const __m128i t = _mm_set1_epi32(0x00800000);
        return _mm_movemask_epi8(_mm_cmpeq_epi32(_mm_max_epu32(mn, t), mn)) == 0xffff;
    }
};
inline __m128 c012(__m128 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }   /* lane 3 zeroed: not an operand */

/* one entry on the vector path: nd[0..11] given, 12..53 computed; R's checks on the sums into k */
inline void entry_sse(__m128 *nd, Acc &k) {
#define PM_MUL(n, a, b, l) nd[n] = _mm_mul_ps(nd[a], KC_SPLAT(nd[b], l))
#define PM_ADD(n, a, b) (nd[n] = _mm_add_ps(nd[a], nd[b]), k.val(nd[n]))
    PM_MUL(12, 4, 0, 0), PM_MUL(13, 5, 0, 1), PM_ADD(14, 12, 13), PM_MUL(15, 6, 0, 2), PM_ADD(16, 14, 15);
    PM_MUL(17, 8, 16, 0), PM_MUL(18, 9, 16, 1), PM_ADD(19, 17, 18), PM_MUL(20, 10, 16, 2), PM_ADD(21, 19, 20);
    PM_MUL(22, 6, 1, 2), PM_MUL(23, 4, 1, 0), PM_MUL(24, 5, 1, 1), PM_ADD(25, 23, 24), PM_ADD(26, 22, 25);
    PM_MUL(27, 10, 26, 2), PM_MUL(28, 8, 26, 0), PM_MUL(29, 9, 26, 1), PM_ADD(30, 28, 29), PM_ADD(31, 27, 30);
    PM_MUL(32, 6, 2, 2), PM_MUL(33, 4, 2, 0), PM_MUL(34, 5, 2, 1), PM_ADD(35, 33, 34), PM_ADD(36, 32, 35);
    PM_MUL(37, 10, 36, 2), PM_MUL(38, 8, 36, 0), PM_MUL(39, 9, 36, 1), PM_ADD(40, 38, 39), PM_ADD(41, 37, 40);
    PM_MUL(42, 6, 3, 2), PM_MUL(43, 5, 3, 1), PM_MUL(44, 4, 3, 0), PM_ADD(45, 7, 44), PM_ADD(46, 43, 45), PM_ADD(47, 42, 46);
    PM_MUL(48, 10, 47, 2), PM_MUL(49, 9, 47, 1), PM_MUL(50, 8, 47, 0), PM_ADD(51, 11, 50), PM_ADD(52, 49, 51), PM_ADD(53, 48, 52);
#undef PM_MUL
#undef PM_ADD
}

/* W's check over an entry whose R failed: its operand inputs (c lanes 0..2, B; M's in `cst`) and every computed node */
inline bool entry_w(const __m128 *nd, const Acc &cst, bool fz) {
    Acc k;
    k.reset();
    for (int j = 0; j < 4; j++) k.in(c012(nd[j])), k.in(nd[4 + j]);
    for (int n = 12; n < NODES; n++) k.val(nd[n]);
    k.merge(cst);
    return k.w(fz);
}
}  // namespace

extern "C" void cloth_pm_81cdff40(ClothPm *a) {
    const bool fz = a->fz != 0, wflags = (a->fpsr_in & cw::FAST_FLAGS) == cw::FAST_FLAGS;
    uint32_t fl = 0;
    Lanes M[4];
    memcpy(M, a->m, 64);
    Lanes blk[16][NODES], rst[NODES];
    a->slow = a->wway = 0;
    __m128 nd[NODES];
    Acc cst;   /* (M, the call's: every lane an operand) */
    cst.reset();
    for (int j = 0; j < 4; j++) nd[8 + j] = ld4(a->m + 16 * j), cst.in(nd[8 + j]);
    const bool m_r = cst.r();
    const size_t n = 16 * (size_t)a->blocks + a->rest;
    for (size_t i = 0; i < n; i++) {
        const bool in_block = i < 16 * (size_t)a->blocks, last_block = in_block && i >= 16 * ((size_t)a->blocks - 1);
        const bool keep = last_block || i + 1 == n;
        const uint8_t *c = a->in + 64 * i;
        uint16_t bi;
        memcpy(&bi, a->idx + 2 * i, 2);
        const uint8_t *b = a->bones + 64 * (size_t)bi;
        Acc k;
        k.reset();
        for (int j = 0; j < 4; j++) {
            nd[j] = ld4(c + 16 * j), nd[4 + j] = ld4(b + 16 * j);
            k.in(c012(nd[j])), k.in(nd[4 + j]);
        }
        entry_sse(nd, k);
        Lanes *keep_to = last_block ? blk[i & 15] : rst;
        if (m_r && k.r()) {   /* R */
            for (int j = 0; j < 4; j++) st4(a->out + 64 * i + 16 * j, nd[OUT_NODE[j]]);
            if (keep)
                for (int q = 0; q < NODES; q++) st4u(keep_to[q], nd[q]);
        } else if (wflags && entry_w(nd, cst, fz)) {   /* W: the computed nodes' NaNs made the default NaN */
            for (int q = 12; q < NODES; q++) nd[q] = cw::w_canon(nd[q]);
            for (int j = 0; j < 4; j++) st4(a->out + 64 * i + 16 * j, nd[OUT_NODE[j]]);
            if (keep)
                for (int q = 0; q < NODES; q++) st4u(keep_to[q], nd[q]);
            a->wway++;
        } else {   /* A */
            Lanes *t = keep_to, tmp[NODES];
            if (!keep) t = tmp;
            load_entry(a, i, M, t);
            entry_arm(t, in_block && (i & 15) != 15, fz ? 1u : 0u, fl);
            for (int j = 0; j < 4; j++) memcpy(a->out + 64 * i + 16 * j, t[OUT_NODE[j]], 16);
            a->slow++;
        }
    }
    exit_state(a, M, blk, rst);
    a->fpsr = fl & ~a->fpsr_in & ~(uint32_t)cw::IXC;
}
#else
extern "C" void cloth_pm_81cdff40(ClothPm *a) { cloth_pm_81cdff40_scalar(a); }
#endif
