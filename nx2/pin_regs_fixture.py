"""nx2/pin_regs.py (A64_PIN_REGS): guest registers passed between lifted functions in host registers, game-free.

Isolation: the game's build never runs the pass: nx2/pin_regs.py is none of the lift's sources (make_game.lift_sources)
and nx2/rtgen.py's a64.h and a64_rt.c (the game's) have none of the pinned forms; write_rt's have them.

Text checks: the switches' values (register lists, ranges checked before they are made, limits; A64_PIN_ABI 1, 0, unset
and anything else); off, the lifted C is left byte for byte and a stale a64_pin.h goes; on, a function's head, its
pinned registers (after a cast too), its calls, returns, SVCs (stored before, read after) and traps (stored before); a
function that hands the context to a host call, or uses the register file as a whole, keeps a context-based body; the
declarations, the hooks' exit trampolines; the refusals (a setjmp owner's call, the gameplay HUD wrapper as
nx2/oot_patches.py writes it, main's locals on), each in a folder of its own that it leaves as it was, a refusal in a
later file included; the generated header in both modes.

Compiled checks (Clang: preserve_none and musttail; nx2/build.py compiles lifted code with clang on every OS): whole
programs emitted by the real lifter (a64_lift.Lifter.write, nx2/poll.py and nx2/entry_hooks.py installed) over a
made-up image (the instruction texts made up, as tests/test_split_giants.py does; the calls, returns, loops, polls, tail
calls, site-cached BLRs with more targets than a site keeps, a BR, an SVC, an HLE hook and an ENTRY_HOOK_SYM splice are
the emitter's and the runtime's: rt64's a64_rt.c is linked), each built plain (nx2/rtgen.py's runtime, the game's) and
pinned (pin_regs.write_rt's), run from the same random states with the lift's and the runtime's switches cleared. Every
callee lowers SP, makes an SVC in that frame and restores SP before it returns, so a register a call keeps is checked on
a site's hit, its second slot and its miss. The context after the run (every
register, the flags), the guest memory and the log of SVC and hook calls (each with a hash of the context it saw) must
be equal. Exact pinning is checked on callees that write any register; A64_PIN_ABI on callees that keep AAPCS64
(they change x0, x1 and the scratch registers only), the contract it relies on: there, in the plain build too, the
context after the run leaves out x2-x18 and x30, which AAPCS64 leaves undefined after a return (the host gets x0, x1).

The compiler: --cc, else $CC, else LONGSHOT_MINGW's clang when it is set (the Builder's llvm-mingw), else clang on
PATH; one that is missing, is not Clang, or does not take preserve_none with an indirect musttail as written (probed
with warnings as errors before anything is built: Clang 19 or later) fails the check.

Not one of tests/run_all.py's checks (it runs tests/test_*.py and nx2/test_*.py; beside nx2/pin_regs.py, not in tests/,
where any other .py counts as a shared helper and runs the whole suite): the experiment is no part of the game's build,
and the standard suite's Linux jobs install Ubuntu 24.04's clang, Clang 18, which has no preserve_none, so the strict
probe would fail there. Run it by hand with a Clang 19 or later:

    python -I -B nx2/pin_regs_fixture.py [--cc clang-19] [--cflags "--target=x86_64-w64-windows-gnu"]
    (Windows: the Builder's llvm-mingw is found through LONGSHOT_MINGW; Ubuntu 24.04: apt install clang-19, --cc clang-19)
"""
import argparse
import os
import random
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path)
import pin_regs  # noqa: E402

FAILS = []
SWITCHES = ("A64_", "HOS_", "RX_")   # (the lift's, the runtime's and the compile's switches: none inherited)


def check(ok, what):
    if not ok:
        FAILS.append(what)
        print("FAIL: " + what)


def clean_env(drop=(), **kw):
    """this process's environment without any lift, runtime or compile switch; main's locals off (A64_LOCAL_REGS=0,
    A64_LOCAL_FLAGS=0: the pass's condition) unless named in drop; then kw"""
    e = {k: v for k, v in os.environ.items() if not k.upper().startswith(SWITCHES)}
    e.update({k: "0" for k in ("A64_LOCAL_REGS", "A64_LOCAL_FLAGS") if k not in drop})
    e.update(kw)
    return e


def env(drop=(), **kw):
    return mock.patch.dict(os.environ, clean_env(drop, **kw), clear=True)


def refused(what, call):
    try:
        call()
    except SystemExit:
        return
    check(False, what)


def snapshot(d):
    return {name: open(os.path.join(d, name), "rb").read() for name in sorted(os.listdir(d))}


# ---- text checks ---------------------------------------------------------------------------------------------------
PLAIN = """#include "a64.h"
void f_80000100(Ctx *A64_NOESC);
void f_80000200(Ctx *A64_NOESC);
void f_80000000(Ctx *__restrict A64_NOESC c) {
    { uint64_t _r = ((uint64_t)(uint32_t)c->x[0]) << 1; c->x[31] = _r; c->x[2] = _r; }
c->x[30] = 0x80000008ULL; f_80000100(c);
    a64_svc(c, 7u);
if (c->x[2] == 0) { TAILCALL(f_80000200); }
{ uint64_t _t = c->x[9]; c->x[30] = 0x80000014ULL; A64_ICALL(c, _t); }
    a64_trap(c, 0x80000018ULL, 0x00000000u); return;
return;
}
void f_80000100(Ctx *__restrict A64_NOESC c) {
    c->x[0] += 1; hos_probe(c);
return;
}
void f_80000200(Ctx *__restrict A64_NOESC c) {
    memcpy(c->x + 1, c->x, 8);
return;
}
"""
HOOKS = """#include "a64.h"
void hos_hle(Ctx *A64_NOESC);
void f_80000300(Ctx *A64_NOESC c) { TAILCALL(hos_hle); }
"""


def text_checks():
    with env(A64_PIN_REGS="0-7, 30,sp"):
        check(pin_regs.regs() == (0, 1, 2, 3, 4, 5, 6, 7, 30, 31), "A64_PIN_REGS takes numbers, ranges and sp")
    with env(A64_PIN_REGS="29-31,0"):
        check(pin_regs.regs() == (0, 29, 30, 31), "A64_PIN_REGS: a range and a number, sorted")
    # (a range is checked before it is made: 0-1000000000 is refused at once, not built; 31-0 is no empty set)
    for bad in ("0-10", "x0,y", "40", "0-1000000000", "31-0", "5-3", "\u0663", "0-\u0663", "-3", "0-", ","):
        with env(A64_PIN_REGS=bad):
            refused("A64_PIN_REGS=%s is refused" % ascii(bad), pin_regs.regs)
    with env():
        check(pin_regs.regs() == () and not pin_regs.abi(), "unset: off")
    for value, trust in (("1", True), ("0", False), ("", False)):
        with env(A64_PIN_ABI=value):
            check(pin_regs.abi() is trust, "A64_PIN_ABI=%r: %s" % (value, "AAPCS64" if trust else "exact"))
    for bad in ("yes", "2", "true"):
        with env(A64_PIN_ABI=bad):
            refused("A64_PIN_ABI=%r is refused" % bad, pin_regs.abi)

    d = tempfile.mkdtemp(prefix="pin-regs-text-")
    try:
        for name, text in (("code_000.c", PLAIN), ("a64_hooks.c", HOOKS), ("a64_pin.h", "stale\n")):
            open(os.path.join(d, name), "w", newline="\n").write(text)
        with env():
            check(pin_regs.pin_dir(d) is None, "off: pin_dir does nothing")
        check(open(os.path.join(d, "code_000.c"), newline="").read() == PLAIN and
              open(os.path.join(d, "a64_hooks.c"), newline="").read() == HOOKS, "off: the lifted C is left byte for byte")
        check(not os.path.exists(os.path.join(d, "a64_pin.h")), "off: a stale a64_pin.h is removed")
        with env(A64_PIN_REGS="0,2,31"):
            st = pin_regs.pin_dir(d)
        s = open(os.path.join(d, "code_000.c")).read()
        hooks = open(os.path.join(d, "a64_hooks.c")).read()
        header = open(os.path.join(d, "a64_pin.h")).read()
    finally:
        shutil.rmtree(d, ignore_errors=True)
    check(st == {"pinned": 1, "context": 2}, "one function pinned, two context based: %s" % st)
    at = {e: s.index("A64Ret f_%08x(Ctx *__restrict" % e) for e in (0x80000000, 0x80000100, 0x80000200)}
    main = s[at[0x80000000]:at[0x80000100]]
    check("\nA64_PFN A64Ret f_80000000(Ctx *__restrict A64_NOESC c, A64_PIN_PARAMS) {\n" in s, "the pinned head")
    check("((uint64_t)(uint32_t)x0_) << 1; x31_ = _r; x2_ = _r;" in main, "pinned registers renamed, after a cast too")
    check("c->x[30] = 0x80000008ULL; A64_PCALL(f_80000100);" in main, "a call hands the pinned registers on (x30 is not pinned)")
    check("A64_PIN_STORE(c); a64_svc(c, 7u); A64_PIN_LOAD(c);" in main, "an SVC: stored before, read again after")
    check("if (x2_ == 0) { TAILCALL(f_80000200); }" in main, "a tail call")
    check("A64_ICALL(c, _t);" in main and "_t = c->x[9]" in main, "an indirect call (x9 not pinned)")
    check("(A64_PIN_STORE(c), a64_trap)(c, 0x80000018ULL, 0x00000000u); A64_PRETURN;" in main, "a trap sees the registers")
    check(main.count("A64_PRETURN;") == 2 and "return;" not in main, "every return returns the pinned registers")
    host = s[at[0x80000100]:at[0x80000200]]
    check(host.startswith("A64Ret f_80000100(Ctx *__restrict A64_NOESC c, A64_PIN_PARAMS) { A64_PIN_STORE(c);\n")
          and "c->x[0] += 1; hos_probe(c);" in host and "A64_PRETURN_CTX;" in host,
          "a function handing the context to a host call keeps a context-based body")
    whole = s[at[0x80000200]:]
    check("A64_PIN_STORE(c);\n" in whole and "memcpy(c->x + 1, c->x, 8);" in whole,
          "a function using the register file as a whole keeps a context-based body")
    check("A64_PFN A64Ret f_80000100(Ctx *A64_NOESC, A64_PIN_PARAMS);" in s, "the declarations")
    check("A64_PFN A64Ret f_80000300(Ctx *A64_NOESC c, A64_PIN_PARAMS) { A64_PIN_STORE(c); hos_hle(c); A64_PIN_LOAD(c); "
          "A64_PRETURN; }" in hooks and "void hos_hle(Ctx *A64_NOESC);" in hooks, "a hook: an exit trampoline to the host")
    check("#define A64_PIN_PARAMS uint64_t x0_, uint64_t x2_, uint64_t x31_" in header, "the header's parameters")
    check("#define A64_PIN_RET(c) ((c)->x[2] = x2_, (A64Ret){x0_, x31_})" in header and
          "#define A64_PIN_RET(c) ((c)->x[2] = x2_, (c)->x[31] = x31_, x0_)" in header,
          "exact: x0 and SP return in registers (one on Win64), the rest through the context")
    abi = pin_regs.header((0, 1, 2, 30, 31), True)
    check("#define A64_PIN_RET(c) ((A64Ret){x0_, x1_})" in abi and "#define A64_PIN_BACK(c, r) (x0_ = (r).a, x1_ = (r).b)" in abi
          and "#define A64_PIN_RET(c) ((c)->x[1] = x1_, x0_)" in abi, "A64_PIN_ABI: x0 and x1 come back, the caller keeps the rest")
    refusal_checks()
    isolation_checks()


SETJMP = "void f_80000400(Ctx *__restrict A64_NOESC c) {\nif (recomp_sj_setjmp(_sj) == 0) f_80000000(c);\nreturn;\n}\n"


def hud_wrapped():
    """made-up lifted C for the gameplay HUD's function, wrapped as nx2/oot_patches.py's patch wraps it: a plain helper
    with the function's body, defined after the wrapper, before the next lifted function"""
    import oot_patches
    head = oot_patches.MENU_TICK_HEAD
    src = ('#include "a64.h"\n' + head + "    c->x[0] += 1;\nreturn;\n}\n" +
           "void f_80000100(Ctx *__restrict A64_NOESC c) {\n    c->x[0] += 2;\nreturn;\n}\n")
    out = oot_patches.patch_gameplay_hud_screen(src)
    check(out is not None and "void gameplay_hud_update_game(Ctx *__restrict A64_NOESC c) {" in out,
          "the gameplay HUD patch wraps the made-up function")
    return out or src


def refusal_checks():
    """each refusal in a folder of its own, left byte for byte as it was: no a64_pin.h, no file rewritten"""
    cases = (   # (what, the switches (main's locals named in drop stay unset: on, main's default), the folder's files)
        ("a setjmp owner's call in a later file", {}, {"code_000.c": PLAIN, "code_001.c": SETJMP}),
        ("the gameplay HUD wrapper's helper between lifted functions", {}, {"code_000.c": PLAIN, "code_001.c": hud_wrapped()}),
        ("A64_LOCAL_REGS=4", {"A64_LOCAL_REGS": "4"}, {"code_000.c": PLAIN}),
        ("main's locals on (A64_LOCAL_REGS and A64_LOCAL_FLAGS unset)", {"drop": ("A64_LOCAL_REGS", "A64_LOCAL_FLAGS")},
         {"code_000.c": PLAIN}),
        ("A64_LOCAL_FLAGS=1", {"A64_LOCAL_FLAGS": "1"}, {"code_000.c": PLAIN}),
    )
    for what, sw, files in cases:
        d = tempfile.mkdtemp(prefix="pin-regs-refused-")
        try:
            for name, text in files.items():
                open(os.path.join(d, name), "w", newline="\n").write(text)
            before = snapshot(d)
            with env(A64_PIN_REGS="0,2,31", **sw):
                refused("%s stops the pass" % what, lambda: pin_regs.pin_dir(d))
            check(snapshot(d) == before, "%s: the folder is left as it was" % what)
        finally:
            shutil.rmtree(d, ignore_errors=True)


def isolation_checks():
    """the game's build never meets the pass: not one of the lift's sources, and the game's runtime is rtgen's alone"""
    import importlib.util
    import rtgen
    spec = importlib.util.spec_from_file_location("make_game_for_pin_regs", os.path.join(ROOT, "nx2", "make_game.py"))
    make_game = importlib.util.module_from_spec(spec)
    with env():
        spec.loader.exec_module(make_game)
        sources = {os.path.normcase(os.path.abspath(f)) for f in make_game.lift_sources()}
    check(os.path.normcase(os.path.join(ROOT, "nx2", "pin_regs.py")) not in sources,
          "nx2/pin_regs.py is none of the lift's sources (the game's lift key)")
    check(os.path.normcase(os.path.join(ROOT, "nx2", "lift.py")) in sources, "lift_sources is read (nx2/lift.py in it)")
    d = tempfile.mkdtemp(prefix="pin-regs-rt-")
    try:
        rtgen.write(os.path.join(d, "game"))
        pin_regs.write_rt(os.path.join(d, "pinned"))
        game, pinned = snapshot(os.path.join(d, "game")), snapshot(os.path.join(d, "pinned"))
    finally:
        shutil.rmtree(d, ignore_errors=True)
    check(not any(w in game[n] for n in game for w in (b"a64_pin", b"preserve_none", b"a64_run", b"A64_PIN")),
          "rtgen's a64.h and a64_rt.c (the game's) have none of the pinned forms")
    h, rt = pinned["a64.h"].decode(), pinned["a64_rt.c"].decode()
    check('#include "a64_pin.h"' in h and "__attribute__((preserve_none))" in h and "#define a64_run(c, f)" in h,
          "write_rt's a64.h: the pinned forms")
    check(rt.count("a64_run(c, f);") == 3 and "a64_run(c, ((A64Fn)" in rt, "write_rt's a64_rt.c runs lifted functions through a64_run")


# ---- compiled checks: programs emitted by the real lifter ----------------------------------------------------------
BASE = 0x80000000
MAIN, CALLEE, JUMPER, TAIL = BASE + 0x1000, BASE + 0x100000, BASE + 0x100100, BASE + 0x100200
VIRT, HOOK = BASE + 0x200000, BASE + 0x200300   # (BLR targets: VIRT, +0x100, +0x200 and the hook: four, a site keeps two)
PROBED = VIRT + 0x100   # (its C starts with an ENTRY_HOOK_SYM splice, nx2/entry_hooks.py: a context-based body)
RET = 0xd65f03c0


def _rel(pc, t, bits):
    return ((t - pc) >> 2) & ((1 << bits) - 1)


class _Image:
    names = {}

    def __init__(self, words, entries, hooks):
        self.words, self.entries, self.hooks = words, set(entries), hooks

    def word(self, pc):
        return self.words.get(pc, 0xD503201F)   # (a NOP: the jump-table search reads back past a function's start)

    def in_code(self, pc):
        return pc in self.words

    def read(self, pc, n):
        return b"".join(struct.pack("<I", self.words[pc + 4 * i]) for i in range(n // 4))


def made_up_program(rng, blocks, conforming):
    """(words, texts): MAIN in blocks of made-up instructions, each ending in a branch, a loop, a call (BL CALLEE, BL
    JUMPER, BL HOOK, BLR X9 to one of four targets), an SVC or a tail call; the callees made up too, each in a frame of
    its own (SP lowered, an SVC there, SP restored before RET). conforming: the callees change only x0, x1 and x9-x15
    (AAPCS64's results and scratch) and SP as AAPCS64 does, else any register MAIN may"""
    texts, words, n = {}, {}, [0]

    def op(text):
        n[0] += 1
        w = 0x91000000 | n[0] << 10 | 3 << 5 | 3   # (an ADD: an "op" to the lifter; its C is this text)
        texts[w] = (text, 0)
        return w
    work = [r for r in range(0, 31) if r not in (1, 2, 9, 10, 28)]   # (x1, x2: memory bases; x9, x10: BLR / BR targets; x28: the count)
    cwork = [0, 11, 12, 13, 14, 15] if conforming else [r for r in work if r != 30] + [11]
    # (a conforming callee's x1, a result, stays a memory base)
    setx1 = op("    c->x[1] = 0x1000ULL + (c->x[0] & 0xff8ULL);")

    def body_op(regs):
        k = rng.random()
        d, s, imm = rng.choice(regs), rng.choice(work), rng.randint(1, 4095)
        if k < 0.35:
            return op("    { uint64_t _a=c->x[%d], _b=%dULL; uint64_t _r=_a*%d+_b; c->x[%d]=_r; }" % (s, imm, 2 * imm + 1, d))
        if k < 0.55:
            return op("    c->x[%d]=recomp_load64(c,c->x[%d] + %d);" % (d, rng.choice((1, 2)), 8 * rng.randint(0, 63)))
        if k < 0.75:
            return op("    { uint64_t _b=c->x[%d]; int64_t _o=%d; recomp_store64(c,(_b+_o),c->x[%d]); }"
                      % (rng.choice((1, 2)), 8 * rng.randint(0, 63), s))
        if k < 0.85:
            return op("    { uint64_t _r = ((uint64_t)(uint32_t)c->x[%d]) ^ c->x[%d]; c->x[%d] = _r; }" % (s, rng.choice(work), d))
        return op("    { uint64_t _a=c->x[%d], _b=%dULL; uint64_t _r=_a-_b; c->n=(int64_t)_r<0; c->z=_r==0; c->c=_a>=_b; "
                  "c->v=((int64_t)_a<0)!=((int64_t)_b<0)&&((int64_t)_r<0)!=((int64_t)_a<0); }" % (s, imm))
    dec = op("    if (c->x[28]) c->x[28] -= 1;")
    pick = op("    c->x[9] = 0x%xULL + (c->x[28] %% 4) * 0x100ULL;" % VIRT)
    starts, pc = [], MAIN
    plan = [[body_op(work) for _ in range(rng.randint(3, 8))] for _ in range(blocks)]
    for ops in plan:
        starts.append(pc)
        pc += 4 * (len(ops) + 2)
    for i, ops in enumerate(plan):
        pc = starts[i]
        for w in ops:
            words[pc] = w
            pc += 4
        r = rng.random()
        if i + 1 == blocks:   # (the end: a tail call; the callees return)
            words[pc], words[pc + 4] = body_op(work), 0x14000000 | _rel(pc + 4, TAIL, 26)
        elif r < 0.2 and i > 1:   # a loop: x28 counts down, CBNZ back (its back edge polls)
            words[pc], words[pc + 4] = dec, 0xB5000000 | _rel(pc + 4, starts[rng.randint(max(0, i - 3), i)], 19) << 5 | 28
        elif r < 0.32:   # B.cond forward
            words[pc] = body_op(work)
            words[pc + 4] = 0x54000000 | _rel(pc + 4, starts[rng.randint(i + 1, min(blocks - 1, i + 5))], 19) << 5 | rng.choice((0, 1, 2, 3, 10, 11))
        elif r < 0.47:
            words[pc], words[pc + 4] = body_op(work), 0x94000000 | _rel(pc + 4, CALLEE, 26)
        elif r < 0.57:
            words[pc], words[pc + 4] = body_op(work), 0x94000000 | _rel(pc + 4, JUMPER, 26)
        elif r < 0.64:
            words[pc], words[pc + 4] = body_op(work), 0x94000000 | _rel(pc + 4, HOOK, 26)
        elif r < 0.8:
            words[pc], words[pc + 4] = pick, 0xD63F0000 | 9 << 5   # BLR X9
        elif r < 0.88:
            words[pc], words[pc + 4] = body_op(work), 0xD4000001 | rng.randint(0, 255) << 5   # SVC
        elif r < 0.94:   # CBZ into another entry: a tail call
            words[pc], words[pc + 4] = body_op(work), 0xB4000000 | _rel(pc + 4, TAIL, 19) << 5 | rng.choice(work)
        else:
            words[pc], words[pc + 4] = body_op(work), body_op(work)
    frame, unframe = op("    c->x[31] -= 0x40ULL;"), op("    c->x[31] += 0x40ULL;")
    for e in (CALLEE, VIRT, VIRT + 0x100, VIRT + 0x200, TAIL):
        # (an SVC in the callee's frame stores the lowered SP to the context; a call returning by A64_PIN_ABI does not
        # hand SP back, so the context still holds it when the caller reads its registers there again)
        words[e], words[e + 4], pc = frame, 0xD4000001 | rng.randint(0, 255) << 5, e + 8
        for _ in range(rng.randint(1, 5)):
            words[pc] = body_op(cwork) if not conforming or rng.random() < 0.7 else setx1
            pc += 4
        words[pc], words[pc + 4] = unframe, RET
    words[JUMPER] = op("    c->x[10] = 0x%xULL;" % TAIL)
    words[JUMPER + 4] = 0xD61F0000 | 10 << 5   # BR X10 (no table: an indirect jump)
    return words, texts


DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
#include "a64.h"
#ifndef a64_run   /* (the plain build: nx2/rtgen.py's runtime, the game's) */
#define a64_run(c, f) (f)(c)
#endif
uint8_t guest_mem[1 << 16];
static uint64_t log_[1 << 14]; static int nlog;
static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 1099511628211ULL; }
static uint64_t hc(const Ctx *c) { uint64_t x = 1469598103934665603ULL; for (int i = 0; i < 32; i++) x = mix(x, c->x[i]);
    return mix(x, c->n | c->z << 1 | c->c << 2 | c->v << 3); }
static void ev(Ctx *c, uint64_t kind) { if (nlog < (1 << 14)) log_[nlog++] = kind ^ hc(c); }
void a64_poll_cur(void) {}
void a64_poll(Ctx *A64_NOESC c) { (void)c; }
void a64_svc(Ctx *A64_NOESC c, uint32_t imm) { ev(c, imm); c->x[0] = hc(c) & 0xffff; }
void hos_test_hook(Ctx *A64_NOESC c) { ev(c, 1000); c->x[0] = c->x[0] * 3 + 1; }
/* (nx2/entry_hooks.py's splice: it sees the caller's registers in the context, and takes every third call) */
int entry_sym_pin_probe(Ctx *A64_NOESC c) { ev(c, 2000); if (c->x[0] % 3) return 0; c->x[0] = c->x[0] * 5 + 7; return 1; }
int main(void) {
    uint64_t digest = 1469598103934665603ULL;
    static Ctx c;
    for (int s = 0; s < 200; s++) {
        srand(s);
        memset(&c, 0, sizeof c);
        for (int i = 0; i < 31; i++) c.x[i] = (uint64_t)rand() << 40 ^ (uint64_t)rand() << 20 ^ (uint64_t)rand();
        c.x[1] = 0x1000 + 8 * (rand() % 512); c.x[2] = 0x6000 + 8 * (rand() % 512); c.x[28] = 20 + rand() % 20;
        c.x[31] = 0xF000; c.n = rand() & 1; c.z = rand() & 1; c.c = rand() & 1; c.v = rand() & 1;
        for (size_t i = 0; i < sizeof guest_mem; i++) guest_mem[i] = (uint8_t)rand();
        nlog = 0;
        A64Fn f = a64_lookup(MAIN);
        if (!f) { printf("no MAIN\n"); return 2; }
        a64_run(&c, f);
#ifdef AAPCS_END   /* (AAPCS64: x2-x18 and x30 undefined after a return; A64_PIN_ABI hands the host only x0, x1) */
        for (int i = 2; i <= 18; i++) c.x[i] = 0;
        c.x[30] = 0;
#endif
        digest = mix(digest, hc(&c));
        for (size_t i = 0; i < sizeof guest_mem; i += 8) { uint64_t v; memcpy(&v, guest_mem + i, 8); digest = mix(digest, v); }
        for (int i = 0; i < nlog; i++) digest = mix(digest, log_[i]);
        digest = mix(digest, (uint64_t)nlog);
    }
    printf("%016llx\n", (unsigned long long)digest);
    return 0;
}
"""


def lift(seed, conforming, gen):
    """the made-up program as the lift writes it: every function, the table and the hooks"""
    import a64_lift
    import a64emit  # noqa: F401
    import entry_hooks
    import poll
    poll.install()
    entry_hooks.install()
    words, texts = made_up_program(random.Random(seed), 40, conforming)
    L = a64_lift.Lifter(_Image(words, (MAIN, CALLEE, JUMPER, TAIL, VIRT, VIRT + 0x100, VIRT + 0x200), {HOOK: "hos_test_hook"}))
    L.discover()
    L.setjmp_owner = {}
    L.entry_hooks = {PROBED: entry_hooks.line("pin_probe")}   # (as entry_hooks.add records one)
    L.no_local.add(PROBED)
    # (Lifter.write translates the instructions with a64emit: the made-up texts stand in for it)
    with mock.patch("a64emit.translate", lambda items: ([texts[w][0] for _, w in items], [0] * len(items))), \
            mock.patch("a64_lift.op_text", lambda t, fpx: t), env():
        L.write(gen)
    for h in ("a64_suyu.h", "a64_fpx.h"):
        open(os.path.join(gen, h), "w").write("")
    return L


def find_cc(asked):
    """Clang: --cc, else $CC, else LONGSHOT_MINGW's (its target and runtime: another clang on PATH cannot use them), else
    clang on PATH. None when the one asked is not Clang, or there is none"""
    cands = [asked] if asked else [os.environ.get("CC")]
    m = os.environ.get("LONGSHOT_MINGW")
    if m and not asked:
        cands += [os.path.join(m, "bin", n) for n in ("x86_64-w64-mingw32-clang.exe", "clang.exe", "clang")]
    if not asked:
        cands.append("clang")
    for c in cands:
        if not c:
            continue
        exe = shutil.which(c) or (c if os.path.isfile(c) else None)
        if not exe:
            continue
        r = subprocess.run([exe, "--version"], capture_output=True, text=True)
        if r.returncode == 0 and "clang" in r.stdout.lower():
            return exe
        if asked:
            return None
    return None


VARIANTS = (   # (name, the switches, which programs: exact pinning on any callees, A64_PIN_ABI on conforming ones)
    ("x0", {"A64_PIN_REGS": "0"}, (False, True)),
    ("x0 sp", {"A64_PIN_REGS": "0,31"}, (False, True)),
    ("x0-x3 x19 x29 x30 sp", {"A64_PIN_REGS": "0-3,19,29-31"}, (False, True)),
    ("ten", {"A64_PIN_REGS": "0-7,30,31"}, (False, True)),
    ("ABI four", {"A64_PIN_REGS": "0,1,30,31", "A64_PIN_ABI": "1"}, (True,)),
    ("ABI ten", {"A64_PIN_REGS": "0-7,30,31", "A64_PIN_ABI": "1"}, (True,)),
)


PROBE = r"""
#include <stdint.h>
typedef struct Ctx Ctx;
#define A64_PFN __attribute__((preserve_none))
typedef A64_PFN uint64_t (*Fn)(Ctx *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t);
extern Fn table[2];
A64_PFN uint64_t leaf(Ctx *c, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h,
                      uint64_t i, uint64_t j, uint64_t k) { (void)c; return a + b + d + e + f + g + h + i + j + k; }
A64_PFN uint64_t jump(Ctx *c, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h,
                      uint64_t i, uint64_t j, uint64_t k) {
    __attribute__((musttail)) return table[a & 1](c, a, b, d, e, f, g, h, i, j, k);
}
"""


def probe(cc, cflags, d):
    """the selected compiler takes the convention as the pass writes it: preserve_none (an ignored attribute is an error
    here, as the builds silence warnings) and an indirect musttail with the context and ten registers"""
    src, obj = os.path.join(d, "probe.c"), os.path.join(d, "probe.o")
    open(src, "w", newline="\n").write(PROBE)
    r = subprocess.run([cc] + cflags + ["-O2", "-c", "-Werror", "-Wignored-attributes", src, "-o", obj],
                       capture_output=True, text=True, env=clean_env())
    check(r.returncode == 0, "%s takes preserve_none and an indirect musttail: %s" % (cc, (r.stdout + r.stderr)[-1500:]))
    return r.returncode == 0


def compiled_checks(cc, cflags):
    import rtgen
    d = tempfile.mkdtemp(prefix="pin-regs-")
    try:
        if not probe(cc, cflags, d):
            return
        rt_plain = rtgen.write(os.path.join(d, "rt64"))   # (the game's runtime)
        rt_pinned = pin_regs.write_rt(os.path.join(d, "rt64_pinned"))
        open(os.path.join(d, "driver.c"), "w", newline="\n").write(DRIVER)
        open(os.path.join(d, "pre.h"), "w").write("#include <stdint.h>\nextern uint8_t guest_mem[];\n")

        def build(tag, gen, opt, conforming, rt):
            exe = os.path.join(d, tag + ".exe")
            fl = cflags + ["-" + opt, "-mcx16", "-ffp-contract=off", "-fno-strict-aliasing", "-I" + rt, "-I" + gen,
                           "-I" + os.path.join(kit.KIT, "rt"), "-DA64_POLLING", "-DA64_WRITE_TRACK",
                           "-DA64_HOST_BASE=((uintptr_t)guest_mem)", "-include", os.path.join(d, "pre.h"), "-Wno-everything",
                           "-mllvm", "-capture-tracking-max-uses-to-explore=5000", "-DMAIN=%#xULL" % MAIN]
            fl += ["-DAAPCS_END"] if conforming else []   # (the plain build too: both hashed the same way)
            srcs = sorted(os.path.join(gen, f) for f in os.listdir(gen) if f.endswith(".c"))
            r = subprocess.run([cc] + fl + srcs + [os.path.join(rt, "a64_rt.c"), os.path.join(d, "driver.c"), "-o", exe],
                               capture_output=True, text=True, env=clean_env())
            check(r.returncode == 0, "%s compiles: %s" % (tag, (r.stdout + r.stderr)[-2000:]))
            if r.returncode:
                return None
            r = subprocess.run([exe], capture_output=True, text=True, timeout=300, env=clean_env())
            check(r.returncode == 0, "%s runs: exit %d %s" % (tag, r.returncode, r.stdout[-200:]))
            return r.stdout.strip() if r.returncode == 0 else None
        for seed in (1, 2, 3):
            for conforming in (False, True):
                gen = os.path.join(d, "gen_%d_%d" % (seed, conforming))
                L = lift(seed, conforming, gen)
                kinds = {k[0] for body, _ in L.funcs.values() for k, _ in body.values()}
                check({"bl", "blr", "br", "svc", "ret", "b", "cbz"} <= kinds, "the program has every transfer: %s" % sorted(kinds))
                plain = {name: open(os.path.join(gen, name), "rb").read() for name in os.listdir(gen)}
                with env():
                    pin_regs.pin_dir(gen)
                check({name: open(os.path.join(gen, name), "rb").read() for name in os.listdir(gen)} == plain,
                      "seed %d: off, the lifted C is byte for byte the lift's" % seed)
                for opt in ("O1", "O2"):
                    ref = build("plain_%d_%d_%s" % (seed, conforming, opt), gen, opt, conforming, rt_plain)
                    for name, sw, programs in VARIANTS:
                        if conforming not in programs:
                            continue
                        g = os.path.join(d, "gen_%d_%d_%s" % (seed, conforming, name.replace(" ", "_")))
                        if not os.path.exists(g):
                            shutil.copytree(gen, g)
                            with env(**sw):
                                st = pin_regs.pin_dir(g)
                            code = "".join(open(os.path.join(g, f)).read() for f in sorted(os.listdir(g)) if f.startswith("code_"))
                            head = "A64_PFN A64Ret f_%08x(Ctx *__restrict A64_NOESC c, A64_PIN_PARAMS) { A64_PIN_STORE(c);\n" % PROBED
                            check(st["context"] >= 1 and head in code and "entry_sym_pin_probe(c)" in code,
                                  "seed %d, %s: the spliced function keeps a context-based body: %s" % (seed, name, st))
                        got = build("pin_%d_%d_%s_%s" % (seed, conforming, name.replace(" ", "_"), opt), g, opt, conforming,
                                    rt_pinned)
                        what = "%s callees" % ("AAPCS64" if conforming else "any")
                        print("seed %d, %s, %s, %s: plain %s, pinned %s" % (seed, what, opt, name, ref, got))
                        check(ref is not None and got == ref, "seed %d, %s, %s, %s: the pinned program runs as the plain one"
                              % (seed, what, opt, name))
    finally:
        shutil.rmtree(d, ignore_errors=True)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc")
    p.add_argument("--cflags", default="", help="more flags for the compiler (a --target, say)")
    a = p.parse_args()
    text_checks()
    cc = find_cc(a.cc)
    check(cc is not None, "a Clang compiler (--cc, $CC, clang on PATH or LONGSHOT_MINGW)")
    if cc:
        compiled_checks(cc, shlex.split(a.cflags))
    print("%d failed" % len(FAILS) if FAILS else "all passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
