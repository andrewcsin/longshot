"""nx2/compact_emit.py: the lane-permute idioms the emitter writes as memcpy runs, written short, game-free.

Text checks: an EXT by 8 and a DUP (element) of each size, lane count and source byte the emitter produces are
rewritten to the one- or two-statement form; a DUP whose copies are not contiguous elements (stride != Zize), and
text that is not one of the shapes, are left exactly as they were; the pass is idempotent.

Compiled checks (the repo's compiler, as build.py finds it): for each rewritten shape the old idiom and the new
statement are compiled against the build's own guest model (nx2/rtgen.py's a64.h) and run from the same random
contexts. Every byte of every vector register must come out the same, because this pass moves 16 bytes and nothing
else -- no float state, no memory, no flags.

    python -I -B tests/test_compact_emit.py [--cc clang]
"""
import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2")]
import compact_emit as CE  # noqa: E402

RUN_ALL_ARGS = ["--cc", "clang"]
FAILS = []


def check(ok, what):
    if not ok:
        FAILS.append(what)
        print("FAIL: " + what)


def ext_text(src, mid, dst):
    return ("{ uint8_t _s[16],_d[16]; memcpy(_s,c->vreg[%d],16); memcpy(_d,c->vreg[%d],16); "
            "memcpy(_d+8,_s+0,8); a64_vst16(c->vreg[%d],_d); }" % (src, mid, dst))


def dup_text(src, off, w, lanes, stride, dst):
    return ("{ uint8_t _s[16]; memcpy(_s,c->vreg[%d],16); uint64_t _e=0; memcpy(&_e,_s+%d,%d); "
            "uint8_t _d[16]; memset(_d,0,16); for(int _i=0;_i<%d;_i++) memcpy(_d+_i*%d,&_e,%d); "
            "a64_vst16(c->vreg[%d],_d); }" % (src, off, w, lanes, stride, w, dst))


def text_checks():
    # EXT by 8, both forms: destination loaded from itself, and from another register
    for src, mid, dst in ((21, 23, 23), (3, 7, 9)):
        new, n = CE.compact("x " + ext_text(src, mid, dst) + " y")
        check(n == [1, 0], "EXT %d->%d counted" % (src, dst))
        check("memcpy" not in new, "EXT %d->%d is one statement: %s" % (src, dst, new))
        check("a64_vset128(c->vreg[%d], c->vreg[%d][0], c->vreg[%d][0])" % (dst, mid, src) in new,
              "EXT %d->%d keeps the low half and one 16-byte store" % (src, dst))
    # DUP: every size, lane count and source byte
    n = 0
    for w in (1, 2, 4):
        for off in range(0, 16 - w + 1, w):
            for lanes in range(1, 16 // w + 1):
                t = dup_text(5, off, w, lanes, w, 9)
                new, c = CE.compact(t)
                check(c == [0, 1] and "memcpy" not in new, "DUP W=%d off=%d lanes=%d rewritten: %s" % (w, off, lanes, new[:200]))
                # the whole-register store stays: one opaque 16-byte store (a64_vset64/vset128), never two halves
                check(("a64_vset64" in new or "a64_vset128" in new) and "c->vreg[9][0] =" not in new and
                      "c->vreg[9][1] =" not in new, "DUP W=%d off=%d lanes=%d keeps one 16-byte store: %s" % (w, off, lanes, new[:200]))
                n += 1
    for off in (0, 8):
        t = dup_text(1, off, 8, 1, 8, 2)
        new, c = CE.compact(t)
        check(c == [0, 1] and "c->vreg[1][%d]" % (off // 8) in new, "DUP 64-bit from vreg[1][%d]" % (off // 8))
    # a DUP whose copies are not elements (stride != size) is the emitter's, not this pass's
    t = dup_text(1, 0, 4, 2, 8, 2)
    new, c = CE.compact(t)
    check(new == t and c == [0, 0], "a strided DUP is left alone")
    # text that is not one of the shapes
    for t in ("{ uint8_t _s[16]; memcpy(_s,c->vreg[1],16); }", "a64_vst16(c->vreg[1],_d);", "for(;;) {}"):
        new, c = CE.compact(t)
        check(new == t and c == [0, 0], "unrelated text untouched: %r" % t[:40])
    # idempotent
    t = ext_text(1, 2, 3) + dup_text(4, 8, 4, 2, 4, 6)
    once, c1 = CE.compact(t)
    twice, c2 = CE.compact(once)
    check(once == twice and c2 == [0, 0], "the pass is idempotent")
    print("text: %d DUP shapes, EXT forms, untouched text and idempotency" % n)


DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "a64.h"
uint8_t guest_mem[1 << 16];
uint8_t a64_dirty[A64_DIRTY_PAGES];
void a64_icall(Ctx *A64_NOESC c, uint64_t t) {}
void a64_ijump(Ctx *A64_NOESC c, uint64_t t) {}
A64Fn a64_lookup(uint64_t a) { return 0; }
void a64_poll_cur(void) {}
void a64_poll(Ctx *A64_NOESC c) {}
/* the lift's whole-register stores (a64_lift.py's VSET_HEADER, written into the header the lifted C is compiled
   against): x86 builds them as one opaque 16-byte SSE store, and these are the same bytes it moves */
static void a64_vst16(uint64_t *d, const void *s) { memcpy(d, s, 16); }
static void a64_vset64(uint64_t *d, uint64_t v) { d[0] = v; d[1] = 0; }
static void a64_vset128(uint64_t *d, uint64_t lo, uint64_t hi) { d[0] = lo; d[1] = hi; }
static int bad;
static void run(int n, Ctx *a, Ctx *b) { if (memcmp(a->vreg, b->vreg, sizeof a->vreg)) { printf("vreg differs at %d\n", n); bad++; } }
@@BODY@@
int main(void) {
    for (int s = 1; s <= 200; s++) {
        Ctx a; srand(s);
        for (int i = 0; i < 32; i++) { a.vreg[i][0] = ((uint64_t)rand() << 34) ^ ((uint64_t)rand() << 3) ^ rand(); a.vreg[i][1] = ((uint64_t)rand() << 30) ^ rand(); }
@@CASES@@
    }
    printf("%d cases differ\n", bad);
    return bad != 0;
}
"""


def find_cc(asked):
    cands = [asked] if asked else [os.environ.get("CC"), "clang"]
    m = os.environ.get("LONGSHOT_MINGW")
    if m and not asked:
        cands += [os.path.join(m, "bin", n) for n in ("x86_64-w64-mingw32-clang.exe", "clang.exe", "clang")]
    for c in cands:
        if not c:
            continue
        exe = shutil.which(c) or (c if os.path.isfile(c) else None)
        if exe:
            r = subprocess.run([exe, "--version"], capture_output=True, text=True)
            if r.returncode == 0 and "clang" in r.stdout.lower():
                return exe
    return None


def compiled_checks(cc):
    cases = []
    for src, mid, dst in ((21, 23, 23), (3, 7, 9), (0, 0, 5)):
        cases.append((ext_text(src, mid, dst), ""))
    for w, off, lanes in ((4, 8, 2), (4, 0, 4), (4, 12, 2), (4, 4, 1), (1, 2, 16), (1, 0, 8), (2, 6, 4), (8, 8, 1)):
        cases.append((dup_text(5, off, w, lanes, w, 9), ""))
    cases.append((dup_text(1, 0, 4, 2, 8, 2), ""))          # left alone: both sides are the same text
    new_cases = []
    for old, _ in cases:
        new, st = CE.compact(old)
        new_cases.append((old, new))
    with tempfile.TemporaryDirectory() as d:
        import rtgen
        import kit
        rt = rtgen.write(os.path.join(d, "rt64"))
        for h in ("a64_suyu.h", "a64_fpx.h"):   # (the generated helpers: no shape here calls them)
            open(os.path.join(d, h), "w").write("")
        open(os.path.join(d, "pre.h"), "w").write("#include <stdint.h>\nextern uint8_t guest_mem[];\n")
        body = "\n".join(
            "static void old_%d(Ctx *c) { %s }\nstatic void new_%d(Ctx *c) { %s }" % (i, o, i, n)
            for i, (o, n) in enumerate(new_cases))
        calls = "\n".join("        { Ctx x = a, y = a; old_%d(&x); new_%d(&y); run(%d, &x, &y); }" % (i, i, i)
                          for i in range(len(new_cases)))
        src = os.path.join(d, "driver.c")
        open(src, "w", newline="\n").write(DRIVER.replace("@@BODY@@", body).replace("@@CASES@@", calls))
        exe = os.path.join(d, "compact.exe")
        fl = ["-O1", "-ffp-contract=off", "-fno-strict-aliasing", "-I" + rt, "-I" + d,
              "-I" + os.path.join(kit.KIT, "rt"), "-DA64_POLLING", "-DA64_WRITE_TRACK",
              "-DA64_HOST_BASE=((uintptr_t)guest_mem)", "-include", os.path.join(d, "pre.h"), "-Wno-everything"]
        r = subprocess.run([cc] + fl + [src, "-o", exe], capture_output=True, text=True)
        check(r.returncode == 0, "the compiled checks build: %s" % (r.stdout + r.stderr)[-2000:])
        if r.returncode:
            return
        r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
        print("compiled: %s" % (r.stdout.strip().splitlines()[-1] if r.stdout.strip() else "exit %d" % r.returncode))
        check(r.returncode == 0, "every rewritten shape computes the same 16 bytes as the idiom: %s" % r.stdout[-500:])


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cc", default="clang")
    a = p.parse_args()
    text_checks()
    cc = find_cc(a.cc)
    if not cc:
        print("skip: no clang (the compiled checks need it)")
    else:
        compiled_checks(cc)
    if FAILS:
        print("FAIL: %d check(s)" % len(FAILS))
        return 1
    print("ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
