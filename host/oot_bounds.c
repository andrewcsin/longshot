/* (longshot) HOS_NATIVE_BOUNDS: the game's model bounds routines on host code, bit for bit. On by default; =0 runs them lifted.

   The routines (the kernels are host/bounds_kernels.c):
     model box  f_80ba37a0  a model's axis-aligned box from its meshes' local boxes under their bones' matrices (with the
                            box transform f_80ba6d80 inside); virtual slot 0x2f0, called per model by f_831e65d0
     sphere     f_800a8000  the sphere merge (two bounding spheres into one, or the larger copied), called per mesh by
                            the bounds pass f_831e65d0 and by the per-model calc f_8009bb80 (host/bounds_sphere.c)
     rotation   f_80021ca0  the transform history's rotation step: two 3x3 rotations (the previous and the latest
                            transform) to quaternions in binary64, their relative rotation, normalised, w >= 0, the
                            axis; from the label L_800232c0 to L_80023870 (the call of acos, left lifted) or L_80023890
                            (host/bounds_rot.c)
   nx2/oot_patches.py (patch_bounds_native, patch_bounds_rot) puts "if (hos_bounds_80ba37a0(c, f_80ba37a0)) return;"
   first in the lifted f_80ba37a0, the rotation step's hook after L_800232c0 and its exit hooks after L_80023870 and
   L_80023890; this file answers them. The rotation step answers by jumping to one of its two ends with every
   register the stretch writes and its three stack stores; in check mode the lifted stretch runs and is compared at
   its end (registers, FPSR, the three words; NZCV apart: the lift keeps only the flags its code reads).

     HOS_NATIVE_BOUNDS unset / 1  a call on the host when the kernel can prove the game's bits, else the lifted routine
     HOS_NATIVE_BOUNDS=0          every call runs as lifted, as on main (the splice asks the switch and returns at once)
     HOS_NATIVE_BOUNDS=check      the kernel (which only reads), then the lifted routine for real, then compared: the six
                                  words the routine leaves at x1, x0, FPSR, x19-x30, SP and v8-v15. The lifted result is the
                                  one kept. Slow: for a look in the game

   What the kernel takes: the lift's own gate for native float (RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC
   already set), the game's own functions in the two virtual slots the routine asks (0x1f8, 0x2f8), meshes that take
   the bone-box path, every float operation of the call within the lift's FPX1 keep rule (then Arm raises no flag but
   IXC, already set), and no read overlapping the output box or the routine's frame. It writes the six words at x1 once
   (the game writes them after every mesh: nothing reads them in between, as no read overlaps them) and marks their
   page as the lifted stores do (A64_MARK, the watch bitmap tested). The routine leaves NZCV as its last CMP (equal)
   when the model has a mesh; the host does the same.
   x0 is left as the routine leaves it (the last mesh's shape, or its frame address SP - 0x180 after a box): of the 46
   sites that call a slot 0x2f0, the 13 that read a scratch register after the call use it as a return value (a bool or
   an int) and pass no output box, so they call other classes' slot 0x2f0 (inferred: the routine returns nothing). The
   other caller-saved registers are dead after the call (AAPCS64; read for f_831e65d0) and the frame below SP is dead:
   neither is written. In check mode the lift's own NZCV may differ (it keeps only the flags its code reads): not
   compared.

   The log: an "oot: bounds" line at most every 10 s while calls come (calls native, lifted and why, meshes and boxes
   native; in check mode also calls compared and MISMATCHES), and the first mismatch's detail. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "bounds_kernels.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BOUNDS_MODE_OFF, BOUNDS_MODE_ON, BOUNDS_MODE_CHECK };
static int bounds_mode_now = -1;

static int bounds_mode(void) {
    int m = __atomic_load_n(&bounds_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_BOUNDS");
        int unset = -1;
        m = !env_on_or("HOS_NATIVE_BOUNDS", 1) ? BOUNDS_MODE_OFF : (v && (v[0] | 0x20) == 'c') ? BOUNDS_MODE_CHECK : BOUNDS_MODE_ON;
        if (__atomic_compare_exchange_n(&bounds_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: bounds: the model box on the host (HOS_NATIVE_BOUNDS%s)",
                    m == BOUNDS_MODE_CHECK ? "=check: each call compared with the lifted code, which is kept" : ", on by default; =0 runs them lifted");
        m = __atomic_load_n(&bounds_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { S_CALLS, S_NATIVE, S_GATE, S_DECLINED, S_MESHES, S_BONES, S_CHECKED, S_MISMATCH, S_WHY0,
       R_CALLS = S_WHY0 + BOUNDS_NREASONS, R_NATIVE, R_GATE, R_DECLINED, R_CHECKED, R_FLAGS, R_MISMATCH, R_WHY0,
       P_CALLS = R_WHY0 + BOUNDS_NREASONS, P_NATIVE, P_GATE, P_DECLINED, P_CHECKED, P_MISMATCH, P_WHY0,
       S_COUNT = P_WHY0 + BOUNDS_NREASONS };
#define P_WHY(w) (P_WHY0 + (w))   /* (the sphere merge) */
#define S_WHY(w) (S_WHY0 + (w))   /* (the model box) */
#define R_WHY(w) (R_WHY0 + (w))   /* (the rotation step) */
static long bounds_total[S_COUNT];
static _Thread_local long bounds_local[S_COUNT];
static _Thread_local unsigned bounds_local_calls;
static int64_t bounds_last_log;
static int bounds_reported;
#define BOUNDS_LOG_NS 10000000000LL
#define BOUNDS_FLUSH_CALLS 256
static const char *const bounds_why_name[BOUNDS_NREASONS] = {"ok", "range", "alias", "virtual", "per-vertex", "float", "path"};

static void bounds_log_line(void) {
    long s[S_COUNT];
    for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&bounds_total[i], __ATOMIC_RELAXED);
    char line[1000];
    size_t at = (size_t)snprintf(line, sizeof line,
                                 "oot: bounds (HOS_NATIVE_BOUNDS=%s) model box f_80ba37a0: calls %ld (native %ld, lifted %ld: FPCR/FPSR %ld",
                                 bounds_mode() == BOUNDS_MODE_CHECK ? "check" : "1", s[S_CALLS], s[S_NATIVE], s[S_DECLINED],
                                 s[S_GATE]);
    for (int w = 1; w < BOUNDS_NREASONS && at < sizeof line; w++)
        at += (size_t)snprintf(line + at, sizeof line - at, ", %s %ld", bounds_why_name[w], s[S_WHY(w)]);
    if (at < sizeof line)
        at += (size_t)snprintf(line + at, sizeof line - at, "), meshes %ld and boxes %ld native", s[S_MESHES], s[S_BONES]);
    if (bounds_mode() == BOUNDS_MODE_CHECK && at < sizeof line)
        at += (size_t)snprintf(line + at, sizeof line - at, "; compared %ld, MISMATCHES %ld", s[S_CHECKED], s[S_MISMATCH]);
    if (at < sizeof line)
        at += (size_t)snprintf(line + at, sizeof line - at, "; rotation step f_80021ca0: calls %ld (native %ld, lifted %ld: "
                               "FPCR/FPSR %ld, float %ld, path %ld, range %ld)", s[R_CALLS], s[R_NATIVE], s[R_DECLINED],
                               s[R_GATE], s[R_WHY(BOUNDS_CLASS)], s[R_WHY(BOUNDS_PATH)], s[R_WHY(BOUNDS_RANGE)]);
    if (bounds_mode() == BOUNDS_MODE_CHECK && at < sizeof line)
        at += (size_t)snprintf(line + at, sizeof line - at, ", compared %ld, lift's flags %ld, MISMATCHES %ld", s[R_CHECKED],
                               s[R_FLAGS], s[R_MISMATCH]);
    if (at < sizeof line)
        at += (size_t)snprintf(line + at, sizeof line - at, "; sphere merge f_800a8000: calls %ld (native %ld, lifted %ld: "
                               "FPCR/FPSR %ld, float %ld, range %ld, apart %ld)", s[P_CALLS], s[P_NATIVE], s[P_DECLINED], s[P_GATE],
                               s[P_WHY(BOUNDS_CLASS)], s[P_WHY(BOUNDS_RANGE)], s[P_WHY(BOUNDS_ALIAS)]);
    if (bounds_mode() == BOUNDS_MODE_CHECK && at < sizeof line)
        snprintf(line + at, sizeof line - at, ", compared %ld, MISMATCHES %ld", s[P_CHECKED], s[P_MISMATCH]);
    hos_log("%s", line);
}

static void bounds_flush(void) {
    for (int i = 0; i < S_COUNT; i++)
        if (bounds_local[i]) __atomic_fetch_add(&bounds_total[i], bounds_local[i], __ATOMIC_RELAXED), bounds_local[i] = 0;
    bounds_local_calls = 0;
    const int64_t now = hos_now_ns();
    int64_t last = __atomic_load_n(&bounds_last_log, __ATOMIC_RELAXED);
    if (!last) {   /* (the first flush starts the clock) */
        __atomic_compare_exchange_n(&bounds_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return;
    }
    if (now - last >= BOUNDS_LOG_NS && __atomic_compare_exchange_n(&bounds_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        bounds_log_line();
}

static inline void bounds_call_done(void) {
    if (++bounds_local_calls >= BOUNDS_FLUSH_CALLS) bounds_flush();
}

/* ---- f_80ba37a0 --------------------------------------------------------------------------------------------------- */
static _Thread_local int bounds_inside;   /* (the lifted routine called from the hook in check mode) */

/* the kernel's answer for the call in c (nothing written): 1 done (b->box), 0 declined (counted) */
static int box_answer(const Ctx *c, BoundsBox *b) {
    if (!RECOMP_FPX_OPEN(c)) return bounds_local[S_GATE]++, bounds_local[S_DECLINED]++, 0;
    b->mem = A64_MEM, b->end = HOS_SPACE_END, b->model = c->x[0], b->out = c->x[1], b->sp = c->x[31], b->flags = (uint32_t)c->x[2];
    b->fz = (int)((c->fpcr >> 24) & 1);
    if (!bounds_model_box_80ba37a0(b)) return bounds_local[S_WHY(b->why)]++, bounds_local[S_DECLINED]++, 0;
    bounds_local[S_NATIVE]++, bounds_local[S_MESHES] += b->meshes, bounds_local[S_BONES] += b->bones;
    return 1;
}

/* "if (hos_bounds_80ba37a0(c, f_80ba37a0)) return;" first in the lifted routine */
int hos_bounds_80ba37a0(Ctx *c, A64Fn lifted) {
    if (bounds_inside) return 0;
    const int mode = bounds_mode();
    if (!mode) return 0;
    bounds_local[S_CALLS]++;
    BoundsBox b;
    const int done = box_answer(c, &b);
    if (mode == BOUNDS_MODE_CHECK) {
        if (!done) {
            bounds_call_done();
            return 0;
        }
        Ctx before;
        memcpy(&before, c, sizeof before);
        bounds_inside = 1;
        lifted(c);
        bounds_inside = 0;
        char what[160] = "";
        uint32_t got[6];
        memcpy(got, GP(b.out), 24);
        if (memcmp(got, b.box, 24)) {
            int k = 0;
            while (got[k] == b.box[k]) k++;
            snprintf(what, sizeof what, "box word %d: host %08" PRIx32 " lifted %08" PRIx32, k, b.box[k], got[k]);
        } else if (c->fpsr != before.fpsr) {
            snprintf(what, sizeof what, "FPSR host %#" PRIx64 " lifted %#" PRIx64, before.fpsr, c->fpsr);
        } else {
            if (c->x[0] != b.x0)
                snprintf(what, sizeof what, "x0 host %#" PRIx64 " lifted %#" PRIx64, b.x0, c->x[0]);
            for (int r = 19; r <= 31 && !what[0]; r++)
                if (c->x[r] != before.x[r])
                    snprintf(what, sizeof what, "x%d host %#" PRIx64 " lifted %#" PRIx64, r, before.x[r], c->x[r]);
            for (int r = 8; r <= 15 && !what[0]; r++)
                if (c->vreg[r][0] != before.vreg[r][0] || c->vreg[r][1] != before.vreg[r][1])
                    snprintf(what, sizeof what, "v%d differs", r);
        }
        bounds_local[S_CHECKED]++;
        if (what[0]) {
            __atomic_fetch_add(&bounds_total[S_MISMATCH], 1, __ATOMIC_RELAXED);
            int no = 0;
            if (__atomic_compare_exchange_n(&bounds_reported, &no, 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                hos_log("oot: bounds: MISMATCH (the first) in the model box f_80ba37a0, model %#" PRIx64 " (%u meshes, %u boxes): %s",
                        b.model, b.meshes, b.bones, what);
        }
        bounds_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    if (!done) {
        bounds_call_done();
        return 0;
    }
    memcpy(GP(b.out), b.box, 24);
    A64_MARK(b.out, 24);
    if (b.meshes) c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* cmp x22, x8 equal: the loop's end */
    c->x[0] = b.x0;   /* (what the routine leaves in x0: no caller reads it, but a caller that did sees the game's) */
    bounds_call_done();
    return 1;
}

/* ---- f_80021ca0's rotation step (host/bounds_rot.c) ---------------------------------------------------------------- */
/* "{ const int _h = hos_bounds_80021ca0_rot(c); if (_h == 1) goto L_80023870; if (_h == 2) goto L_80023890; }" after the
   lifted label L_800232c0, and "hos_bounds_80021ca0_rot_exit(c, 1 | 2);" after L_80023870 and L_80023890. 0: the
   lifted code runs from the label. The stretch's stores are stack stores (s8 at [sp+0x104], s11 and s10 at [sp+0xe8]):
   not marked, as the lift's own _sp stores are not. */
static _Thread_local struct {
    int on, exit;
    Ctx want;
    uint64_t sp;
    uint32_t words[3];
} rot_pending;

static int rot_rd32(uint64_t a, uint32_t *v) {
    const void *p = hos_guest_range(a, 4);
    if (!p) return 0;
    memcpy(v, p, 4);
    return 1;
}

/* the kernel's answer for the state in c (nothing written): its exit (1, 2) or 0 (counted) */
static int rot_answer(const Ctx *c, BoundsRot *b) {
    if (!RECOMP_FPX_OPEN(c)) return bounds_local[R_GATE]++, bounds_local[R_DECLINED]++, 0;
    const uint64_t sp = c->x[31];
    uint32_t e0, e1, t0, t1;
    /* (the stores at sp+0x104 / 0xe8 / 0xec must not reach the constants the stretch reads after them; [x24+0xdc] is
       read before them, [sp+0x10c] is apart) */
    if (!rot_rd32(c->x[24] + 0xdc, &b->x24_dc) || !rot_rd32(sp + 0x10c, &b->sp_10c) ||
        !rot_rd32(0x83ca3340, &e0) || !rot_rd32(0x83ca3344, &e1) || !rot_rd32(0x83ca35b8, &t0) || !rot_rd32(0x83ca35bc, &t1) ||
        !hos_guest_range(sp + 0xe8, 0x24) || (sp + 0xe8 < 0x83ca35c0 && 0x83ca3340 < sp + 0x108))
        return bounds_local[R_WHY(BOUNDS_RANGE)]++, bounds_local[R_DECLINED]++, 0;
    for (int k = 0; k < 32; k++) b->s[k] = (uint32_t)c->vreg[k][0];
    b->w9 = (uint32_t)c->x[9];
    b->eps = (uint64_t)e1 << 32 | e0, b->two_pi = (uint64_t)t1 << 32 | t0;
    b->fz = (int)((c->fpcr >> 24) & 1);
    const int ex = bounds_rot_80021ca0(b);
    if (!ex) return bounds_local[R_WHY(b->why)]++, bounds_local[R_DECLINED]++, 0;
    bounds_local[R_NATIVE]++;
    return b->exit;
}

static void rot_registers(Ctx *c, const BoundsRot *b) {
    for (int k = 0; k < 32; k++)
        if (b->written >> k & 1) c->vreg[k][0] = b->d[k], c->vreg[k][1] = 0;
    c->x[8] = b->x8, c->x[9] = b->x9, c->x[10] = b->x10;
    c->n = (uint8_t)(b->nzcv >> 3 & 1), c->z = (uint8_t)(b->nzcv >> 2 & 1), c->c = (uint8_t)(b->nzcv >> 1 & 1);
    c->v = (uint8_t)(b->nzcv & 1);
}

int hos_bounds_80021ca0_rot(Ctx *c) {
    const int mode = bounds_mode();
    if (!mode) return 0;
    bounds_local[R_CALLS]++;
    BoundsRot b;
    const int ex = rot_answer(c, &b);
    if (mode == BOUNDS_MODE_CHECK) {
        rot_pending.on = ex != 0;
        if (ex) {
            rot_pending.exit = ex, rot_pending.want = *c, rot_pending.sp = c->x[31];
            rot_registers(&rot_pending.want, &b);
            rot_pending.words[0] = b.s[8], rot_pending.words[1] = b.s[11], rot_pending.words[2] = b.s[10];
        }
        bounds_call_done();
        return 0;   /* (the lifted code runs; its exit compares) */
    }
    if (ex) {
        const uint64_t sp = c->x[31];
        memcpy(GP(sp + 0x104), &b.s[8], 4);
        memcpy(GP(sp + 0xe8), &b.s[11], 4);
        memcpy(GP(sp + 0xec), &b.s[10], 4);
        rot_registers(c, &b);
    }
    bounds_call_done();
    return ex;
}

void hos_bounds_80021ca0_rot_exit(Ctx *c, int at) {
    if (!rot_pending.on) return;
    rot_pending.on = 0;
    const Ctx *w = &rot_pending.want;
    char what[200] = "";
    uint32_t got[3];
    memcpy(&got[0], GP(rot_pending.sp + 0x104), 4), memcpy(&got[1], GP(rot_pending.sp + 0xe8), 4), memcpy(&got[2], GP(rot_pending.sp + 0xec), 4);
    if (at != rot_pending.exit) snprintf(what, sizeof what, "the host ends at %d, the lifted code at %d", rot_pending.exit, at);
    for (int r = 0; r < 32 && !what[0]; r++)
        if (w->x[r] != c->x[r]) snprintf(what, sizeof what, "x%d host %#" PRIx64 " lifted %#" PRIx64, r, w->x[r], c->x[r]);
    for (int r = 0; r < 32 && !what[0]; r++)
        if (w->vreg[r][0] != c->vreg[r][0] || w->vreg[r][1] != c->vreg[r][1])
            snprintf(what, sizeof what, "v%d host %016" PRIx64 "%016" PRIx64 " lifted %016" PRIx64 "%016" PRIx64, r, w->vreg[r][1],
                     w->vreg[r][0], c->vreg[r][1], c->vreg[r][0]);
    if (!what[0] && w->fpsr != c->fpsr) snprintf(what, sizeof what, "FPSR host %#" PRIx64 " lifted %#" PRIx64, w->fpsr, c->fpsr);
    if (!what[0] && memcmp(got, rot_pending.words, sizeof got)) snprintf(what, sizeof what, "a stored word differs");
    bounds_local[R_CHECKED]++;
    if (!what[0] && (w->n != c->n || w->z != c->z || w->c != c->c || w->v != c->v)) {
        bounds_local[R_FLAGS]++;   /* (the lift keeps only the flags its code reads: NZCV alone is the lift's) */
        return;
    }
    if (what[0]) {
        __atomic_fetch_add(&bounds_total[R_MISMATCH], 1, __ATOMIC_RELAXED);
        int no = 0;
        if (__atomic_compare_exchange_n(&bounds_reported, &no, 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            hos_log("oot: bounds: MISMATCH (the first) in the rotation step of f_80021ca0: %s", what);
    }
}

/* ---- f_800a8000: the sphere merge (host/bounds_sphere.c) ----------------------------------------------------------- */
/* "if (hos_bounds_800a8000(c, f_800a8000)) return;" first in the lifted routine. Counted on the oot: bounds line with
   the model box's reasons apart (S_SPH_*). */
static _Thread_local int sphere_inside;
static _Thread_local uint8_t sphere_shadow[4096];

static void sphere_registers(Ctx *c, const BoundsSphere *b) {
    for (int k = 0; k < 6; k++)
        c->vreg[k][0] = (uint64_t)b->v[k][1] << 32 | b->v[k][0], c->vreg[k][1] = (uint64_t)b->v[k][3] << 32 | b->v[k][2];
    c->x[8] = b->x8;
    if (b->path == 1) c->x[9] = b->x9, c->x[10] = b->x10;
    c->n = (uint8_t)(b->nzcv >> 3 & 1), c->z = (uint8_t)(b->nzcv >> 2 & 1), c->c = (uint8_t)(b->nzcv >> 1 & 1);
    c->v = (uint8_t)(b->nzcv & 1);
}

int hos_bounds_800a8000(Ctx *c, A64Fn lifted) {
    if (sphere_inside) return 0;
    const int mode = bounds_mode();
    if (!mode) return 0;
    bounds_local[P_CALLS]++;
    if (!RECOMP_FPX_OPEN(c)) return bounds_local[P_GATE]++, bounds_local[P_DECLINED]++, bounds_call_done(), 0;
    for (int k = 0; k < 3; k++)
        if (!hos_guest_range(c->x[k], 32))
            return bounds_local[P_WHY(BOUNDS_RANGE)]++, bounds_local[P_DECLINED]++, bounds_call_done(), 0;
    BoundsSphere b;
    b.fz = (int)((c->fpcr >> 24) & 1);
    if (mode == BOUNDS_MODE_CHECK) {
        uint64_t lo = c->x[0], hi = c->x[0] + 32;
        for (int k = 1; k < 3; k++) lo = c->x[k] < lo ? c->x[k] : lo, hi = c->x[k] + 32 > hi ? c->x[k] + 32 : hi;
        if (hi - lo > sizeof sphere_shadow || !hos_guest_range(lo, hi - lo))   /* (spheres too far apart to copy: not compared) */
            return bounds_local[P_WHY(BOUNDS_ALIAS)]++, bounds_local[P_DECLINED]++, bounds_call_done(), 0;
        memcpy(sphere_shadow, GP(lo), (size_t)(hi - lo));
        b.mem = sphere_shadow, b.x0 = c->x[0] - lo, b.x1 = c->x[1] - lo, b.x2 = c->x[2] - lo;
        const int done = bounds_sphere_800a8000(&b);
        if (!done) {
            bounds_local[P_WHY(b.why)]++, bounds_local[P_DECLINED]++, bounds_call_done();
            return 0;
        }
        bounds_local[P_NATIVE]++;
        Ctx want = *c;
        sphere_registers(&want, &b);
        sphere_inside = 1;
        lifted(c);
        sphere_inside = 0;
        char what[160] = "";
        if (memcmp(sphere_shadow, GP(lo), (size_t)(hi - lo))) snprintf(what, sizeof what, "a byte of the spheres differs");
        for (int r = 0; r < 32 && !what[0]; r++)
            if (want.x[r] != c->x[r]) snprintf(what, sizeof what, "x%d host %#" PRIx64 " lifted %#" PRIx64, r, want.x[r], c->x[r]);
        for (int r = 0; r < 32 && !what[0]; r++)
            if (want.vreg[r][0] != c->vreg[r][0] || want.vreg[r][1] != c->vreg[r][1]) snprintf(what, sizeof what, "v%d differs", r);
        if (!what[0] && want.fpsr != c->fpsr) snprintf(what, sizeof what, "FPSR host %#" PRIx64 " lifted %#" PRIx64, want.fpsr, c->fpsr);
        bounds_local[P_CHECKED]++;
        if (what[0]) {
            __atomic_fetch_add(&bounds_total[P_MISMATCH], 1, __ATOMIC_RELAXED);
            int no = 0;
            if (__atomic_compare_exchange_n(&bounds_reported, &no, 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                hos_log("oot: bounds: MISMATCH (the first) in the sphere merge f_800a8000: %s", what);
        }
        bounds_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    b.mem = A64_MEM, b.x0 = c->x[0], b.x1 = c->x[1], b.x2 = c->x[2];
    if (!bounds_sphere_800a8000(&b)) return bounds_local[P_WHY(b.why)]++, bounds_local[P_DECLINED]++, bounds_call_done(), 0;
    A64_MARK(c->x[0], 32);
    sphere_registers(c, &b);
    bounds_local[P_NATIVE]++;
    bounds_call_done();
    return 1;
}
