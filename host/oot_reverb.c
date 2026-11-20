/* (longshot) HOS_NATIVE_REVERB: the game's reverb on host code (host/reverb_kernel.c), sample for sample and bit for
   bit. Off by default. A switch of its own, apart from HOS_NATIVE_FXTRIGGERS, so that it can be listened to alone.

   nx2/oot_patches.py (patch_fxtriggers, the supported build only) puts a gate first in the lifted f_8372a5a0:
     if (__builtin_expect(hos_reverb_on_8372a5a0, 0) && hos_reverb_8372a5a0(c, f_8372a5a0)) return;
   hos_reverb_on_8372a5a0 is 1 until the first call has read the switch, then 0 unless the switch is on.

   f_8372a5a0 (reverb_kernel.h) runs on the audio engine's low-priority worker, one queued buffer a call, under the
   effect object's mutex. The hook takes a call when it has six channels, FPCR is 0 and FPSR.IXC is set, every buffer
   it will touch is guest memory and every delay line's place lies inside its length. Before the kernel runs it saves
   ONLY the bytes the routine itself writes (its places and filter states in the object, the cells each delay line
   will write, the six sample buffers, three words of its frame): never the object as a block, because another thread
   may set a parameter meanwhile and putting a block back would undo it. A reason the kernel reports (a NaN or an
   infinity loaded, an invalid operation or an overflow, the smallest-normal boundary while FPSR.UFC is clear) puts
   the saved bytes back and the lifted routine runs.

     HOS_NATIVE_REVERB=1      the kernel answers; anything else runs as lifted
     HOS_NATIVE_REVERB=check  both: the kernel, its bytes and registers copied, the saved bytes put back, the lifted
                              routine, then every byte the routine writes, the registers and FPSR compared (the
                              lifted result is the one kept); a difference is logged. A parameter of the object that
                              changed between the two runs makes the call "parameters changed, not compared":
                              neither a difference nor a pass
     HOS_NATIVE_REVERB_LOG=1  the counts (calls, taken, declined by reason) every 4096 calls (always with check) */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "reverb_kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REVERB_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   /* (nx2/oot_patches.py LIFE_BUILD_ID: the addresses' build) */

volatile int hos_reverb_on_8372a5a0 = 1;   /* (nx2/oot_patches.py: 1 until the first call has read the switch) */

enum { RV_OFF, RV_ON, RV_CHECK };
enum { WHY_TAKEN, WHY_FLOAT_MODE, WHY_CHANNELS, WHY_RANGE, WHY_SIZE, WHY_NONFINITE, WHY_INVALID, WHY_BOUNDARY,
       WHY_UNSUPPORTED, WHY_PARAMS, WHY_DIFF, WHY_COUNT };
static const char *const why_name[WHY_COUNT] = {
    "taken", "FPCR/FPSR", "not six channels or off", "memory or a place", "too long", "a NaN or infinity loaded",
    "invalid or overflow", "the 2^-126 boundary", "no SSE4.1/FMA", "parameters changed, not compared", "DIFFERENT"};
#define RV_LOG_EVERY (1L << 12)
#define RV_MAX_COUNT 4096u            /* (samples a call: longer buffers run as lifted) */
#define RV_MAX_SEGS 48
static int rv_mode = -1, rv_log;
static long counts[WHY_COUNT], calls;

static int started;   /* 0: not yet, 2: being read, 1: read */
static void rv_start(void) {
    for (;;) {
        const int s = __atomic_load_n(&started, __ATOMIC_ACQUIRE);
        if (s == 1) return;
        int zero = 0;
        if (s == 0 && __atomic_compare_exchange_n(&started, &zero, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    const char *v = getenv("HOS_NATIVE_REVERB");
    int m = !env_on("HOS_NATIVE_REVERB") ? RV_OFF : (v && (v[0] | 0x20) == 'c') ? RV_CHECK : RV_ON;
    if (m && strcmp(hos_main_build_id, REVERB_BUILD)) {
        hos_log("reverb: HOS_NATIVE_REVERB is for build %s, not %s: off", REVERB_BUILD, hos_main_build_id);
        m = RV_OFF;
    }
    rv_log = m == RV_CHECK || (m && env_on("HOS_NATIVE_REVERB_LOG"));
    if (m)
        hos_log("reverb: the six-channel reverb (f_8372a5a0) on the host%s (HOS_NATIVE_REVERB)",
                m == RV_CHECK ? ", each call checked against the lifted routine" : "");
    rv_mode = m;
    hos_reverb_on_8372a5a0 = m != RV_OFF;
    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
}

static void rv_count(int why) {
    if (!rv_log) return;
    __atomic_fetch_add(&counts[why], 1, __ATOMIC_RELAXED);
    const long n = __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    if ((n & (RV_LOG_EVERY - 1)) == 0) {
        char line[512];
        int len = 0;
        for (int i = 0; i < WHY_COUNT && len < (int)sizeof line - 64; i++) {
            const long k = __atomic_load_n(&counts[i], __ATOMIC_RELAXED);
            if (k) len += snprintf(line + len, sizeof line - (size_t)len, "%s%s %ld", len ? ", " : "", why_name[i], k);
        }
        hos_log("reverb: f_8372a5a0 %ld calls: %s", n, line);
    }
}

static _Thread_local int rv_inside;   /* (check mode: the lifted routine called from here skips the gate) */
static _Thread_local uint8_t *rv_save[2];
static _Thread_local size_t rv_save_n;

/* host memory of n guest bytes at a, for bytes the lifted code reads and writes at 32-bit addresses: NULL past the
   guest window or across a 4 GB line */
static uint8_t *rv_range(uint64_t a, uint64_t n) {
    if (!n || n > 0x100000000ULL || (a & 0xffffffffULL) > 0x100000000ULL - n) return 0;
    return (uint8_t *)hos_guest_range(a, n);
}
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

/* a block of bytes the routine writes; stage: 0 the sample buffers and the frame, 1 or 2 what only that stage writes */
typedef struct { uint8_t *p; uint32_t n; int stage; } Seg;
typedef struct { Seg s[RV_MAX_SEGS]; int n; size_t bytes; } Plan;
static int seg_add(Plan *pl, uint8_t *p, uint64_t n, int stage) {
    if (!p || pl->n == RV_MAX_SEGS) return 0;
    pl->s[pl->n].p = p, pl->s[pl->n].n = (uint32_t)n, pl->s[pl->n].stage = stage, pl->n++, pl->bytes += n;
    return 1;
}
/* the cells one delay line writes in count samples: from its place on, with the wrap. 0: a pointer, a length or a
   place that is not as the routine needs it */
static int line_add(Plan *pl, uint64_t ptr, uint32_t len, uint32_t place, uint32_t elem, uint32_t count, int stage) {
    if ((int32_t)len < 1 || len > (1u << 24) || place >= len) return 0;
    uint8_t *b = rv_range(ptr, (uint64_t)len * elem);
    if (!b) return 0;
    if (count >= len) return seg_add(pl, b, (uint64_t)len * elem, stage);
    const uint32_t first = len - place < count ? len - place : count;
    if (!seg_add(pl, b + (uint64_t)place * elem, (uint64_t)first * elem, stage)) return 0;
    return first == count || seg_add(pl, b, (uint64_t)(count - first) * elem, stage);
}
/* the object's own fields the routine writes (offsets from the object, lengths) */
static const uint16_t state_fields[][3] = {{0x388, 0x14, 1}, {0x3d4, 8, 1}, {0x3f0, 16, 1},
                                           {0x4a0, 4, 2}, {0x4d8, 16, 2}, {0x500, 16, 2}, {0x540, 16, 2}};
#define STATE_FIELDS (int)(sizeof state_fields / sizeof state_fields[0])
#define PARAM_LO 0x2a0
#define PARAM_N 0x370   /* (the object from +0x2a0 to +0x610: every parameter and state field the routine reads) */

static int rv_plan(const Ctx *c, uint32_t count, Plan *pl, uint8_t **obj_out) {
    pl->n = 0, pl->bytes = 0;
    uint8_t *o = rv_range(c->x[0], PARAM_LO + PARAM_N);
    const uint8_t *blk = rv_range(c->x[2], 0x30);
    uint8_t *frame = rv_range(c->x[31] - 0x20, 0x18);
    if (!o || !blk || !frame) return 0;
    *obj_out = o;
    for (int i = 0; i < STATE_FIELDS; i++) seg_add(pl, o + state_fields[i][0], state_fields[i][1], state_fields[i][2]);
    for (int i = 0; i < 6; i++)
        if (!seg_add(pl, rv_range(u64(blk + 8 * i), 4ull * count), 4ull * count, 0)) return 0;
    if (o[0x300]) {   /* stage 1: four lines of one length and place; the cell line */
        for (int i = 0; i < 4; i++)
            if (!line_add(pl, u64(o + 0x350 + 8 * i), u32(o + 0x370), u32(o + 0x388), 4, count, 1)) return 0;
        if (u32(o + 0x3d8) >= u32(o + 0x3d0) || !line_add(pl, u64(o + 0x3a0), u32(o + 0x3d0), u32(o + 0x3d4), 16, count, 1)) return 0;
    }
    if (o[0x450]) {   /* stage 2: the cell line, eight lines each with its own place and length */
        if (!line_add(pl, u64(o + 0x490), u32(o + 0x49c), u32(o + 0x4a0), 16, count, 2)) return 0;
        for (int i = 0; i < 4; i++)
            if (!line_add(pl, u64(o + 0x4a8 + 8 * i), u32(o + 0x4c8 + 4 * i), u32(o + 0x4d8 + 4 * i), 4, count, 2) ||
                !line_add(pl, u64(o + 0x520 + 8 * i), u32(o + 0x550 + 4 * i), u32(o + 0x540 + 4 * i), 4, count, 2))
                return 0;
    }
    return seg_add(pl, frame, 0x18, 0);
}
static void segs_copy(const Plan *pl, uint8_t *to) {
    for (int i = 0; i < pl->n; i++) memcpy(to, pl->s[i].p, pl->s[i].n), to += pl->s[i].n;
}
static void segs_restore(const Plan *pl, const uint8_t *from) {
    for (int i = 0; i < pl->n; i++) memcpy(pl->s[i].p, from, pl->s[i].n), from += pl->s[i].n;
}
/* the object's parameters: +0x2a0 .. +0x610 without the fields the routine itself writes */
static void params_copy(const uint8_t *o, uint8_t *to) {
    memcpy(to, o + PARAM_LO, PARAM_N);
    for (int i = 0; i < STATE_FIELDS; i++) memset(to + state_fields[i][0] - PARAM_LO, 0, state_fields[i][1]);
}
static int why_of(int status) {
    return status & REVERB_UNSUPPORTED ? WHY_UNSUPPORTED : status & REVERB_NONFINITE ? WHY_NONFINITE :
           status & REVERB_INVALID ? WHY_INVALID : WHY_BOUNDARY;
}

int hos_reverb_8372a5a0(Ctx *c, A64Fn lifted) {
    if (rv_mode < 0) rv_start();
    if (rv_mode == RV_OFF || rv_inside) return 0;
    if (c->fpcr != 0 || !(c->fpsr & 0x10)) return rv_count(WHY_FLOAT_MODE), 0;
    const uint32_t count = (uint32_t)c->x[3];
    if ((uint32_t)c->x[1] != 6 || (int32_t)count < 1) return rv_count(WHY_CHANNELS), 0;
    if (count > RV_MAX_COUNT) return rv_count(WHY_SIZE), 0;
    Plan pl;
    uint8_t *o = 0;
    if (!rv_plan(c, count, &pl, &o)) return rv_count(WHY_RANGE), 0;
    if (!o[0x2a0]) return rv_count(WHY_CHANNELS), 0;   /* (the effect is off: the routine returns at once) */
    ReverbMem m;
    static const uint64_t vec_at[6] = {REVERB_VEC0, REVERB_VEC1, REVERB_VEC2, REVERB_VEC3, REVERB_VEC4, REVERB_VEC5};
    m.base = (uint8_t *)GP(0);   /* (the guest window: an address is its low 32 bits from here, as the lifted code reads memory) */
    m.table = rv_range(REVERB_TABLE, 128 * 16), m.mono = rv_range(REVERB_MONO, 4);
    int ok = m.base && m.table && m.mono;
    for (int i = 0; i < 6; i++) m.vec[i] = rv_range(vec_at[i], 16), ok = ok && m.vec[i];
    if (!ok) return rv_count(WHY_RANGE), 0;
    if (rv_save_n < pl.bytes) {
        uint8_t *a = (uint8_t *)realloc(rv_save[0], pl.bytes), *b = a ? (uint8_t *)realloc(rv_save[1], pl.bytes) : 0;
        if (a) rv_save[0] = a;
        if (b) rv_save[1] = b;
        if (!a || !b) return rv_save_n = 0, rv_count(WHY_SIZE), 0;
        rv_save_n = pl.bytes;
    }
    uint8_t params[PARAM_N];
    if (rv_mode == RV_CHECK) params_copy(o, params);
    segs_copy(&pl, rv_save[0]);
    ReverbRegs r;
    memcpy(r.x, c->x, sizeof r.x), memcpy(r.v, c->vreg, sizeof r.v);
    int ufc = 0;
    const int status = reverb_run(&m, &r, count, !(c->fpsr & 8), &ufc);
    if (status) {
        segs_restore(&pl, rv_save[0]);
        return rv_count(why_of(status)), 0;
    }
    if (rv_mode == RV_CHECK) {
        segs_copy(&pl, rv_save[1]);
        segs_restore(&pl, rv_save[0]);
        const uint64_t fpsr = c->fpsr;
        rv_inside = 1;
        lifted(c);
        rv_inside = 0;
        uint8_t now[PARAM_N];
        params_copy(o, now);
        if (memcmp(now, params, PARAM_N)) {   /* (set by another thread between the two runs: neither a difference nor a pass) */
            static int told;
            if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) < 16)
                hos_log("reverb: f_8372a5a0 a parameter of object %#llx changed between the two runs: not compared (logged 16 "
                        "times at most; the count is in the reverb line)", (unsigned long long)c->x[0]);
            return rv_count(WHY_PARAMS), 1;
        }
        /* (the frame's three words are the hook's own in the other mode: not the kernel's, not compared; NZCV is not
           comparable, the lift keeps only the flags it needs) */
        const uint8_t *k = rv_save[1];
        int dm = 0, first = -1;
        for (int i = 0; i < pl.n - 1; i++) {
            if (memcmp(pl.s[i].p, k, pl.s[i].n)) dm++, first = first < 0 ? i : first;
            k += pl.s[i].n;
        }
        int dx = 0, dv = 0;
        for (int i = 1; i <= 18; i++) dx += i != 7 && c->x[i] != r.x[i];
        for (int i = 0; i < 25; i++) dv += (i < 8 || i > 15) && memcmp(c->vreg[i], r.v[i], 16);
        const int df = c->fpsr != (fpsr | (ufc ? 8u : 0u));
        if (dm || dx || dv || df) {
            hos_log("reverb: f_8372a5a0 DIFFERENT from the lifted routine: %d of %d blocks of memory (first %d: 0..6 the "
                    "object's state, 7..12 the six sample buffers, then the delay lines), %d x registers, %d v registers%s; "
                    "object %#llx, %u samples", dm, pl.n - 1, first, dx, dv, df ? ", FPSR" : "",
                    (unsigned long long)c->x[0], count);
            rv_count(WHY_DIFF);
        } else {
            rv_count(WHY_TAKEN);
        }
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    /* the frame the routine leaves below SP (x29, x30, x19 saved at SP-0x20: dead after the return, written all the same) */
    memcpy(pl.s[pl.n - 1].p, &c->x[29], 8), memcpy(pl.s[pl.n - 1].p + 8, &c->x[30], 8), memcpy(pl.s[pl.n - 1].p + 16, &c->x[19], 8);
    /* the pages marked as the lifted stores mark them: the sample buffers always; a stage's bytes when the stage ran
       (its byte set and the reverb not muted) */
    {
        const int on[3] = {1, o[0x300] && o[0x2a1] != 1, o[0x450] && o[0x2a1] != 1};
        for (int i = 0; i < pl.n - 1; i++)
            if (on[pl.s[i].stage]) HOS_WRITTEN(pl.s[i].p, pl.s[i].n);
    }
    for (int i = 1; i <= 18; i++)
        if (i != 7) c->x[i] = r.x[i];
    memcpy(c->vreg[0], r.v[0], 8 * 16), memcpy(c->vreg[16], r.v[16], 9 * 16);
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* (the loop's last SUBS x9, x9, #1 came to zero) */
    if (ufc) c->fpsr |= 8;
    rv_count(WHY_TAKEN);
    return 1;
}
