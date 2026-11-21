/* (longshot) Small float routines of the game's physics and actor loops answered natively, bit for bit (HOS_MATH), and the
   differential check that proves it in the game (HOS_MATH_CHECK).

   Ported from Hookshot's native engine (Hookshot commit 60a53da7, "A fork's native engine", by NotRexed; the engine comes
   from the HeyListen fork of Hookshot, GPL-3.0-or-later): host/hl_math.c (the units, the switches, the check and the
   counters), native/src/c/hl_math.cpp and native/include/hl/bridge/MathBridge.h (where each function's inputs are, read in
   place). The kernels are host/hos_math_kernels.c. Changes from Hookshot's: the entry gates are nx2/oot_patches.py's
   (patch_math_gates, on the supported build) rather than hashes of the lifted text; the unit Hookshot answers through a
   pointer (0x81a040bc: a64_lookup_replaced, which nothing in Hookshot's runtime calls) has a gate like the others; every
   byte the native path writes is marked for the GPU mirror with the lifted store's A64_MARK filter; the switches are read at the first call, after
   longshot_env.txt; Hookshot's subIntegrateLastStep check (0x8182dc20, nothing native there yet) is not ported.

   Units (names for HOS_MATH_UNITS):
     box     0x81a040bc  a body's world box from its oriented box (with 0x8170341c); also reached through Havok's shape table
     affine  0x80ba6d80  a centre / half-extents box under a 3x4 matrix
     verts   0x81746440  the box of a convex vertex set under a precise transform
     sphere  0x800a8400  a model's bounding sphere over its bones' spheres
     body    0x817d9d80  the per-body box update of the solver's last substep (verts, box and the segment's box inside); it
                         writes the body and appends stream records through pointers it computes
     relxf   0x817036a0  the placement of one precise transform relative to another (Havok's narrow phase), 80 bytes; from
                         HeyListen's relxf unit (commit 7412a10f, Sacrappy), in Hookshot since 732c2bd1 (NotRexed): run_n
     support 0x817472e0  the support point of a convex vertex set along a direction (the narrow phase's GSK); a 16-byte
                         answer (from HeyListen's Support.cpp, Sacrappy, as merged into Hookshot 732c2bd1: see run_support)
   A call goes native only in the translation's own native float state (RECOMP_FPX_OPEN: the guest FPCR has no bit but FZ
   set, round to nearest, and FPSR.IXC is set already) and when the kernel finds every value ordinary (hos_math_kernels.h);
   otherwise ("declined") the lifted function runs, as before. The native path leaves FPSR as it is: IXC is set, and the
   other flags (IOC, UFC, OFC, IDC) only the lifted function can raise, from lanes or conversions whose results it does not
   use or saturates; sticky, so the two differ only in which call raises one first.

     HOS_MATH unset / 1  every unit native (on by default)
     HOS_MATH=0          every call runs as lifted, as on main (also false, off, no)
     HOS_MATH_UNITS=affine,sphere   only these units (with HOS_MATH on, or with the check); "all": every unit
     HOS_MATH_CHECK=1    the differential check on every unit (or those of HOS_MATH_UNITS): each call computes the native answer
                         into scratch, then runs the lifted function for real and compares what it wrote. The game gets the
                         lifted results. Counts and the first mismatches, with their inputs and both outputs, go to the log
     HOS_MATH_LOG=1      the counters every 10 s and at the end (always with the check)

   The lifted code holds, at the head of each function, `if (__builtin_expect(hos_math_on_<addr>, 0) && hos_math_<addr>(c))
   return;`. hos_math_on_<addr> starts at 1 so that the first call reads the switches (the environment and
   longshot_env.txt are set by then: a constructor would run before the file is read) and leaves it 0 when the unit is
   off: then the gate costs one load and a branch not taken. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "hos_math_kernels.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOS_MATH_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   /* (nx2/oot_patches.py LIFE_BUILD_ID: the addresses' build) */
#define FPCR_FZ (1ull << 24)
#define FPSR_IXC 0x10ull
/* (the translation's own float gate, RECOMP_FPX_OPEN: FPCR at its default but FZ, the host's inhibit bit 32 included, and
   FPSR.IXC already set. With IXC set the native path leaves FPSR as it is and is right to: every value it answers for is
   one whose only Arm flag would be IXC. Hookshot's answered without IXC and set it, a flag the game had not raised) */
#define FP_OPEN(c) (((c)->fpsr & FPSR_IXC) && !((c)->fpcr & ~FPCR_FZ))
#define BOX_BIAS_PTR 0x84ca4680ULL      /* (a global pointer: 0x81a040bc adds the two floats at its +80 to every extent) */
#define VERTEX_START 0x83eb0c20ULL      /* (the starting bound 0x81746440 loads: Havok's large float in four lanes) */
#define SHAPE_TABLE_PTR 0x84ca78c8ULL   /* (a pointer to the pointer to the shape-type table: 512-byte entries, box function at +24) */
#define CONVEX_BOX_FN 0x8173e2acULL
#define SEGMENT_BOX_FN 0x8174bb00ULL    /* (a two-vertex convex: the box of the segment plus the radius) */
#define LOG_FIRST 10
#define SNAP 512
#define SPANS 6
#define OTHER_SHAPES 8

/* the gates' switches (nx2/oot_patches.py MATH_GATES): 1 until the first call has read the switches */
volatile int hos_math_on_81a040bc = 1, hos_math_on_80ba6d80 = 1, hos_math_on_81746440 = 1, hos_math_on_800a8400 = 1,
             hos_math_on_817d9d80 = 1;
volatile int hos_math_on_817036a0 = 1;   /* (relxf) */
volatile int hos_math_on_817472e0 = 1;   /* (support) */

typedef struct { uint64_t at; uint32_t n; } Span;   /* guest bytes a call reads, logged with a mismatch */

static const char *const why_name[HOS_MATH_WHYS] = {"none", "input-nan-inf", "input-subnormal", "sum-tiny", "sum-overflow",
                                                    "mul-underflow", "mul-overflow", "fma-midpoint", "fma-range", "div-range",
                                                    "sqrt-range", "narrow-tiny", "narrow-overflow"};
static const char *const body_decline_name[HOS_MATH_BODY_DECLINES] = {"none", "values", "shape", "cast", "no-ctx", "block-full"};

typedef struct Unit {
    const char *name;
    uint64_t guest;
    int (*native)(const Ctx *c, void *out);   /* the 32-byte answer into out: 1, or 0 when the kernel declines */
    uint64_t (*out_at)(const Ctx *c);          /* where the function writes its 32 bytes */
    int (*inputs)(const Ctx *c, Span *s);      /* what it reads (at most SPANS ranges), for the check's log */
    volatile int *gate;
    A64Fn lifted;
    int native_on, check_on;
    int64_t calls, answered, declined_fpcr, declined_inputs, compared, mismatches, fpsr_differs;
    int64_t why[HOS_MATH_WHYS];             /* declined by the value rules: which rule */
    int64_t body[HOS_MATH_BODY_DECLINES];   /* (body) declined, by reason */
    int64_t other_fn[OTHER_SHAPES][2];      /* (body) shape box functions not answered: address, calls */
    int fpcr_or, fpcr_and, logged, why_logged;
} Unit;

#define ADD(p, v) __atomic_fetch_add((p), (v), __ATOMIC_RELAXED)
/* (the counters only when they are logged: six worker threads adding to one unit's counters on every call would move
   its cache line between their cores, as the job dispatcher's page marks do) */
#define COUNT(p) do { if (log_on) ADD((p), 1); } while (0)

/* ---- where each unit's inputs and output are as the function receives them (MathBridge.h's offsets) ---- */
/* 0x81a040bc: x0 the body (radius at +104, frame at +128), x1 the precise transform, x2 the box */
static int box_native(const Ctx *c, void *out) {
    const uint8_t *body = (const uint8_t *)GP(c->x[0]);
    const float *bias = (const float *)GP(G64(BOX_BIAS_PTR) + 80);
    float radius;
    memcpy(&radius, body + 104, 4);
    HosMathBox box;
    if (!hos_math_oriented_box_box((const HosMathXf *)GP(c->x[1]), (const float (*)[4])(body + 128), radius, bias, &box)) return 0;
    memcpy(out, &box, 32);
    return 1;
}
static uint64_t box_out(const Ctx *c) { return c->x[2]; }
static int box_inputs(const Ctx *c, Span *s) {
    s[0] = (Span){c->x[0] + 104, 4};
    s[1] = (Span){c->x[0] + 128, 64};
    s[2] = (Span){c->x[1], 76};
    s[3] = (Span){G64(BOX_BIAS_PTR) + 80, 8};
    return 4;
}

/* 0x80ba6d80: x0 the box out, x1 centre and half extents (6 floats), x2 the matrix's four columns */
static int affine_native(const Ctx *c, void *out) {
    float ce[6], m[4][4];
    memcpy(ce, GP(c->x[1]), sizeof ce);
    memcpy(m, GP(c->x[2]), sizeof m);
    HosMathBox box;
    if (!hos_math_affine_box(ce, (const float (*)[4])m, &box)) return 0;
    memcpy(out, &box, 32);
    return 1;
}
static uint64_t affine_out(const Ctx *c) { return c->x[0]; }
static int affine_inputs(const Ctx *c, Span *s) {
    s[0] = (Span){c->x[1], 24};
    s[1] = (Span){c->x[2], 64};
    return 2;
}

/* 0x81746440: x0 the vertex array's header (Havok's relative array: a signed offset from the header to the first vertex, 0
   for none, then the count), x1 the precise transform, x2 the box */
static int verts_native(const Ctx *c, void *out) {
    const uint8_t *array = (const uint8_t *)GP(c->x[0]);
    int32_t off, n;
    memcpy(&off, array, 4);
    memcpy(&n, array + 4, 4);
    if (off == 0 && n != 0) return 0;   /* (no array: the guest then walks from address 0, so only a count of 0 is answered) */
    HosMathBox box;
    if (!hos_math_vertex_set_box((const float *)GP(c->x[0] + (int64_t)off), n, (const HosMathXf *)GP(c->x[1]),
                                 (const float *)GP(VERTEX_START), &box))
        return 0;
    memcpy(out, &box, 32);
    return 1;
}
static uint64_t verts_out(const Ctx *c) { return c->x[2]; }
static int verts_inputs(const Ctx *c, Span *s) {
    const int32_t off = (int32_t)G32(c->x[0]), n = (int32_t)G32(c->x[0] + 4);
    s[0] = (Span){c->x[0], 8};
    s[1] = (Span){c->x[1], 76};
    s[2] = (Span){VERTEX_START, 16};
    s[3] = (Span){c->x[0] + (int64_t)off, off && n > 0 ? (uint32_t)(n < 32 ? n : 32) * 12 : 0};
    return 4;
}

/* 0x800a8400: x0 the bounds object (+0 its descriptor, +56 its sphere record or 0), x1 the object holding the bone palette
   (+32: 64-byte matrices). The descriptor: +32 the 16-bit palette index of each sphere (several), +64 the 16-byte local
   spheres, +84 the one index (one), +88 the count, +90 whether there are several. When a sphere replaces the record whole
   the function copies 32 bytes from its own frame, the last 12 of which it never wrote: what lay at SP - 28 at the call */
#define SPHERE_STALE_BELOW_SP 28
static int sphere_native(const Ctx *c, void *out) {
    const uint64_t bounds = c->x[0], rec = G64(bounds + 56);
    if (!rec) return 0;
    const uint64_t d = G64(bounds);
    const uint8_t multi = *(const uint8_t *)GP(d + 90);
    uint16_t count;
    memcpy(&count, GP(d + 88), 2);
    const uint16_t *bone = multi ? (const uint16_t *)GP(G64(d + 32)) : (const uint16_t *)GP(d + 84);
    const int n = multi && count >= 2 ? count : 1;
    HosMathSphere s;
    memcpy(&s, out, 32);
    if (!hos_math_model_sphere((const float (*)[4])GP(G64(d + 64)), bone, n, (const float (*)[4][4])GP(G64(c->x[1] + 32)),
                               (const uint8_t *)GP(c->x[31] - SPHERE_STALE_BELOW_SP), &s))
        return 0;
    memcpy(out, &s, 32);
    return 1;
}
static uint64_t sphere_out(const Ctx *c) { return G64(c->x[0] + 56); }
static int sphere_inputs(const Ctx *c, Span *s) {
    const uint64_t d = G64(c->x[0]);
    s[0] = (Span){c->x[0], 64};
    s[1] = (Span){d, 96};
    s[2] = (Span){G64(d + 64), 8 * 16};
    s[3] = (Span){G64(c->x[0] + 56), 32};
    s[4] = (Span){c->x[31] - 28, 12};
    s[5] = (Span){c->x[1] + 32, 8};
    return 6;
}

/* 0x817036a0 (relxf): x1 the transform a, x2 the transform b (76 bytes each), x0 the 80-byte result. The guest stores the
   result's zero word (+76) first and everything else after its last read, so a result over an input is exact (the kernel
   reads all before it writes) unless that zero word lands on bytes it reads: then it is left to the lifted function */
#define RELXF_OUT 80
static int relxf_native(const Ctx *c, void *out) {
    const uint64_t zero_at = c->x[0] + 76;
    for (int i = 1; i <= 2; i++)
        if (zero_at + 4 > c->x[i] && zero_at < c->x[i] + 76) return 0;
    HosMathXf a, b;
    memcpy(&a, GP(c->x[1]), sizeof a);
    memcpy(&b, GP(c->x[2]), sizeof b);
    HosMathRelXf r;
    if (!hos_math_relative_transform(&a, &b, &r)) return 0;
    memcpy(out, &r, RELXF_OUT);
    return 1;
}
static uint64_t relxf_out(const Ctx *c) { return c->x[0]; }
static int relxf_inputs(const Ctx *c, Span *s) {
    s[0] = (Span){c->x[1], 76};
    s[1] = (Span){c->x[2], 76};
    return 2;
}

/* 0x817472e0: x0 the vertex array's header (Havok's relative array, as for verts), x1 the direction (4 floats, w not used),
   x2 the 16-byte answer. The constants the function reads from its module's data are read where it reads them, at each
   call (the kernel assumes none of them; they are the image's .rodata, the two pointers .data) */
#define SUPPORT_JUMP 0x83eb4560ULL       /* (four bytes: the case by n & 3) */
#define SUPPORT_SELECT 0x83eb09b0ULL     /* (eight bytes: the three-vertex case's mask to index) */
#define SUPPORT_PAD_PTR 0x84ca4680ULL    /* (a pointer to a block holding the two-vertex case's padding float at +0x30) */
#define SUPPORT_LANES_PTR 0x84cb8120ULL  /* (a pointer to a block holding the rounds' step at +0x40 and lane indices at +0x50) */
#define SUPPORT_LANES 0x83eb08c0ULL      /* (that block as the cases' starts address it themselves, by adrp: the rounds read the
                                            indices through the pointer and the starts read them here, so the native path,
                                            which has one set, answers only while the pointer holds this block) */
static int support_native(const Ctx *c, uint8_t out[16]) {
    const uint64_t set = c->x[0];
    int32_t off, n;
    memcpy(&off, GP(set), 4);
    memcpy(&n, GP(set + 4), 4);
    if (off == 0 || n < 1) return 0;   /* (no array: the guest reads from address 0; no vertex: it reads four past the end) */
    if (G64(SUPPORT_LANES_PTR) != SUPPORT_LANES) return 0;
    HosMathSupportTables t;
    memcpy(t.jump, GP(SUPPORT_JUMP), 4);
    memcpy(t.select, GP(SUPPORT_SELECT), 8);
    memcpy(&t.pad, GP(G64(SUPPORT_PAD_PTR) + 0x30), 4);
    memcpy(t.step, GP(SUPPORT_LANES + 0x40), 16);
    memcpy(t.index, GP(SUPPORT_LANES + 0x50), 16);
    float dir[4];
    memcpy(dir, GP(c->x[1]), 16);
    return hos_math_support_point((const uint8_t *)GP(set + (int64_t)off), n, dir, &t, out);
}
static int support_inputs(const Ctx *c, Span *s) {
    const int32_t off = (int32_t)G32(c->x[0]), n = (int32_t)G32(c->x[0] + 4);
    s[0] = (Span){c->x[0], 8};
    s[1] = (Span){c->x[1], 16};
    s[2] = (Span){c->x[0] + (int64_t)off, off && n > 0 ? (uint32_t)(n < 32 ? n : 32) * 12 : 0};
    return 3;
}

enum { U_BOX, U_AFFINE, U_VERTS, U_SPHERE, U_BODY, U_RELXF, U_SUPPORT, UNITS };
static Unit units[UNITS] = {
    [U_BOX] = {.name = "box", .guest = 0x81a040bcULL, .native = box_native, .out_at = box_out, .inputs = box_inputs,
               .gate = &hos_math_on_81a040bc},
    [U_AFFINE] = {.name = "affine", .guest = 0x80ba6d80ULL, .native = affine_native, .out_at = affine_out,
                  .inputs = affine_inputs, .gate = &hos_math_on_80ba6d80},
    [U_VERTS] = {.name = "verts", .guest = 0x81746440ULL, .native = verts_native, .out_at = verts_out, .inputs = verts_inputs,
                 .gate = &hos_math_on_81746440},
    [U_SPHERE] = {.name = "sphere", .guest = 0x800a8400ULL, .native = sphere_native, .out_at = sphere_out,
                  .inputs = sphere_inputs, .gate = &hos_math_on_800a8400},
    [U_BODY] = {.name = "body", .guest = 0x817d9d80ULL, .gate = &hos_math_on_817d9d80},   /* (run_body below) */
    [U_RELXF] = {.name = "relxf", .guest = 0x817036a0ULL, .native = relxf_native, .out_at = relxf_out, .inputs = relxf_inputs,
                 .gate = &hos_math_on_817036a0},   /* (run_n below: 80 bytes) */
    [U_SUPPORT] = {.name = "support", .guest = 0x817472e0ULL, .inputs = support_inputs, .gate = &hos_math_on_817472e0},
                                                                                       /* (run_support below) */
};

/* ---- switches ---- */
static int mode, check, log_on;
static char chosen[256];   /* HOS_MATH_UNITS */

static int listed(const char *list, const char *name) {
    if (!strcmp(list, "all")) return 1;
    const size_t n = strlen(name);
    for (const char *p = list; *p;) {
        while (*p == ',' || *p == ' ') p++;
        size_t k = 0;
        while (p[k] && p[k] != ',' && p[k] != ' ') k++;
        if (k == n) {
            size_t i = 0;
            while (i < n && (p[i] | 0x20) == name[i]) i++;
            if (i == n) return 1;
        }
        p += k;
    }
    return 0;
}

static void report_at_exit(void);
static int started;   /* 0: not yet, 2: being done, 1: done */
/* (from any thread: the first calls of several threads wait for one to read the switches) */
static void start(void) {
    for (;;) {
        int s = __atomic_load_n(&started, __ATOMIC_ACQUIRE);
        if (s == 1) return;
        int zero = 0;
        if (s == 0 && __atomic_compare_exchange_n(&started, &zero, 2, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
    }
    mode = env_on_or("HOS_MATH", 1);
    check = env_on("HOS_MATH_CHECK");
    log_on = check || env_on("HOS_MATH_LOG");
    const char *e = getenv("HOS_MATH_UNITS");
    snprintf(chosen, sizeof chosen, "%s", e ? e : "");
    const int supported = !strcmp(hos_main_build_id, HOS_MATH_BUILD);
    char line[512];
    int n = snprintf(line, sizeof line, "math:");
    int any = 0;
    for (int i = 0; i < UNITS; i++) {
        Unit *u = &units[i];
        u->check_on = check && (!chosen[0] || listed(chosen, u->name));
        u->native_on = !check && mode && (!chosen[0] || listed(chosen, u->name));
        u->fpcr_and = -1;
        if (!supported || !(u->lifted = a64_lookup(u->guest))) u->native_on = u->check_on = 0;
        any |= u->native_on || u->check_on;
        if (n < (int)sizeof line)
            n += snprintf(line + n, sizeof line - n, " %s %s;", u->name, u->check_on ? "checked" : u->native_on ? "native" : "off");
    }
    if (any || mode || check) {
        if (!supported) snprintf(line + n, sizeof line - n, " (not the build the addresses are of: %s)", hos_main_build_id);
        else snprintf(line + n, sizeof line - n, " (HOS_MATH%s%s%s%s)",
                      !getenv("HOS_MATH") ? ", on by default; =0 runs them lifted" : mode ? "=1" : "=0",
                      check ? ", HOS_MATH_CHECK" : "", chosen[0] ? ", units " : "", chosen);
        hos_log("%s", line);
    }
    if (log_on && any) atexit(report_at_exit);
    for (int i = 0; i < UNITS; i++) *units[i].gate = units[i].native_on || units[i].check_on;
    __atomic_store_n(&started, 1, __ATOMIC_RELEASE);
}

/* ---- the counters ---- */
static void report(int force) {
    static int64_t last;
    const int64_t now = hos_now_ns();
    int64_t was = __atomic_load_n(&last, __ATOMIC_RELAXED);
    if (!force && (now - was < 10000000000LL ||
                   !__atomic_compare_exchange_n(&last, &was, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)))
        return;
    for (int i = 0; i < UNITS; i++) {
        const Unit *u = &units[i];
        if (!u->calls) continue;
        hos_log("math: %s: calls %lld native %lld declined %lld (float state %lld, inputs %lld) compared %lld mismatches %lld "
                "fpsr-differs %lld; fpcr bits in every call %#x, in some %#x",
                u->name, (long long)u->calls, (long long)u->answered, (long long)(u->declined_fpcr + u->declined_inputs),
                (long long)u->declined_fpcr, (long long)u->declined_inputs, (long long)u->compared, (long long)u->mismatches,
                (long long)u->fpsr_differs, (unsigned)u->fpcr_and, (unsigned)u->fpcr_or);
        char line[640];
        int n = 0;
        for (int w = 1; w < HOS_MATH_WHYS && n < 560; w++)
            if (u->why[w]) n += snprintf(line + n, sizeof line - n, " %s %lld", why_name[w], (long long)u->why[w]);
        if (n) hos_log("math: %s: declined by rule:%s", u->name, line);
        n = 0;
        for (int w = 1; w < HOS_MATH_BODY_DECLINES; w++)
            if (u->body[w]) n += snprintf(line + n, sizeof line - n, " %s %lld", body_decline_name[w], (long long)u->body[w]);
        for (int k = 0; k < OTHER_SHAPES && n < 500; k++)
            if (u->other_fn[k][0])
                n += snprintf(line + n, sizeof line - n, "%s %#llx x%lld", k ? "," : "; other shape functions",
                              (unsigned long long)u->other_fn[k][0], (long long)u->other_fn[k][1]);
        if (n) hos_log("math: %s: declined:%s", u->name, line);
    }
}
static void report_at_exit(void) { report(1); }

/* the value rule a kernel gave up on, counted (the first few logged with the operation's values) */
static void count_why(Unit *u) {
    uint64_t v[3];
    const int w = hos_math_last_why(v);
    if (w <= 0 || w >= HOS_MATH_WHYS) return;
    ADD(&u->why[w], 1);
    if (ADD(&u->why_logged, 1) < 8)
        hos_log("math: %s declined: %s, operands %#llx %#llx result %#llx", u->name, why_name[w], (unsigned long long)v[0],
                (unsigned long long)v[1], (unsigned long long)v[2]);
}

static void hex(char *to, size_t cap, const uint8_t *p, size_t n) {
    size_t at = 0;
    for (size_t i = 0; i < n && at + 3 < cap; i++) at += snprintf(to + at, cap - at, "%s%02x", i && !(i & 3) ? " " : "", p[i]);
    to[at] = 0;
}

static void counted(Unit *u, const Ctx *c) {
    if (!log_on) return;
    ADD(&u->calls, 1);
    __atomic_fetch_or(&u->fpcr_or, (int)c->fpcr, __ATOMIC_RELAXED);
    __atomic_fetch_and(&u->fpcr_and, (int)c->fpcr, __ATOMIC_RELAXED);
    if (log_on) report(0);
}

/* ---- one call ---- */
static _Thread_local int bypass;   /* the check is running the lifted function on this thread: the gates say 0 */

/* The check: the native answer computed (mine), the lifted function run for real, the 32 bytes at out compared. */
static void compare(Unit *u, Ctx *c, uint64_t out, const uint8_t mine[32]) {
    Span s[SPANS];
    uint8_t in[SNAP];
    int ns = 0;
    size_t used = 0;
    if (__atomic_load_n(&u->logged, __ATOMIC_RELAXED) < LOG_FIRST) {   /* (the inputs as they were, should this call mismatch) */
        ns = u->inputs(c, s);
        for (int i = 0; i < ns; i++) {
            if (used + s[i].n > SNAP) s[i].n = (uint32_t)(SNAP - used);
            memcpy(in + used, GP(s[i].at), s[i].n);
            used += s[i].n;
        }
    }
    const uint64_t fpcr = c->fpcr, fpsr = c->fpsr;
    bypass = 1;
    u->lifted(c);
    bypass = 0;
    ADD(&u->compared, 1);
    if (c->fpsr != fpsr) ADD(&u->fpsr_differs, 1);   /* (a flag the lifted function raised and the native path would not) */
    const uint8_t *theirs = (const uint8_t *)GP(out);
    if (!memcmp(theirs, mine, 32)) return;
    ADD(&u->mismatches, 1);
    if (!ns || ADD(&u->logged, 1) >= LOG_FIRST) return;
    char a[128], b[128], h[1400];
    hex(a, sizeof a, theirs, 32);
    hex(b, sizeof b, mine, 32);
    hos_log("math: %s MISMATCH at out %#llx, fpcr %#llx: lifted %s / native %s", u->name, (unsigned long long)out,
            (unsigned long long)fpcr, a, b);
    used = 0;
    for (int i = 0; i < ns; i++) {
        hex(h, sizeof h, in + used, s[i].n);
        hos_log("math: %s   input %d at %#llx: %s", u->name, i, (unsigned long long)s[i].at, h);
        used += s[i].n;
    }
}

/* 1 when the call was answered (natively, or by the check's run of the lifted function); 0: run the lifted function */
static int run(Unit *u, Ctx *c) {
    if (bypass) return 0;
    /* (the unit's state is tested after start(): a thread that read the gate's switch before another thread's start() turned
       the unit off must not go on) */
    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE) != 1) start();
    if (!u->native_on && !u->check_on) return 0;
    counted(u, c);
    /* (the scratch starts as the guest's 32 bytes: a kernel that writes part of them leaves the rest as they are) */
    const uint64_t out = u->out_at(c);
    uint8_t mine[32];
    if (!FP_OPEN(c)) {
        COUNT(&u->declined_fpcr);
        return 0;
    }
    if (!out || (memcpy(mine, GP(out), 32), !u->native(c, mine))) {
        COUNT(&u->declined_inputs);
        if (log_on) count_why(u);
        return 0;
    }
    if (u->check_on) {
        compare(u, c, out, mine);
        return 1;
    }
    memcpy(GP(out), mine, 32);
    A64_MARK(out, 32);
    COUNT(&u->answered);
    return 1;
}

/* ---- body: 0x817d9d80, the per-body box update of the last substep ----
   Called once per body by 0x8182dc20 with x0 the simulation thread's context (0: none), x1 the motion, x2 the solver's
   record, x3 a box (min 4, max 4 floats), x4 the body, x5 the motion state. It writes the body (its transform, quantised
   speeds, flags and stored box) and appends records to the thread's stream blocks, through pointers it computes: the
   kernel makes a plan (what the function would leave), which the native run writes and the check compares, byte for byte,
   after running the lifted function: the body's 192 bytes, the moved-bodies block's header word, and each record and header
   the plan appends. The shape's own box is reached through the shape-type table; the kernel answers the three shapes whose
   box functions it has (the convex vertex set through 0x8173e2ac, the oriented box, the segment) and declines the others.
   The thread context: the moved-bodies stream's current block at +1568, the second stream's index holder at +1888 (a
   signed byte at its +677) and its array of 80-byte entries at +1896 (the entry's writer at +32, whose first word is the
   block). A block's header word: bytes used in the low half (records from +32), records in the high half. */
typedef struct {
    uint64_t block;            /* guest address of the block */
    HosMathAppend a;
} Append;
typedef struct {
    HosMathBodyOut out;
    Append add[2];
    int appends;
} BodyPlan;

static int shape_kind(Unit *u, uint64_t body) {
    if ((*(const uint8_t *)GP(body + 140)) & 8) return 0;   /* (the inline path: no table) */
    const uint64_t shape = G64(body + 120);
    const uint64_t fn = G64(G64(G64(SHAPE_TABLE_PTR)) + ((uint64_t)(*(const uint8_t *)GP(shape + 24)) << 9) + 24);
    if (fn == CONVEX_BOX_FN) return 1;
    if (fn == units[U_BOX].guest) return 2;
    if (fn == SEGMENT_BOX_FN) return 3;
    for (int k = 0; log_on && k < OTHER_SHAPES; k++) {   /* (counted for the log: which functions the kernel leaves) */
        int64_t zero = 0;
        if (__atomic_compare_exchange_n(&u->other_fn[k][0], &zero, (int64_t)fn, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) ||
            (uint64_t)zero == fn) {
            ADD(&u->other_fn[k][1], 1);
            break;
        }
    }
    return 0;
}

/* the kernel's inputs read in place; 0 with *why when it declines */
static int body_plan(Unit *u, const Ctx *c, BodyPlan *plan, int *why) {
    const uint64_t ctx = c->x[0], motion = c->x[1], record = c->x[2], prev = c->x[3], body = c->x[4], state = c->x[5];
    const uint64_t global = G64(BOX_BIAS_PTR);
    HosMathBodyIn in;
    memcpy(&in.body, GP(body), sizeof in.body);
    const uint8_t *m = (const uint8_t *)GP(motion);
    memcpy(in.m48, m + 48, 8);
    memcpy(in.m64, m + 64, 8);
    memcpy(&in.m80, m + 80, 4);
    memcpy(in.m96, m + 96, 8);
    memcpy(in.m104, m + 104, 8);
    memcpy(in.m120, m + 120, 8);
    memcpy(&in.r76, GP(record + 76), 4);
    memcpy(&in.r32, GP(record + 32), 4);
    memcpy(in.prev, GP(prev), sizeof in.prev);
    const uint8_t *s = (const uint8_t *)GP(state);
    memcpy(in.orient, s, sizeof in.orient);
    memcpy(in.com, s + 16, sizeof in.com);
    memcpy(in.s40, s + 40, sizeof in.s40);
    const uint8_t *g = (const uint8_t *)GP(global);
    memcpy(in.g80, g + 80, 16);
    memcpy(in.g96, g + 96, 8);
    memcpy(in.g336, g + 336, 8);
    memcpy(in.g512, g + 512, 8);
    memcpy(in.g640, g + 640, 8);
    in.shape_kind = shape_kind(u, body);
    in.vertices = NULL;
    in.vertex_count = 0;
    in.box_frame = NULL;
    in.convex_radius = in.box_radius = 0.0f;
    in.radius_scale = 0;
    in.vertex_start = (const float *)GP(VERTEX_START);
    const uint64_t shape = in.body.shape;
    if (!(in.body.flags140 & 8) && in.shape_kind) {
        const uint8_t *sh = (const uint8_t *)GP(shape);
        int32_t off, count;
        memcpy(&off, sh + 56, 4);
        memcpy(&count, sh + 60, 4);
        if (in.shape_kind == 3) {   /* (the segment's two vertices are read whatever the array's count) */
            if (off == 0) {
                *why = HOS_MATH_BODY_SHAPE;
                return 0;
            }
            in.vertices = (const float *)GP(shape + 56 + (int64_t)off);
            memcpy(&in.convex_radius, sh + 104, 4);
        } else if (in.shape_kind == 1) {
            /* (an offset of 0 means no array: only a count of 0 is answered, as verts_native) */
            if (off == 0 && count != 0) {
                *why = HOS_MATH_BODY_SHAPE;
                return 0;
            }
            in.vertices = (const float *)GP(shape + 56 + (int64_t)off);
            in.vertex_count = count;
            memcpy(&in.convex_radius, sh + 104, 4);
            memcpy(&in.radius_scale, sh + 108, 2);
        } else {
            in.box_frame = (const float *)(sh + 128);
            memcpy(&in.box_radius, sh + 104, 4);
        }
    }
    /* the streams */
    uint64_t block1 = 0, block2 = 0;
    in.has_ctx = ctx != 0;
    in.has_stream2 = in.same_block = 0;
    in.header1 = in.header2 = 0;
    if (in.has_ctx) {
        block1 = G64(ctx + 1568);
        in.header1 = G32(block1);
        const uint64_t holder = G64(ctx + 1888), entries = G64(ctx + 1896);
        const int64_t index = (int8_t)*(const uint8_t *)GP(holder + 677);
        if (index != -1 && entries) {
            const uint64_t writer = G64(entries + (uint64_t)(int64_t)(int32_t)((int32_t)index * 80) + 32);
            block2 = G64(writer);
            in.has_stream2 = 1;
            in.header2 = G32(block2);
            in.same_block = block2 == block1;
        }
    }
    if (!hos_math_body_box_update(&in, &plan->out, why)) return 0;
    plan->appends = 0;
    if (plan->out.append1) plan->add[plan->appends++] = (Append){block1, plan->out.add1};
    if (plan->out.append2) plan->add[plan->appends++] = (Append){block2, plan->out.add2};
    return 1;
}

static void body_mismatch(Unit *u, const Ctx *in, const char *what, const uint8_t *theirs, const uint8_t *mine, int n,
                          const uint8_t *before) {
    ADD(&u->mismatches, 1);
    if (ADD(&u->logged, 1) >= LOG_FIRST) return;
    char a[400], b[400], h[400];
    for (int off = 0; off < n; off += 64) {
        const int k = n - off < 64 ? n - off : 64;
        if (!memcmp(theirs + off, mine + off, k)) continue;
        hex(a, sizeof a, theirs + off, k);
        hex(b, sizeof b, mine + off, k);
        hos_log("math: body MISMATCH %s +%d, fpcr %#llx: lifted %s / native %s", what, off, (unsigned long long)in->fpcr, a, b);
        if (before) {
            hex(h, sizeof h, before + off, k);
            hos_log("math: body   before %s", h);
        }
    }
}

static int run_body(Unit *u, Ctx *c) {
    if (bypass) return 0;
    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE) != 1) start();
    if (!u->native_on && !u->check_on) return 0;
    counted(u, c);
    if (!FP_OPEN(c)) {
        COUNT(&u->declined_fpcr);
        return 0;
    }
    static _Thread_local BodyPlan plan;
    int why = HOS_MATH_BODY_NONE;
    if (!body_plan(u, c, &plan, &why)) {
        COUNT(&u->declined_inputs);
        if (why > 0 && why < HOS_MATH_BODY_DECLINES) COUNT(&u->body[why]);
        if (why == HOS_MATH_BODY_VALUES && log_on) count_why(u);
        return 0;
    }
    uint8_t *body = (uint8_t *)GP(c->x[4]);
    if (u->check_on) {
        uint8_t before[192];
        memcpy(before, body, 192);
        const uint64_t block1 = c->x[0] ? G64(c->x[0] + 1568) : 0;
        uint32_t want1 = block1 ? G32(block1) : 0;
        for (int i = 0; i < plan.appends; i++)
            if (plan.add[i].block == block1) want1 = plan.add[i].a.header;
        const uint64_t fpsr = c->fpsr;
        bypass = 1;
        u->lifted(c);
        bypass = 0;
        ADD(&u->compared, 1);
        if (c->fpsr != fpsr) ADD(&u->fpsr_differs, 1);
        const uint8_t *mine = (const uint8_t *)&plan.out.body;
        if (memcmp(body, mine, 192)) body_mismatch(u, c, "body", body, mine, 192, before);
        else if (block1 && G32(block1) != want1) {
            const uint32_t got = G32(block1);
            body_mismatch(u, c, "block header", (const uint8_t *)&got, (const uint8_t *)&want1, 4, NULL);
        } else
            for (int i = 0; i < plan.appends; i++) {
                const Append *a = &plan.add[i];
                const uint8_t *at = (const uint8_t *)GP(a->block);
                if (G32(a->block) != a->a.header || memcmp(at + a->a.at, a->a.rec, a->a.len)) {
                    uint8_t m[20], t[20];
                    memcpy(m, &a->a.header, 4);
                    memcpy(m + 4, a->a.rec, 16);
                    memcpy(t, at, 4);
                    memcpy(t + 4, at + a->a.at, 16);
                    body_mismatch(u, c, i ? "append 2" : "append 1", t, m, 4 + (int)a->a.len, NULL);
                    break;
                }
            }
        return 1;
    }
    const uint8_t *mine = (const uint8_t *)&plan.out.body;
    for (int i = 0; i < 192;) {   /* (the bytes the function stores, in runs) */
        if (!plan.out.written[i]) {
            i++;
            continue;
        }
        int j = i;
        while (j < 192 && plan.out.written[j]) j++;
        memcpy(body + i, mine + i, j - i);
        A64_MARK(c->x[4] + (uint64_t)i, j - i);
        i = j;
    }
    for (int i = 0; i < plan.appends; i++) {
        const Append *a = &plan.add[i];
        uint8_t *at = (uint8_t *)GP(a->block);
        memcpy(at + a->a.at, a->a.rec, a->a.len);
        memcpy(at, &a->a.header, 4);
        A64_MARK(a->block + a->a.at, a->a.len);
        A64_MARK(a->block, 4);
    }
    COUNT(&u->answered);
    return 1;
}

/* ---- the gates (nx2/oot_patches.py MATH_GATES): the function's arguments are in c as at its entry; 1 with its results in
   c and memory when answered, 0 to run the lifted function ---- */
int hos_math_81a040bc(Ctx *c) { return run(&units[U_BOX], c); }
int hos_math_80ba6d80(Ctx *c) { return run(&units[U_AFFINE], c); }
int hos_math_81746440(Ctx *c) { return run(&units[U_VERTS], c); }
int hos_math_800a8400(Ctx *c) { return run(&units[U_SPHERE], c); }
int hos_math_817d9d80(Ctx *c) { return run_body(&units[U_BODY], c); }

/* ---- a unit whose function writes another size than 32 bytes at out (relxf: 80): run and compare as above, with the
   length given. Kept apart from run() and compare() so that each unit added to this module merges on its own; they are the
   same steps (the float gate, the kernel into scratch, the check's lifted run, the marks) ---- */
#define OUT_MAX 128
static void compare_n(Unit *u, Ctx *c, uint64_t out, const uint8_t *mine, int len) {
    Span s[SPANS];
    uint8_t in[SNAP];
    int ns = 0;
    size_t used = 0;
    if (__atomic_load_n(&u->logged, __ATOMIC_RELAXED) < LOG_FIRST) {
        ns = u->inputs(c, s);
        for (int i = 0; i < ns; i++) {
            if (used + s[i].n > SNAP) s[i].n = (uint32_t)(SNAP - used);
            memcpy(in + used, GP(s[i].at), s[i].n);
            used += s[i].n;
        }
    }
    const uint64_t fpcr = c->fpcr, fpsr = c->fpsr;
    bypass = 1;
    u->lifted(c);
    bypass = 0;
    ADD(&u->compared, 1);
    if (c->fpsr != fpsr) ADD(&u->fpsr_differs, 1);
    const uint8_t *theirs = (const uint8_t *)GP(out);
    if (!memcmp(theirs, mine, len)) return;
    ADD(&u->mismatches, 1);
    if (!ns || ADD(&u->logged, 1) >= LOG_FIRST) return;
    char a[400], b[400], h[1400];
    hex(a, sizeof a, theirs, len);
    hex(b, sizeof b, mine, len);
    hos_log("math: %s MISMATCH at out %#llx, fpcr %#llx: lifted %s / native %s", u->name, (unsigned long long)out,
            (unsigned long long)fpcr, a, b);
    used = 0;
    for (int i = 0; i < ns; i++) {
        hex(h, sizeof h, in + used, s[i].n);
        hos_log("math: %s   input %d at %#llx: %s", u->name, i, (unsigned long long)s[i].at, h);
        used += s[i].n;
    }
}

static int run_n(Unit *u, Ctx *c, int len) {
    if (bypass) return 0;
    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE) != 1) start();
    if (!u->native_on && !u->check_on) return 0;
    counted(u, c);
    const uint64_t out = u->out_at(c);
    uint8_t mine[OUT_MAX];
    if (!FP_OPEN(c)) {
        COUNT(&u->declined_fpcr);
        return 0;
    }
    if (!out || len > OUT_MAX || (memcpy(mine, GP(out), len), !u->native(c, mine))) {
        COUNT(&u->declined_inputs);
        if (log_on) count_why(u);
        return 0;
    }
    if (u->check_on) {
        compare_n(u, c, out, mine, len);
        return 1;
    }
    memcpy(GP(out), mine, len);
    A64_MARK(out, len);
    COUNT(&u->answered);
    return 1;
}

int hos_math_817036a0(Ctx *c) { return run_n(&units[U_RELXF], c, RELXF_OUT); }

/* ---- support: 0x817472e0, the support point of a convex vertex set ----
   Ported from HeyListen's native engine (native/src/math/Support.cpp and engine/host/hl_math.c, by Sacrappy: commit
   7412a10f, fixed in 1bc4239a (the rounds start at the fifth vertex for a count of 0 mod 4 and read nothing past the n-th)
   and 4bb9c91d (the module's minus-infinity padding accepted)), as merged into Hookshot by NotRexed (732c2bd1), where
   HL_MATH_CHECK compared 1.8 M calls in three scenes with no mismatch. Changed from theirs: Longshot's gate
   (nx2/oot_patches.py), the answer marked for the GPU mirror, the float gate FP_OPEN, the lane indices' pointer checked.
   The function is reached through the convex shape's thunk 0x81743538 (x0 = the shape + 56; a tail call), whose address
   the shape function table at 0x84cc0000 holds: the narrow phase's GSK iteration 0x81730760 calls it most, 0x81738e10 and
   0x8176fea0 too. A wrong answer here moves contact points, so its check mode (HOS_MATH_CHECK) compares all 16 bytes.
   The answer is 16 bytes, not run()'s 32: its own run and comparison, the same steps. */
static int run_support(Unit *u, Ctx *c) {
    if (bypass) return 0;
    if (__atomic_load_n(&started, __ATOMIC_ACQUIRE) != 1) start();
    if (!u->native_on && !u->check_on) return 0;
    counted(u, c);
    if (!FP_OPEN(c)) {
        COUNT(&u->declined_fpcr);
        return 0;
    }
    const uint64_t out = c->x[2];
    uint8_t mine[16];
    if (!out || !support_native(c, mine)) {
        COUNT(&u->declined_inputs);
        if (log_on) count_why(u);
        return 0;
    }
    if (u->check_on) {
        compare_n(u, c, out, mine, 16);
        return 1;
    }
    memcpy(GP(out), mine, 16);
    A64_MARK(out, 16);
    COUNT(&u->answered);
    return 1;
}

int hos_math_817472e0(Ctx *c) { return run_support(&units[U_SUPPORT], c); }
