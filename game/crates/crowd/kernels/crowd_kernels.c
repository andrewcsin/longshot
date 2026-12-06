/* Host kernels for three Havok AI collision avoidance routines, written from docs/dev/reference/native-crowd/SPEC.md and INTERFACE.md. */
#pragma STDC FENV_ACCESS ON
#include <stdint.h>
#include <string.h>
#include <emmintrin.h>
#include "crowd_kernels.h"

typedef __m128 V;
typedef __m128i I;

#define CI(v) _mm_castps_si128(v)
#define CF(v) _mm_castsi128_ps(v)
#define ZV _mm_setzero_ps()
#define K32(c) _mm_set1_epi32((int)(c))
#define SH(v, a, b, c, d) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(d, c, b, a))
#define KEEP(v) __asm__ volatile("" : : "x"(v))

static inline unsigned get_csr(void) { unsigned m; __asm__ volatile("stmxcsr %0" : "=m"(m) : : "memory"); return m; }
static inline void set_csr(unsigned m) { __asm__ volatile("ldmxcsr %0" : : "m"(m) : "memory"); }

/* signalling ordered compares (LT_OS / LE_OS) and the quiet equality, in asm so the predicate stays */
#ifdef __AVX__
static inline V CLT(V a, V b) { V r; __asm__("vcmpltps %2, %1, %0" : "=x"(r) : "x"(a), "x"(b)); return r; }
static inline V CLE(V a, V b) { V r; __asm__("vcmpleps %2, %1, %0" : "=x"(r) : "x"(a), "x"(b)); return r; }
static inline V CEQ(V a, V b) { V r; __asm__("vcmpeqps %2, %1, %0" : "=x"(r) : "x"(a), "x"(b)); return r; }
#else
static inline V CLT(V a, V b) { __asm__("cmpltps %1, %0" : "+x"(a) : "x"(b)); return a; }
static inline V CLE(V a, V b) { __asm__("cmpleps %1, %0" : "+x"(a) : "x"(b)); return a; }
static inline V CEQ(V a, V b) { __asm__("cmpeqps %1, %0" : "+x"(a) : "x"(b)); return a; }
#endif

#ifdef __SSE4_1__
#include <smmintrin.h>
static inline V SEL(V m, V a, V b) { return _mm_blendv_ps(b, a, m); }  /* masks are all ones or all zeros */
#else
static inline V SEL(V m, V a, V b) { return _mm_or_ps(_mm_and_ps(m, a), _mm_andnot_ps(m, b)); }
#endif
static inline V LO(V v) { return CF(_mm_move_epi64(CI(v))); }
static inline V P4(V p) { return _mm_movelh_ps(p, p); }
static inline V NEG(V v) { return _mm_xor_ps(v, CF(K32(0x80000000u))); }
static inline V ABS(V v) { return _mm_and_ps(v, CF(K32(0x7fffffff))); }
static inline V EXP0(V v) { return CF(_mm_cmpeq_epi32(_mm_and_si128(CI(v), K32(0x7f800000)), _mm_setzero_si128())); }
static inline int ZS(V v) { return (_mm_cvtsi128_si32(CI(v)) & 0x7f800000) == 0; }
static inline int L0(V m) { return _mm_cvtsi128_si32(CI(m)) != 0; }
static inline uint32_t B0(V v) { return (uint32_t)_mm_cvtsi128_si32(CI(v)); }
static inline V LDP(const void *p) { return CF(_mm_loadl_epi64((const I *)p)); }  /* pair [a, b, 0, 0] */
static inline V LD(const void *p) { return _mm_loadu_ps((const float *)p); }

/* the per-call checks: tiny products / quotients (capsule, neighbour) or +-2^-126 ones (choose), armmax NaN */
typedef struct { I a0; V st; int bad; } Ck;  /* tiny-product minimum, stored-NaN mask, armmax NaN seen */

#define TINY_K 0x7fffffff
/* min over the high 16 bits of (|r| + 0x7fffffff): zero stays at the top, a nonzero |r| maps to -32768 + hi(|r| - 1) */
static inline void tiny(Ck *c, V r) {
    c->a0 = _mm_min_epi16(c->a0, _mm_add_epi32(_mm_and_si128(CI(r), K32(0x7fffffff)), K32(TINY_K)));
}
static inline int tiny_hit(const Ck *c) {
    I m = _mm_cmplt_epi16(c->a0, _mm_set1_epi16((short)(-32768 + 0x0d80)));
    return (_mm_movemask_epi8(m) & 0xcccc) != 0;
}

static inline V MUL(Ck *c, V a, V b) { V r = _mm_mul_ps(a, b); tiny(c, r); return r; }
static inline V DIV(Ck *c, V a, V b) { V r = _mm_div_ps(a, b); tiny(c, r); return r; }
#define ADD _mm_add_ps
#define SUB _mm_sub_ps
#define SQRT _mm_sqrt_ps

static inline V dot3(Ck *c, V a, V b) {
    V p = MUL(c, a, b);
    V x1 = _mm_shuffle_ps(p, ZV, _MM_SHUFFLE(0, 0, 1, 0));
    V x2 = _mm_shuffle_ps(p, ZV, _MM_SHUFFLE(0, 0, 0, 1));
    V x3 = _mm_shuffle_ps(p, ZV, _MM_SHUFFLE(0, 0, 2, 2));
    return ADD(ADD(x1, x2), x3);
}
static inline V inplane(Ck *c, V v, V n) { return SUB(v, MUL(c, n, P4(dot3(c, n, v)))); }
static inline V cross(Ck *c, V a, V b) {
    V r = SUB(MUL(c, a, SH(b, 1, 2, 0, 1)), MUL(c, SH(a, 1, 2, 0, 1), b));
    return _mm_shuffle_ps(r, _mm_shuffle_ps(r, ZV, _MM_SHUFFLE(0, 0, 0, 0)), _MM_SHUFFLE(2, 0, 2, 1));
}
/* lo(a) / [b0, b1, 1, 1], lanes 2, 3 -> 0 */
static inline V div2(Ck *c, V a, V b) {
    V d = _mm_shuffle_ps(b, _mm_set1_ps(1.0f), _MM_SHUFFLE(1, 0, 1, 0));
    return LO(DIV(c, LO(a), d));
}
/* Arm's maximum on bits; NaN anywhere marks the call bad */
static inline V armmax(Ck *c, V a, V b) {
    I ai = CI(a), bi = CI(b), am = K32(0x7fffffff);
    I n = _mm_or_si128(_mm_cmpgt_epi32(_mm_and_si128(ai, am), K32(0x7f800000)),
                       _mm_cmpgt_epi32(_mm_and_si128(bi, am), K32(0x7f800000)));
    if (_mm_movemask_epi8(n)) c->bad = 1;
    I ka = _mm_xor_si128(ai, _mm_and_si128(_mm_srai_epi32(ai, 31), am));
    I kb = _mm_xor_si128(bi, _mm_and_si128(_mm_srai_epi32(bi, 31), am));
    return SEL(CF(_mm_cmpgt_epi32(kb, ka)), b, a);
}
/* a store: a NaN lane shows in the mask, a subnormal one raises Denormal (both decline) */
static inline void STORE(Ck *c, void *p, V v) { c->st = _mm_or_ps(c->st, _mm_cmpunord_ps(v, v)); _mm_storeu_ps((float *)p, v); }
/* float read under FZ: nonzero and below 2^-100 */
static int tiny_read(const void *p, int n) {
    const uint8_t *b = (const uint8_t *)p;
    int i = 0;
    if (n >= 4) {
        I m = _mm_setzero_si128();
        for (; i + 4 <= n; i += 4) {
            I a = _mm_and_si128(_mm_loadu_si128((const I *)(b + 4 * i)), K32(0x7fffffff));
            m = _mm_or_si128(m, _mm_cmpgt_epi32(_mm_add_epi32(a, K32(0x72800000)), K32(0x72800000)));
        }
        if (_mm_movemask_epi8(m)) return 1;
    }
    for (; i < n; i++) {
        uint32_t a; memcpy(&a, b + 4 * i, 4); a &= 0x7fffffff;
        if (a && a < 0x0d800000u) return 1;
    }
    return 0;
}
/* scalar compare: -1 less, 0 equal, 1 greater, 2 decline (NaN or subnormal) */
static inline int order(uint32_t s, uint32_t t) {
    uint32_t as = s & 0x7fffffff, at = t & 0x7fffffff;
    if (as > 0x7f800000u || at > 0x7f800000u) return 2;
    if ((as && as < 0x00800000u) || (at && at < 0x00800000u)) return 2;
    int32_t ks = (s >> 31) ? -(int32_t)as : (int32_t)as, kt = (t >> 31) ? -(int32_t)at : (int32_t)at;
    return ks < kt ? -1 : ks > kt;
}
static inline void decode(const uint8_t *p, V *fu, V *fw) {
    I r = _mm_unpacklo_epi8(_mm_loadl_epi64((const I *)p), _mm_setzero_si128());
    *fu = _mm_cvtepi32_ps(_mm_unpacklo_epi16(r, _mm_setzero_si128()));
    *fw = _mm_cvtepi32_ps(_mm_unpackhi_epi16(r, _mm_setzero_si128()));
}
static inline uint64_t rd64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* a read range: mapped, and not over the stack bytes the routine writes first */
typedef struct { CrowdRange range; uint64_t slo, shi; int fz; int why; } Rd;
static inline const uint8_t *get(Rd *r, uint64_t a, uint64_t n) {
    const uint8_t *p = (const uint8_t *)r->range(a, n);
    if (!p) { r->why = CROWD_RANGE; return NULL; }
    if (a < r->shi && r->slo < a + n) { r->why = CROWD_ALIAS; return NULL; }
    return p;
}
static inline const uint8_t *getf(Rd *r, uint64_t a, uint64_t n, int nf) {
    const uint8_t *p = get(r, a, n);
    if (p && r->fz && tiny_read(p, nf)) { r->why = CROWD_FLAGS; return NULL; }
    return p;
}
static inline int overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) { return a < b + m && b < a + n; }

#define GET(p, a, n) do { if (!((p) = get(rd, (a), (n)))) return 0; } while (0)
#define GETF(p, a, n, nf) do { if (!((p) = getf(rd, (a), (n), (nf)))) return 0; } while (0)
#define GETS(p, a) do { GET(p, a, 8); if (tiny_read(p, 2)) FAIL(CROWD_FLAGS); } while (0)
#define FAIL(r) do { rd->why = (r); return 0; } while (0)

/* finish: store check over the table, then the flags */
static int finish(int ok, Ck *ck, Rd *rd, CrowdOut *o, unsigned csr, int *why) {
    if (!ok) { *why = rd->why; o->acc_w = o->table_w = o->pen_w = 0; return 0; }
    unsigned f = csr & 0x3f;
    int r = 0;
    if (ck->bad || tiny_hit(ck) || (f & 0x12)) r = CROWD_FLAGS;
    else {
        if (_mm_movemask_ps(ck->st)) r = CROWD_OUT;
    }
    if (r) { *why = r; o->acc_w = o->table_w = o->pen_w = 0; return 0; }
    o->fpsr_or = (f & 1) | ((f >> 1) & 2) | ((f >> 1) & 4) | ((f >> 1) & 16);
    *why = CROWD_OK;
    return 1;
}

/* ---------------------------------------------------------------- capsule */

__attribute__((noinline)) static int capsule_core(const uint64_t *x, uint64_t stack, Rd *rd, CrowdOut *o, Ck *ck) {
    const uint8_t *blk, *e1p, *e2p, *rp, *spw, *posp, *cell, *onesp, *tcell, *tab, *bytes, *offp, *stepp, *kp, *accp;
    GET(blk, x[5], 0x60);
    int t0 = order(rd64(blk + 0x50) & 0xffffffffu, 0);
    if (t0 == 2) FAIL(CROWD_FCMP);
    if (t0 == 0) { o->result = 0; o->nzcv = 6; o->path = 1; return 1; }
    if (rd->fz && tiny_read(blk + 0x10, 18)) FAIL(CROWD_FLAGS);
    GETF(e1p, x[1], 16, 4); GETF(e2p, x[2], 16, 4); GETF(rp, x[3], 8, 2); GET(spw, stack, 8);
    uint64_t acc_at = rd64(spw); o->acc_at = acc_at;
    GETF(posp, x[0], 16, 4); GET(cell, CROWD_CONSTANTS_CELL, 8);
    uint64_t C = rd64(cell);
    GETF(onesp, C + 0x60, 16, 4); GET(tcell, x[6], 8);
    uint64_t tab_at = rd64(tcell), bb = rd64(blk); o->table_at = tab_at;

    V U = LD(blk + 0x10), W = LD(blk + 0x20), cu = LD(blk + 0x30), cw = LD(blk + 0x40), T = LDP(blk + 0x50);
    V E1 = LD(e1p), E2 = LD(e2p), R = LDP(rp), pos = LD(posp), ONES = LD(onesp);

    V seg = SUB(E2, E1);
    V su = dot3(ck, U, seg), sw = dot3(ck, W, seg);
    V len2 = ADD(MUL(ck, su, su), MUL(ck, sw, sw));
    int ol = order(B0(len2), 0);
    if (ol == 2) FAIL(CROWD_FCMP);
    if (ol == 0) FAIL(CROWD_POINT);
    V rel = SUB(pos, E1);
    V ru = dot3(ck, U, rel), rw = dot3(ck, rel, W);
    V inv_len = ZS(len2) ? ZV : div2(ck, ONES, SQRT(LO(len2)));
    V du = MUL(ck, su, inv_len), dw = MUL(ck, sw, inv_len), R2 = MUL(ck, R, R);
    V side = SUB(MUL(ck, rw, du), MUL(ck, ru, dw));
    int outside = !L0(CLT(ABS(side), R));

#define LOOP_READS()                                                                       \
    GETF(tab, tab_at, 512, 128); GET(bytes, bb + 8, 256);                                  \
    if (overlap(tab_at, 512, bb + 8, 256)) FAIL(CROWD_ALIAS);                              \
    GETF(offp, C + 0x40, 16, 4); GETS(stepp, C + 0x1e0);
#define INSIDE_READS()                                                                     \
    GETF(kp, x[4], 8, 2); GETF(accp, acc_at, 16, 4);                                       \
    if (overlap(acc_at, 16, tab_at, 512) || overlap(acc_at, 16, bb + 8, 256)) FAIL(CROWD_ALIAS);

    V zero = ZV;
    if (outside) {
        int os = order(B0(side), 0);
        if (os == 2) FAIL(CROWD_FCMP);
        if (os < 0) { o->result = 0; o->nzcv = 8; o->path = 0; return 1; }
        V inv_t = div2(ck, ONES, T);
        V su4 = P4(su), sw4 = P4(sw);
        int orr = order(B0(R), 0x38d1b717u);
        if (orr == 2) FAIL(CROWD_FCMP);
        LOOP_READS();
        V OFF = LD(offp), STEP4 = P4(LDP(stepp));
        V ru4 = P4(ru), rw4 = P4(rw);
        if (orr >= 0) {
            V eu = P4(ADD(ru, MUL(ck, R, dw))), ew = P4(SUB(rw, MUL(ck, R, du)));
            V R2_4 = P4(R2), it4 = P4(inv_t);
            for (int g = 0; g < 32; g++) {
                V old = LD(tab + 16 * g);
                V c1 = SUB(MUL(ck, su4, cw), MUL(ck, sw4, cu));
                V c2 = SUB(MUL(ck, eu, cw), MUL(ck, ew, cu));
                V al = ADD(MUL(ck, sw4, cw), MUL(ck, su4, cu));
                V at = MUL(ck, c2, _mm_andnot_ps(EXP0(c1), DIV(ck, ONES, c1)));
                V pb = _mm_and_ps(ONES, _mm_and_ps(CEQ(c1, zero), CLT(al, zero)));
                V cl = SEL(CLT(at, ONES), at, ONES);
                V s = armmax(ck, pb, cl);
                V qu = SUB(ru4, MUL(ck, su4, s)), qw = SUB(rw4, MUL(ck, sw4, s));
                V spd2 = ADD(MUL(ck, cw, cw), MUL(ck, cu, cu));
                V b = ADD(MUL(ck, cu, qu), MUL(ck, cw, qw));
                V c = ADD(MUL(ck, qw, qw), SUB(MUL(ck, qu, qu), R2_4));
                V disc = SUB(MUL(ck, b, b), MUL(ck, spd2, c));
                V iv = _mm_andnot_ps(EXP0(spd2), DIV(ck, ONES, spd2));
                V real = CLT(zero, disc);
                V root = SUB(NEG(b), SQRT(_mm_and_ps(real, disc)));
                V t = MUL(ck, it4, MUL(ck, iv, root));
                V sooner = _mm_and_ps(_mm_and_ps(CLT(b, zero), real), CLT(t, old));
                V fu, fw; decode(bytes + 8 * g, &fu, &fw);
                cu = ADD(OFF, _mm_mul_ps(STEP4, fu)); cw = ADD(OFF, _mm_mul_ps(STEP4, fw));
                STORE(ck, o->table + 16 * g, SEL(sooner, t, old));
            }
            o->path = 3;
        } else {
            V reach = P4(MUL(ck, SUB(MUL(ck, ru, sw), MUL(ck, rw, su)), inv_t));
            for (int g = 0; g < 32; g++) {
                V old = LD(tab + 16 * g);
                V c1 = SUB(MUL(ck, su4, cw), MUL(ck, sw4, cu));
                V c2 = SUB(MUL(ck, ru4, cw), MUL(ck, rw4, cu));
                V ic = _mm_andnot_ps(EXP0(c1), DIV(ck, ONES, c1));
                V s = MUL(ck, c2, ic), t = MUL(ck, reach, ic);
                V sooner = _mm_and_ps(_mm_and_ps(CLT(s, ONES), CLT(zero, s)), _mm_and_ps(CLT(zero, t), CLT(t, old)));
                V fu, fw; decode(bytes + 8 * g, &fu, &fw);
                cu = ADD(OFF, _mm_mul_ps(STEP4, fu)); cw = ADD(OFF, _mm_mul_ps(STEP4, fw));
                STORE(ck, o->table + 16 * g, SEL(sooner, t, old));
            }
            o->path = 2;
        }
        KEEP(cu); KEEP(cw);
        o->table_w = 1; o->result = 0; o->nzcv = 6;
        return 1;
    }

    V len = div2(ck, ONES, inv_len);
    V al = ADD(MUL(ck, ru, du), MUL(ck, rw, dw));
    V bs = LO(CLT(al, zero)), pe = LO(CLT(len, al));
    V be = SUB(len, al);
    V bey = LO(SEL(pe, be, _mm_and_ps(bs, al)));
    V dsq = ADD(MUL(ck, side, side), MUL(ck, bey, bey));
    int inside_ends = L0(CLT(dsq, R2));
    if (inside_ends) {
        LOOP_READS();
        INSIDE_READS();
        V OFF = LD(offp), STEP4 = P4(LDP(stepp)), K = LDP(kp), acc = LD(accp);
        V du4 = P4(du), dw4 = P4(dw);
        V push = P4(MUL(ck, SUB(R, side), K));
        V n = SUB(MUL(ck, W, du4), MUL(ck, U, dw4));
        STORE(ck, o->acc, ADD(acc, MUL(ck, n, push)));
        for (int g = 0; g < 32; g++) {
            V old = LD(tab + 16 * g);
            V cl = SUB(MUL(ck, du4, cw), MUL(ck, dw4, cu));
            V fu, fw; decode(bytes + 8 * g, &fu, &fw);
            cu = ADD(OFF, _mm_mul_ps(STEP4, fu)); cw = ADD(OFF, _mm_mul_ps(STEP4, fw));
            STORE(ck, o->table + 16 * g, SEL(CLE(cl, zero), STEP4, old));
        }
        KEEP(cu); KEEP(cw);
        o->acc_w = o->table_w = 1; o->result = 1; o->nzcv = 6; o->path = 4;
        return 1;
    }
    {
        int os = order(B0(side), 0);
        if (os == 2) FAIL(CROWD_FCMP);
        if (os < 0) { o->result = 0; o->nzcv = 8; o->path = 0; return 1; }
    }
    V T4 = P4(T);
    V E = SEL(P4(bs), E1, E2);
    E = _mm_shuffle_ps(E, _mm_shuffle_ps(E, R, _MM_SHUFFLE(0, 0, 2, 2)), _MM_SHUFFLE(2, 0, 1, 0));
    V te = SUB(pos, E);
    V pr = LO(SH(E, 2, 3, 2, 3));
    V pp = MUL(ck, pr, pr);
    V re2 = LO(SH(pp, 1, 1, 1, 1));
    V eu = dot3(ck, U, te), ew = dot3(ck, W, te), dist2 = dot3(ck, te, te);
    V zu = P4(dot3(ck, U, zero)), zw = P4(dot3(ck, W, zero));
    V c = SUB(dist2, re2);
    int oc = order(B0(c), 0);
    if (oc == 2) FAIL(CROWD_FCMP);
    LOOP_READS();
    V vu = SUB(MUL(ck, cu, T4), zu), vw = SUB(MUL(ck, cw, T4), zw);
    V eu4 = P4(eu), ew4 = P4(ew);
    if (oc >= 0) {
        V OFF = LD(offp), STEP4 = P4(LDP(stepp));
        V c4 = P4(c);
        for (int g = 0; g < 32; g++) {
            V old = LD(tab + 16 * g);
            V a = ADD(MUL(ck, vu, vu), MUL(ck, vw, vw));
            V b = ADD(MUL(ck, eu4, vu), MUL(ck, ew4, vw));
            V disc = SUB(MUL(ck, b, b), MUL(ck, c4, a));
            V real = CLT(zero, disc);
            V t = DIV(ck, SUB(NEG(b), SQRT(_mm_and_ps(real, disc))), a);
            V fu, fw; decode(bytes + 8 * g, &fu, &fw);
            cu = ADD(OFF, _mm_mul_ps(STEP4, fu)); cw = ADD(OFF, _mm_mul_ps(STEP4, fw));
            vu = SUB(MUL(ck, T4, cu), zu); vw = SUB(MUL(ck, T4, cw), zw);
            V sooner = _mm_and_ps(_mm_and_ps(CLT(b, zero), real), CLT(t, old));
            STORE(ck, o->table + 16 * g, SEL(sooner, t, old));
        }
        KEEP(vu); KEEP(vw);
        o->table_w = 1; o->result = 0; o->nzcv = 6; o->path = 5;
        return 1;
    }
    INSIDE_READS();
    V OFF = LD(offp), STEP4 = P4(LDP(stepp)), K = LDP(kp), acc = LD(accp);
    V away = ZS(dist2) ? MUL(ck, te, zero) : DIV(ck, te, P4(SQRT(dist2)));
    V push = P4(MUL(ck, SQRT(LO(NEG(c))), K));
    STORE(ck, o->acc, ADD(acc, MUL(ck, away, push)));
    for (int g = 0; g < 32; g++) {
        V old = LD(tab + 16 * g);
        V cl = ADD(MUL(ck, eu4, vu), MUL(ck, ew4, vw));
        V fu, fw; decode(bytes + 8 * g, &fu, &fw);
        cu = ADD(OFF, _mm_mul_ps(STEP4, fu)); cw = ADD(OFF, _mm_mul_ps(STEP4, fw));
        vu = SUB(MUL(ck, T4, cu), zu); vw = SUB(MUL(ck, T4, cw), zw);
        STORE(ck, o->table + 16 * g, SEL(CLE(cl, zero), STEP4, old));
    }
    KEEP(vu); KEEP(vw);
    o->acc_w = o->table_w = 1; o->result = 1; o->nzcv = 6; o->path = 6;
    return 1;
}

static void out_init(CrowdOut *o) {
    o->table_at = o->acc_at = o->pen_at = 0;
    o->table_w = o->acc_w = o->pen_w = 0;
    o->result = 0; o->nzcv = 6; o->fpsr_or = 0; o->path = -1; o->clear_v89 = 0;
}

int crowd_capsule_820e2520(const uint64_t x[7], uint64_t stack, int fz, CrowdRange range, CrowdOut *o, int *why) {
    out_init(o);
    Rd rd = {range, stack - 0x90, stack, fz, 0};
    I top = _mm_set1_epi32(0x7fffffff);
    Ck ck = {top, _mm_setzero_ps(), 0};
    unsigned old = get_csr();
    set_csr(0x1f80);
    int ok = capsule_core(x, stack, &rd, o, &ck);
    unsigned f = get_csr();
    set_csr(old);
    return finish(ok, &ck, &rd, o, f, why);
}

/* ---------------------------------------------------------------- neighbour */

__attribute__((noinline)) static int agent_core(const uint64_t *x, uint64_t stack, Rd *rd, CrowdOut *o, Ck *ck) {
    const uint8_t *wp, *A, *B, *np, *cell = 0, *onesp = 0, *blk, *tcell, *gp, *tab, *bytes, *offp, *stepp;
    GET(wp, x[1] + 0xd8, 4);
    uint32_t wb; memcpy(&wb, wp, 4);
    int ow = order(wb, 0);
    if (ow == 2) FAIL(CROWD_FCMP);
    if (ow == 0) { o->result = 0; o->nzcv = 6; o->path = 1; return 1; }
    if (rd->fz && tiny_read(wp, 1)) FAIL(CROWD_FLAGS);
    GET(A, x[0] + 0x30, 0xb0); GET(B, x[1] + 0x30, 0xb0); GETF(np, x[2], 16, 4);
    if (rd->fz && (tiny_read(A, 12) || tiny_read(B, 12) || tiny_read(A + 0x70, 1) || tiny_read(B + 0x70, 1)))
        FAIL(CROWD_FLAGS);
    int32_t pa, pb; memcpy(&pa, A + 0xac, 4); memcpy(&pb, B + 0xac, 4);
    uint64_t C = 0;
    if (pa < pb) { GET(cell, CROWD_CONSTANTS_CELL, 8); C = rd64(cell); GETF(onesp, C + 0x60, 16, 4); }

    V N = LD(np);
    V va = inplane(ck, LD(A + 0x10), N);
    V drift = SUB(LD(A + 0x20), LD(B + 0x20));
    V vb = inplane(ck, SUB(LD(B + 0x10), drift), N);
    V wt = _mm_load_ss((const float *)wp);
    V wt2 = _mm_unpacklo_ps(wt, wt);  /* [w, w, 0, 0] */
    V share, ishare, ONES;
    if (pa < pb) {
        ONES = LD(onesp);
        ishare = ZV; share = LO(ONES);
    } else {
        V sa = dot3(ck, va, va), sb = dot3(ck, vb, vb);
        int faster = L0(CLT(sb, sa));
        V P11 = _mm_setr_ps(1.0f, 1.0f, 0.0f, 0.0f);
        V ma = SQRT(LO(sa));
        share = MUL(ck, faster ? ma : P11, wt2);
        int os = order(B0(share), 0);
        if (os == 2) FAIL(CROWD_FCMP);
        if (os == 0) { o->result = 0; o->nzcv = 6; o->path = 1; return 1; }
        GET(cell, CROWD_CONSTANTS_CELL, 8); C = rd64(cell); GETF(onesp, C + 0x60, 16, 4);
        ONES = LD(onesp);
        V mb = SQRT(LO(sb));
        V other = MUL(ck, SUB(LO(ONES), wt2), faster ? mb : P11);
        share = div2(ck, ADD(other, share), share);
        ishare = div2(ck, ONES, share);
    }
    GETF(blk, x[3], 0x58, 0);
    if (rd->fz && tiny_read(blk + 0x10, 18)) FAIL(CROWD_FLAGS);
    GET(tcell, x[6], 8);
    uint64_t tab_at = rd64(tcell), bb = rd64(blk); o->table_at = tab_at;
    V T = LDP(blk + 0x50);
    V off = inplane(ck, SUB(LD(A), LD(B)), N);
    V dist2 = dot3(ck, off, off);
    V Rs = _mm_add_ss(_mm_load_ss((const float *)(A + 0x70)), _mm_load_ss((const float *)(B + 0x70)));
    V rv = SUB(va, vb);
    V sq = MUL(ck, Rs, Rs);
    V gap = SUB(dist2, _mm_unpacklo_ps(sq, sq));
    V it = ZS(T) ? ZV : div2(ck, ONES, T);
    V rs2 = dot3(ck, rv, rv);
    V share4 = P4(share);
    V odr = dot3(ck, off, rv);
    V scaled = MUL(ck, va, share4);
    V closing = ZV;
    if (!ZS(odr)) { GETF(gp, x[4], 8, 2); closing = div2(ck, MUL(ck, rs2, LDP(gp)), odr); }
    V rest = SUB(va, scaled);
    V rdir = ZS(rs2) ? MUL(ck, rv, ZV) : DIV(ck, rv, P4(SQRT(LO(rs2))));
    V T4 = P4(T);
    V avoid = SUB(rest, vb);
    V U = LD(blk + 0x10), W = LD(blk + 0x20), cu = LD(blk + 0x30), cw = LD(blk + 0x40);
    int og = order(B0(gap), 0);
    if (og == 2) FAIL(CROWD_FCMP);
    V zero = ZV;
    GETF(tab, tab_at, 512, 128); GET(bytes, bb + 8, 256);
    if (overlap(tab_at, 512, bb + 8, 256)) FAIL(CROWD_ALIAS);

    if (og > 0) {
        const uint8_t *neverp, *penp, *pcell, *pen;
        GETF(offp, C + 0x40, 16, 4); GETS(stepp, C + 0x1e0);
        GETF(neverp, C + 0x250, 16, 4); GETF(penp, C + 0x2a0, 8, 2);
        GET(pcell, x[7], 8);
        uint64_t pen_at = rd64(pcell); o->pen_at = pen_at;
        GETF(pen, pen_at, 512, 128);
        if (overlap(pen_at, 512, tab_at, 512) || overlap(pen_at, 512, bb + 8, 256)) FAIL(CROWD_ALIAS);
        V OFF = LD(offp), STEP4 = P4(LDP(stepp)), NEVER = LD(neverp), PEN = LDP(penp);
        V Rs2 = _mm_unpacklo_ps(Rs, Rs);  /* [Rs, Rs, 0, 0] */
        V k = MUL(ck, ishare, it);
        V aw = dot3(ck, W, avoid), ou = dot3(ck, off, U), au = dot3(ck, U, avoid), owv = dot3(ck, off, W);
        V nis = LO(NEG(ishare));
        V gap4 = P4(gap);
        V reach = MUL(ck, share, T);
        V bu = P4(MUL(ck, k, au)), bw = P4(MUL(ck, k, aw));
        V rc = cross(ck, N, rdir);
        V reach2 = P4(MUL(ck, reach, reach));
        V lu = P4(MUL(ck, reach, ou)), lw = P4(MUL(ck, reach, owv));
        V extent = ABS(dot3(ck, off, rc));
        V ratio = div2(ck, closing, LO(armmax(ck, LO(extent), Rs2)));
        V sd = cross(ck, off, N);
        V pv = MUL(ck, ratio, Rs2);
        V hd = dot3(ck, sd, rv);
        V nonneg = LO(CLE(zero, LO(pv)));
        V pv4 = P4(pv);
        sd = _mm_xor_ps(sd, _mm_and_ps(P4(LO(CLT(hd, zero))), CF(K32(0x80000000u))));
        V as = dot3(ck, avoid, sd);
        V st = MUL(ck, T4, sd);
        V asn = MUL(ck, as, nis);
        V limit = P4(LO(SEL(nonneg, PEN, asn)));
        V swv = P4(dot3(ck, W, st)), suv = P4(dot3(ck, U, st));
        V negz = CF(K32(0x80000000u));
        for (int g = 0; g < 32; g++) {
            V old = LD(tab + 16 * g), oldp = LD(pen + 16 * g);
            V qu = ADD(bu, cu), qw = ADD(bw, cw);
            V tw = ADD(MUL(ck, suv, cu), MUL(ck, swv, cw));
            V a = MUL(ck, reach2, ADD(MUL(ck, qu, qu), MUL(ck, qw, qw)));
            V b = ADD(MUL(ck, lu, qu), MUL(ck, lw, qw));
            STORE(ck, o->pen + 16 * g, ADD(SEL(CLT(tw, limit), pv4, negz), oldp));
            V disc = SUB(MUL(ck, b, b), MUL(ck, gap4, a));
            V real = CLE(zero, disc);
            V ia = DIV(ck, ONES, a);
            V root = SUB(NEG(b), SQRT(_mm_and_ps(real, disc)));
            V t = MUL(ck, root, SEL(EXP0(a), NEVER, ia));
            V sooner = _mm_and_ps(_mm_and_ps(CLT(zero, root), real), CLT(t, old));
            V fu, fw; decode(bytes + 8 * g, &fu, &fw);
            cu = ADD(OFF, _mm_mul_ps(STEP4, fu)); cw = ADD(OFF, _mm_mul_ps(STEP4, fw));
            STORE(ck, o->table + 16 * g, SEL(sooner, t, old));
        }
        KEEP(cu); KEEP(cw);
        o->pen_w = o->table_w = 1; o->result = 0; o->nzcv = 6; o->path = 7; o->clear_v89 = 1;
        return 1;
    }

    const uint8_t *kp, *spw, *accp;
    GETF(kp, x[5], 8, 2); GET(spw, stack, 8);
    uint64_t acc_at = rd64(spw); o->acc_at = acc_at;
    GETF(offp, CROWD_CONST_OFFSET_ROW, 16, 4); GETS(stepp, CROWD_CONST_STEP_ROW);
    GETF(accp, acc_at, 16, 4);
    if (overlap(acc_at, 16, tab_at, 512) || overlap(acc_at, 16, bb + 8, 256)) FAIL(CROWD_ALIAS);
    V OFF = LD(offp), STEP4 = P4(LDP(stepp)), K = LDP(kp), acc = LD(accp);
    V U0 = SH(U, 0, 0, 0, 0), U1 = SH(U, 1, 1, 1, 1), U2 = SH(U, 2, 2, 2, 2);
    V W0 = SH(W, 0, 0, 0, 0), W1 = SH(W, 1, 1, 1, 1), W2 = SH(W, 2, 2, 2, 2);
    V tu = MUL(ck, cu, T4), tw = MUL(ck, cw, T4);
    V wx = ADD(MUL(ck, tu, U0), MUL(ck, tw, W0));
    V wy = ADD(MUL(ck, tu, U1), MUL(ck, tw, W1));
    V wz = ADD(MUL(ck, tu, U2), MUL(ck, tw, W2));
    V away = ZS(dist2) ? MUL(ck, off, zero) : DIV(ck, off, P4(SQRT(LO(dist2))));
    V depth = SQRT(LO(NEG(gap)));
    V push = P4(MUL(ck, div2(ck, depth, share), K));
    STORE(ck, o->acc, ADD(acc, MUL(ck, away, push)));
    V A0 = SH(avoid, 0, 0, 0, 0), A1 = SH(avoid, 1, 1, 1, 1), A2 = SH(avoid, 2, 2, 2, 2);
    V Y0 = SH(away, 0, 0, 0, 0), Y1 = SH(away, 1, 1, 1, 1), Y2 = SH(away, 2, 2, 2, 2);
    for (int g = 0; g < 32; g++) {
        V old = LD(tab + 16 * g);
        V al = ADD(ADD(MUL(ck, ADD(A0, MUL(ck, share4, wx)), Y0), MUL(ck, ADD(A1, MUL(ck, share4, wy)), Y1)),
                   MUL(ck, ADD(A2, MUL(ck, share4, wz)), Y2));
        V fu, fw; decode(bytes + 8 * g, &fu, &fw);
        tu = MUL(ck, T4, ADD(OFF, _mm_mul_ps(STEP4, fu)));
        tw = MUL(ck, T4, ADD(OFF, _mm_mul_ps(STEP4, fw)));
        wx = ADD(MUL(ck, tu, U0), MUL(ck, tw, W0));
        wy = ADD(MUL(ck, tu, U1), MUL(ck, tw, W1));
        wz = ADD(MUL(ck, tu, U2), MUL(ck, tw, W2));
        STORE(ck, o->table + 16 * g, SEL(CLE(al, zero), STEP4, old));
    }
    KEEP(wx); KEEP(wy); KEEP(wz);
    o->acc_w = o->table_w = 1; o->result = 1; o->nzcv = 6; o->path = 8; o->clear_v89 = 1;
    return 1;
}

int crowd_agent_820e1d60(const uint64_t x[8], uint64_t stack, int fz, CrowdRange range, CrowdOut *o, int *why) {
    out_init(o);
    Rd rd = {range, stack - 0x10, stack, fz, 0};
    I top = _mm_set1_epi32(0x7fffffff);
    Ck ck = {top, _mm_setzero_ps(), 0};
    unsigned old = get_csr();
    set_csr(0x1f80);
    int ok = agent_core(x, stack, &rd, o, &ck);
    unsigned f = get_csr();
    set_csr(old);
    return finish(ok, &ck, &rd, o, f, why);
}

/* ---------------------------------------------------------------- choose loop */

typedef struct { I e0, e1, e2, e3; } Ck2;
static inline void m126(Ck2 *c, V r) {
    I t = _mm_or_si128(c->e3, _mm_cmpeq_epi32(_mm_and_si128(CI(r), K32(0x7fffffff)), K32(0x00800000)));
    c->e3 = c->e2; c->e2 = c->e1; c->e1 = c->e0; c->e0 = t;
}
static inline V M2(Ck2 *c, V a, V b) { V r = _mm_mul_ps(a, b); m126(c, r); return r; }
static inline V D2(Ck2 *c, V a, V b) { V r = _mm_div_ps(a, b); m126(c, r); return r; }
static inline V dnan(V v) {  /* 0xffc00000 -> 0x7fc00000 */
    I e = _mm_cmpeq_epi32(CI(v), K32(0xffc00000u));
    return _mm_xor_ps(v, _mm_and_ps(CF(e), CF(K32(0x80000000u))));
}
#define VS(k) CF(_mm_loadu_si128((const I *)v[k]))

__attribute__((noinline)) static void choose_core(const uint64_t v[32][2], const uint8_t *bytes, const uint8_t *times,
                                                  const uint8_t *penp, V DU, V DW, V SC, CrowdLoop *o, Ck2 *ck) {
    V THR = VS(4), AXU = VS(5), AXW = VS(6), WFAR = VS(7), REACH = VS(16), BIAS = VS(17), SHAPE = VS(18), KW = VS(19);
    V STEP = VS(20), SIDU = VS(22), WNEAR = VS(23), GAIN = VS(24), SIDW = VS(25), KU = VS(26), LMASK = VS(27);
    V OFF = VS(29);
    I index = _mm_loadu_si128((const I *)v[8]), istep = _mm_loadu_si128((const I *)v[30]);
    I bidx = _mm_loadu_si128((const I *)v[28]);
    V best = VS(21), cw = VS(10), cu = VS(11);
    V better = ZV, scaled_u = ZV, score = ZV, urg = ZV, pen = ZV;
    I raw = _mm_setzero_si128();
    for (int g = 0; g < 32; g++) {
        pen = LD(penp + 16 * g);
        raw = _mm_loadl_epi64((const I *)(bytes + 8 * g));
        V tm = LD(times + 16 * g);
        /* armmax(TIMES, STEP); no NaN here (checked) */
        I ka = CI(tm), kb = CI(STEP), am = K32(0x7fffffff);
        ka = _mm_xor_si128(ka, _mm_and_si128(_mm_srai_epi32(ka, 31), am));
        kb = _mm_xor_si128(kb, _mm_and_si128(_mm_srai_epi32(kb, 31), am));
        V time = SEL(CF(_mm_cmpgt_epi32(kb, ka)), STEP, tm);
        V ak = M2(ck, ADD(M2(ck, KW, cw), M2(ck, KU, cu)), GAIN);
        V ad = SUB(M2(ck, GAIN, ADD(M2(ck, cu, DU), M2(ck, cw, DW))), BIAS);
        V second = CLT(ak, ad);
        V approach = _mm_and_ps(dnan(SEL(second, ad, ak)), LMASK);
        V spread = M2(ck, SC, M2(ck, SHAPE, ADD(M2(ck, cu, cu), M2(ck, M2(ck, cw, cw), SEL(second, WFAR, WNEAR)))));
        V lateral = M2(ck, SC, ADD(M2(ck, AXW, cw), ADD(M2(ck, AXU, cu), SUB(approach, spread))));
        V side = ADD(M2(ck, SIDW, cw), M2(ck, SIDU, cu));
        V facing = M2(ck, time, M2(ck, side, SC));
        urg = _mm_andnot_ps(CLT(facing, THR), D2(ck, REACH, time));
        score = SUB(ADD(pen, lateral), urg);
        I r16 = _mm_unpacklo_epi8(raw, _mm_setzero_si128());
        V fu = _mm_cvtepi32_ps(_mm_unpacklo_epi16(r16, _mm_setzero_si128()));
        V fw = _mm_cvtepi32_ps(_mm_unpackhi_epi16(r16, _mm_setzero_si128()));
        cw = ADD(OFF, _mm_mul_ps(STEP, fw));
        scaled_u = _mm_mul_ps(STEP, fu);
        cu = ADD(OFF, scaled_u);
        better = CLT(best, score);
        I bm = CI(better);
        bidx = _mm_or_si128(_mm_and_si128(bm, index), _mm_andnot_si128(bm, bidx));
        best = SEL(better, score, best);
        index = _mm_add_epi32(index, istep);
    }
    memcpy(o->v, v, sizeof o->v);
#define PUT(k, val) _mm_storeu_si128((I *)o->v[k], CI(val))
    PUT(0, better); PUT(1, dnan(scaled_u)); PUT(2, dnan(score)); PUT(3, dnan(urg));
    _mm_storeu_si128((I *)o->v[8], index);
    _mm_storeu_si128((I *)o->v[9], raw);
    PUT(10, dnan(cw)); PUT(11, dnan(cu)); PUT(12, pen); PUT(13, SC); PUT(14, DU); PUT(21, best);
    _mm_storeu_si128((I *)o->v[28], bidx);
}

/* any NaN (under FZ also any nonzero subnormal) among n floats, n a multiple of 2 */
static int has_nan(const void *p, int n, int fz) {
    const uint8_t *b = (const uint8_t *)p;
    I m = _mm_setzero_si128(), nanl = K32(0x7f800000), sub = K32(fz ? 0x7f800000u : 0x80000000u);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        I a = _mm_and_si128(_mm_loadu_si128((const I *)(b + 4 * i)), K32(0x7fffffff));
        m = _mm_or_si128(m, _mm_cmpgt_epi32(a, nanl));
        m = _mm_or_si128(m, _mm_cmpgt_epi32(_mm_add_epi32(a, sub), K32(0x7f800000)));
    }
    if (i < n) {
        I a = _mm_and_si128(_mm_loadl_epi64((const I *)(b + 4 * i)), K32(0x7fffffff));
        m = _mm_or_si128(m, _mm_cmpgt_epi32(a, nanl));
        m = _mm_or_si128(m, _mm_cmpgt_epi32(_mm_add_epi32(a, sub), K32(0x7f800000)));
    }
    return _mm_movemask_epi8(m) != 0;
}

int crowd_choose_820e3140(const uint64_t x[32], const uint64_t v[32][2], int fz, CrowdRange range, CrowdLoop *o,
                          int *why) {
    if (x[26] != 0) { *why = CROWD_STATE; return 0; }
    uint64_t F = x[29];
    const uint8_t *pb = range(F - 0xb0, 8), *pdu = range(F - 0x38, 8), *pdw = range(F - 0xb8, 8),
                  *psc = range(F - 0x60, 8), *pmon = range(x[27], 8);
    if (!pb || !pdu || !pdw || !psc || !pmon) { *why = CROWD_RANGE; return 0; }
    uint64_t bb = rd64(pb);
    const uint8_t *bytes = range(bb + 8, 256), *times = range(x[24], 512), *pen = range(x[25], 512);
    if (!bytes || !times || !pen) { *why = CROWD_RANGE; return 0; }
    uint64_t mon = rd64(pmon);
    if (!mon) { *why = CROWD_MONITOR; return 0; }
    const uint8_t *ps = range(mon + 0x3e8, 8);
    if (!ps) { *why = CROWD_RANGE; return 0; }
    uint64_t stream = rd64(ps);
    if (stream) {
        const uint8_t *pq = range(stream + 0x30, 8);
        if (!pq) { *why = CROWD_RANGE; return 0; }
        const uint8_t *pq8 = range(rd64(pq) + 8, 1);
        if (!pq8) { *why = CROWD_RANGE; return 0; }
        if (*pq8) { *why = CROWD_MONITOR; return 0; }
    }
    if (v[31][0] | v[31][1]) { *why = CROWD_STATE; return 0; }
    static const unsigned char slots[] = {4, 5, 6, 7, 10, 11, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 29};
    for (unsigned i = 0; i < sizeof slots; i++)
        if (has_nan(v[slots[i]], 4, fz)) { *why = CROWD_FLAGS; return 0; }
    if (has_nan(pdu, 2, fz) || has_nan(pdw, 2, fz) || has_nan(psc, 2, fz) || has_nan(times, 128, fz) ||
        has_nan(pen, 128, fz)) { *why = CROWD_FLAGS; return 0; }

    {   /* STEP * byte (1..255) is never +-2^-126 when every nonzero |STEP| is at least 2^-125 */
        I a = _mm_and_si128(_mm_loadu_si128((const I *)v[20]), K32(0x7fffffff));
        if (_mm_movemask_epi8(_mm_cmpgt_epi32(_mm_add_epi32(a, K32(0x7f000000)), K32(0x7f000000)))) {
            *why = CROWD_FLAGS; return 0;
        }
    }
    V DU = P4(LDP(pdu)), DW = P4(LDP(pdw)), SC = P4(LDP(psc));
    Ck2 ck = {_mm_setzero_si128(), _mm_setzero_si128(), _mm_setzero_si128(), _mm_setzero_si128()};
    unsigned old = get_csr();
    set_csr(fz ? 0x9f80 : 0x1f80);
    choose_core(v, bytes, times, pen, DU, DW, SC, o, &ck);
    unsigned f = get_csr();
    set_csr(old);
    if (_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(ck.e0, ck.e1), _mm_or_si128(ck.e2, ck.e3)))) { *why = CROWD_FLAGS; return 0; }
    f &= 0x3f;
    o->fpsr_or = (f & 1) | ((f >> 1) & 2) | ((f >> 1) & 4) | ((f >> 1) & 8) | ((f >> 1) & 16);
    o->monitor = mon; o->scratch = stream ? 0 : bb + 248; o->stream = stream;
    o->times_end = x[24] + 512; o->pen_end = x[25] + 512; o->groups = 32;
    *why = CROWD_OK;
    return 1;
}
