"""nx2/compact_emit.py: the lane-permute idioms the emitter writes as memcpy runs, written short, game-free.

Text checks: every shape of the family the emitter produces is rewritten to its one- or two-statement form -- EXT by
8, DUP (element), INS (element), INS (general) from a register or from the zero register, DUP (general), DUP (scalar),
SMOV, UMOV, FMOV both ways -- over each size, lane count and byte offset the emitter can write. A shape whose copies are
not one of these (a strided DUP, an INS whose source lane crosses the register's two halves, a DUP (general) whose
stride is not its element size) and text that is not one of the shapes are left exactly as they were, and the pass is
idempotent. A site that writes a whole vector register keeps the one opaque 16-byte store: a64_vset64/a64_vset128,
never two 8-byte halves.

Compiled checks (the repo's compiler, as build.py finds it): for each shape the old idiom and the new statement are
compiled against the build's own guest model (nx2/rtgen.py's a64.h) and run from the same 200 random contexts. Every
byte of every vector register and every general register must come out the same, because these shapes move bytes and
nothing else -- no float state, no memory, no flags.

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


def ins_text(src, dst, od, os_, w):
    return ("{ uint8_t _s[16],_d[16]; memcpy(_s,c->vreg[%d],16); memcpy(_d,c->vreg[%d],16); "
            "memcpy(_d+%d,_s+%d,%d); a64_vst16(c->vreg[%d],_d); }" % (src, dst, od, os_, w, dst))


def ins_zero_text(src, od, w):
    return ("{ uint8_t _d[16]; memcpy(_d,c->vreg[%d],16); uint64_t _e=(uint64_t)0; "
            "memcpy(_d+%d,&_e,%d); a64_vst16(c->vreg[%d],_d); }" % (src, od, w, src))


def ins_gpr_text(src, gen, od, w):
    return ("{ uint8_t _d[16]; memcpy(_d,c->vreg[%d],16); uint64_t _e=c->x[%d]; "
            "memcpy(_d+%d,&_e,%d); a64_vst16(c->vreg[%d],_d); }" % (src, gen, od, w, src))


def dup_gpr_text(gen, lanes, w, dst, stride=None):
    return ("{ uint64_t _e=c->x[%d]; uint8_t _d[16]; memset(_d,0,16); "
            "for(int _i=0;_i<%d;_i++) memcpy(_d+_i*%d,&_e,%d); a64_vst16(c->vreg[%d],_d); }"
            % (gen, lanes, w if stride is None else stride, w, dst))


def dup_scalar_text(src, off, w, dst):
    return ("{ uint8_t _s[16]; memcpy(_s,c->vreg[%d],16); uint64_t _e=0; memcpy(&_e,_s+%d,%d); "
            "a64_vset64(c->vreg[%d],_e); }" % (src, off, w, dst))


def umov_text(src, off, w, gen):
    return ("{ uint8_t _s[16]; memcpy(_s,c->vreg[%d],16); uint64_t _e=0; memcpy(&_e,_s+%d,%d); "
            "c->x[%d]=_e; }" % (src, off, w, gen))


def smov_text(src, off, w, gen, mask=None):
    return ("{ uint8_t _s[16]; memcpy(_s,c->vreg[%d],16); uint64_t _e=0; memcpy(&_e,_s+%d,%d); "
            "uint64_t _r=(uint64_t)(int64_t)(int%d_t)_e;%s c->x[%d]=_r; }"
            % (src, off, w, 8 * w, " _r &= 0x%sULL;" % mask if mask else "", gen))


def fmov_fp_text(dst, gen, w):
    return "{ a64_vset64(c->vreg[%d],0); memcpy(&c->vreg[%d][0],&c->x[%d],%d); }" % (dst, dst, gen, w)


def fmov_gpr_text(src, w, gen):
    return "{ uint64_t _r=0; memcpy(&_r,&c->vreg[%d][0],%d); c->x[%d]=_r; }" % (src, w, gen)


def changed(old, kind):
    """the new text and whether exactly one site of this kind was rewritten"""
    new, n = CE.compact(old)
    return new, n[kind] == 1 and sum(n.values()) == 1


def one_store(new, dst):
    """a site that writes a whole register: one opaque 16-byte store, never two halves, no memcpy left"""
    return (new.count("a64_vset64(") + new.count("a64_vset128(") == 1 and "memcpy" not in new and
            "c->vreg[%d][0] =" % dst not in new and "c->vreg[%d][1] =" % dst not in new)


def src_one_half(od, os_, w):
    """an INS's source lane lies in one half of the source register (the shapes this pass writes)"""
    return os_ // 8 == (os_ + w - 1) // 8


def text_checks():
    # EXT by 8, both forms: destination loaded from itself, and from another register
    for src, mid, dst in ((21, 23, 23), (3, 7, 9)):
        new, ok = changed("x " + ext_text(src, mid, dst) + " y", "ext")
        check(ok, "EXT %d->%d counted" % (src, dst))
        check(new.count("memcpy") == 0, "EXT %d->%d is one statement: %s" % (src, dst, new))
        check("a64_vset128(c->vreg[%d], c->vreg[%d][0], c->vreg[%d][0])" % (dst, mid, src) in new,
              "EXT %d->%d keeps the low half and one 16-byte store" % (src, dst))
    # DUP (element): every size, lane count and source byte
    n = 0
    for w in (1, 2, 4):
        for off in range(0, 16 - w + 1, w):
            for lanes in range(1, 16 // w + 1):
                t = dup_text(5, off, w, lanes, w, 9)
                new, ok = changed(t, "dup")
                check(ok and "memcpy" not in new, "DUP W=%d off=%d lanes=%d rewritten: %s" % (w, off, lanes, new[:200]))
                check(one_store(new, 9), "DUP W=%d off=%d lanes=%d keeps one 16-byte store: %s"
                      % (w, off, lanes, new[:200]))
                n += 1
    for off in (0, 8):
        new, ok = changed(dup_text(1, off, 8, 1, 8, 2), "dup")
        check(ok and "c->vreg[1][%d]" % (off // 8) in new, "DUP 64-bit from vreg[1][%d]" % (off // 8))
    # INS (element): W bytes of one register over W bytes of another. Every size and byte offset the emitter writes;
    # one whose source lane crosses the source register's two halves is the emitter's text, not one of these forms.
    for w in (1, 2, 4, 8):
        for od in range(0, 16 - w + 1, w):
            for os_ in range(0, 16 - w + 1, w):
                src, dst = (7, 7) if od == os_ else (7, 11)
                t = ins_text(src, dst, od, os_, w)
                new, c = CE.compact(t)
                if not src_one_half(od, os_, w):
                    check(new == t and sum(c.values()) == 0,
                          "INS W=%d od=%d os=%d across the source's halves is left alone: %s" % (w, od, os_, new[:160]))
                    continue
                kind = "ext" if (od, os_, w) == (8, 0, 8) else "ins"   # (the EXT by 8 has its own rule, same text)
                check(c[kind] == 1 and sum(c.values()) == 1 and "memcpy" not in new,
                      "INS W=%d od=%d os=%d rewritten: %s" % (w, od, os_, new[:200]))
                check(one_store(new, dst), "INS W=%d od=%d os=%d keeps one 16-byte store: %s"
                      % (w, od, os_, new[:200]))
                n += 1
    # INS (general) from the zero register and from a register, every size and byte offset (offsets cross the halves)
    for w in (1, 2, 4, 8):
        for od in range(0, 16 - w + 1, w):
            new, ok = changed(ins_zero_text(6, od, w), "ins0")
            check(ok and one_store(new, 6), "INS0 W=%d od=%d rewritten: %s" % (w, od, new[:200]))
            new, ok = changed(ins_gpr_text(6, 22, od, w), "insg")
            check(ok and one_store(new, 6) and "c->x[22]" in new,
                  "INSG W=%d od=%d rewritten: %s" % (w, od, new[:200]))
            n += 2
    # DUP (general): every size and lane count, and the top half zeroed when the lanes stop at the low one
    for w in (1, 2, 4, 8):
        for lanes in range(1, 16 // w + 1):
            new, ok = changed(dup_gpr_text(9, lanes, w, 4), "dupg")
            check(ok and one_store(new, 4) and "c->x[9]" in new,
                  "DUPG W=%d lanes=%d rewritten: %s" % (w, lanes, new[:200]))
            check(("a64_vset128" in new) == (lanes * w > 8), "DUPG W=%d lanes=%d: the top half only when it is used"
                  % (w, lanes))
            n += 1
    # DUP (scalar): one lane zero-extended into the low half, top zeroed
    for w in (1, 2, 4, 8):
        for off in range(0, 16 - w + 1, w):
            new, ok = changed(dup_scalar_text(3, off, w, 14), "dups")
            check(ok and one_store(new, 14) and "memcpy" not in new,
                  "DUPS W=%d off=%d rewritten: %s" % (w, off, new[:200]))
            n += 1
    # UMOV and SMOV: one lane out into a general register
    for w in (1, 2, 4, 8):
        for off in range(0, 16 - w + 1, w):
            new, ok = changed(umov_text(3, off, w, 14), "umov")
            check(ok and new.startswith("c->x[14] = ") and new.endswith(";") and "memcpy" not in new,
                  "UMOV W=%d off=%d rewritten: %s" % (w, off, new[:200]))
            n += 1
    for w in (1, 2, 4):
        for off in range(0, 16 - w + 1, w):
            for mask in (None, "FFFFFFFF"):
                new, ok = changed(smov_text(3, off, w, 14, mask), "smov")
                check(ok and "int%d_t" % (8 * w) in new and "memcpy" not in new,
                      "SMOV W=%d off=%d mask=%s rewritten: %s" % (w, off, mask, new[:200]))
                n += 1
    # FMOV both ways: the low W bytes of a general register, and of a vector register
    for w in (4, 8):
        new, ok = changed(fmov_fp_text(5, 10, w), "fmov_fp")
        check(ok and one_store(new, 5) and "c->x[10]" in new, "FMOV general -> FP W=%d rewritten: %s" % (w, new[:200]))
        new, ok = changed(fmov_gpr_text(5, w, 10), "fmov_gpr")
        check(ok and new.startswith("c->x[10] = ") and "c->vreg[5][0]" in new,
              "FMOV FP -> general W=%d rewritten: %s" % (w, new[:200]))
        n += 2
    # shapes this pass does not write are the emitter's, byte for byte
    left = [dup_text(1, 0, 4, 2, 8, 2),            # (a DUP whose copies are not elements)
            dup_gpr_text(9, 2, 4, 4, stride=8),     # (a DUP (general) whose stride is not the element size)
            ins_text(7, 11, 0, 4, 8),               # (an INS whose source lane crosses the two halves)
            "{ uint8_t _s[16]; memcpy(_s,c->vreg[1],16); }",
            "{ a64_vset64(c->vreg[5],0); memcpy(&c->vreg[5][1],&c->x[10],4); }",   # (not the low half)
            "a64_vst16(c->vreg[1],_d);", "for(;;) {}", ""]
    for t in left:
        new, c = CE.compact(t)
        check(new == t and sum(c.values()) == 0, "not one of the shapes, untouched: %r" % t[:60])
    # idempotent, all the shapes at once
    t = (ext_text(1, 2, 3) + dup_text(4, 8, 4, 2, 4, 6) + ins_text(1, 2, 12, 0, 4) + ins_zero_text(3, 8, 8) +
         ins_gpr_text(4, 5, 6, 4) + dup_gpr_text(7, 4, 4, 8) + dup_scalar_text(9, 4, 4, 10) + umov_text(11, 8, 4, 12) +
         smov_text(13, 0, 2, 14, "FFFFFFFF") + fmov_fp_text(15, 16, 4) + fmov_gpr_text(17, 8, 18))
    once, c1 = CE.compact(t)
    twice, c2 = CE.compact(once)
    check(once == twice and sum(c2.values()) == 0, "the pass is idempotent")
    check(sum(c1.values()) == 11, "all eleven forms in one text: %s" % c1)
    print("text: %d shape variants, the forms left alone, untouched text and idempotency" % n)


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
/* (every byte of every vector register and every general register: these shapes move bytes and nothing else) */
static void run(int n, Ctx *a, Ctx *b) {
    if (memcmp(a->vreg, b->vreg, sizeof a->vreg) || memcmp(a->x, b->x, sizeof a->x)) {
        printf("state differs at %d\n", n);
        bad++;
    }
}
@@BODY@@
int main(void) {
    for (int s = 1; s <= 200; s++) {
        Ctx a; srand(s);
        for (int i = 0; i < 32; i++) {
            a.vreg[i][0] = ((uint64_t)rand() << 34) ^ ((uint64_t)rand() << 3) ^ rand();
            a.vreg[i][1] = ((uint64_t)rand() << 30) ^ rand();
            a.x[i] = ((uint64_t)rand() << 33) ^ ((uint64_t)rand() << 2) ^ rand();
        }
@@CASES@@
    }
    printf("%d cases differ\n", bad);
    return bad != 0;
}
"""


def compiled_cases():
    """every shape, at the sizes, lane counts and byte offsets the game's C has (and the edges around them)"""
    cases = []
    for src, mid, dst in ((21, 23, 23), (3, 7, 9), (0, 0, 5)):
        cases.append(ext_text(src, mid, dst))
    for w, off, lanes in ((4, 8, 2), (4, 0, 4), (4, 12, 2), (4, 4, 1), (1, 2, 16), (1, 0, 8), (2, 6, 4), (8, 8, 1)):
        cases.append(dup_text(5, off, w, lanes, w, 9))
    for od, os_, w in ((12, 0, 4), (4, 0, 4), (0, 0, 4), (8, 8, 4), (8, 0, 4), (2, 6, 2), (5, 3, 1), (0, 8, 8),
                       (8, 0, 8), (4, 12, 4), (0, 12, 4), (12, 0, 2)):
        cases.append(ins_text(7, 11, od, os_, w))
    for od, w in ((12, 4), (4, 4), (0, 8), (8, 8), (2, 2), (15, 1), (6, 4), (1, 1)):
        cases.append(ins_zero_text(6, od, w))
    for od, w, gen in ((4, 4, 22), (8, 4, 5), (12, 4, 9), (6, 4, 12), (0, 8, 3), (8, 8, 4), (15, 1, 7), (1, 2, 8),
                       (2, 4, 1)):
        cases.append(ins_gpr_text(6, gen, od, w))
    for w, lanes in ((4, 4), (4, 2), (1, 16), (2, 8), (8, 1), (2, 3), (1, 5)):
        cases.append(dup_gpr_text(9, lanes, w, 4))
    for off, w in ((4, 4), (8, 4), (12, 4), (2, 1), (0, 8), (8, 8), (6, 2)):
        cases.append(dup_scalar_text(3, off, w, 14))
    for off, w in ((4, 4), (8, 4), (12, 4), (0, 1), (8, 8), (2, 2), (15, 1)):
        cases.append(umov_text(3, off, w, 14))
    for off, w, mask in ((4, 4, "FFFFFFFF"), (0, 4, None), (0, 1, "FFFFFFFF"), (1, 1, "FFFFFFFF"), (6, 2, "FFFFFFFF"),
                         (8, 4, None)):
        cases.append(smov_text(3, off, w, 14, mask))
    for w in (4, 8):
        cases.append(fmov_fp_text(5, 10, w))
        cases.append(fmov_gpr_text(5, w, 10))
    cases.append(dup_text(1, 0, 4, 2, 8, 2))       # (left alone: both sides are the same text)
    cases.append(ins_text(7, 11, 0, 4, 8))         # (left alone: the source lane crosses the two halves)
    return cases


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
    cases = compiled_cases()
    new_cases = []
    for old in cases:
        new, _ = CE.compact(old)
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
        check(r.returncode == 0, "every rewritten shape computes the same bytes as the idiom: %s" % r.stdout[-500:])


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
