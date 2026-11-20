"""HOS_NATIVE_ANIM: the animation maths' hooks (host/oot_anim.c, nx2/oot_patches.py patch_anim).

- nx2/oot_patches.py puts a hook first in f_814f6c60, once, on the supported build only, and a second run changes nothing.
- host/oot_anim.c, built as it is with host/anim_kernels.c over a small guest window of its own (and the page of main's
  pointer to the sine table), with a stand-in for the lifted routine that counts its calls:
  - off (unset or 0): the hook never answers; the lifted routine runs;
  - on: a blend is answered with the kernel's bytes in the record x1 + 0x50 * w3 (w3 negative too), the record's page
    marked for the GPU mirror, FPSR left as it was; the hook leaves to the lifted routine (writing nothing) the blender's
    multiplicative mode, an FPCR other than the default (FZ apart), FPSR.IXC clear, a record or result past the window, a
    record over the result or the blender's flag byte, and inputs the kernel declines;
  - check: the lifted routine runs and its result stays; a difference from the host kernel is logged.
The gate the hook uses is the lift's own RECOMP_FPX_OPEN, cut from the vendored translator (third_party/a64-kit).

python -I -B tests/test_oot_anim.py [--cc gcc]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# (env_on, the switches' rule, before the code: gpu/vk/compat/longshot_env.h)
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")
sys.path.insert(0, str(ROOT / "nx2"))
import oot_patches  # noqa: E402

LIFTED = ('#include "a64.h"\n'
          "void f_814f6c00(Ctx *__restrict A64_NOESC c) {\n"
          "}\n"
          "void f_814f6c60(Ctx *__restrict A64_NOESC c) {\n"
          "    /* nop/hint */\n"
          "    { uint64_t _a=c->x[31], _b=80ULL; uint64_t _r=_a-_b; c->x[31]=_r; }\n"
          "}\n"
          "void f_814f6ea0(Ctx *__restrict A64_NOESC c) {\n"
          "}\n")

HOS_H = r'''
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; uint64_t fpcr, fpsr; } Ctx;
typedef void (*A64Fn)(Ctx *);
#define WINDOW 0x40000ull   /* (64 pages of guest memory) */
#define HIGH 0x84cb4000ull  /* (and the page of main's pointer to the sine table) */
extern uint8_t *window, *high;
extern uint8_t marks[WINDOW >> 12];
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a < WINDOW && n <= WINDOW - a) return window + a;
    if (a >= HIGH && a - HIGH < 0x1000 && n <= 0x1000 - (a - HIGH)) return high + (a - HIGH);
    return (void *)0;
}
void test_written(const void *p, size_t n);
#define HOS_WRITTEN(p, n) test_written((p), (n))
void hos_log(const char *fmt, ...);
@GATE@
'''

FIXTURE = r'''
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "anim_kernels.h"
int hos_anim_814f6c60(Ctx *c, A64Fn lifted);
uint8_t *window, *high;
uint8_t marks[WINDOW >> 12];
static int lifted_calls, logged_diff, lifted_bad;
void test_written(const void *p, size_t n) {
    const size_t a = (size_t)((const uint8_t *)p - window);
    for (size_t q = a >> 12; q <= (a + n - 1) >> 12; q++) marks[q] = 1;
}
void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt), vsnprintf(line, sizeof line, fmt, ap), va_end(ap);
    if (strstr(line, "DIFFERENT from")) logged_diff++;
    printf("  log: %s\n", line);
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static uint8_t before[WINDOW];
enum { BLEND = 0x100, RES = 0x200, TABLE = 0x1000, RECS = 0x8000 };

static uint64_t table_at(void) { uint64_t t; memcpy(&t, high + 0xdc8, 8); return t; }
/* the lifted routine's stand-in: the kernel's own result (a bad variant flips one byte), counted */
static void lifted_blend(Ctx *c) {
    float w;
    memcpy(&w, &c->vreg[0][0], 4);
    uint8_t *rec = window + c->x[1] + (int64_t)(int32_t)c->x[3] * 0x50;
    lifted_calls++;
    if (anim_blend_euler(window + c->x[2], rec, window + table_at(), w) && lifted_bad) rec[0x24] ^= 1;
}
static void scene(void) {
    memset(window, 0, WINDOW), memset(high, 0, 0x1000);
    const uint64_t t = TABLE;
    memcpy(high + 0xdc8, &t, 8);
    for (int i = 0; i < 256; i++) {
        const double a = 6.283185307179586 * i / 256, a1 = 6.283185307179586 * (i + 1) / 256;
        const float e[4] = {(float)cos(a), (float)sin(a), (float)(cos(a1) - cos(a)), (float)(sin(a1) - sin(a))};
        memcpy(window + TABLE + 16 * i, e, 16);
    }
    const float v[11] = {1.0f, 2.0f, 0.5f, 3.0f, -4.0f, 5.0f, 0.0f, 0.5f, -1.25f, 2.0f, 0.0f};
    const uint32_t flags = 0x0f800000u;
    memcpy(window + RES, &flags, 4), memcpy(window + RES + 4, v, 44);
    for (int b = 0; b < 4; b++)
        for (int k = 0; k < 16; k++) { const float x = 0.25f * k - 1.0f + b; memcpy(window + RECS + 0x50 * b + 4 * k, &x, 4); }
    memset(marks, 0, sizeof marks);
}
static Ctx ctx(uint64_t recs, uint64_t res, int32_t bone) {
    Ctx c;
    memset(&c, 0, sizeof c);
    const float w = 0.5f;
    c.x[0] = BLEND, c.x[1] = recs, c.x[2] = res, c.x[3] = (uint32_t)bone | 0xdead000000000000ull;   /* (only w3 counts) */
    memcpy(&c.vreg[0][0], &w, 4);
    c.fpsr = 0x10;
    return c;
}

static void on(void) {
    scene();
    static uint8_t want[0x50];
    memcpy(want, window + RECS + 0x50 * 2, 0x50);
    CHECK(anim_blend_euler(window + RES, want, window + TABLE, 0.5f) == 1);
    Ctx c = ctx(RECS, RES, 2);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && lifted_calls == 0 && c.fpsr == 0x10);
    CHECK(!memcmp(window + RECS + 0x50 * 2, want, 0x50));
    CHECK(marks[RECS >> 12] && !marks[(RECS >> 12) - 1] && !marks[(RECS >> 12) + 1]);
    puts("PASS: on: a blend is answered with the kernel's bytes, its page marked, FPSR as it was");
    scene(), memcpy(want, window + RECS, 0x50);
    CHECK(anim_blend_euler(window + RES, want, window + TABLE, 0.5f) == 1);
    c = ctx(RECS + 0x50, RES, -1), c.fpcr = 1u << 24;   /* (a negative bone: SMADDL; FZ is no reason to decline) */
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && !memcmp(window + RECS, want, 0x50));
    puts("PASS: on: the bone index is signed (x1 + 0x50 * w3), FZ is taken");
    struct { const char *why; uint64_t fpcr, fpsr, recs, res; int32_t bone; int mode; } no[] = {
        {"the multiplicative scale mode", 0, 0x10, RECS, RES, 0, 1},
        {"default NaN", 1u << 25, 0x10, RECS, RES, 0, 0},
        {"round toward +inf", 1u << 22, 0x10, RECS, RES, 0, 0},
        {"the host's inhibit bit", 1ull << 32, 0x10, RECS, RES, 0, 0},
        {"FPSR.IXC clear", 0, 0x9f & ~0x10u, RECS, RES, 0, 0},
        {"a record past the window", 0, 0x10, WINDOW - 0x40, RES, 0, 0},
        {"a result past the window", 0, 0x10, RECS, WINDOW - 0x20, 0, 0},
        {"a record over the result", 0, 0x10, RES - 0x20, RES, 0, 0},
        {"a record over the blender's flag byte", 0, 0x10, BLEND - 0x10, RES, 0, 0},
        {"a NaN angle", 0, 0x10, RECS, RES, 0, 2},
        {"a subnormal weight", 0, 0x10, RECS, RES, 0, 3},
    };
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        scene();
        if (no[i].mode == 1) window[BLEND + 0xc] = 1;
        if (no[i].mode == 2) { const uint32_t nan = 0x7fc00000u; memcpy(window + RES + 0x24, &nan, 4); }
        memcpy(before, window, WINDOW);
        c = ctx(no[i].recs, no[i].res, no[i].bone), c.fpcr = no[i].fpcr, c.fpsr = no[i].fpsr;
        if (no[i].mode == 3) { const uint32_t sub = 0x00000123u; memcpy(&c.vreg[0][0], &sub, 4); }
        if (hos_anim_814f6c60(&c, lifted_blend) != 0 || memcmp(before, window, WINDOW)) {
            fprintf(stderr, "FAIL: the hook answered (or wrote) for %s\n", no[i].why);
            exit(1);
        }
    }
    CHECK(lifted_calls == 0);
    puts("PASS: on: the multiplicative mode, another float mode, memory past the window, overlaps and declined inputs are left to the lifted routine, untouched");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "off";
    window = calloc(1, WINDOW), high = calloc(1, 0x1000);
    CHECK(window != NULL && high != NULL);
    if (!strcmp(mode, "off")) {
        scene();
        memcpy(before, window, WINDOW);
        Ctx c = ctx(RECS, RES, 1);
        CHECK(hos_anim_814f6c60(&c, lifted_blend) == 0 && !memcmp(before, window, WINDOW) && lifted_calls == 0);
        puts("PASS: off: the hook leaves every call to the lifted routine");
        return 0;
    }
    if (!strcmp(mode, "on")) {
        on();
        return 0;
    }
    /* check */
    scene();
    Ctx c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && lifted_calls == 1 && logged_diff == 0);
    lifted_bad = 1;
    scene(), c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && lifted_calls == 2 && logged_diff == 1);
    static uint8_t want[0x50];
    scene(), memcpy(want, window + RECS + 0x50, 0x50);
    CHECK(anim_blend_euler(window + RES, want, window + TABLE, 0.5f) == 1);
    want[0x24] ^= 1;
    lifted_bad = 1, c = ctx(RECS, RES, 1);
    CHECK(hos_anim_814f6c60(&c, lifted_blend) == 1 && !memcmp(window + RECS + 0x50, want, 0x50));   /* (the lifted result kept) */
    puts("PASS: check: the lifted routine runs and is kept, a difference from the host kernel is logged");
    return 0;
}
'''


def gate():
    """RECOMP_FPX_OPEN and its masks, as the vendored translator defines them for the lifted code"""
    t = (ROOT / "third_party" / "a64-kit" / "lift" / "suyu" / "arm64_to_c.h").read_text(encoding="utf-8")
    lines = [m.group(0) for name in ("INHIBIT", "FPCR_MASK", "OPEN")
             for m in [re.search(r"^#define RECOMP_FPX_%s\b.*$" % name, t, re.M)] if m]
    assert len(lines) == 3, "the translator's RECOMP_FPX_OPEN gate was not found"
    return "\n".join(lines)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()

    out, counts, _ = oot_patches.patch_file(LIFTED, "code_hot.c", True)
    for f in oot_patches.ANIM_FUNCS:
        assert counts["anim hook " + f] == 1, f
    head, call = oot_patches.ANIM_HEAD % "814f6c60", oot_patches.ANIM_CALL % ("814f6c60", "814f6c60")
    assert out.count(call) == 1 and out.count(oot_patches.ANIM_DECLS["814f6c60"]) == 1
    assert out.index(call) == out.index(head) + len(head), "the hook is not f_814f6c60's first statement"
    assert "hos_anim_" not in out[out.index("void f_814f6c00("):out.index("void f_814f6c60(")], "another function was hooked"
    assert "hos_anim_" not in out[out.index("void f_814f6ea0("):], "another function was hooked"
    again, counts2, _ = oot_patches.patch_file(out, "code_hot.c", True)
    assert again == out and counts2["anim hook 814f6c60"] == 1, "a second run changed the text"
    plain, counts3, _ = oot_patches.patch_file(LIFTED, "code_hot.c", False)
    assert plain == LIFTED and not counts3["anim hook 814f6c60"], "the hooks are made on builds other than the supported one"
    print("PASS: nx2/oot_patches.py: the hook first in f_814f6c60, once, the supported build only")

    cc = shutil.which(a.cc) or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        print("SKIP: no C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="oot-anim-") as tmp:
        tmp = Path(tmp)
        (tmp / "hos.h").write_text(HOS_H.replace("@GATE@", gate()), encoding="utf-8")
        (tmp / "fixture.c").write_text(FIXTURE, encoding="utf-8")
        # (beside the stand-in hos.h: an include in quotes looks in the including file's folder first)
        for f in ("oot_anim.c", "anim_kernels.c", "anim_kernels.h"):
            (tmp / f).write_text((ROOT / "host" / f).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        # (x86-64-v3 where the compiler takes it: the kernel needs SSE4.1 and a fused multiply-add, as the game's build has)
        v3 = ["-march=x86-64-v3"] if subprocess.run([cc, "-march=x86-64-v3", "-x", "c", "-c", "-o", os.devnull, "-"],
                                                    input="int x;\n", capture_output=True, text=True).returncode == 0 else []
        if not v3:
            print("SKIP: the compiler has no -march=x86-64-v3 (an x86 build is what this checks)")
            return
        subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-include", ENV_ON_H, "-I", str(tmp)] + v3 +
                       [str(tmp / "fixture.c"), str(tmp / "oot_anim.c"), str(tmp / "anim_kernels.c"), "-lm", "-o", str(exe)],
                       check=True)
        env = {k: v for k, v in os.environ.items() if k != "HOS_NATIVE_ANIM"}
        for mode, value in (("off", None), ("off", "0"), ("on", "1"), ("check", "check")):
            run_env = dict(env) if value is None else dict(env, HOS_NATIVE_ANIM=value)
            r = subprocess.run([str(exe), mode], env=run_env, capture_output=True, text=True)
            print("\n".join(line for line in r.stdout.splitlines() if line.startswith("PASS")))
            if r.returncode:
                raise SystemExit("FAIL (%s):\n%s%s" % (value, r.stdout, r.stderr))


if __name__ == "__main__":
    main()
