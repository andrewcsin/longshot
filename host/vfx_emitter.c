/* (longshot) HOS_NATIVE_VFX: f_8125f0e0, an emitter's per-frame update, on host code (wired in host/oot_vfx.c).

   The routine (main+0x125f0e0, the emitter calc under the particle update job f_81270540 -> f_812707c0) takes x0 = the
   emitter, x1 = the caller's context {system, emitter set, ...}, s0 = the frame's time step. In the game's order it:
   takes a tick (f_85106370) and calls a profiler hook pair (f_812ac880 / f_812adea0); adds the step to the emitter's
   time(s) at +0xe4 / +0xdc; copies the emitter set's matrix (64 bytes) to +0xac0; asks each module of the second list
   three things through its table (slots 0x3c0, 0x3d8, 0x3e0: a mask or'ed into +0x28, +0xa0, +0xa8); runs the
   particle list's bookkeeping (f_812f5340, f_812f0100); when particles were removed, calls each removed one's
   callbacks (f_812eecb0 fills a walker; the slot 0x370 / 0x390 calls of the modules flagged for it, f_805e8ba0); then
   the module calls of the frame through the tables (slots 0x330, 0x358, 0x338 with an early way out when +0x25 says
   so, 0x360 + 0x4d8, 0x340, 0x368 + 0x4e0, each with the step in s0 and a struct on the stack); f_8125ff80 or the
   ring walk over the particles' times (+0x970, from +0xcc to +0xc8) that rebuilds the live list at +0x2c8; then
   either f_81260460 and the matrix block (kernel 3) or the emitter's own time and its end test (f_8126a170, the
   slot 0x350 / 0x378 calls) and the matrix block's twin; the tick's difference to [x1+0x38] (f_851063b0); the
   profiler hook pair's end (f_812ac890 / f_812adf00).

   Here: the same steps in the same order, every call as lifted code (A64_ICALL, the lift's own per-site cache, with
   the game's x0 / x1 / x2 / x3, s0, x29, x30 and SP, and the game's struct contents in its stack frame), the frame
   laid out as the game's (the saved registers; x30 unsigned, as the lift stores it), the scalar float steps through the
   lift's own helpers (a64_fpx_hot_add32_add32 / sub32, recomp_fixed_to_fp: the game's bits, FPSR included) and the
   compares as the lift's exact block does them (FZ, the IDC and IOC bits). The matrix block: kernel 3
   (vfx_emitter_rows_8125f840) when the fast-float gate is open and it takes the call, else the lift's own statements
   of that block (a function nx2/oot_patches.py cuts out of the lift at build time and hands to the hook). Declined
   (nothing written) only when the emitter or the frame is not in a host range. The registers it leaves are the
   epilogue's (x19-x30, SP, d8 / d9 from the frame); x0 and the scratch registers are the last callee's, as in the
   game. */
#include <stdint.h>
#include <string.h>
#if defined(VFX_EMITTER_TEST)   /* (tests/test_vfx_emitter.py: its own Ctx, memory, calls and float steps) */
#include "vfx_emitter_test.h"
#elif defined(VFX_EMITTER_STANDALONE)   /* (the offline harness: its own memory and calls) */
#include "a64.h"
void *vfx_guest_range(uint64_t a, uint64_t n);
#define VFX_RANGE_FN vfx_guest_range
#define VFX_MARK(p, n) ((void)0)
#else
#include "hos.h"
#define VFX_RANGE_FN hos_guest_range
#define VFX_MARK HOS_WRITTEN
#endif
#include "vfx_kernels.h"
#include "vfx_emitter.h"

static void *ve_range(uint64_t a, uint64_t n) { return VFX_RANGE_FN(a, n); }

/* the emitter's fields (in a host range for the whole call: checked at entry) */
static inline uint32_t e32(const uint8_t *E, uint32_t o) { uint32_t v; memcpy(&v, E + o, 4); return v; }
static inline uint64_t e64(const uint8_t *E, uint32_t o) { uint64_t v; memcpy(&v, E + o, 8); return v; }
static inline void w32(uint8_t *E, uint32_t o, uint32_t v) { memcpy(E + o, &v, 4); VFX_MARK(E + o, 4); }
static inline void w64(uint8_t *E, uint32_t o, uint64_t v) { memcpy(E + o, &v, 8); VFX_MARK(E + o, 8); }
/* the frame (the stack: no write marks, as the lift's _sp stores) */
static inline void f32(uint8_t *Fp, uint32_t o, uint32_t v) { memcpy(Fp + o, &v, 4); }
static inline void f64(uint8_t *Fp, uint32_t o, uint64_t v) { memcpy(Fp + o, &v, 8); }
static inline uint64_t g64f(const uint8_t *Fp, uint32_t o) { uint64_t v; memcpy(&v, Fp + o, 8); return v; }

#define LD64(a) recomp_load64(c, (a))
#define LD32(a) ((uint32_t)recomp_load32(c, (a)))
#define LD8(a) ((uint32_t)recomp_load8(c, (a)))
/* a call: x30 the game's return address; A64_ICALL gives each place its own cache, as the lift's BLR */
#define VE_CALL(t, ret) do { c->x[30] = (ret); A64_ICALL(c, (t)); } while (0)
/* a module's table slot: x8 the target, x0 the module (x1, x2, s0 set by the caller first) */
#define VE_SLOT(obj, slot, ret) do { const uint64_t o_ = (obj); c->x[0] = o_; c->x[8] = LD64(LD64(o_) + (slot)); \
    VE_CALL(c->x[8], ret); } while (0)
#define VE_S0(bits) (c->vreg[0][0] = (uint32_t)(bits), c->vreg[0][1] = 0)

/* FCMP / FCMPE's outcome as the lift's exact block computes it: FZ flushes a subnormal input (IDC), a NaN is
   unordered (IOC when signalling) */
enum { VC_LT, VC_EQ, VC_GT, VC_UN };
static inline int ve_cmp(Ctx *c, uint32_t a, uint32_t b) {
    const uint32_t S = 0x80000000u, X = 0x7f800000u, M = 0x7fffffu, Q = 0x400000u;
    if (c->fpcr & (1ull << 24)) {
        if (!(a & X) && (a & M)) a &= S, c->fpsr |= 128;
        if (!(b & X) && (b & M)) b &= S, c->fpsr |= 128;
    }
    const int an = (a & X) == X && (a & M), bn = (b & X) == X && (b & M);
    if (an || bn) {
        if ((an && !(a & Q)) || (bn && !(b & Q))) c->fpsr |= 1;
        return VC_UN;
    }
    if (a == b || !((a | b) & ~S)) return VC_EQ;
    const int lt = ((a ^ b) & S) ? !!(a & S) : ((a & S) ? a > b : a < b);
    return lt ? VC_LT : VC_GT;
}
static inline uint32_t ve_add(Ctx *c, uint32_t n, uint32_t m) { return (uint32_t)a64_fpx_hot_add32_add32(c, n, m); }
static inline uint32_t ve_sub(Ctx *c, uint32_t n, uint32_t m) { return (uint32_t)a64_fpx_hot_sub32_sub32(c, n, m); }
static inline uint32_t ve_i2f(Ctx *c, uint32_t w) { return (uint32_t)recomp_fixed_to_fp(w, 32, 32, 0, 1, c->fpcr, &c->fpsr); }
/* "fcmp x, #0.0; b.lt": less or unordered */
static inline int ve_lt0(Ctx *c, uint32_t x) { const int r = ve_cmp(c, x, 0); return r == VC_LT || r == VC_UN; }
/* "fsub a, t, s; fcmp a, #0; scvtf l; fccmp a, l, #0, ge": 1 when a >= 0 and a < l (b.mi), in the game's order */
static inline int ve_age_mi(Ctx *c, uint32_t t, uint32_t s, uint32_t life) {
    const uint32_t a = ve_sub(c, t, s);
    const int r = ve_cmp(c, a, 0);
    const uint32_t l = ve_i2f(c, life);
    if (r != VC_GT && r != VC_EQ) return 0;   /* (ge failed: NZCV = #0, N clear) */
    return ve_cmp(c, a, l) == VC_LT;
}

/* the matrix block (0x8125f840.. or its twin), x24 = x20 + 0xac0 */
static void ve_rows(Ctx *c, uint64_t x20, VfxRowsFn lifted, VfxEmitterStats *st) {
    int why = VFX_FPX;
    if (st->check) {   /* the kernel's rows aside, the block undone, the lift's statements run (kept), compared */
        uint8_t *w1 = (uint8_t *)VFX_RANGE_FN(x20 + 0xa80, 0x40), *w2 = (uint8_t *)VFX_RANGE_FN(x20 + 0xb00, 0x40);
        uint8_t before[0x80], mine[0x80];
        if (w1 && w2) memcpy(before, w1, 0x40), memcpy(before + 0x40, w2, 0x40);
        if (w1 && w2 && RECOMP_FPX_OPEN(c) && vfx_emitter_rows_8125f840(x20, x20 + 0xac0, ve_range, &why)) {
            memcpy(mine, w1, 0x40), memcpy(mine + 0x40, w2, 0x40);
            memcpy(w1, before, 0x40), memcpy(w2, before + 0x40, 0x40);
            c->x[20] = x20, c->x[24] = x20 + 0xac0;
            lifted(c);
            uint8_t game[0x80];
            memcpy(game, w1, 0x40), memcpy(game + 0x40, w2, 0x40);
            if (!memcmp(mine, game, 0x80)) {
                st->rows_same++;
            } else {
                int k = 0;
                while (mine[k] == game[k]) k++;
                st->rows_diff++, st->diff_at = k, st->diff_mine = mine[k], st->diff_game = game[k];
            }
            return;
        }
    } else if (RECOMP_FPX_OPEN(c) && vfx_emitter_rows_8125f840(x20, x20 + 0xac0, ve_range, &why)) {
        VFX_MARK(A64_PTR(x20 + 0xa80), 0x40);
        VFX_MARK(A64_PTR(x20 + 0xb00), 0x40);
        st->rows_native++;
        return;
    }
    st->rows_lifted++, st->rows_why[why < VFX_NREASONS ? why : 0]++;
    c->x[20] = x20, c->x[24] = x20 + 0xac0;
    lifted(c);
}

int vfx_emitter_8125f0e0(Ctx *c, VfxRowsFn rows, VfxEmitterStats *st) {
    const uint64_t x0 = c->x[0], x19 = c->x[1], x20 = x0, sp0 = c->x[31], S = sp0 - 0xe0;
    uint8_t *E = (uint8_t *)VFX_RANGE_FN(x20, 0xb40), *Fp = (uint8_t *)VFX_RANGE_FN(S, 0xe0);
    if (!E || !Fp || !rows || (S < x20 + 0xb40 && x20 < sp0)) return 0;
    uint32_t s8 = (uint32_t)c->vreg[0][0];
    /* the prologue */
    f64(Fp, 0x70, c->vreg[9][0]), f64(Fp, 0x78, c->vreg[8][0]);
    f64(Fp, 0x80, c->x[29]), f64(Fp, 0x88, c->x[30]), f64(Fp, 0x90, c->x[27]);
    f64(Fp, 0xa0, c->x[26]), f64(Fp, 0xa8, c->x[25]), f64(Fp, 0xb0, c->x[24]), f64(Fp, 0xb8, c->x[23]);
    f64(Fp, 0xc0, c->x[22]), f64(Fp, 0xc8, c->x[21]), f64(Fp, 0xd0, c->x[20]), f64(Fp, 0xd8, c->x[19]);
    c->x[31] = S, c->x[29] = S + 0x80;
    const uint64_t x29 = S + 0x80, x22 = x20 + 0x1f8;
    uint32_t w23;

    VE_CALL(0x85106370ull, 0x8125f118ull);
    const uint64_t x21 = c->x[0];
    c->x[0] = LD64(x19);
    VE_CALL(0x812ac880ull, 0x8125f124ull);
    if (c->x[0] & 1) {
        c->x[0] = LD64(x19), c->x[1] = x20, c->x[2] = x19;
        VE_CALL(0x812adea0ull, 0x8125f138ull);
    }
    {
        const uint32_t t = e32(E, 0xe4), kind = e32(E, 0x20);
        w64(E, 0x28, 0);
        w32(E, 0xe4, ve_add(c, s8, t));
        if (kind == 2) w32(E, 0xdc, ve_add(c, s8, e32(E, 0xdc)));
    }
    {
        const uint64_t m = LD64(x19 + 8);
        uint64_t q[8];
        for (int i = 0; i < 8; i++) q[i] = LD64(m + 0x70 + 8 * i);
        const int64_t n = (int32_t)e32(E, 0x58);
        for (int i = 0; i < 8; i++) w64(E, 0xac0 + 8 * i, q[i]);
        if ((uint32_t)n) {   /* 0x8125f1ac: three questions to each module of the second list */
            uint64_t p = e64(E, 0x50), k = (uint64_t)n << 3;
            do {
                const uint64_t mo = LD64(p);
                VE_SLOT(mo, 0x3c0, 0x8125f1c0ull);
                const uint64_t mask = c->x[0];
                w64(E, 0x28, e64(E, 0x28) | mask);
                VE_SLOT(mo, 0x3d8, 0x8125f1e0ull);
                if (c->x[0] & 1) {
                    w64(E, 0xa0, e64(E, 0xa0) | mask);
                    VE_SLOT(mo, 0x3e0, 0x8125f21cull);
                } else {
                    VE_SLOT(mo, 0x3e0, 0x8125f1f4ull);
                }
                if (c->x[0] & 1) w64(E, 0xa8, e64(E, 0xa8) | mask);
                p += 8, k -= 8;
            } while (k);
        }
    }
    {
        const uint64_t q = e64(E, 0x108);
        if (q) recomp_store32(c, q, e32(E, 0xe8));
    }
    w23 = 0xffffffffu;
    f64(Fp, 8, x20), f32(Fp, 0x10, w23);
    c->x[0] = x20 + 0x128, c->x[1] = S + 8;
    VE_CALL(0x812f5340ull, 0x8125f258ull);
    c->x[0] = x22;
    VE_CALL(0x812f0100ull, 0x8125f264ull);
    if ((c->x[0] & 1) && e32(E, 0x20) == 1) {   /* 0x8125f268: the removed particles' callbacks */
        const uint32_t s9 = e32(E, 0xe8);
        c->x[0] = S + 8, c->x[1] = x22, c->x[2] = x20 + 0x970, c->x[3] = x20 + 0x988;
        VE_CALL(0x812eecb0ull, 0x8125f28cull);
        {
            const uint64_t a = LD64(x19), b = LD64(x19 + 8);
            f64(Fp, 0x60, x20), f64(Fp, 0x68, 0), f64(Fp, 0x50, a), f64(Fp, 0x58, b);
        }
        int32_t cap = (int32_t)e32(E, 0x7c);
        if (cap >= 1) {
            for (int64_t i = 0;;) {
                const uint64_t pa = g64f(Fp, 0x18), pb = g64f(Fp, 0x20);
                f32(Fp, 8, (uint32_t)i);
                const uint64_t ta = LD64(pa) + (uint64_t)i * 8;
                f64(Fp, 0x28, ta);
                f64(Fp, 0x30, LD64(pb) + (uint64_t)i * 0x34);
                const uint32_t t0 = LD32(ta);
                if (ve_lt0(c, t0)) goto next;
                if (ve_age_mi(c, s9, t0, LD32(ta + 4))) goto next;
                f64(Fp, 0x68, LD64(e64(E, 0xf0) + (uint64_t)i * 8));
                c->x[0] = LD64(x19);
                VE_CALL(0x812ac780ull, 0x8125f33cull);
                if (c->x[0] & 1) {
                    c->x[0] = LD64(x19), c->x[1] = S + 8, c->x[2] = x29 - 0x30;
                    VE_CALL(0x812ad580ull, 0x8125f350ull);
                }
                {
                    const int64_t n = (int32_t)e32(E, 0x40);
                    if ((uint32_t)n) {
                        uint64_t p = e64(E, 0x38), k = (uint64_t)n << 3;
                        do {
                            const uint64_t mo = LD64(p);
                            if (LD8(mo + 9) & 0x10) {
                                c->x[1] = S + 8, c->x[2] = x29 - 0x30;
                                VE_SLOT(mo, 0x370, 0x8125f390ull);
                            }
                            p += 8, k -= 8;
                        } while (k);
                    }
                }
                {
                    const int64_t n = (int32_t)e32(E, 0x58);
                    if ((uint32_t)n) {
                        uint64_t p = e64(E, 0x50), k = (uint64_t)n << 3;
                        do {
                            const uint64_t mo = LD64(p);
                            if (LD8(mo + 9) & 0x10) {
                                c->x[1] = S + 8, c->x[2] = x29 - 0x30;
                                VE_SLOT(mo, 0x390, 0x8125f3ecull);
                            }
                            p += 8, k -= 8;
                        } while (k);
                    }
                }
                VE_S0(0xbf800000u);   /* -1.0 */
                c->x[0] = S + 8, c->x[1] = x20 + 0x758;
                VE_CALL(0x805e8ba0ull, 0x8125f2d0ull);
                cap = (int32_t)e32(E, 0x7c);
            next:
                if (++i >= (int64_t)cap) break;
            }
        }
    }
    /* 0x8125f3f0: the frame's module calls */
    uint64_t r9, r8, r10;
    uint32_t r11;
    {
        const uint64_t a68 = e64(E, 0x68);
        r9 = LD64(x19), r8 = LD64(x19 + 8);
        const int64_t n = (int32_t)e32(E, 0x40);
        f32(Fp, 0x30, w23), f64(Fp, 0x18, x20), f64(Fp, 0x20, a68);
        r10 = LD64(x19 + 0x18);
        f64(Fp, 8, r9), f64(Fp, 0x10, r8), f64(Fp, 0x28, r10);
        if ((uint32_t)n) {
            uint64_t p = e64(E, 0x38), k = (uint64_t)n << 3;
            do {
                const uint64_t mo = LD64(p);
                if (LD8(mo + 8) & 0x10) {
                    VE_S0(s8), c->x[1] = S + 8;
                    VE_SLOT(mo, 0x330, 0x8125f44cull);
                }
                p += 8, k -= 8;
            } while (k);
            r9 = LD64(x19), r8 = LD64(x19 + 8), r10 = LD64(x19 + 0x18);
        }
    }
    f64(Fp, 8, r9), f64(Fp, 0x10, r8), f64(Fp, 0x18, x20), f64(Fp, 0x20, r10), f32(Fp, 0x28, 0xffffffffu);
    {
        const int64_t n = (int32_t)e32(E, 0x58);
        if ((uint32_t)n) {
            uint64_t p = e64(E, 0x50), k = (uint64_t)n << 3;
            do {
                const uint64_t mo = LD64(p);
                if (LD8(mo + 8) & 0x10) {
                    VE_S0(s8), c->x[1] = S + 8;
                    VE_SLOT(mo, 0x358, 0x8125f4acull);
                }
                p += 8, k -= 8;
            } while (k);
            r9 = LD64(x19), r8 = LD64(x19 + 8), r10 = LD64(x19 + 0x18);
        }
    }
    {
        const uint64_t a68 = e64(E, 0x68);
        int64_t n = (int32_t)e32(E, 0x5f8);
        f64(Fp, 8, r9), f64(Fp, 0x10, r8), f64(Fp, 0x28, r10), f64(Fp, 0x38, x20 + 0xd4), f64(Fp, 0x40, x20 + 0xd8);
        f64(Fp, 0x48, x20 + 0x83), f64(Fp, 0x18, x20), f64(Fp, 0x20, a68);
        r11 = LD32(x19 + 0x30);
        f32(Fp, 0x30, r11);
        if ((uint32_t)n) {
            uint64_t p = e64(E, 0x5f0);
            do {
                const uint32_t b = LD8(p);
                p++;
                c->x[0] = LD64(e64(E, 0x38) + (uint64_t)b * 8);
                VE_S0(s8), c->x[1] = S + 8;
                VE_SLOT(c->x[0], 0x338, 0x8125f520ull);
                if ((E[0x25] & 0xff) == 1) goto tail;
            } while (--n);
            r9 = LD64(x19), r8 = LD64(x19 + 8), r10 = LD64(x19 + 0x18), r11 = LD32(x19 + 0x30);
        }
    }
    {
        int64_t n = (int32_t)e32(E, 0x6b8);
        f64(Fp, 8, r9), f64(Fp, 0x10, r8), f64(Fp, 0x18, x20), f64(Fp, 0x20, r10), f32(Fp, 0x28, r11);
        if ((uint32_t)n) {
            uint64_t p = e64(E, 0x6b0);
            do {
                const uint32_t b = LD8(p);
                p++;
                VE_S0(s8), c->x[1] = S + 8;
                VE_SLOT(LD64(e64(E, 0x50) + (uint64_t)b * 8), 0x360, 0x8125f580ull);
                VE_S0(s8), c->x[1] = S + 8;
                VE_SLOT(LD64(e64(E, 0x50) + (uint64_t)b * 8), 0x4d8, 0x8125f59cull);
            } while (--n);
        }
    }
    c->x[0] = x22;
    VE_CALL(0x812f0100ull, 0x8125f5acull);
    w23 = (uint32_t)c->x[0];
    {
        const uint32_t kind = e32(E, 0x20);
        uint32_t w8;
        int go = 1;
        if (kind == 1) w8 = 1;
        else if ((LD8(x19 + 0x50) & 0xff) != 1) go = 0, w8 = 0;
        else w8 = kind == 2;
        if (go && (w23 & w8) == 1) {
            VE_S0(s8), c->x[0] = x20, c->x[1] = x19;
            VE_CALL(0x8125ff80ull, 0x8125f5ecull);
            goto calls2;
        }
    }
    {   /* 0x8125f5f0: the live list cleared, then rebuilt by a walk over the particles' times */
        c->x[0] = e64(E, 0x2c8), c->x[1] = 0, c->x[2] = (uint64_t)(int64_t)(int32_t)e32(E, 0x2d0) << 4;
        VE_CALL(0x8572f300ull, 0x8125f604ull);
        uint32_t w9 = e32(E, 0xcc);
        w32(E, 0xd0, 0);
        if ((w23 & ((int32_t)w9 > -1)) != 1) goto calls2;
        const uint32_t s0 = e32(E, 0xe8), w8 = e32(E, 0xc8), w10 = e32(E, 0x7c);
        if (w9 != w8) {
            const uint64_t x11 = e64(E, 0x970);
            for (;;) {   /* 0x8125f69c */
                const uint64_t q = x11 + (uint64_t)(int64_t)(int32_t)w9 * 8;
                const uint32_t t1 = LD32(q);
                const uint32_t nx = (int32_t)(w9 + 1) >= (int32_t)w10 ? 0 : w9 + 1;
                if (ve_lt0(c, t1)) {   /* b.lt: to 0x8125f688 */
                    w9 = nx;
                    if (w9 == w8) break;
                    continue;
                }
                if (ve_age_mi(c, s0, t1, LD32(q + 4))) goto found;   /* (b.mi to 0x8125f634 with this w9) */
                w9 = nx;
                if (w9 == w8) break;
            }
            w32(E, 0xcc, w8);   /* 0x8125f6f0 */
            goto last;
        }
    found:
        w32(E, 0xcc, w9);   /* 0x8125f634 */
        if (w9 != w8) {
            uint32_t w11 = 1;
            uint64_t x12 = 0;
            do {
                const uint64_t x13 = e64(E, 0x2c8);
                w11++;
                recomp_store32(c, x13 + x12, w9);
                x12 += 0x10;
                w9 = (int32_t)(w9 + 1) >= (int32_t)w10 ? 0 : w9 + 1;
            } while (w9 != w8);
            recomp_store32(c, e64(E, 0x2c8) + (x12 & 0xffffffff0ull), w8);
            w32(E, 0xd0, w11);
            goto calls2;
        }
    last: {   /* 0x8125f6f4 */
            const uint64_t q = e64(E, 0x970) + (uint64_t)(int64_t)(int32_t)w8 * 8;
            const uint32_t t1 = LD32(q);
            if (ve_lt0(c, t1)) goto calls2;
            if (!ve_age_mi(c, s0, t1, LD32(q + 4))) goto calls2;
            recomp_store32(c, e64(E, 0x2c8), w8);
            w32(E, 0xd0, 1);
        }
    }
calls2: {   /* 0x8125f734 */
        const uint64_t a68 = e64(E, 0x68);
        r10 = LD64(x19 + 0x18), r9 = LD64(x19), r8 = LD64(x19 + 8);
        int64_t n = (int32_t)e32(E, 0x610);
        f64(Fp, 0x18, x20), f64(Fp, 0x20, x22), f64(Fp, 0x28, a68), f64(Fp, 0x30, r10);
        r11 = LD32(x19 + 0x30);
        f64(Fp, 8, r9), f64(Fp, 0x10, r8), f32(Fp, 0x38, r11);
        if ((uint32_t)n) {
            uint64_t p = e64(E, 0x608);
            do {
                const uint32_t b = LD8(p);
                p++;
                VE_S0(s8), c->x[1] = S + 8;
                VE_SLOT(LD64(e64(E, 0x38) + (uint64_t)b * 8), 0x340, 0x8125f780ull);
            } while (--n);
            r9 = LD64(x19), r8 = LD64(x19 + 8), r10 = LD64(x19 + 0x18), r11 = LD32(x19 + 0x30);
        }
    }
    {
        int64_t n = (int32_t)e32(E, 0x6d0);
        f64(Fp, 0x18, x20), f64(Fp, 0x20, x22), f64(Fp, 8, r9), f64(Fp, 0x10, r8), f64(Fp, 0x28, r10), f32(Fp, 0x30, r11);
        if ((uint32_t)n) {
            uint64_t p = e64(E, 0x6c8);
            do {
                const uint32_t b = LD8(p);
                p++;
                VE_S0(s8), c->x[1] = S + 8;
                VE_SLOT(LD64(e64(E, 0x50) + (uint64_t)b * 8), 0x368, 0x8125f7e0ull);
                VE_S0(s8), c->x[1] = S + 8;
                VE_SLOT(LD64(e64(E, 0x50) + (uint64_t)b * 8), 0x4e0, 0x8125f7fcull);
            } while (--n);
        }
    }
    {   /* 0x8125f804: the matrix block, or the emitter's time and its end test, then the twin */
        const uint64_t R = e64(E, 0x88);
        const uint32_t t = e32(E, 0xe8);
        const uint32_t b19 = LD8(R + 0x19), b1a = LD8(R + 0x1a), b26 = E[0x26];
        if (!((b19 & ~b1a) & 1) && !(b26 & 1)) {
            const int r = ve_cmp(c, t, e32(E, 0xec));
            if (r != VC_LT && r != VC_UN) {
                c->x[0] = x20, c->x[1] = x19;
                VE_CALL(0x81260460ull, 0x8125f840ull);
                ve_rows(c, x20, rows, st);
                goto tail;
            }
        }
        w32(E, 0xe8, ve_add(c, s8, t));   /* 0x8125fae0 */
        int ends;   /* (to 0x8125fb98: the end test's module calls) */
        if ((LD8(R + 0x19) & 0xff) == 1 && !(LD8(R + 0x1a) & 1)) {
            const uint32_t n82 = E[0x82] ^ 1u, n83 = E[0x83] ^ 1u;
            w23 = b26 & n82 & n83;
            s8 = e32(E, w23 ? 0xc4 : 0xc0);
            c->x[0] = R;
            VE_CALL(0x8126a170ull, 0x8125fb28ull);
            const uint32_t d = ve_i2f(c, (uint32_t)c->x[0]), now = e32(E, 0xe8), lim = ve_add(c, s8, d);
            const int r = ve_cmp(c, now, lim);
            if (r == VC_GT || r == VC_EQ) ends = 1;
            else ends = (w23 & ((int32_t)e32(E, 0xc8) < 0)) & 1;
        } else {
            w23 = 0;
            ends = 0;
            if (b26 && !(E[0x82] & 1) && !(E[0x83] & 1)) {
                s8 = e32(E, 0xc4);
                c->x[0] = R;
                VE_CALL(0x8126a170ull, 0x8125fb74ull);
                const uint32_t d = ve_i2f(c, (uint32_t)c->x[0]), now = e32(E, 0xe8), lim = ve_add(c, s8, d);
                const int r = ve_cmp(c, now, lim);
                ends = r == VC_GT || r == VC_EQ || ((int32_t)e32(E, 0xc8) < 0);
            }
        }
        if (ends) {   /* 0x8125fb98 */
            r9 = LD64(x19), r8 = LD64(x19 + 8), r10 = LD64(x19 + 0x18), r11 = LD32(x19 + 0x30);
            const int64_t n = (int32_t)e32(E, 0x40);
            f64(Fp, 0x18, x20), f64(Fp, 0x20, x22), f64(Fp, 8, r9), f64(Fp, 0x10, r8), f64(Fp, 0x28, 0), f64(Fp, 0x30, r10);
            f32(Fp, 0x38, r11);
            w23 = 1;
            if ((uint32_t)n) {
                uint64_t p = e64(E, 0x38), k = (uint64_t)n << 3;
                do {
                    const uint64_t mo = LD64(p);
                    if (LD8(mo + 9) & 1) {
                        c->x[1] = S + 8;
                        VE_SLOT(mo, 0x350, 0x8125fbf4ull);
                        w23 &= (uint32_t)c->x[0];
                    }
                    p += 8, k -= 8;
                } while (k);
                r9 = LD64(x19), r8 = LD64(x19 + 8), r10 = LD64(x19 + 0x18), r11 = LD32(x19 + 0x30);
            }
            f64(Fp, 8, r9), f64(Fp, 0x10, r8);
            const int64_t n2 = (int32_t)e32(E, 0x58);
            f64(Fp, 0x18, x20), f64(Fp, 0x20, x22), f64(Fp, 0x28, r10), f32(Fp, 0x30, r11);
            if ((uint32_t)n2) {
                uint64_t p = e64(E, 0x50), k = (uint64_t)n2 << 3;
                do {
                    const uint64_t mo = LD64(p);
                    if (LD8(mo + 9) & 1) {
                        c->x[1] = S + 8;
                        VE_SLOT(mo, 0x378, 0x8125fc74ull);
                        w23 &= (uint32_t)c->x[0];
                    }
                    p += 8, k -= 8;
                } while (k);
            }
        } else {
            w23 = 0;
        }
        ve_rows(c, x20, rows, st);   /* 0x8125fc7c: the twin */
        if (w23 & 1) w32(E, 0xd0, 0), E[0x25] = 1, VFX_MARK(E + 0x25, 1);
    }
tail:   /* 0x8125ff28 */
    VE_CALL(0x85106370ull, 0x8125ff2cull);
    c->x[0] -= x21;
    VE_CALL(0x851063b0ull, 0x8125ff34ull);
    recomp_store64(c, x19 + 0x38, c->x[0]);
    c->x[0] = LD64(x19);
    VE_CALL(0x812ac890ull, 0x8125ff40ull);
    if (c->x[0] & 1) {
        c->x[0] = LD64(x19), c->x[1] = x20, c->x[2] = x19;
        VE_CALL(0x812adf00ull, 0x8125ff54ull);
    }
    /* the epilogue: from the frame */
    c->vreg[9][0] = g64f(Fp, 0x70), c->vreg[9][1] = 0, c->vreg[8][0] = g64f(Fp, 0x78), c->vreg[8][1] = 0;
    c->x[20] = g64f(Fp, 0xd0), c->x[19] = g64f(Fp, 0xd8), c->x[27] = g64f(Fp, 0x90);
    c->x[22] = g64f(Fp, 0xc0), c->x[21] = g64f(Fp, 0xc8), c->x[24] = g64f(Fp, 0xb0), c->x[23] = g64f(Fp, 0xb8);
    c->x[26] = g64f(Fp, 0xa0), c->x[25] = g64f(Fp, 0xa8), c->x[29] = g64f(Fp, 0x80), c->x[30] = g64f(Fp, 0x88);
    c->x[31] = sp0;
    st->done++;
    return 1;
}
