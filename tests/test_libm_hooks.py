"""The libm entry hooks (host/oot_libm.c): the switch, the decline rules, check mode, and the splice.

The maths themselves are compared to the game by longshot-dev/libm-rewrite-tools/prove.py. Here the vendored
functions are stubs, so the wrapper can be checked without a game. A NaN, a disallowed FPCR, an FPSR without
IXC, a denormal input under flush-to-zero, a tiny flush-to-zero result, a result that would raise a flag the
caller's FPSR lacks, or powf with |y| == 1 makes the hook return 0. Also: MXCSR written only when its mode bits
differ, and the HOS_NATIVE_LIBM_LOG counters.
python -I -B tests/test_libm_hooks.py
"""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path: compiler_command)
import kit  # noqa: E402,F401
import a64_lift  # noqa: E402
import entry_hooks  # noqa: E402

HOS = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct Ctx {
    uint64_t x[32];
    uint8_t n, z, c, v;
    uint64_t vreg[32][2];
    uint64_t fpcr, fpsr;
} Ctx;
typedef void (*A64Fn)(Ctx *);
#define A64_NOESC
#define WINDOW 0x400000ull
extern uint8_t *A64_MEM;
#define GP(a) ((void *)(A64_MEM + (uint64_t)(a)))
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    return a < WINDOW && n <= WINDOW - a ? GP(a) : (void *)0;
}
void written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) written((p), (n))
extern uint8_t watched[WINDOW >> 12];
#define A64_MARK(a, n) do { if (watched[(uint64_t)(a) >> 12]) written(GP(a), (n)); } while (0)
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
#define ENTRY_HOOK_SYM_FN(sym) int entry_sym_##sym(Ctx *c, A64Fn fn)
'''

FIXTURE = r'''
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <xmmintrin.h>
#include "hos.h"

uint8_t mem[WINDOW];
uint8_t *A64_MEM = mem;
int stub_calls;
unsigned saw_mxcsr;
int writes;
uint8_t watched[WINDOW >> 12];
uint8_t dirty[WINDOW >> 12];
int check_marks;
uint64_t expect_addr;
uint32_t expect_value;
int reentered;

void written(const void *p, size_t n) {
    uint64_t a = (const uint8_t *)p - mem;
    if (check_marks && (a != expect_addr || n != 4 || memcmp(p, &expect_value, 4))) {
        fprintf(stderr, "sincos mark range or write-before-mark failed\n"); exit(1);
    }
    for (uint64_t q = a >> 12; q <= (a + n - 1) >> 12; q++) dirty[q] = 1;
    writes++;
}
int64_t hos_now_ns(void) { return 1; }
static char logs[4096];
void hos_log(const char *fmt, ...) {
    size_t n = strlen(logs);
    va_list ap;
    va_start(ap, fmt);
    if (n + 1 < sizeof logs) vsnprintf(logs + n, sizeof logs - n, fmt, ap);
    va_end(ap);
    n = strlen(logs);
    if (n + 3 < sizeof logs) memcpy(logs + n, " | ", 4);
}

static float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint32_t u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

float libm_or_sinf(float x) {
    stub_calls++;
    saw_mxcsr = _mm_getcsr();
    uint32_t u = u32(x);
    if (u == 0x3e800000u) return f32(0x00800000u); /* below twice the smallest normal */
    if (u == 0x3e000000u) return f32(0x01000000u); /* exactly twice the smallest normal */
    if (u == 0x3f800000u) return f32(0xffc00000u); /* a NaN result: the hook must decline */
    return x;
}
float libm_or_cosf(float x) { stub_calls++; return x; }
float libm_or_expf(float x) { stub_calls++; return x; }
float libm_or_exp2f(float x) { stub_calls++; return x; }
float libm_or_logf(float x) { stub_calls++; return x; }
float libm_or_log2f(float x) { stub_calls++; return x; }
float libm_mu_log10f(float x) { stub_calls++; return x; }
float libm_mu_acosf(float x) { stub_calls++; return x; }
float libm_or_powf(float a, float b) {
    stub_calls++; saw_mxcsr = _mm_getcsr();
    uint32_t ua = u32(a), ub = u32(b);
    if (ua == 0xbf800000u && ub == 0x3fc00000u) return f32(0xffc00000u); /* made-up NaN */
    if ((ua & 0x7fffffffu) > 0x7f800000u || (ub & 0x7fffffffu) > 0x7f800000u)
        return f32(0x7fc00123u);
    return f32(ua ^ ub);
}
float libm_mu_fmodf(float a, float b) {
    stub_calls++;
    uint32_t ua = u32(a), ub = u32(b);
    if (ua == 0x40400000u && ub == 0x40000000u) return f32(0xffc00000u);
    if ((ua & 0x7fffffffu) > 0x7f800000u || (ub & 0x7fffffffu) > 0x7f800000u)
        return f32(0xffc00000u);
    return f32(ua ^ ub);
}
float libm_mu_atan2f(float y, float x) {
    stub_calls++;
    uint32_t uy = u32(y), ux = u32(x);
    if ((uy & 0x7fffffffu) > 0x7f800000u || (ux & 0x7fffffffu) > 0x7f800000u)
        return f32(0xffc00000u);
    if (uy == 0x8069524fu) return f32(0xffc00000u); /* made-up NaN; the sign must stay */
    return f32(uy ^ (ux >> 16));
}
void libm_or_sincosf(float x, float *s, float *c) {
    (void)x; stub_calls++; *s = f32(0x3f800000u); *c = f32(0x40000000u);
}
double libm_mu_acos(double x) {
    stub_calls++;
    if (x == 2.0) { uint64_t n = 0xfff8000000000000ULL; double d; memcpy(&d, &n, 8); return d; }
    return x;
}

#include "oot_libm.c"

static void lifted_zero(Ctx *c) { c->vreg[0][0] = 0; c->fpsr = 0x20; }
static void lifted_same(Ctx *c) { /* leave the registers; the native result is not stored yet */ c->fpsr = 3; }
static int depth;
static void lifted_reenter(Ctx *c) {
    if (depth++ > 2) { reentered = -2; return; }
    reentered = entry_sym_sinf(c, lifted_reenter);
    c->vreg[0][0] = 0x42;
}
static void lifted_sincos(Ctx *c) {
    uint32_t z = 0x11;
    memcpy(GP(c->x[0]), &z, 4);
    memcpy(GP(c->x[1]), &z, 4);
}

static Ctx ctx;
static unsigned c_s0;
static unsigned long long c_v0;
static unsigned c_v1;

static void dump(int ret) {
    printf("ret=%d\ncalls=%d\nmxcsr=%x\ns0=%x\nv0=%llx\nv1=%x\nwrites=%d\nreentered=%d\nlog=%s",
           ret, stub_calls, saw_mxcsr, (unsigned)c_s0, (unsigned long long)c_v0, (unsigned)c_v1,
           writes, reentered, logs);
}

static void finish(int ret) {
    c_s0 = (unsigned)ctx.vreg[0][0];
    c_v0 = ctx.vreg[0][0];
    c_v1 = (unsigned)ctx.vreg[1][0];
    dump(ret);
}

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "";
    _mm_setcsr(0x1F80u);
    memset(&ctx, 0, sizeof ctx);
    memset(watched, 1, sizeof watched);
    ctx.vreg[0][0] = 0x40000000ull; /* 2.0 */
    ctx.fpsr = 0x9f; /* every sticky flag the family can raise, already set */
    int ret = 0;
    if (!strcmp(which, "sincos-marks")) {
        /* Each output independently filtered, including a four-byte store straddling a page.
           Aliased outputs retain the sine-then-cosine order. */
        for (unsigned cross = 0; cross < 2; cross++) for (unsigned mask = 0; mask < 4; mask++) {
            ctx.x[0] = 0x1ffe + (cross ? 0 : 2); ctx.x[1] = 0x4000;
            memset(watched, 0, sizeof watched); memset(dirty, 0, sizeof dirty); writes = 0;
            watched[ctx.x[0] >> 12] = mask & 1;
            watched[ctx.x[1] >> 12] = (mask >> 1) & 1;
            ret = entry_sym_sincosf(&ctx, lifted_sincos);
            if (!ret || writes != !!(mask & 1) + !!(mask & 2)) return 2;
            for (unsigned q = 0; q < WINDOW >> 12; q++) {
                int want = ((mask & 1) && q >= ctx.x[0] >> 12 && q <= (ctx.x[0] + 3) >> 12) ||
                           ((mask & 2) && q == ctx.x[1] >> 12);
                if (dirty[q] != want) return 3;
            }
            uint32_t s, co; memcpy(&s, GP(ctx.x[0]), 4); memcpy(&co, GP(ctx.x[1]), 4);
            if (s != 0x3f800000u || co != 0x40000000u) return 4;
        }
        /* Observe each destination at its own mark (only one watched at a time). */
        check_marks = 1;
        for (int i = 0; i < 2; i++) {
            memset(watched, 0, sizeof watched); watched[ctx.x[i] >> 12] = 1;
            expect_addr = ctx.x[i]; expect_value = i ? 0x40000000u : 0x3f800000u;
            memset(GP(expect_addr), 0, 4);
            if (!entry_sym_sincosf(&ctx, lifted_sincos)) return 5;
        }
        check_marks = 0;
        ctx.x[1] = ctx.x[0]; memset(watched, 1, sizeof watched);
        if (!entry_sym_sincosf(&ctx, lifted_sincos)) return 6;
        uint32_t co; memcpy(&co, GP(ctx.x[0]), 4); if (co != 0x40000000u) return 7;
        return 0;
    }
    if (!strcmp(which, "off")) ret = entry_sym_sinf(&ctx, lifted_zero);
    else if (!strcmp(which, "on")) ret = entry_sym_sinf(&ctx, lifted_zero);
    else if (!strcmp(which, "nan")) { ctx.vreg[0][0] = 0x3f800000ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "nan-in")) { ctx.vreg[0][0] = 0x7fc00001ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "fz")) { ctx.fpcr = 0x01000000ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "fz-rp")) { ctx.fpcr = 0x01000000ull | (1ull << 22); ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "rm")) { ctx.fpcr = 2ull << 22; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "rz")) { ctx.fpcr = 3ull << 22; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "dn")) { ctx.fpcr = 1ull << 25; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "bit0")) { ctx.fpcr = 1; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "fpsr0")) { ctx.fpsr = 0; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "fpsr-no-ixc")) { ctx.fpsr = 0x8f; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "ixc")) { ctx.fpsr = 0x10; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "ixc-tiny")) { ctx.fpsr = 0x10; ctx.vreg[0][0] = 0x3e800000ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "all-tiny")) { ctx.vreg[0][0] = 0x3e800000ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "ixc-inf")) {
        /* the stub's 1 ^ 2 is an infinity from finite inputs: an overflow the caller's FPSR lacks */
        ctx.fpsr = 0x11; ctx.vreg[0][0] = 0x3f800000ull; ctx.vreg[1][0] = 0x40000000ull;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "pow-one")) {
        ctx.vreg[0][0] = 0x40400000ull; ctx.vreg[1][0] = 0x3f800000ull;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "pow-minus-one")) {
        ctx.vreg[0][0] = 0x40400000ull; ctx.vreg[1][0] = 0xbf800000ull;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "mxcsr-flags")) {
        /* the mode bits match: MXCSR is not written, its status flag stays */
        _mm_setcsr(0x1F80u | 0x20u); ret = entry_sym_sinf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "mxcsr-mode")) {
        /* rounding down in the caller: written for the call, put back after */
        _mm_setcsr(0x1F80u | 0x2000u); ret = entry_sym_sinf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "counters-trivial")) {
        /* declined at the front without the log; with it, the body counts it as trivial */
        ctx.vreg[0][0] = 0x40400000ull; ctx.vreg[1][0] = 0xbf800000ull;
        ret = entry_sym_powf(&ctx, lifted_zero);
        libm_report(1);
    }
    else if (!strcmp(which, "counters")) {
        ret = entry_sym_sinf(&ctx, lifted_zero);          /* answered, all of 0x9F set */
        ctx.fpsr = 0x10; ret += entry_sym_sinf(&ctx, lifted_zero);   /* answered under IXC only */
        ctx.fpsr = 0; ret += entry_sym_sinf(&ctx, lifted_zero);      /* declined: fpsr */
        ctx.fpsr = 0x9f; ctx.vreg[0][0] = 0x7fc00001ull; ret += entry_sym_sinf(&ctx, lifted_zero);   /* nan-in */
        libm_report(1);
    }
    else if (!strcmp(which, "denorm-fz")) { ctx.fpcr = 0x01000000ull; ctx.vreg[0][0] = 1; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "denorm-rn")) { ctx.vreg[0][0] = 1; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "tiny-fz")) { ctx.fpcr = 0x01000000ull; ctx.vreg[0][0] = 0x3e800000ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "bound-fz")) { ctx.fpcr = 0x01000000ull; ctx.vreg[0][0] = 0x3e000000ull; ret = entry_sym_sinf(&ctx, lifted_zero); }
    else if (!strcmp(which, "pow")) {
        ctx.vreg[0][0] = 0x3f800000ull; ctx.vreg[1][0] = 0x40000000ull;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "pow-quiet")) {
        /* a NaN input: the game's routine answers, the stub is not called */
        ctx.vreg[0][0] = 0x7fecd745ull; ctx.vreg[1][0] = 0x7f9b07fcull;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "pow-keep")) {
        ctx.vreg[0][0] = 0xffad344bull; ctx.vreg[1][0] = 0x4b71368full;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "pow-invalid")) {
        ctx.vreg[0][0] = 0xbf800000ull; ctx.vreg[1][0] = 0x3fc00000ull;
        ret = entry_sym_powf(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "atan2-zero")) {
        ctx.vreg[0][0] = 0x80000000ull; ctx.vreg[1][0] = 0x40000000ull;
        ret = entry_sym_atan2f(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "log-one")) { ctx.vreg[0][0] = 0x3f800000ull; ret = entry_sym_log10f(&ctx, lifted_zero); }
    else if (!strcmp(which, "acosf-minus-one")) { ctx.vreg[0][0] = 0xbf800000ull; ret = entry_sym_acosf(&ctx, lifted_zero); }
    else if (!strcmp(which, "acos-one")) { ctx.vreg[0][0] = 0xbff0000000000000ull; ret = entry_sym_acos(&ctx, lifted_zero); }
    else if (!strcmp(which, "atan2")) {
        ctx.vreg[0][0] = 0x3f800000ull; ctx.vreg[1][0] = 0x40000000ull;
        ret = entry_sym_atan2f(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "atan2-quiet")) {
        ctx.vreg[0][0] = 0x7fecd745ull; ctx.vreg[1][0] = 0x7f9b07fcull;
        ret = entry_sym_atan2f(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "atan2-made")) {
        ctx.vreg[0][0] = 0x8069524full; ctx.vreg[1][0] = 0x005d1289ull;
        ret = entry_sym_atan2f(&ctx, lifted_zero);
    }
    else if (!strcmp(which, "acos")) { ctx.vreg[0][0] = 0x4000000000000000ull; ret = entry_sym_acos(&ctx, lifted_zero); }
    else if (!strcmp(which, "acos-on")) { ctx.vreg[0][0] = 0x3fe0000000000000ull; ret = entry_sym_acos(&ctx, lifted_zero); }
    else if (!strcmp(which, "check-diff")) ret = entry_sym_sinf(&ctx, lifted_zero);
    else if (!strcmp(which, "check-flag")) ret = entry_sym_sinf(&ctx, lifted_same);
    else if (!strcmp(which, "reenter")) ret = entry_sym_sinf(&ctx, lifted_reenter);
    else if (!strcmp(which, "sincos")) {
        ctx.x[0] = 0x1000; ctx.x[1] = 0x1004;
        ret = entry_sym_sincosf(&ctx, lifted_sincos);
        uint32_t s = 0, co = 0;
        memcpy(&s, mem + 0x1000, 4); memcpy(&co, mem + 0x1004, 4);
        c_s0 = s; c_v1 = co;
    }
    else if (!strcmp(which, "sincos-check")) {
        ctx.x[0] = 0x1000; ctx.x[1] = 0x1004;
        ret = entry_sym_sincosf(&ctx, lifted_sincos);
        uint32_t s = 0, co = 0;
        memcpy(&s, mem + 0x1000, 4); memcpy(&co, mem + 0x1004, 4);
        c_s0 = s; c_v1 = co;
    }
    else if (!strcmp(which, "sincos-bad")) {
        ctx.x[0] = WINDOW; ctx.x[1] = 0x1004;
        ret = entry_sym_sincosf(&ctx, lifted_sincos);
    }
    else { fprintf(stderr, "unknown %s\n", which); return 2; }
    if (strcmp(which, "sincos") && strcmp(which, "sincos-check")) finish(ret);
    else dump(ret);
    unsigned after = _mm_getcsr();
    printf("\nrestored=%x\n", after);
    return 0;
}
'''


def fail(msg):
    raise SystemExit("FAIL: " + msg)


def splice():
    got = entry_hooks.hooks()
    for sym in ("sinf", "cosf", "sincosf", "powf", "expf", "exp2f", "logf", "log2f", "log10f",
                "atan2f", "acos", "acosf"):
        if got.get(sym) != 0:
            fail("%s missing from the entry hooks" % sym)
        if sym not in entry_hooks.fn_form:
            fail("%s is not an ENTRY_HOOK_SYM_FN" % sym)
    # fmodf: proven, not hooked (it cannot beat main's form by more than the hook costs), so main keeps its locals
    if "fmodf" in got:
        fail("fmodf is hooked again")
    if got.get("memset") != 8 or got.get("memcmp") != 16:
        fail("libc size gates changed")
    text = entry_hooks.line("sinf", 0, 0x85751760)
    if "entry_sym_sinf(c, f_85751760)" not in text or "A64Fn" not in text or \
            "void f_85751760(Ctx *__restrict A64_NOESC c);" not in text:
        fail("sinf splice: " + text)
    plain = entry_hooks.line("memcpy")
    if "f_" in plain or "A64Fn" in plain:
        fail("memcpy splice changed: " + plain)

    class Mod:
        def __init__(self):
            self.name, self.base = "sdk", 0x85000000

    class Img:
        def __init__(self):
            self.sdk = Mod()
            self.modules = [self.sdk]
            self.entries = {0x85751760}
            self.hooks = {}
            self.exports = {"sinf": (self.sdk, {"value": 0x751760, "type": "func"})}

    lifter = a64_lift.Lifter(Img())
    found = entry_hooks.add(lifter, lifter.img)
    if found.get("sinf") != 0x85751760:
        fail("sinf was not recorded: %r" % found)
    line = lifter.entry_hooks[0x85751760]
    if "f_85751760" not in line:
        fail("recorded line: " + line)
    if 0x85751760 not in lifter.no_local:
        fail("sinf was not kept in the context")
    print("PASS: splice")


def parse(text):
    out = {}
    for line in text.splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        out[k] = v
    return out


def run_case(exe, name, env):
    e = os.environ.copy()
    e.pop("HOS_NATIVE_LIBM", None)
    e.pop("HOS_NATIVE_LIBM_LOG", None)   # (an inherited log switch would put counters in the quiet cases)
    e.update(env)
    r = subprocess.run([str(exe), name], env=e, capture_output=True, text=True)
    if r.returncode != 0:
        fail("%s exit %s\n%s" % (name, r.returncode, r.stderr))
    return parse(r.stdout)


def wrapper(exe):
    unset = run_case(exe, "on", {})
    if unset["ret"] != "1" or unset["calls"] != "1" or "host maths on" not in unset["log"]:
        fail("unset is not on: " + str(unset))
    off = run_case(exe, "off", {"HOS_NATIVE_LIBM": "off"})
    if off["ret"] != "0" or off["calls"] != "0" or off["s0"] != "40000000":
        fail("off: " + str(off))
    off0 = run_case(exe, "off", {"HOS_NATIVE_LIBM": "0"})
    if off0["ret"] != "0" or off0["calls"] != "0":
        fail("zero is not off: " + str(off0))

    on = run_case(exe, "on", {"HOS_NATIVE_LIBM": "1"})
    if on["ret"] != "1" or on["calls"] != "1" or on["s0"] != "40000000" or on["v0"] != "40000000":
        fail("on passthrough: " + str(on))
    if on["restored"] != "1f80":
        fail("MXCSR not restored: " + on["restored"])
    if "host maths on" not in on["log"]:
        fail("no on log: " + on["log"])

    def declined(name, got, calls, s0):
        if got["ret"] != "0" or got["calls"] != calls or got["s0"] != s0 or got["restored"] != "1f80":
            fail(name + ": " + str(got))

    nan = run_case(exe, "nan", {"HOS_NATIVE_LIBM": "1"})
    declined("NaN result", nan, "1", "3f800000")
    nan_in = run_case(exe, "nan-in", {"HOS_NATIVE_LIBM": "1"})
    declined("NaN input", nan_in, "0", "7fc00001")

    fz = run_case(exe, "fz", {"HOS_NATIVE_LIBM": "1"})
    if fz["ret"] != "1" or fz["calls"] != "1" or fz["s0"] != "40000000" or fz["mxcsr"] != "9fc0":
        fail("FZ only: " + str(fz))
    for name in ("fz-rp", "rm", "rz", "dn", "bit0"):
        got = run_case(exe, name, {"HOS_NATIVE_LIBM": "1"})
        declined(name, got, "0", "40000000")
    fpsr0 = run_case(exe, "fpsr0", {"HOS_NATIVE_LIBM": "1"})
    declined("clear FPSR", fpsr0, "0", "40000000")
    noixc = run_case(exe, "fpsr-no-ixc", {"HOS_NATIVE_LIBM": "1"})
    declined("every flag but IXC", noixc, "0", "40000000")
    ixc = run_case(exe, "ixc", {"HOS_NATIVE_LIBM": "1"})
    if ixc["ret"] != "1" or ixc["calls"] != "1" or ixc["s0"] != "40000000" or ixc["mxcsr"] != "1f80":
        fail("IXC only: " + str(ixc))
    # the stub's 0x00800000: answered with all of 0x9F set (FZ clear), declined with IXC only (an underflow)
    itiny = run_case(exe, "ixc-tiny", {"HOS_NATIVE_LIBM": "1"})
    declined("tiny result under IXC only", itiny, "1", "3e800000")
    atiny = run_case(exe, "all-tiny", {"HOS_NATIVE_LIBM": "1"})
    if atiny["ret"] != "1" or atiny["s0"] != "800000":
        fail("tiny result with 0x9F: " + str(atiny))
    iinf = run_case(exe, "ixc-inf", {"HOS_NATIVE_LIBM": "1"})
    declined("infinity from finite inputs under IXC only", iinf, "1", "3f800000")
    for name in ("pow-one", "pow-minus-one"):
        got = run_case(exe, name, {"HOS_NATIVE_LIBM": "1"})
        declined(name, got, "0", "40400000")
    mf = run_case(exe, "mxcsr-flags", {"HOS_NATIVE_LIBM": "1"})
    if mf["ret"] != "1" or mf["mxcsr"] != "1fa0" or mf["restored"] != "1fa0":
        fail("MXCSR with only a status flag set is not left alone: " + str(mf))
    mm = run_case(exe, "mxcsr-mode", {"HOS_NATIVE_LIBM": "1"})
    if mm["ret"] != "1" or mm["mxcsr"] != "1f80" or mm["restored"] != "3f80":
        fail("MXCSR rounding mode not set and put back: " + str(mm))
    cn = run_case(exe, "counters", {"HOS_NATIVE_LIBM": "1", "HOS_NATIVE_LIBM_LOG": "1"})
    want = ("oot: libm: sinf: calls 4 answered 2 (with IXC only 1) declined off 0 cpu 0 fpcr 0 fpsr 1 guest 0 "
            "nan-in 1 denormal-in 0 trivial 0 nan-out 0 tiny-out 0 flag-out 0")
    if cn["ret"] != "2" or want not in cn["log"]:
        fail("counters: " + str(cn))
    ct = run_case(exe, "counters-trivial", {"HOS_NATIVE_LIBM": "1", "HOS_NATIVE_LIBM_LOG": "1"})
    if ct["ret"] != "0" or ct["calls"] != "0" or "oot: libm: powf: calls 1 answered 0" not in ct["log"] or \
            " trivial 1 " not in ct["log"]:
        fail("a trivial input with the counters on: " + str(ct))
    # the switch off and the log on: every call counted as declined "off"
    offlog = run_case(exe, "counters", {"HOS_NATIVE_LIBM": "0", "HOS_NATIVE_LIBM_LOG": "1"})
    if offlog["ret"] != "0" or "oot: libm: sinf: calls 4 answered 0 (with IXC only 0) declined off 4 " not in offlog["log"]:
        fail("counters with the switch off: " + str(offlog))
    quiet = run_case(exe, "counters", {"HOS_NATIVE_LIBM": "1"})
    if "calls" in quiet["log"]:
        fail("counters without HOS_NATIVE_LIBM_LOG: " + str(quiet))
    dfz = run_case(exe, "denorm-fz", {"HOS_NATIVE_LIBM": "1"})
    declined("denormal under FZ", dfz, "0", "1")
    drn = run_case(exe, "denorm-rn", {"HOS_NATIVE_LIBM": "1"})
    if drn["ret"] != "1" or drn["calls"] != "1" or drn["s0"] != "1":
        fail("denormal with FZ clear: " + str(drn))
    tiny = run_case(exe, "tiny-fz", {"HOS_NATIVE_LIBM": "1"})
    declined("tiny FZ result", tiny, "1", "3e800000")
    bound = run_case(exe, "bound-fz", {"HOS_NATIVE_LIBM": "1"})
    if bound["ret"] != "1" or bound["s0"] != "1000000" or bound["mxcsr"] != "9fc0":
        fail("twice the smallest normal: " + str(bound))

    powf = run_case(exe, "pow", {"HOS_NATIVE_LIBM": "1"})
    # 0x3f800000 xor 0x40000000, an infinity, still answered
    if powf["ret"] != "1" or powf["s0"] != "7f800000" or powf["v1"] != "40000000":
        fail("powf args: " + str(powf))
    pq = run_case(exe, "pow-quiet", {"HOS_NATIVE_LIBM": "1"})
    declined("powf NaN input", pq, "0", "7fecd745")
    pk = run_case(exe, "pow-keep", {"HOS_NATIVE_LIBM": "1"})
    declined("powf NaN base", pk, "0", "ffad344b")
    pi = run_case(exe, "pow-invalid", {"HOS_NATIVE_LIBM": "1"})
    declined("powf NaN result", pi, "1", "bf800000")
    # the inputs the game's routine returns at once for: declined before the host computes
    for name, s0 in (("atan2-zero", "80000000"), ("log-one", "3f800000"),
                     ("acosf-minus-one", "bf800000"), ("acos-one", "0")):
        got = run_case(exe, name, {"HOS_NATIVE_LIBM": "1"})
        declined(name, got, "0", s0)
    atan = run_case(exe, "atan2", {"HOS_NATIVE_LIBM": "1"})
    # both lanes were read and y is the first argument
    if atan["ret"] != "1" or atan["s0"] != "3f804000":
        fail("atan2f args: " + str(atan))
    aq = run_case(exe, "atan2-quiet", {"HOS_NATIVE_LIBM": "1"})
    declined("atan2f NaN input", aq, "0", "7fecd745")
    am = run_case(exe, "atan2-made", {"HOS_NATIVE_LIBM": "1"})
    declined("atan2f NaN result", am, "1", "8069524f")

    acos = run_case(exe, "acos", {"HOS_NATIVE_LIBM": "1"})
    if acos["ret"] != "0" or acos["calls"] != "1" or acos["v0"] != "4000000000000000" or acos["restored"] != "1f80":
        fail("acos NaN result: " + str(acos))
    ac = run_case(exe, "acos-on", {"HOS_NATIVE_LIBM": "1"})
    if ac["ret"] != "1" or ac["calls"] != "1" or ac["v0"] != "3fe0000000000000":
        fail("acos finite: " + str(ac))

    diff = run_case(exe, "check-diff", {"HOS_NATIVE_LIBM": "check"})
    if diff["ret"] != "1" or diff["s0"] != "0" or "result differs" not in diff["log"]:
        fail("check diff: " + str(diff))
    if "check" not in diff["log"]:
        fail("check log: " + diff["log"])

    flag = run_case(exe, "check-flag", {"HOS_NATIVE_LIBM": "Check"})
    # lifted_same leaves s0 as the input 2.0, which is what the stub returns, and sets FPSR
    if flag["ret"] != "1" or flag["s0"] != "40000000" or "result differs" in flag["log"] or "FPSR" not in flag["log"]:
        fail("check flags: " + str(flag))

    re = run_case(exe, "reenter", {"HOS_NATIVE_LIBM": "check"})
    if re["ret"] != "1" or re["reentered"] != "0" or re["calls"] != "1" or re["s0"] != "42":
        fail("reenter: " + str(re))

    sc = run_case(exe, "sincos", {"HOS_NATIVE_LIBM": "1"})
    run_case(exe, "sincos-marks", {"HOS_NATIVE_LIBM": "1"})
    if sc["ret"] != "1" or sc["s0"] != "3f800000" or sc["v1"] != "40000000" or sc["writes"] != "2":
        fail("sincos: " + str(sc))
    bad = run_case(exe, "sincos-bad", {"HOS_NATIVE_LIBM": "1"})
    if bad["ret"] != "0" or bad["writes"] != "0" or bad["calls"] != "0":
        fail("sincos bad pointer: " + str(bad))
    scc = run_case(exe, "sincos-check", {"HOS_NATIVE_LIBM": "c"})
    if scc["ret"] != "1" or scc["s0"] != "11" or scc["writes"] != "0" or "sincosf result differs" not in scc["log"]:
        fail("sincos check: " + str(scc))
    print("PASS: wrapper")


def main():
    splice()
    import tempfile
    from compiler_command import compiler_command
    cc = compiler_command("CC", "clang", "gcc")
    if not cc[0]:
        print("SKIP: wrapper (no C compiler: set CC)")
        return
    with tempfile.TemporaryDirectory() as td:
        td = Path(td)
        (td / "hos.h").write_text(HOS, encoding="utf-8")
        # Beside the stand-in hos.h: a quoted include looks in the including file's folder first.
        (td / "oot_libm.c").write_text((ROOT / "host" / "oot_libm.c").read_text(encoding="utf-8"), encoding="utf-8")
        (td / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        exe = td / "libm_hooks.exe"
        env_h = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")
        cmd = cc + ["-std=c11", "-O2", "-Wall", "-Werror", "-include", env_h, "-I", str(td),
               str(td / "fixture.c"), "-o", str(exe)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            fail("compile\n" + r.stderr)
        wrapper(exe)
    print("PASS")


if __name__ == "__main__":
    main()
