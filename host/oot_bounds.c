/* (longshot) HOS_NATIVE_BOUNDS: the game's model bounds routines on host code, bit for bit. Off by default.

   The routines (the kernels are host/bounds_kernels.c):
     model box  f_80ba37a0  a model's axis-aligned box from its meshes' local boxes under their bones' matrices (with the
                            box transform f_80ba6d80 inside); virtual slot 0x2f0, called per model by f_831e65d0
   nx2/oot_patches.py (patch_bounds_native) puts "if (hos_bounds_80ba37a0(c, f_80ba37a0)) return;" first in the lifted
   function; this file answers it.

     HOS_NATIVE_BOUNDS unset / 0  every call runs as lifted (the splice asks the switch and returns at once)
     HOS_NATIVE_BOUNDS=1          a call on the host when the kernel can prove the game's bits, else the lifted routine
     HOS_NATIVE_BOUNDS=check      the kernel (which only reads), then the lifted routine for real, then compared: the six
                                  words the routine leaves at x1, FPSR, x19-x30, SP and v8-v15. The lifted result is the
                                  one kept. Slow: for a look in the game

   What the kernel takes: the lift's own gate for native float (RECOMP_FPX_OPEN: FPCR at its default but FZ, FPSR.IXC
   already set), the game's own functions in the two virtual slots the routine asks (0x1f8, 0x2f8), meshes that take
   the bone-box path, every float operation of the call within the lift's FPX1 keep rule (then Arm raises no flag but
   IXC, already set), and no read overlapping the output box or the routine's frame. It writes the six words at x1 once
   (the game writes them after every mesh: nothing reads them in between, as no read overlaps them) and marks their
   page (HOS_WRITTEN). The routine leaves NZCV as its last CMP (equal) when the model has a mesh; the host does the same.
   The caller-saved registers are dead after the call (AAPCS64; read for f_831e65d0) and the frame below SP is dead:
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
        m = !env_on("HOS_NATIVE_BOUNDS") ? BOUNDS_MODE_OFF : (v && (v[0] | 0x20) == 'c') ? BOUNDS_MODE_CHECK : BOUNDS_MODE_ON;
        if (__atomic_compare_exchange_n(&bounds_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: bounds: the model box on the host (HOS_NATIVE_BOUNDS%s)",
                    m == BOUNDS_MODE_CHECK ? "=check: each call compared with the lifted code, which is kept" : "=1");
        m = __atomic_load_n(&bounds_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { S_CALLS, S_NATIVE, S_GATE, S_DECLINED, S_MESHES, S_BONES, S_CHECKED, S_MISMATCH, S_COUNT = S_MISMATCH + 1 + BOUNDS_NREASONS };
#define S_WHY(w) (S_MISMATCH + 1 + (w))
static long bounds_total[S_COUNT];
static _Thread_local long bounds_local[S_COUNT];
static _Thread_local unsigned bounds_local_calls;
static int64_t bounds_last_log;
static int bounds_reported;
#define BOUNDS_LOG_NS 10000000000LL
#define BOUNDS_FLUSH_CALLS 256
static const char *const bounds_why_name[BOUNDS_NREASONS] = {"ok", "range", "alias", "virtual", "per-vertex", "float"};

static void bounds_log_line(void) {
    long s[S_COUNT];
    for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&bounds_total[i], __ATOMIC_RELAXED);
    char line[600];
    size_t at = (size_t)snprintf(line, sizeof line,
                                 "oot: bounds (HOS_NATIVE_BOUNDS=%s) model box f_80ba37a0: calls %ld (native %ld, lifted %ld: FPCR/FPSR %ld",
                                 bounds_mode() == BOUNDS_MODE_CHECK ? "check" : "1", s[S_CALLS], s[S_NATIVE], s[S_DECLINED],
                                 s[S_GATE]);
    for (int w = 1; w < BOUNDS_NREASONS && at < sizeof line; w++)
        at += (size_t)snprintf(line + at, sizeof line - at, ", %s %ld", bounds_why_name[w], s[S_WHY(w)]);
    if (at < sizeof line)
        at += (size_t)snprintf(line + at, sizeof line - at, "), meshes %ld and boxes %ld native", s[S_MESHES], s[S_BONES]);
    if (bounds_mode() == BOUNDS_MODE_CHECK && at < sizeof line)
        snprintf(line + at, sizeof line - at, "; compared %ld, MISMATCHES %ld", s[S_CHECKED], s[S_MISMATCH]);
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
    b->mem = A64_MEM, b->model = c->x[0], b->out = c->x[1], b->sp = c->x[31], b->flags = (uint32_t)c->x[2];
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
    HOS_WRITTEN(GP(b.out), 24);
    if (b.meshes) c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* cmp x22, x8 equal: the loop's end */
    bounds_call_done();
    return 1;
}
