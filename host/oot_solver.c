/* (longshot) HOS_NATIVE_SOLVER: pieces of the game's rigid-body physics (Havok Physics) on host code, bit for bit.
   On by default (HOS_NATIVE_SOLVER=0: every call lifted).

   The pieces (nx2/oot_patches.py, patch_solver_native, makes the splices; this file answers them):
     walk  f_81a012e0  the mesh triangle walk: for each triangle key of a compressed collision mesh the routine decodes
                       the key's quad (four vertices, 16-bit packed or plain floats, scaled), writes the triangle, its
                       flags and its material into the collide work buffer and calls the collide callback. The hook is
                       for the loop's head label and does one triangle's body, the material lookup f_818a0d60 included;
                       the callback's call and the loop's control stay lifted. NOT SPLICED IN: the lifted code never
                       calls it. Its two splices in the loop cost the lifted body 12 to 28 % with the switch off and
                       the host's body saves 0 to 36 % with it on; it is kept, with its tests, for a version of the
                       whole routine with one gate at its entry.
     tri   f_80171a90  the triangle set-up: the work buffer's triangle made into a triangle shape (its vertices, its
                       plane and the plane's copies, the counts), a leaf: a hook first in the function.
     quat  f_80168130  a rotation matrix from a quaternion (three columns of four floats), a leaf. NOT SPLICED IN: the
                       lifter writes this routine with a fast float region (24 to 26 ns a call measured on its text
                       of today, not the 53 to 59 of the stock lift of 2026-11-12); the host's 21 ns saves 14 to 19 %
                       at best and a few percent on a busy PC.
     within f_803be11c whether three vectors are within a tolerance of three others (1 or 0), a leaf that writes no
                       memory: a hook first.
     corner f_81a043b0 a box's support vertex: one of its eight vertices by the signs of three dot products with a
                       direction, a leaf. NOT SPLICED IN: the lifted code never calls it. The lifter writes this
                       routine with its fast float paths already (14 to 17 ns a call measured) and the host's hook takes
                       18; against the stock lift of 2026-11-12 (43 to 47 ns) it had looked like half the time saved.
                       Kept with its tests.
     capbox f_8174bb00 the bounding box of a two-vertex shape with a radius (a capsule) under a transform, a leaf.
                       NOT SPLICED IN either. Against the lifter's text of today (49 / 61 ns a call, FPCR 0 / FZ) the
                       host's hook takes 25: about half saved. But the hook's line alone, first in that text with the
                       switch off, cost it 17 to 21 % (8 to 10 ns): with FPCR 0 the saving is 2.5 times that cost,
                       and the lift's text for a function the patch file names (every register in the context) was
                       not measured and can only cost more. Kept with its tests.

     HOS_NATIVE_SOLVER unset / 1  a call the host can prove runs on the host; any other runs lifted, untouched
     HOS_NATIVE_SOLVER=0          every call runs as lifted, as on main (the splices read hos_solver_live, 0 after the
                                  first call)
     HOS_NATIVE_SOLVER=check      the host's answer is computed and kept aside, the lifted code runs for real, then both
                                  are compared: every register the piece leaves changed, the flags the lift keeps, and
                                  every byte it writes. The lifted result is the one kept. Slow: for a look in the game

   What the host proves before it answers (else the call is left to the lifted code with nothing written):
   - the float state is the lift's own gate for native float (RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC
     already set), wherever the piece does float arithmetic;
   - every operand of every float operation (all lanes, the unused ones too) is zero or of magnitude in [2^-63, 2^63).
     Then no result is tiny, infinite or NaN, IEEE arithmetic gives the Arm bits, FZ changes nothing, and the only FPSR
     flag the Arm code would raise is IXC (set already). The operations are FSUB, FADD, FMUL, FDIV, FSQRT and SCVTF:
     all correctly rounded on both sides; no estimate instruction (FRECPE, FRSQRTE) and no fused multiply-add;
   - FABD, FMAX and FCMGE (within), FCMLT #0 (corner), FMIN and FMAX (capbox): with no NaN and no subnormal operand (a
     sum or a difference of two values of the class above is zero or of magnitude in [2^-86, 2^64)) they raise no flag,
     and a zero of either sign compares as zero on both sides. Arm's FMAX and FMIN differ from SSE's only where both
     operands are zero with different signs (Arm gives +0, for FMIN -0, whatever the order; SSE the second operand).
     capbox takes max(a, b) AND max(b, a) and min(a, b) OR min(b, a), which are Arm's bits in every case; FABD's result
     has its sign cleared, a zero's too, so within's maximum of FABD results is the same on both without that;
   - every address is inside the guest window, and nothing the piece writes overlaps what it reads after that write
     (the host reads first and writes last: with no overlap that is the game's order);
   - walk: the material table has at most 2^20 entries and its search ends within 40 steps without leaving them; x28
     holds the 6 the routine put there before its loop.
   Then the hook writes the bytes the game's instructions write and leaves every register and flag as they leave them
   (walk: at the label the splice jumps to; tri and quat: at their return). The pages written are marked for the GPU
   mirror with the lifted stores' own A64_MARK groups (the watch bitmap tested); the guest stack is not (the lift marks
   no stack store).

   The log: "oot: solver" lines (three pieces a line) at most every 10 s while calls come (per piece: calls answered,
   calls left to the lifted code by reason, and in check mode calls compared and MISMATCHES), and the first mismatch's
   detail. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if (defined(__SSE2__) || defined(_M_X64)) && !defined(SOLVER_NO_HOST)
#include <emmintrin.h>
#define SOLVER_HOST 1
#else
#define SOLVER_HOST 0   /* (no SSE2: every call runs lifted, whatever the switch) */
#endif

enum { SOLVER_OFF, SOLVER_ON, SOLVER_CHECK };
/* (the splices' gate, read by the lifted code before it calls in here: 1 until the first call has read the switch, since
   a constructor would run before longshot_env.txt is read; then 1 only while the switch is on) */
volatile int hos_solver_live = 1;
static int solver_mode_now = -1;

static int solver_mode(void) {
    int m = __atomic_load_n(&solver_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_SOLVER");
        int unset = -1;
        m = !SOLVER_HOST || !env_on_or("HOS_NATIVE_SOLVER", 1) ? SOLVER_OFF : (v && (v[0] | 0x20) == 'c') ? SOLVER_CHECK : SOLVER_ON;
        if (__atomic_compare_exchange_n(&solver_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: solver: pieces of the rigid-body physics on the host (HOS_NATIVE_SOLVER%s)",
                    m == SOLVER_CHECK ? "=check: each call compared with the lifted code, which is kept" : ", on by default; =0 runs them lifted");
        m = __atomic_load_n(&solver_mode_now, __ATOMIC_RELAXED);
        if (!m) hos_solver_live = 0;
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { K_WALK, K_TRI, K_QUAT, K_WITHIN, K_CORNER, K_CAPBOX, K_COUNT };
static const char *const solver_name[K_COUNT] = {"walk f_81a012e0", "tri f_80171a90", "quat f_80168130", "within f_803be11c",
                                                 "corner f_81a043b0", "capbox f_8174bb00"};
/* (S_NATIVE: answered; S_GATE..S_OTHER: left to the lifted code and why; check mode: compared, MISMATCHES) */
enum { S_NATIVE, S_GATE, S_RANGE, S_ALIAS, S_CLASS, S_OTHER, S_CHECKED, S_MISMATCH, S_COUNT };
static long solver_total[K_COUNT][S_COUNT];
static _Thread_local long solver_local[K_COUNT][S_COUNT];
static _Thread_local unsigned solver_local_calls;
static int64_t solver_last_log;
#define SOLVER_LOG_NS 10000000000LL
#define SOLVER_FLUSH_CALLS 1024
#define SOLVER_LINE_PIECES 3   /* (pieces a log line: hos_log cuts a line at 1024 characters) */

static void solver_log_line(void) {
    const int check = solver_mode() == SOLVER_CHECK;
    long mism = 0;
    for (int first = 0; first < K_COUNT; first += SOLVER_LINE_PIECES) {
        char line[1000];
        size_t at = 0;
        const int end = first + SOLVER_LINE_PIECES < K_COUNT ? first + SOLVER_LINE_PIECES : K_COUNT;
        at += (size_t)snprintf(line + at, sizeof line - at, "oot: solver (HOS_NATIVE_SOLVER=%s)", check ? "check" : "1");
        for (int k = first; k < end && at < sizeof line; k++) {
            long s[S_COUNT];
            for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&solver_total[k][i], __ATOMIC_RELAXED);
            mism += s[S_MISMATCH];
            at += (size_t)snprintf(line + at, sizeof line - at,
                                   "%s %s: %s %ld, lifted for FPCR/FPSR %ld, addresses %ld, overlap %ld, values %ld, other %ld",
                                   k > first ? ";" : "", solver_name[k], check ? "host answers" : "on the host", s[S_NATIVE],
                                   s[S_GATE], s[S_RANGE], s[S_ALIAS], s[S_CLASS], s[S_OTHER]);
            if (check && at < sizeof line)
                at += (size_t)snprintf(line + at, sizeof line - at, ", compared %ld, MISMATCHES %ld", s[S_CHECKED], s[S_MISMATCH]);
        }
        if (check && end == K_COUNT && at < sizeof line) snprintf(line + at, sizeof line - at, "; MISMATCHES in all %ld", mism);
        hos_log("%s", line);
    }
}

/* the thread's counts into the totals, and the line when 10 s have passed since the last */
static void solver_flush(void) {
    for (int k = 0; k < K_COUNT; k++)
        for (int i = 0; i < S_COUNT; i++)
            if (solver_local[k][i]) __atomic_fetch_add(&solver_total[k][i], solver_local[k][i], __ATOMIC_RELAXED), solver_local[k][i] = 0;
    solver_local_calls = 0;
    const int64_t now = hos_now_ns();
    int64_t last = __atomic_load_n(&solver_last_log, __ATOMIC_RELAXED);
    if (!last) {   /* (the first flush starts the clock) */
        __atomic_compare_exchange_n(&solver_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return;
    }
    if (now - last >= SOLVER_LOG_NS && __atomic_compare_exchange_n(&solver_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        solver_log_line();
}

static inline void solver_count(int k, int s) {
    solver_local[k][s]++;
    if (++solver_local_calls >= SOLVER_FLUSH_CALLS) solver_flush();
}

/* (the totals so far, the calling thread's included, and their line: the tests call it; the game logs only the
   lines every 10 s) */
void hos_solver_end(void) {
    if (__atomic_load_n(&solver_mode_now, __ATOMIC_RELAXED) <= 0) return;
    solver_flush();
    solver_log_line();
}

static int solver_reported;   /* (the first mismatch's detail is logged; the count says the rest) */
static void solver_mismatch(int k, const char *what) {
    solver_local[k][S_MISMATCH]++;
    if (!__atomic_exchange_n(&solver_reported, 1, __ATOMIC_RELAXED))
        hos_log("oot: solver: MISMATCH (the first) in %s: %s differs from the lifted code's", solver_name[k], what);
}

#if SOLVER_HOST
/* ---- shared ---------------------------------------------------------------------------------------------------------- */
static inline uint16_t ld16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void st16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void st64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline uint64_t sx32(uint32_t v) { return (uint64_t)(int64_t)(int32_t)v; }
static inline const uint8_t *rd(uint64_t a, uint64_t n) { return (const uint8_t *)hos_guest_range(a, n); }
/* (two address ranges inside the guest window, so their ends do not wrap) */
static inline int apart(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a + an <= b || b + bn <= a; }
static inline void setv(uint64_t *r, __m128i v) { _mm_storeu_si128((__m128i *)r, v); }
static inline __m128 ldps(const uint8_t *p) { return _mm_loadu_ps((const float *)p); }
/* (x, y, z, z) of a vertex of three floats */
static inline __m128 xyzz(const uint8_t *p) {
    const __m128 z = _mm_load_ss((const float *)(p + 8));
    return _mm_movelh_ps(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)p)), _mm_unpacklo_ps(z, z));
}
/* (the low two lanes, the upper two zero: what a .2s result leaves in the register) */
static inline __m128 lo2(__m128 v) { return _mm_castsi128_ps(_mm_move_epi64(_mm_castps_si128(v))); }
/* the lanes of v that are neither zero nor of magnitude in [2^-63, 2^63): all ones in such a lane */
static inline __m128i cls_bad(__m128 v) {
    const __m128i a = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
    const __m128i in = _mm_cmplt_epi32(_mm_xor_si128(_mm_sub_epi32(a, _mm_set1_epi32(0x20000000)), _mm_set1_epi32((int)0x80000000u)),
                                       _mm_set1_epi32((int)(0x3f000000u ^ 0x80000000u)));
    return _mm_andnot_si128(_mm_or_si128(in, _mm_cmpeq_epi32(a, _mm_setzero_si128())), _mm_set1_epi32(-1));
}

/* ---- walk: one triangle of the mesh triangle walk f_81a012e0, from its loop head 0x81a013a0 to the callback's call
   at 0x81a015b0 -------------------------------------------------------------------------------------------------------
   State at the head (read from the instructions): x19 the callback object, x20 the walk's state ([x20] the collide work
   buffer, +0x28 the triangle key shifted up), x21 the mesh shape (+0x1c the key's bit count, +0x50 the vertices' quantum,
   +0x60 / +0x64 the material table and its count, +0x88 the sections), x22 the quad's flags, x24 its section, x25 its
   index in the section, x26 whether it is a real quad, x27 the key the frame's vertices belong to, and the frame:
   [sp+8] = x21 + 0x88, [sp+0x10] the mesh's scale, [sp+0x2c] whether the scale mirrors, [sp+0x30..0x90) the quad's
   vertices (v0 at +0x30, v3 at +0x40 and +0x80, v1 at +0x60, v2 at +0x70).
   The body: unless the frame's vertices are this key's quad, decode it (section = sections + 64 * (key >> 9), the
   primitive word = four vertex indices, each vertex (section's int base + its u16s) as float * quantum, or three plain
   floats, all times the scale) into the frame; the triangle (v0, v1, v2) or (v0, v2, v3) by the key's low bit, with the
   fourth vertex v3 for a quad and v0 else, into the buffer at +0x950, mirrored if the scale is; the flags at +0x98c
   (0x2c3, 0x6c3 for a quad, | 0x20 by the section's bit array); the material (f_818a0d60: the last entry of the shape's
   table whose key is not above the triangle's, by binary search; the table's second u16 when it has two entries) at
   +0x118. */
typedef struct {
    uint64_t x[32];        /* the registers the body leaves changed: bit r of xm says x[r] is one */
    uint64_t v[6][2];      /* v0-v5: bit r of vm */
    uint32_t xm, vm;
    uint8_t z, decode;     /* NZCV = 0 Z 0 0 (the TST of the quad bit); decode: the frame's vertices were written */
    uint16_t flags, material;
    uint64_t buf, sp;
    uint8_t cache[5][16];  /* sp+0x30 (v0), sp+0x40 (v3), sp+0x60 (v1), sp+0x70 (v2), sp+0x80 (v3) */
    uint8_t tri[4][16];    /* buf+0x950, +0x95c, +0x968, +0x974: each vertex's first 12 bytes */
} SolverWalk;
#define WALK_SEARCH_MAX 40
#define WALK_TABLE_MAX 0x100000u   /* (a material table of more entries than this is left to the lifted code) */

/* 1: w holds what the body does to this state; -reason (S_*): not proven, nothing to be written */
static int walk_answer(const Ctx *c, SolverWalk *w) {
    const uint64_t x20 = c->x[20], x21 = c->x[21], sp = c->x[31];
    const uint8_t *const p20 = rd(x20, 0x38), *const p21 = rd(x21, 0x90), *const fr = rd(sp, 0x90);
    if (!p20 || !p21 || !fr) return -S_RANGE;
    const uint64_t x1 = (uint64_t)ld32(p20 + 0x28) >> ((32u - p21[0x1c]) & 63);
    const uint32_t key = (uint32_t)x1 & 0xfffffffeu, w23 = (uint32_t)x1 & 1;
    uint64_t x24 = c->x[24];
    uint32_t w25 = (uint32_t)c->x[25], quad = (uint32_t)c->x[26] & 1, w22 = (uint32_t)c->x[22];
    __m128i q30, q40, qb, qc;   /* [sp+0x30], [sp+0x40] and the triangle's second and third vertex's slots */
    w->xm = 1u << 0 | 1u << 1 | 1u << 8 | 1u << 9 | 1u << 10 | 1u << 11 | 1u << 12 | 1u << 23 | 1u << 30;
    w->vm = 0xf, w->decode = 0;
    if ((uint32_t)c->x[27] != key) {   /* ---- the quad's vertices into the frame */
        if (!RECOMP_FPX_OPEN(c)) return -S_GATE;
        if ((uint32_t)c->x[28] != 6) return -S_OTHER;   /* (the 16-bit vertices' stride, set once before the loop) */
        const uint64_t tab = ld64(fr + 8);
        const uint8_t *const tp = rd(tab, 4);
        if (!tp) return -S_RANGE;
        w25 = ((uint32_t)x1 >> 1) & 0xff;
        x24 = sx32(ld32(tp)) + tab + ((x1 >> 3) & 0x1fffffc0);
        const uint8_t *const s = rd(x24, 0x40);
        if (!s) return -S_RANGE;
        const uint32_t base_x = ld32(s + 0x20), vo = ld32(s + 0x10);
        const uint64_t verts = vo ? x24 + 0x10 + sx32(vo) : 0;
        const uint8_t *const pp = rd(x24 + 8 + sx32(ld32(s + 8)) + (uint64_t)w25 * 4, 4);
        if (!pp) return -S_RANGE;
        const uint32_t pw = ld32(pp), b0 = pw & 0xff, b1 = (pw >> 8) & 0xff, b2 = (pw >> 16) & 0xff, b3 = pw >> 24;
        const __m128 scale = ldps(fr + 0x10);
        __m128i bad = cls_bad(scale);
        __m128 f0, f1, f2, f3;
        if (base_x != 0x7fffffffu) {   /* 16-bit vertices: (the section's int base + the u16s) as float, times the quantum */
            const uint8_t *const a0 = rd(verts + b0 * 6, 8), *const a1 = rd(verts + b1 * 6, 8), *const a2 = rd(verts + b2 * 6, 8),
                          *const a3 = rd(verts + b3 * 6, 8);
            if (!a0 || !a1 || !a2 || !a3) return -S_RANGE;
            const __m128i base = _mm_loadu_si128((const __m128i *)(s + 0x20)), zero = _mm_setzero_si128();
            const __m128 quantum = ldps(p21 + 0x50);
#define WALK_UNPACK(p) _mm_mul_ps(quantum, _mm_cvtepi32_ps(_mm_add_epi32(base, _mm_unpacklo_epi16(_mm_loadl_epi64((const __m128i *)(p)), zero))))
            f0 = WALK_UNPACK(a0), f1 = WALK_UNPACK(a1), f2 = WALK_UNPACK(a2), f3 = WALK_UNPACK(a3);
#undef WALK_UNPACK
            bad = _mm_or_si128(bad, cls_bad(quantum));
            w->x[13] = (uint64_t)b0 * 6, w->x[14] = base_x;
            setv(w->v[5], _mm_loadl_epi64((const __m128i *)a3));
            w->vm |= 1u << 5;
        } else {                       /* plain float vertices, 12 bytes each */
            const uint8_t *const a0 = rd(verts + b0 * 12, 12), *const a1 = rd(verts + b1 * 12, 12), *const a2 = rd(verts + b2 * 12, 12),
                          *const a3 = rd(verts + b3 * 12, 12);
            if (!a0 || !a1 || !a2 || !a3) return -S_RANGE;
            f0 = xyzz(a0), f1 = xyzz(a1), f2 = xyzz(a2), f3 = xyzz(a3);
            w->x[13] = verts + (uint64_t)b1 * 12 + 8, w->x[14] = 0xc;
        }
        bad = _mm_or_si128(_mm_or_si128(bad, _mm_or_si128(cls_bad(f0), cls_bad(f1))), _mm_or_si128(cls_bad(f2), cls_bad(f3)));
        if (_mm_movemask_epi8(bad)) return -S_CLASS;
        f0 = _mm_mul_ps(scale, f0), f1 = _mm_mul_ps(scale, f1), f2 = _mm_mul_ps(scale, f2), f3 = _mm_mul_ps(scale, f3);
        quad = ((b2 - b3) & (uint32_t)((int32_t)(b3 - b1) >> 16)) != 0;
        w22 = quad ? 0x6c3 : 0x2c3;
        w->decode = 1;
        _mm_storeu_ps((float *)w->cache[0], f0), _mm_storeu_ps((float *)w->cache[1], f3), _mm_storeu_ps((float *)w->cache[2], f1);
        _mm_storeu_ps((float *)w->cache[3], f2), _mm_storeu_ps((float *)w->cache[4], f3);
        q30 = _mm_castps_si128(f0), q40 = _mm_castps_si128(f3);
        qb = _mm_castps_si128(w23 ? f2 : f1), qc = _mm_castps_si128(w23 ? f3 : f2);
        w->x[15] = 0x7fffffff, w->x[22] = w22, w->x[24] = x24, w->x[25] = w25, w->x[26] = quad, w->x[27] = key;
        setv(w->v[4], _mm_castps_si128(scale));
        w->xm |= 1u << 13 | 1u << 14 | 1u << 15 | 1u << 22 | 1u << 24 | 1u << 25 | 1u << 26 | 1u << 27;
        w->vm |= 1u << 4;
    } else {
        q30 = _mm_loadu_si128((const __m128i *)(fr + 0x30)), q40 = _mm_loadu_si128((const __m128i *)(fr + 0x40));
        qb = _mm_loadu_si128((const __m128i *)(fr + 0x50 + 16 * (w23 + 1)));
        qc = _mm_loadu_si128((const __m128i *)(fr + 0x50 + 16 * (w23 | 2)));
    }
    /* ---- the flags: the quad's, and bit 5 by the section's bit array */
    const uint8_t *const p18 = rd(x24 + 0x18, 8);
    if (!p18) return -S_RANGE;
    uint16_t flags = (uint16_t)w22;
    uint64_t bit_at = 0;
    if (ld32(p18 + 4)) {
        bit_at = x24 + 0x18 + sx32(ld32(p18)) + (w25 >> 2);
        const uint8_t *const bp = rd(bit_at, 1);
        if (!bp) return -S_RANGE;
        if ((*bp >> (w23 | (w25 & 3) << 1)) & 1) flags |= 0x20;
    }
    /* ---- the material (f_818a0d60, x0 = the shape, w1 = the key) */
    const uint32_t count = ld32(p21 + 0x64), k1 = (uint32_t)x1;
    const uint64_t table = x21 + 0x60 + sx32(ld32(p21 + 0x60));
    uint64_t t_lo, t_hi;   /* the table bytes read: [t_lo, t_hi) */
    if (count == 2) {
        const uint8_t *const mp = rd(table + 4, 2);
        if (!mp) return -S_RANGE;
        w->material = ld16(mp), t_lo = table + 4, t_hi = table + 6;
    } else {
        /* the search reads entries 0 .. count (the one past the table's last is read as the next key): all of them taken
           as read, and a step that would leave them is left to the lifted code */
        if (count - 1 >= WALK_TABLE_MAX) return -S_OTHER;
        const uint8_t *const tp = rd(table, 8 * ((uint64_t)count + 1));
        if (!tp) return -S_RANGE;
        t_lo = table, t_hi = table + 8 * ((uint64_t)count + 1);
        uint32_t lo = 0, hi = count - 1, key0, key1 = 0;
        int64_t mid;
        for (int step = 0;; step++) {
            if (step == WALK_SEARCH_MAX) return -S_OTHER;
            const uint32_t sum = hi + lo;
            const uint32_t lt = (sum >> 31) ^ ((~(hi ^ lo) & (hi ^ sum)) >> 31);   /* ADDS, then LT: N != V */
            mid = (int64_t)((int32_t)(sum + lt) >> 1);
            if ((uint64_t)mid >= count) return -S_OTHER;
            key0 = ld32(tp + 8 * mid);
            if (key0 <= k1) {
                key1 = ld32(tp + 8 * mid + 8);
                if (key1 > k1) break;
            }
            if (key0 < k1) lo = (uint32_t)(mid + 1);
            else hi = (uint32_t)mid - 1;
        }
        w->material = ld16(tp + 8 * mid + 4);
        w->x[13] = key0, w->x[14] = key1;
        w->xm |= 1u << 13 | 1u << 14;
    }
    /* ---- where it all goes, and that none of it is read again after it is written */
    const uint64_t buf = ld64(p20);
    if (!rd(buf + 0x118, 2) || !rd(buf + 0x950, 0x3e)) return -S_RANGE;
#define WALK_CLEAR(a, n) (apart((a), (n), buf + 0x118, 2) && apart((a), (n), buf + 0x950, 0x3e))
#define WALK_CLEAR_FRAME(a, n) (WALK_CLEAR(a, n) && (!w->decode || apart((a), (n), sp + 0x30, 0x60)))
    if (!WALK_CLEAR(sp + 0x2c, 0x64) || !WALK_CLEAR_FRAME(x24 + 0x18, 8) || (bit_at && !WALK_CLEAR_FRAME(bit_at, 1)) ||
        !WALK_CLEAR_FRAME(x20, 8) || !WALK_CLEAR_FRAME(x21 + 0x60, 8) || !WALK_CLEAR_FRAME(t_lo, t_hi - t_lo))
        return -S_ALIAS;
#undef WALK_CLEAR
#undef WALK_CLEAR_FRAME
    /* ---- the triangle: v0, the two by the key's low bit, and v3 (a quad) or v0 again; the second swapped with the
       third (or, for a quad, the fourth) when the scale mirrors */
    const uint32_t flip = ld32(fr + 0x2c);
    const __m128i qd = quad ? q40 : q30;
    __m128i tb = qb, tc = qc, td = qd;
    w->x[0] = w->material, w->x[1] = x1, w->x[8] = buf + 0x95c, w->x[9] = buf + 0x974, w->x[10] = buf, w->x[11] = 0;
    w->x[12] = sp + 0x50, w->x[23] = w23, w->x[30] = 0x81a01514ull;
    if (flip) {
        const __m128i other = quad ? qd : qc;
        w->x[9] = buf + (quad ? 0x974 : 0x968), w->x[10] = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi32(qb, 2));
        w->x[11] = (uint64_t)_mm_cvtsi128_si64(qb), w->x[12] = (uint32_t)_mm_cvtsi128_si32(_mm_shuffle_epi32(other, 2));
        tb = other;
        if (quad) td = qb;
        else tc = qb;
    }
    _mm_storeu_si128((__m128i *)w->tri[0], q30), _mm_storeu_si128((__m128i *)w->tri[1], tb);
    _mm_storeu_si128((__m128i *)w->tri[2], tc), _mm_storeu_si128((__m128i *)w->tri[3], td);
    setv(w->v[0], qd), setv(w->v[1], qb), setv(w->v[2], qc), setv(w->v[3], q30);
    w->z = !quad, w->flags = flags, w->buf = buf, w->sp = sp;
    return 1;
}

static void walk_apply(Ctx *c, const SolverWalk *w) {
    if (w->decode) {
        uint8_t *const fr = (uint8_t *)GP(w->sp);
        memcpy(fr + 0x30, w->cache[0], 16), memcpy(fr + 0x40, w->cache[1], 16), memcpy(fr + 0x60, w->cache[2], 16);
        memcpy(fr + 0x70, w->cache[3], 16), memcpy(fr + 0x80, w->cache[4], 16);
    }
    uint8_t *const b = (uint8_t *)GP(w->buf);
    /* (the triangle: 16 bytes a vertex, each next vertex over the one before's fourth float; the last one its 12 bytes) */
    memcpy(b + 0x950, w->tri[0], 16), memcpy(b + 0x95c, w->tri[1], 16), memcpy(b + 0x968, w->tri[2], 16);
    memcpy(b + 0x974, w->tri[3], 12);
    st16(b + 0x98c, w->flags), st16(b + 0x118, w->material);
    A64_MARK(w->buf + 0x118, 2);
    A64_MARK(w->buf + 0x950, 0x30);
    A64_MARK(w->buf + 0x98c, 2);
    c->x[0] = w->x[0], c->x[1] = w->x[1], c->x[8] = w->x[8], c->x[9] = w->x[9], c->x[10] = w->x[10], c->x[11] = w->x[11];
    c->x[12] = w->x[12], c->x[23] = w->x[23], c->x[30] = w->x[30];
    if (w->xm & 1u << 13) c->x[13] = w->x[13], c->x[14] = w->x[14];
    if (w->decode) {
        c->x[15] = w->x[15], c->x[22] = w->x[22], c->x[24] = w->x[24], c->x[25] = w->x[25], c->x[26] = w->x[26], c->x[27] = w->x[27];
        memcpy(c->vreg[4], w->v[4], 16);
        if (w->vm & 1u << 5) memcpy(c->vreg[5], w->v[5], 16);
    }
    memcpy(c->vreg[0], w->v[0], 16), memcpy(c->vreg[1], w->v[1], 16), memcpy(c->vreg[2], w->v[2], 16), memcpy(c->vreg[3], w->v[3], 16);
    c->n = 0, c->z = w->z, c->c = 0, c->v = 0;
}

/* check mode, at the label the body ends at: the lifted body's result against the answer made at its head */
static void walk_compare(const Ctx *c, const SolverWalk *w) {
    char what[96] = "";
    const uint8_t *const fr = (const uint8_t *)GP(w->sp), *const b = (const uint8_t *)GP(w->buf);
    for (uint32_t m = w->xm; m && !what[0]; m &= m - 1)
        if (c->x[__builtin_ctz(m)] != w->x[__builtin_ctz(m)]) snprintf(what, sizeof what, "x%d", __builtin_ctz(m));
    for (uint32_t m = w->vm; m && !what[0]; m &= m - 1)
        if (memcmp(c->vreg[__builtin_ctz(m)], w->v[__builtin_ctz(m)], 16)) snprintf(what, sizeof what, "v%d", __builtin_ctz(m));
    if (!what[0] && c->z != w->z) snprintf(what, sizeof what, "the Z flag");
    if (!what[0] && w->decode && (memcmp(fr + 0x30, w->cache[0], 16) || memcmp(fr + 0x40, w->cache[1], 16) ||
                                  memcmp(fr + 0x60, w->cache[2], 16) || memcmp(fr + 0x70, w->cache[3], 16) ||
                                  memcmp(fr + 0x80, w->cache[4], 16)))
        snprintf(what, sizeof what, "the quad's vertices in the frame");
    if (!what[0] && ld16(b + 0x98c) != w->flags) snprintf(what, sizeof what, "the flags (%#x, host %#x)", ld16(b + 0x98c), w->flags);
    if (!what[0] && ld16(b + 0x118) != w->material) snprintf(what, sizeof what, "the material (%#x, host %#x)", ld16(b + 0x118), w->material);
    if (!what[0] && (memcmp(b + 0x950, w->tri[0], 12) || memcmp(b + 0x95c, w->tri[1], 12) || memcmp(b + 0x968, w->tri[2], 12) ||
                     memcmp(b + 0x974, w->tri[3], 12)))
        snprintf(what, sizeof what, "the triangle's vertices");
    solver_local[K_WALK][S_CHECKED]++;
    if (what[0]) solver_mismatch(K_WALK, what);
}

static _Thread_local struct { int has; SolverWalk w; } walk_kept;   /* (check mode: the head's answer, for the exit) */

/* ---- tri: the triangle set-up f_80171a90(x0 = the collide work buffer, x1 = the triangle shape), a leaf --------------
   Reads the triangle at x0+0x950 (A, B, C, D: 12 bytes each) and x0+0x980 (a u64), +0x988 (a float), +0x98c (the flags);
   writes the shape's vertex array (at x1+0x38 + its offset: the four vertices, D = C when the flags' bit 10 is clear),
   its vertex count [x1+0x3c] (4, or 3), two bytes 3 of the array at x1+0x50, the plane array (at x1+0x40 + its offset):
   the plane, its negative, the plane, the plane; and [x1+0x1a] the flags, [x1+0x30] the u64, [x1+0x68] the float.
   The plane: N = (B - A) x (C - A), d = -(A . N), both times 1 / sqrt(N . N) (times 0 when N . N has a zero exponent:
   no division then); the 1 is the pair at 0x83eb0a30. Returns x1. */
#define TRI_ONE 0x83eb0a30ull
typedef struct {
    uint64_t x0, x1, vert, plane, marks;
    uint64_t x8, x10, x12;
    uint64_t v[13][2];           /* v0-v7, v16-v20 */
    uint64_t f980;
    uint32_t f988;
    uint16_t flags;
    uint8_t n, quad;             /* NZCV = n 0 1 0 (a CMP with 0 of a nonzero offset) */
    uint8_t verts[48], pl[16], npl[16];
} SolverTri;

static int tri_answer(const Ctx *c, SolverTri *t) {
    if (!RECOMP_FPX_OPEN(c)) return -S_GATE;
    const uint64_t x0 = c->x[0], x1 = c->x[1];
    const uint8_t *const b = rd(x0 + 0x950, 0x3e), *const h = rd(x1 + 0x18, 0x54), *const one = rd(TRI_ONE, 8);
    if (!b || !h || !one) return -S_RANGE;
    const uint32_t ov = ld32(h + 0x20), op = ld32(h + 0x28), om = ld32(h + 0x38);
    if (!ov || !op || !om) return -S_OTHER;   /* (an array at offset 0 is taken as address 0 by the game: left to it) */
    const uint64_t vert = x1 + 0x38 + sx32(ov), plane = x1 + 0x40 + sx32(op), marks = x1 + 0x50 + sx32(om);
    if (!rd(vert, 0x30) || !rd(plane, 0x40) || !rd(marks, 8)) return -S_RANGE;
    /* nothing written is read after it: the three arrays apart from each other, from the buffer's words read late
       (+0x980..0x98e) and from the shape's fields read late (+0x38, +0x50) or written (+0x1a, +0x30, +0x3c, +0x68) */
    if (!apart(vert, 0x30, plane, 0x40) || !apart(vert, 0x30, marks, 8) || !apart(plane, 0x40, marks, 8) ||
        !apart(vert, 0x30, x0 + 0x980, 0xe) || !apart(plane, 0x40, x0 + 0x980, 0xe) || !apart(marks, 8, x0 + 0x980, 0xe) ||
        !apart(x1 + 0x18, 0x54, x0 + 0x980, 0xe))
        return -S_ALIAS;
    if (!apart(vert, 0x30, x1 + 0x18, 0x54) || !apart(plane, 0x40, x1 + 0x18, 0x54) || !apart(marks, 8, x1 + 0x18, 0x54)) {
        static const uint8_t field[6][2] = {{0x1a, 2}, {0x30, 8}, {0x38, 4}, {0x3c, 4}, {0x50, 4}, {0x68, 4}};
        for (int i = 0; i < 6; i++)
            if (!apart(vert, 0x30, x1 + field[i][0], field[i][1]) || !apart(plane, 0x40, x1 + field[i][0], field[i][1]) ||
                !apart(marks, 8, x1 + field[i][0], field[i][1]))
                return -S_ALIAS;
    }
    const __m128 A = xyzz(b), B = xyzz(b + 12), C = xyzz(b + 24);
    const __m128 E1 = _mm_sub_ps(B, A), E2 = _mm_sub_ps(C, A);
    __m128i bad = _mm_or_si128(_mm_or_si128(cls_bad(A), cls_bad(B)), _mm_or_si128(cls_bad(C), _mm_or_si128(cls_bad(E1), cls_bad(E2))));
    const __m128 m16 = _mm_mul_ps(E2, _mm_shuffle_ps(E1, E1, _MM_SHUFFLE(1, 0, 2, 1)));   /* E2 * E1.yzxy */
    const __m128 m17 = _mm_mul_ps(E1, _mm_shuffle_ps(E2, E2, _MM_SHUFFLE(1, 0, 2, 1)));   /* E1 * E2.yzxy */
    const __m128 Np = _mm_sub_ps(m17, m16);                                               /* (Nz, Nx, Ny, unused) */
    const __m128 Nr = _mm_shuffle_ps(Np, Np, _MM_SHUFFLE(0, 3, 2, 1));                    /* (Nx, Ny, unused, Nz) */
    bad = _mm_or_si128(bad, _mm_or_si128(cls_bad(m16), cls_bad(m17)));
    bad = _mm_or_si128(bad, _mm_and_si128(cls_bad(Np), _mm_setr_epi32(-1, -1, -1, 0)));
    const __m128 sq18 = lo2(_mm_mul_ps(Np, Np)), sq20 = lo2(_mm_mul_ps(Nr, Nr));          /* (Nz2, Nx2), (Nx2, Ny2) */
    const __m128 sxy = _mm_add_ss(sq20, _mm_shuffle_ps(sq20, sq20, 1));                   /* Nx2 + Ny2 */
    const __m128 len2 = _mm_add_ss(sxy, sq18);                                            /* (Nx2 + Ny2) + Nz2 */
    bad = _mm_or_si128(bad, _mm_or_si128(_mm_or_si128(cls_bad(sq18), cls_bad(sq20)), _mm_or_si128(cls_bad(lo2(sxy)), cls_bad(lo2(len2)))));
    __m128 inv = _mm_setzero_ps();
    if (_mm_cvtsi128_si32(_mm_castps_si128(len2)) & 0x7f800000) {
        const __m128 k = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)one));
        const __m128 len = _mm_sqrt_ss(len2);
        inv = _mm_div_ps(_mm_movelh_ps(k, k), _mm_shuffle_ps(len, len, 0));               /* (k0, k1, k0, k1) / len */
        bad = _mm_or_si128(bad, _mm_or_si128(cls_bad(k), cls_bad(inv)));
    }
    __m128 v16 = _mm_movelh_ps(Nr, _mm_and_ps(Np, _mm_castsi128_ps(_mm_setr_epi32(-1, 0, 0, 0))));   /* (Nx, Ny, Nz, 0) */
    const __m128 an = _mm_mul_ps(A, v16);                                                 /* (AxNx, AyNy, AzNz, Az * 0) */
    const __m128 v19 = _mm_shuffle_ps(an, an, _MM_SHUFFLE(1, 0, 3, 2));
    const __m128 dxy = _mm_add_ss(an, _mm_shuffle_ps(an, an, 1));                         /* AxNx + AyNy */
    const __m128 dot = lo2(_mm_add_ps(v19, _mm_shuffle_ps(dxy, dxy, 0)));                 /* (AzNz + dxy, Az * 0 + dxy) */
    bad = _mm_or_si128(bad, _mm_or_si128(cls_bad(an), _mm_or_si128(cls_bad(lo2(dxy)), cls_bad(dot))));
    if (_mm_movemask_epi8(bad)) return -S_CLASS;
    const __m128 sign = _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u));
    const __m128 v6 = _mm_xor_ps(dot, sign);                                              /* FNEG, four lanes */
    v16 = _mm_shuffle_ps(v16, _mm_shuffle_ps(v16, v6, _MM_SHUFFLE(0, 0, 2, 2)), _MM_SHUFFLE(2, 0, 1, 0));   /* lane 3 = -dot */
    const __m128 pl = _mm_mul_ps(inv, v16), npl = _mm_xor_ps(pl, sign);
    t->x0 = x0, t->x1 = x1, t->vert = vert, t->plane = plane, t->marks = marks;
    t->flags = ld16(b + 0x3c), t->f980 = ld64(b + 0x30), t->f988 = ld32(b + 0x38);
    t->quad = (t->flags >> 10) & 1;
    memcpy(t->verts, b, 48);
    if (!t->quad) memcpy(t->verts + 36, t->verts + 24, 12);
    _mm_storeu_ps((float *)t->pl, pl), _mm_storeu_ps((float *)t->npl, npl);
    t->x8 = t->quad ? x1 + 0x38 : vert, t->x10 = t->quad ? t->flags : ld32(b + 32), t->x12 = t->f980;
    t->n = (t->quad ? om : ov) >> 31;
    setv(t->v[0], _mm_cvtsi32_si128((int)t->f988)), setv(t->v[1], _mm_castps_si128(npl));
    setv(t->v[2], _mm_cvtsi32_si128((int)ld32(b + 20))), setv(t->v[3], _mm_loadl_epi64((const __m128i *)(b + 12)));
    setv(t->v[4], _mm_cvtsi32_si128((int)ld32(b + 32))), setv(t->v[5], _mm_loadl_epi64((const __m128i *)(b + 24)));
    setv(t->v[6], _mm_castps_si128(v6)), setv(t->v[7], _mm_loadl_epi64((const __m128i *)(b + 36)));
    setv(t->v[8], _mm_castps_si128(v16)), setv(t->v[9], _mm_cvtsi32_si128((int)ld32(b + 44)));
    setv(t->v[10], _mm_castps_si128(inv)), setv(t->v[11], _mm_castps_si128(v19)), setv(t->v[12], _mm_castps_si128(sq20));
    return 1;
}

static const uint8_t tri_vreg[13] = {0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20};

static void tri_apply(Ctx *c, const SolverTri *t) {
    uint8_t *const v = (uint8_t *)GP(t->vert), *const p = (uint8_t *)GP(t->plane), *const m = (uint8_t *)GP(t->marks),
            *const s = (uint8_t *)GP(t->x1);
    memcpy(v, t->verts, 32);
    A64_MARK(t->vert, 32);
    memcpy(v + 32, t->verts + 32, 16);
    A64_MARK(t->vert + 32, 16);
    m[3] = 3, m[7] = 3;
    A64_MARK(t->marks + 3, 5);
    memcpy(p, t->pl, 16), memcpy(p + 16, t->npl, 16), memcpy(p + 32, t->pl, 16), memcpy(p + 48, t->pl, 16);
    A64_MARK(t->plane, 64);
    st16(s + 0x1a, t->flags), st64(s + 0x30, t->f980), st32(s + 0x68, t->f988), st32(s + 0x3c, t->quad ? 4 : 3);
    A64_MARK(t->x1 + 0x1a, 0x52);
    c->x[0] = t->x1, c->x[8] = t->x8, c->x[9] = 3, c->x[10] = t->x10, c->x[11] = t->x1 + 0x50, c->x[12] = t->x12;
    for (int i = 0; i < 13; i++) memcpy(c->vreg[tri_vreg[i]], t->v[i], 16);
    c->n = t->n, c->z = 0, c->c = 1, c->v = 0;
}

/* check mode: the lifted routine's result against the answer made before it ran (NZCV left out: the lift keeps only the
   flags a later instruction reads, and none is read after this leaf's last compare) */
static void tri_compare(const Ctx *c, const SolverTri *t) {
    char what[96] = "";
    const uint8_t *const v = (const uint8_t *)GP(t->vert), *const p = (const uint8_t *)GP(t->plane),
                  *const m = (const uint8_t *)GP(t->marks), *const s = (const uint8_t *)GP(t->x1);
    if (c->x[0] != t->x1 || c->x[8] != t->x8 || c->x[9] != 3 || c->x[10] != t->x10 || c->x[11] != t->x1 + 0x50 || c->x[12] != t->x12)
        snprintf(what, sizeof what, "an x register");
    for (int i = 0; i < 13 && !what[0]; i++)
        if (memcmp(c->vreg[tri_vreg[i]], t->v[i], 16)) snprintf(what, sizeof what, "v%d", tri_vreg[i]);
    if (!what[0] && memcmp(v, t->verts, 48)) snprintf(what, sizeof what, "the shape's vertices");
    if (!what[0] && (memcmp(p, t->pl, 16) || memcmp(p + 16, t->npl, 16) || memcmp(p + 32, t->pl, 16) || memcmp(p + 48, t->pl, 16)))
        snprintf(what, sizeof what, "the shape's planes");
    if (!what[0] && (m[3] != 3 || m[7] != 3 || ld16(s + 0x1a) != t->flags || ld64(s + 0x30) != t->f980 ||
                     ld32(s + 0x68) != t->f988 || ld32(s + 0x3c) != (t->quad ? 4u : 3u)))
        snprintf(what, sizeof what, "the shape's fields");
    solver_local[K_TRI][S_CHECKED]++;
    if (what[0]) solver_mismatch(K_TRI, what);
}

/* ---- quat: f_80168130(x0 = out, x1 = a quaternion x y z w), a leaf: the rotation matrix's three columns, four floats
   each, at x0, x0+0x10, x0+0x20 --------------------------------------------------------------------------------------
   With d = q + q, p = q * d, a = d * q.x, b = d * q.y, e = d * q.w (four lanes each, all computed):
     [x0]      = ((1 - p.z) - b.y, a.y + e.z, a.z - e.y, b.z - e.x)
     [x0+0x10] = (a.y - e.z, (1 - p.z) - a.x, b.z + e.x, a.z + e.y)
     [x0+0x20] = (a.z + e.y, b.z - e.x, (1 - a.x) - b.y, 0)
   (the game's own association and lanes, the fourth lanes included). It leaves v0-v7 and v16-v20 changed, no x
   register and no flag. */
typedef struct {
    uint64_t out;
    uint64_t v[13][2];           /* v0-v7, v16-v20 */
    uint8_t m[48];
} SolverQuat;
static const uint8_t quat_vreg[13] = {0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20};

static int quat_answer(const Ctx *c, SolverQuat *t) {
    if (!RECOMP_FPX_OPEN(c)) return -S_GATE;
    const uint64_t out = c->x[0];
    const uint8_t *const qp = rd(c->x[1], 16);
    if (!qp || !rd(out, 48)) return -S_RANGE;
#define LANE(v, i) _mm_shuffle_ps((v), (v), (i))                 /* lane i in lane 0 */
#define ALONE(v) _mm_move_ss(_mm_setzero_ps(), (v))              /* (lane 0, 0, 0, 0): what a scalar result leaves */
    const __m128 q = ldps(qp), one = _mm_set_ss(1.0f), d = _mm_add_ps(q, q), p = _mm_mul_ps(q, d);
    const __m128 a = _mm_mul_ps(d, LANE(q, 0x00)), b = _mm_mul_ps(d, LANE(q, 0x55)), e = _mm_mul_ps(d, LANE(q, 0xff));
    const __m128 by = LANE(b, 1), ay = LANE(a, 1), ez = LANE(e, 2), az = LANE(a, 2), ey = LANE(e, 1), bz = LANE(b, 2);
    const __m128 t1 = _mm_sub_ss(one, LANE(p, 2));                                    /* 1 - p.z */
    const __m128 s20 = _mm_add_ss(ay, ez), s7 = _mm_sub_ss(ay, ez), s19 = _mm_add_ss(az, ey), s2 = _mm_sub_ss(az, ey);
    const __m128 s17 = _mm_sub_ss(t1, by), t2 = _mm_sub_ss(t1, a);                    /* (1 - p.z) - b.y, (1 - p.z) - a.x */
    const __m128 s1 = _mm_sub_ss(bz, e), s0 = _mm_add_ss(bz, e);                      /* b.z - e.x, b.z + e.x */
    const __m128 t3 = _mm_sub_ss(one, a), s0b = _mm_sub_ss(t3, by);                   /* 1 - a.x, (1 - a.x) - b.y */
    /* the operands: q, d whole; of the products the lanes a later operation reads; the two partial sums */
    __m128i bad = _mm_or_si128(cls_bad(q), cls_bad(d));
    bad = _mm_or_si128(bad, _mm_and_si128(cls_bad(p), _mm_setr_epi32(0, 0, -1, 0)));
    bad = _mm_or_si128(bad, _mm_and_si128(_mm_or_si128(cls_bad(a), cls_bad(e)), _mm_setr_epi32(-1, -1, -1, 0)));
    bad = _mm_or_si128(bad, _mm_and_si128(cls_bad(b), _mm_setr_epi32(0, -1, -1, 0)));
    bad = _mm_or_si128(bad, _mm_or_si128(cls_bad(ALONE(t1)), cls_bad(ALONE(t3))));
    if (_mm_movemask_epi8(bad)) return -S_CLASS;
    const __m128 c0 = _mm_movelh_ps(_mm_unpacklo_ps(s17, s20), _mm_unpacklo_ps(s2, s1));
    const __m128 c1 = _mm_movelh_ps(_mm_unpacklo_ps(s7, t2), _mm_unpacklo_ps(s0, s19));
    const __m128 c2 = _mm_movelh_ps(_mm_unpacklo_ps(s19, s1), ALONE(s0b));
    t->out = out;
    _mm_storeu_ps((float *)t->m, c0), _mm_storeu_ps((float *)(t->m + 16), c1), _mm_storeu_ps((float *)(t->m + 32), c2);
    setv(t->v[0], _mm_castps_si128(ALONE(s0b))), setv(t->v[1], _mm_castps_si128(ALONE(s1)));
    setv(t->v[2], _mm_castps_si128(ALONE(s2))), setv(t->v[3], _mm_castps_si128(a));
    setv(t->v[4], _mm_castps_si128(ALONE(bz))), setv(t->v[5], _mm_castps_si128(ALONE(ey)));
    setv(t->v[6], _mm_castps_si128(ALONE(by))), setv(t->v[7], _mm_castps_si128(c1));
    setv(t->v[8], _mm_castps_si128(one)), setv(t->v[9], _mm_castps_si128(c0)), setv(t->v[10], _mm_castps_si128(c2));
    setv(t->v[11], _mm_castps_si128(ALONE(s19))), setv(t->v[12], _mm_castps_si128(ALONE(s20)));
#undef LANE
#undef ALONE
    return 1;
}

/* ---- within: f_803be11c(x0 = three vectors of four floats, x1 = three more, x2 = a tolerance), a leaf ---------------
   Per lane m = max(max(|[x1] - [x0]|, |[x1+0x10] - [x0+0x10]|), |[x1+0x20] - [x0+0x20]|) (FABD, FMAX) and k = all ones
   where tolerance >= m (FCMGE, the tolerance in all four lanes), else zero. w8 = k0 & k1 & k2, w0 = 1 when that is
   set, else 0. No memory is written. It leaves x0, x8, v0 = k1 & k2 & (k0, k1, k2, k3), v1 = k1 & k2 in every lane,
   v2 = k2 in every lane, v3 = [x0+0x20], and NZCV of CMP w8, #0: N = (w8 != 0), Z = (w8 == 0), C = 1, V = 0.
   The operands: the six vectors and the tolerance, every lane (lane 3 is computed too and stays in v0). The three
   differences are zero or of magnitude in [2^-86, 2^64) then, with their signs cleared: FMAX and FCMGE of such values
   raise no flag, and SSE's maxps and cmpleps give their bits. */
typedef struct {
    uint64_t x0, x8;
    uint64_t v[4][2];            /* v0-v3 */
} SolverWithin;

static int within_answer(const Ctx *c, SolverWithin *t) {
    if (!RECOMP_FPX_OPEN(c)) return -S_GATE;
    const uint8_t *const a = rd(c->x[1], 0x30), *const b = rd(c->x[0], 0x30), *const tp = rd(c->x[2], 4);
    if (!a || !b || !tp) return -S_RANGE;
    const __m128 a0 = ldps(a), a1 = ldps(a + 16), a2 = ldps(a + 32), b0 = ldps(b), b1 = ldps(b + 16), b2 = ldps(b + 32);
    const __m128 tol = _mm_castsi128_ps(_mm_set1_epi32((int)ld32(tp)));
    const __m128i bad = _mm_or_si128(_mm_or_si128(_mm_or_si128(cls_bad(a0), cls_bad(a1)), _mm_or_si128(cls_bad(a2), cls_bad(b0))),
                                     _mm_or_si128(_mm_or_si128(cls_bad(b1), cls_bad(b2)), cls_bad(tol)));
    if (_mm_movemask_epi8(bad)) return -S_CLASS;
    const __m128 mag = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const __m128 d1 = _mm_and_ps(_mm_sub_ps(a1, b1), mag), d0 = _mm_and_ps(_mm_sub_ps(a0, b0), mag), d2 = _mm_and_ps(_mm_sub_ps(a2, b2), mag);
    const __m128i k = _mm_castps_si128(_mm_cmple_ps(_mm_max_ps(_mm_max_ps(d0, d1), d2), tol));   /* tolerance >= m */
    const __m128i k2 = _mm_shuffle_epi32(k, 0xaa), k12 = _mm_and_si128(_mm_shuffle_epi32(k, 0x55), k2), all = _mm_and_si128(k12, k);
    t->x8 = (uint32_t)_mm_cvtsi128_si32(all), t->x0 = t->x8 != 0;
    setv(t->v[0], all), setv(t->v[1], k12), setv(t->v[2], k2), setv(t->v[3], _mm_castps_si128(b2));
    return 1;
}

static void within_apply(Ctx *c, const SolverWithin *t) {
    c->x[0] = t->x0, c->x[8] = t->x8;
    for (int i = 0; i < 4; i++) memcpy(c->vreg[i], t->v[i], 16);
    c->n = (uint8_t)t->x0, c->z = !t->x0, c->c = 1, c->v = 0;
}

/* ---- corner: f_81a043b0(x0 = a box shape, x1 = a direction, x2 = out), a leaf ---------------------------------------
   The shape: [x0+0x38] the offset of its vertex array (eight vertices of 12 bytes, at x0+0x38 + the offset), and
   [x0+0x80], [x0+0x90], [x0+0xa0] three vectors R0, R1, R2. With D = [x1], four lanes computed:
     s = (R0.z, R1.z, R2.z, R2.w) * D.z + ((R0.x, R1.x, R2.x, R2.y) * D.x + (R0.y, R1.y, R2.y, R2.w) * D.y)
   The vertex's index: bit 0 where s0 < 0, bit 1 where s1 < 0, bit 2 where s2 < 0 (FCMLT #0: a zero of either sign is
   not below). [x2] = the vertex's three floats, then the word index | 0x3f000000. Everything is read before the 16
   bytes are written, so the out vector may lie on anything the routine reads. It leaves x0 = x0 + 0x38, x8 = the word,
   x9 = the index, x10 = the vertex's address + 8, x11 = 12, v0 = (v.z, v.z, 0, 0), v1 = (v.x, v.y, v.z, v.z), v2 = the
   product with D.x, v3 and v4 = the gathered z and x lanes, v5 = (R2.y, R2.w, R2.x, R2.y); no flag.
   The operands: the three gathered vectors, D's first three lanes, the three products and the first sum, every lane
   (lane 3's sum is not read, but its products and sums could raise a flag). The last sum is zero or of magnitude in
   [2^-86, 2^64): FCMLT raises nothing. The vertex is copied, not computed with: any bits. */
typedef struct {
    uint64_t x0, x8, x9, x10, out;
    uint64_t v[6][2];            /* v0-v5 */
    uint8_t m[16];
} SolverCorner;

static int corner_answer(const Ctx *c, SolverCorner *t) {
    if (!RECOMP_FPX_OPEN(c)) return -S_GATE;
    const uint64_t x0 = c->x[0] + 0x38, out = c->x[2];
    const uint8_t *const h = rd(x0, 0x78), *const dp = rd(c->x[1], 16);
    if (!h || !dp || !rd(out, 16)) return -S_RANGE;
    const uint64_t verts = x0 + sx32(ld32(h));
    const __m128 r0 = ldps(h + 0x48), r1 = ldps(h + 0x58), r2 = ldps(h + 0x68), d = ldps(dp);
    const __m128 lo01 = _mm_unpacklo_ps(r0, r1);                                                  /* (R0.x, R1.x, R0.y, R1.y) */
    const __m128 gx = _mm_movelh_ps(lo01, r2);                                                    /* (R0.x, R1.x, R2.x, R2.y) */
    const __m128 gy = _mm_shuffle_ps(lo01, r2, _MM_SHUFFLE(3, 1, 3, 2));                          /* (R0.y, R1.y, R2.y, R2.w) */
    const __m128 gz = _mm_shuffle_ps(_mm_unpackhi_ps(r0, r1), r2, _MM_SHUFFLE(3, 2, 1, 0));       /* (R0.z, R1.z, R2.z, R2.w) */
    const __m128 px = _mm_mul_ps(gx, _mm_shuffle_ps(d, d, 0x00)), py = _mm_mul_ps(gy, _mm_shuffle_ps(d, d, 0x55));
    const __m128 pz = _mm_mul_ps(gz, _mm_shuffle_ps(d, d, 0xaa));
    const __m128 sxy = _mm_add_ps(px, py), s = _mm_add_ps(pz, sxy);
    __m128i bad = _mm_or_si128(_mm_or_si128(cls_bad(gx), cls_bad(gy)),
                               _mm_or_si128(cls_bad(gz), _mm_and_si128(cls_bad(d), _mm_setr_epi32(-1, -1, -1, 0))));
    bad = _mm_or_si128(bad, _mm_or_si128(_mm_or_si128(cls_bad(px), cls_bad(py)), _mm_or_si128(cls_bad(pz), cls_bad(sxy))));
    if (_mm_movemask_epi8(bad)) return -S_CLASS;
    const uint32_t index = (uint32_t)_mm_movemask_ps(_mm_cmplt_ps(s, _mm_setzero_ps())) & 7;
    const uint64_t at = verts + (uint64_t)index * 12;
    const uint8_t *const vp = rd(at, 12);
    if (!vp) return -S_RANGE;
    const __m128i xy = _mm_loadl_epi64((const __m128i *)vp), z = _mm_cvtsi32_si128((int)ld32(vp + 8));
    const __m128i zz = _mm_unpacklo_epi32(z, z), vertex = _mm_unpacklo_epi64(xy, zz);             /* (z, z, 0, 0), (x, y, z, z) */
    t->x0 = x0, t->x8 = index | 0x3f000000u, t->x9 = index, t->x10 = at + 8, t->out = out;
    _mm_storeu_si128((__m128i *)t->m, vertex);
    st32(t->m + 12, (uint32_t)t->x8);
    setv(t->v[0], zz), setv(t->v[1], vertex), setv(t->v[2], _mm_castps_si128(px)), setv(t->v[3], _mm_castps_si128(gz));
    setv(t->v[4], _mm_castps_si128(gx)), setv(t->v[5], _mm_castps_si128(_mm_shuffle_ps(r2, r2, _MM_SHUFFLE(1, 0, 3, 1))));
    return 1;
}

static void corner_apply(Ctx *c, const SolverCorner *t) {
    memcpy(GP(t->out), t->m, 16);
    A64_MARK(t->out, 16);
    c->x[0] = t->x0, c->x[8] = t->x8, c->x[9] = t->x9, c->x[10] = t->x10, c->x[11] = 12;
    for (int i = 0; i < 6; i++) memcpy(c->vreg[i], t->v[i], 16);
}

/* ---- capbox: f_8174bb00(x0 = a shape of two vertices and a radius, x1 = a transform, x2 = out), a leaf -------------
   The shape: [x0+0x38] the offset of its vertex array (two vertices A, B of 12 bytes, at x0+0x38 + the offset),
   [x0+0x68] the radius r. The transform: [x1], [x1+0x10], [x1+0x20] the columns T0, T1, T2, [x1+0x30] T3, and
   [x1+0x40] a vector E, used as (E.x, E.y, E.z, E.z). Four lanes each:
     PA = T3 + ((T2 * A.z + (T0 * A.x + T1 * A.y)) + E)        PB = T3 + (E + ((T0 * B.x + T1 * B.y) + T2 * B.z))
     [x2] = FMIN(PA, PB) - r        [x2+0x10] = FMAX(PA, PB) + r
   Everything is read before the 32 bytes are written, so the out vectors may lie on anything the routine reads. It
   leaves x0 = x0 + 0x38, x8 = x0 + 0x68, v0 = [x2+0x10], v1 = [x2], v2 = r in every lane, v3 = FMIN(PA, PB),
   v4 = T2 * B.z, v5 = T3, v6 = T2 * A.z, v7 = ([x1+0x48], [x1+0x4c], 0, 0); no flag.
   The operands: every lane of the four columns, of E as used, the six coordinates, r, the six products and the eight
   sums (the last two are FMIN's and FMAX's operands, and their results the last FSUB's and FADD's).
   FMIN and FMAX: Arm gives -0 for FMIN(+0, -0) and +0 for FMAX(+0, -0) whatever the order, SSE's minps and maxps give
   the second operand when both are zero. min(a, b) OR min(b, a) and max(a, b) AND max(b, a) are Arm's bits: for
   operands that are not both zero the two orders are the same value (no NaN here), and of two zeros OR keeps a sign
   bit that either has, AND one that both have. */
typedef struct {
    uint64_t x0, x8, out;
    uint64_t v[8][2];            /* v0-v7 */
    uint8_t m[32];
} SolverCapbox;

static int capbox_answer(const Ctx *c, SolverCapbox *t) {
    if (!RECOMP_FPX_OPEN(c)) return -S_GATE;
    const uint64_t x0 = c->x[0] + 0x38, out = c->x[2];
    const uint8_t *const h = rd(x0, 0x34), *const tp = rd(c->x[1], 0x50);
    if (!h || !tp || !rd(out, 0x20)) return -S_RANGE;
    const uint8_t *const vp = rd(x0 + sx32(ld32(h)), 0x18);
    if (!vp) return -S_RANGE;
    const __m128 t0 = ldps(tp), t1 = ldps(tp + 0x10), t2 = ldps(tp + 0x20), t3 = ldps(tp + 0x30), e = xyzz(tp + 0x40);
    const __m128 ab = ldps(vp), b2 = _mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(vp + 16)));   /* (A.x A.y A.z B.x), (B.y B.z 0 0) */
    const __m128 r = _mm_castsi128_ps(_mm_set1_epi32((int)ld32(h + 0x30)));
#define LANE(v, i) _mm_shuffle_ps((v), (v), (i))                 /* one lane in all four: i = 0x00, 0x55, 0xaa, 0xff */
    const __m128 ax = _mm_mul_ps(t0, LANE(ab, 0x00)), ay = _mm_mul_ps(t1, LANE(ab, 0x55)), az = _mm_mul_ps(t2, LANE(ab, 0xaa));
    const __m128 bx = _mm_mul_ps(t0, LANE(ab, 0xff)), by = _mm_mul_ps(t1, LANE(b2, 0x00)), bz = _mm_mul_ps(t2, LANE(b2, 0x55));
#undef LANE
    const __m128 axy = _mm_add_ps(ax, ay), bxy = _mm_add_ps(bx, by), b3 = _mm_add_ps(bxy, bz), a3 = _mm_add_ps(az, axy);
    const __m128 ae = _mm_add_ps(a3, e), be = _mm_add_ps(e, b3), pa = _mm_add_ps(t3, ae), pb = _mm_add_ps(t3, be);
    __m128i bad = _mm_or_si128(_mm_or_si128(_mm_or_si128(cls_bad(t0), cls_bad(t1)), _mm_or_si128(cls_bad(t2), cls_bad(t3))),
                               _mm_or_si128(_mm_or_si128(cls_bad(e), cls_bad(ab)), _mm_or_si128(cls_bad(b2), cls_bad(r))));
    bad = _mm_or_si128(bad, _mm_or_si128(_mm_or_si128(cls_bad(ax), cls_bad(ay)), _mm_or_si128(cls_bad(az), cls_bad(bx))));
    bad = _mm_or_si128(bad, _mm_or_si128(_mm_or_si128(cls_bad(by), cls_bad(bz)), _mm_or_si128(cls_bad(axy), cls_bad(bxy))));
    bad = _mm_or_si128(bad, _mm_or_si128(_mm_or_si128(cls_bad(b3), cls_bad(a3)), _mm_or_si128(cls_bad(ae), cls_bad(be))));
    bad = _mm_or_si128(bad, _mm_or_si128(cls_bad(pa), cls_bad(pb)));
    if (_mm_movemask_epi8(bad)) return -S_CLASS;
    const __m128 lo = _mm_or_ps(_mm_min_ps(pa, pb), _mm_min_ps(pb, pa)), hi = _mm_and_ps(_mm_max_ps(pa, pb), _mm_max_ps(pb, pa));
    const __m128 top = _mm_add_ps(hi, r), bottom = _mm_sub_ps(lo, r);
    t->x0 = x0, t->x8 = x0 + 0x30, t->out = out;
    _mm_storeu_ps((float *)t->m, bottom), _mm_storeu_ps((float *)(t->m + 16), top);
    setv(t->v[0], _mm_castps_si128(top)), setv(t->v[1], _mm_castps_si128(bottom)), setv(t->v[2], _mm_castps_si128(r));
    setv(t->v[3], _mm_castps_si128(lo)), setv(t->v[4], _mm_castps_si128(bz)), setv(t->v[5], _mm_castps_si128(t3));
    setv(t->v[6], _mm_castps_si128(az)), setv(t->v[7], _mm_loadl_epi64((const __m128i *)(tp + 0x48)));
    return 1;
}

static void capbox_apply(Ctx *c, const SolverCapbox *t) {
    memcpy(GP(t->out), t->m, 32);
    A64_MARK(t->out, 32);
    c->x[0] = t->x0, c->x[8] = t->x8;
    for (int i = 0; i < 8; i++) memcpy(c->vreg[i], t->v[i], 16);
}
#endif   /* SOLVER_HOST */

/* ---- the splices' entries --------------------------------------------------------------------------------------------
   walk, at f_81a012e0's label L_81a013a0: 1 = the body is done, go to L_81a015b0; 0 = run the lifted body.
   walk's exit, at L_81a015b0: check mode's comparison.
   tri, quat, within, first in their function: 1 = done, return; 0 = run the lifted function (corner and capbox: the
   same, but nx2/oot_patches.py does not put their hooks in). */
int hos_solver_81a012e0(Ctx *c) {
#if SOLVER_HOST
    const int mode = solver_mode();
    if (!mode) return 0;
    if (mode == SOLVER_CHECK) {
        const int r = walk_answer(c, &walk_kept.w);
        walk_kept.has = r > 0;
        solver_count(K_WALK, r > 0 ? S_NATIVE : -r);
        return 0;
    }
    SolverWalk w;
    const int r = walk_answer(c, &w);
    if (r <= 0) return solver_count(K_WALK, -r), 0;
    walk_apply(c, &w);
    solver_count(K_WALK, S_NATIVE);
    return 1;
#else
    (void)c;
    hos_solver_live = 0;
    return 0;
#endif
}

void hos_solver_81a012e0_exit(Ctx *c) {
#if SOLVER_HOST
    if (__atomic_load_n(&solver_mode_now, __ATOMIC_RELAXED) != SOLVER_CHECK || !walk_kept.has) return;
    walk_kept.has = 0;
    walk_compare(c, &walk_kept.w);
#else
    (void)c;
#endif
}

#if SOLVER_HOST
static _Thread_local int solver_inside;   /* (check mode: the lifted routine called from its own hook must not answer again) */
#endif

int hos_solver_80171a90(Ctx *c, A64Fn lifted) {
#if SOLVER_HOST
    const int mode = solver_mode();
    if (!mode || solver_inside) return 0;
    SolverTri t;
    const int r = tri_answer(c, &t);
    solver_count(K_TRI, r > 0 ? S_NATIVE : -r);
    if (mode == SOLVER_CHECK) {
        solver_inside = 1;
        lifted(c);
        solver_inside = 0;
        if (r > 0) tri_compare(c, &t);
        return 1;
    }
    if (r <= 0) return 0;
    tri_apply(c, &t);
    return 1;
#else
    (void)c, (void)lifted;
    hos_solver_live = 0;
    return 0;
#endif
}

int hos_solver_80168130(Ctx *c, A64Fn lifted) {
#if SOLVER_HOST
    const int mode = solver_mode();
    if (!mode || solver_inside) return 0;
    SolverQuat t;
    const int r = quat_answer(c, &t);
    solver_count(K_QUAT, r > 0 ? S_NATIVE : -r);
    if (mode == SOLVER_CHECK) {
        solver_inside = 1;
        lifted(c);
        solver_inside = 0;
        if (r > 0) {
            char what[32] = "";
            for (int i = 0; i < 13 && !what[0]; i++)
                if (memcmp(c->vreg[quat_vreg[i]], t.v[i], 16)) snprintf(what, sizeof what, "v%d", quat_vreg[i]);
            if (!what[0] && memcmp(GP(t.out), t.m, 48)) snprintf(what, sizeof what, "the matrix");
            solver_local[K_QUAT][S_CHECKED]++;
            if (what[0]) solver_mismatch(K_QUAT, what);
        }
        return 1;
    }
    if (r <= 0) return 0;
    memcpy(GP(t.out), t.m, 48);
    A64_MARK(t.out, 48);
    for (int i = 0; i < 13; i++) memcpy(c->vreg[quat_vreg[i]], t.v[i], 16);
    return 1;
#else
    (void)c, (void)lifted;
    hos_solver_live = 0;
    return 0;
#endif
}

int hos_solver_803be11c(Ctx *c, A64Fn lifted) {
#if SOLVER_HOST
    const int mode = solver_mode();
    if (!mode || solver_inside) return 0;
    SolverWithin t;
    const int r = within_answer(c, &t);
    solver_count(K_WITHIN, r > 0 ? S_NATIVE : -r);
    if (mode == SOLVER_CHECK) {
        solver_inside = 1;
        lifted(c);
        solver_inside = 0;
        if (r > 0) {
            char what[32] = "";
            if (c->x[0] != t.x0 || c->x[8] != t.x8) snprintf(what, sizeof what, "an x register");
            for (int i = 0; i < 4 && !what[0]; i++)
                if (memcmp(c->vreg[i], t.v[i], 16)) snprintf(what, sizeof what, "v%d", i);
            solver_local[K_WITHIN][S_CHECKED]++;
            if (what[0]) solver_mismatch(K_WITHIN, what);
        }
        return 1;
    }
    if (r <= 0) return 0;
    within_apply(c, &t);
    return 1;
#else
    (void)c, (void)lifted;
    hos_solver_live = 0;
    return 0;
#endif
}

int hos_solver_81a043b0(Ctx *c, A64Fn lifted) {
#if SOLVER_HOST
    const int mode = solver_mode();
    if (!mode || solver_inside) return 0;
    SolverCorner t;
    const int r = corner_answer(c, &t);
    solver_count(K_CORNER, r > 0 ? S_NATIVE : -r);
    if (mode == SOLVER_CHECK) {
        solver_inside = 1;
        lifted(c);
        solver_inside = 0;
        if (r > 0) {
            char what[32] = "";
            if (c->x[0] != t.x0 || c->x[8] != t.x8 || c->x[9] != t.x9 || c->x[10] != t.x10 || c->x[11] != 12)
                snprintf(what, sizeof what, "an x register");
            for (int i = 0; i < 6 && !what[0]; i++)
                if (memcmp(c->vreg[i], t.v[i], 16)) snprintf(what, sizeof what, "v%d", i);
            if (!what[0] && memcmp(GP(t.out), t.m, 16)) snprintf(what, sizeof what, "the vertex");
            solver_local[K_CORNER][S_CHECKED]++;
            if (what[0]) solver_mismatch(K_CORNER, what);
        }
        return 1;
    }
    if (r <= 0) return 0;
    corner_apply(c, &t);
    return 1;
#else
    (void)c, (void)lifted;
    hos_solver_live = 0;
    return 0;
#endif
}

int hos_solver_8174bb00(Ctx *c, A64Fn lifted) {
#if SOLVER_HOST
    const int mode = solver_mode();
    if (!mode || solver_inside) return 0;
    SolverCapbox t;
    const int r = capbox_answer(c, &t);
    solver_count(K_CAPBOX, r > 0 ? S_NATIVE : -r);
    if (mode == SOLVER_CHECK) {
        solver_inside = 1;
        lifted(c);
        solver_inside = 0;
        if (r > 0) {
            char what[32] = "";
            if (c->x[0] != t.x0 || c->x[8] != t.x8) snprintf(what, sizeof what, "an x register");
            for (int i = 0; i < 8 && !what[0]; i++)
                if (memcmp(c->vreg[i], t.v[i], 16)) snprintf(what, sizeof what, "v%d", i);
            if (!what[0] && memcmp(GP(t.out), t.m, 32)) snprintf(what, sizeof what, "the box");
            solver_local[K_CAPBOX][S_CHECKED]++;
            if (what[0]) solver_mismatch(K_CAPBOX, what);
        }
        return 1;
    }
    if (r <= 0) return 0;
    capbox_apply(c, &t);
    return 1;
#else
    (void)c, (void)lifted;
    hos_solver_live = 0;
    return 0;
#endif
}
