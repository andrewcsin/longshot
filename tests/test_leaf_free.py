"""(longshot) The whole-function check without the game: nx2/test_leaf.py's comparison of lifted functions against Unicorn,
over made-up functions instead of the game's.

nx2/test_leaf.py lifts random functions out of the game's modules, runs them natively and in Unicorn (ARMv8.x "max" CPU) and
compares the results, but it needs the game, so it is skipped everywhere. This makes the functions instead, from a seeded
generator, and lifts them through the production emitter: the passes nx2/lift.py installs, in its order (nx2/insn.py's forms,
the fast float regions of nx2/fastfp.py, nx2/dead_flags.py, nx2/walk.py, nx2/lift_fixes.py, nx2/entry_hooks.py,
nx2/suyu_rt_fixes.py, then nx2/poll.py's loop polls, as with --write), each instruction through a64_lift.op_text and each
file through a64_lift.mark_groups last, then built with the lifted code's flags (nx2/build.py: -O1, -march for this CPU,
-ffp-contract=off, -fno-strict-aliasing, -mcx16, A64_POLLING, A64_WRITE_TRACK) on the 64-bit guest window (nx2/rtgen.py).

The functions:
  - straight runs of instructions drawn as tests/test_insn_free.py draws them (random words of the load/store, data-processing
    and SIMD/FP classes, grouped by form), leaving out every form tests/insn_free_known.txt lists, every signed LSE min/max
    form (Unicorn's bug that the list names: it has only the ones its own draw caught), each word the translator does not
    handle, and the exclusive loads and stores (their monitor is the harness's stub, not the runtime's). Each drawn word's
    registers are fitted: loads and stores address the scratch area only, through x20-x23 (pointers set in the state; pre-
    and post-index writeback moves them by a multiple of 16), SP and, in a function with a frame, x29, with x24 a small
    index; no drawn word writes x20-x26, x28-x30 or SP. A word Unicorn rejects alone is dropped. The code keeps to the
    AAPCS64 for NZCV, as the lifter's dead flags assume: a word or B.cond reading a flag goes only where every path has set
    it (a64_lift.flag_masks of its C), all four at a root's entry (the state's), none at a callee's entry or after a BL;
  - control flow: forward B.cond (after a flag-setting compare), CBZ/CBNZ and TBZ/TBNZ over a few instructions, if/else with
    a forward B, counted loops (x25, or x28 in a callee: MOVZ, the body, SUBS + B.NE or SUB + CBNZ back), a block below the
    function's entry reached by a conditional branch and branching back (nx2/lift_fixes.py's entry goto), a frame (STP x29,
    x30 pre-index, MOV x29, SP, SUB SP for locals, LDP post-index), BL to a second made-up function, a tail call (B to it),
    and runs of 8-14 single-precision float ops (scalar FADD/FSUB/FMUL/FDIV/FSQRT/FMADD family, vector 2S/4S FADD/FSUB/FMUL/
    FMLA/FMLS), which nx2/fastfp.py makes fast regions. Every function ends with RET (or the tail call into one that does);
  - entry hooks (nx2/entry_hooks.py): about one function in five starts with a spliced hook, as the standalone lift splices
    host/nn_libc.c's, here harness functions that count their calls and decline (return 0, the lifted code runs on); half
    with ENTRY_HOOK_SYM_FROM's size gate (x2 >= 64). The count must be Unicorn's count of entries into those functions.

The image is synthetic (nx2/image.py's EdenImage made without an exefs, as tests/test_walk.py makes one, at 0x80000000), its
entries the made-up functions'; the lifter discovers it as the lift does (a64_lift.Lifter.discover). Each root runs from
--states random states: x0-x19, x27 test_leaf's mix of small numbers, random values and scratch pointers, x20-x23 pointers
into the scratch area, x24 a small multiple of 16, random NZCV, FPCR 0 or FZ, FPSR 0 or IXC (the fast float gate), V0-V31
float lanes, doubles or random bits; the scratch area (1 MB above 4 GB) test_leaf's splitmix64 words, the stack in it.

Compared after the return, as test_leaf.py does: X0-X30, SP, V0-V31, every 4 KB page of the scratch area that ends up
different (page set and contents), and FPSR's cumulative bits, reported apart (--fpsr: they fail too). NZCV is not compared:
flags are dead at a return (the AAPCS64), and the lifter drops the flag stores no later instruction reads. Also checked: a
changed scratch page outside the stack has its write-watch mark (A64_WRITE_TRACK's a64_dirty, after mark_groups; stores
through SP and the frame pointer are unmarked by design), the entry hooks' call counts, and that no function halted. A case
Unicorn faults in or does not return from within 400,000 instructions is not comparable and is skipped; a case the native
harness crashes in fails.

Not checked: the game's own instruction mix and code shapes (nx2/test_leaf.py), indirect calls and branches, jump tables,
PLT stubs, SVCs, exclusive pairs, the system registers, A64_LOCAL_REGS (off by default), and an entry hook that takes the
call. On a mismatch it prints the function's disassembly, the state and the differing registers (--show-c: the lifted C
too), keeps its build folder and exits 1. The lifted C compiles one file at a time unless --jobs says more (a timed run may
share the PC).

It has teeth (each by hand, then restored, 2026-11-18, --count 50): ADD (immediate) emitted as SUB in nx2/insn.py's
translate (11 of 49 roots fail), B.GE emitted as B.LT in nx2/fastfp.py's emit_function (8), nx2/lift_fixes.py's entry goto
left out (11: the functions with a block below their entry), the LSE ops' A64_MARK left out in nx2/insn.py (19: written
pages without their mark), and the fast float regions' AVX operands swapped in FASTFP_HEADER (10).

    python -I -B tests/test_leaf_free.py [--count 300] [--states 4] [--seed 1] [--cc clang] [--fpsr] [--show 3] [--show-c]
                                         [--keep] [--jobs 1]
"""
import argparse
import collections
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))   # (python -I leaves the script folder off: test_insn_free's draw)
sys.path.insert(0, os.path.join(ROOT, "nx2"))
RUN_ALL_ARGS = ["--cc", "clang"]
RUN_ALL_MODULES = ["unicorn", "capstone", "numpy"]

import kit  # noqa: E402  (a64-kit on the path)
import nso2  # noqa: E402,F401
import insn  # noqa: E402
import fastfp  # noqa: E402
import dead_flags  # noqa: E402
import walk  # noqa: E402
import lift_fixes  # noqa: E402
import entry_hooks  # noqa: E402
import suyu_rt_fixes  # noqa: E402
import poll  # noqa: E402
import image as eden_image  # noqa: E402
import nx_image  # noqa: E402
import rtgen  # noqa: E402
import host_cpu  # noqa: E402
import a64emit  # noqa: E402
import a64_lift  # noqa: E402
import a64_rtgen  # noqa: E402
import toolchain  # noqa: E402

# nx2/lift.py's order (its module level, then poll.install() with --write): each one wraps the emit of the one before
insn.install()
fastfp.install()
dead_flags.install()
walk.install()
lift_fixes.install()
entry_hooks.install()
suyu_rt_fixes.install()
poll.install()

import numpy as np  # noqa: E402
import capstone  # noqa: E402
import unicorn  # noqa: E402
from unicorn import arm64_const as A  # noqa: E402
import test_leaf  # noqa: E402  (nx2/test_leaf.py: its state layout, scratch words and page hash; its installs are done above)
import test_insn_free  # noqa: E402  (its draw and known list)

BASE = eden_image.CODE_39BIT          # (the image's address, as Eglantine loads it)
SCRATCH, SCRATCH_SIZE, PAGE = test_leaf.SCRATCH, test_leaf.SCRATCH_SIZE, test_leaf.PAGE
SENTINEL = test_leaf.SENTINEL         # (LR of the outermost call: a mapped page with no code)
STACK_ZONE = SCRATCH + SCRATCH_SIZE - 0x24000   # (pages from here up are the stack's: no write-watch mark asked of them)
STATE, XREG, QREG, M64 = test_leaf.STATE, test_leaf.XREG, test_leaf.QREG, test_leaf.M64
FZ = 1 << 24

PTRS = (20, 21, 22, 23)    # base registers: pointers into the scratch area
IDX = 24                   # the index register: a small multiple of 16
CNT, CNT2 = 25, 28         # loop counters: a root's, a callee's
RESERVED = set(PTRS) | {IDX, CNT, 26, CNT2, 29, 30, 31}   # (no drawn word writes these; x29 the frame pointer, 31 SP)
FREE = [r for r in range(31) if r not in RESERVED]       # x0-x19, x27
FREE_EVEN = [r for r in FREE if not r & 1]
EXCLUSIVE = ("ldxr", "ldaxr", "ldxp", "ldaxp", "stxr", "stlxr", "stxp", "stlxp")
# (Unicorn's bug that tests/insn_free_known.txt names: version 2.1.4 compares the signed LSE min/max unsigned. The known list
# has the forms its own draw caught; here every one of them is left out, ldsmina as much as ldsminab)
UNICORN_LSE = ("ldsmax", "ldsmin", "stsmax", "stsmin")
HOOK_ANY, HOOK_GATE, GATE = "leaf_free_any", "leaf_free_gate", 64
COND_NAMES = ["eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"]

MD = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
MD.detail = True


def decode(w, pc=0x10000):
    return next(MD.disasm(struct.pack("<I", w), pc), None)


def form(ins):
    """an instruction's form, as test_insn_free groups and names them: the mnemonic and its vector arrangements"""
    arr = tuple(sorted(set(op.vas for op in ins.operands if getattr(op, "vas", 0))))
    return ins.mnemonic + (" (%s)" % ",".join(map(str, arr)) if arr else "")


def gpr(ins, r):
    """the number of a general register capstone names (31 for SP), or None (XZR, a vector or system register)"""
    name = ins.reg_name(r)
    if name in ("sp", "wsp"):
        return 31
    alias = {"fp": 29, "lr": 30}
    if name in alias:
        return alias[name]
    if name and name[0] in "xw" and name[1:].isdigit():
        return int(name[1:])
    return None


def mem_operand(ins):
    return next((op for op in ins.operands if op.type == capstone.arm64.ARM64_OP_MEM), None)


def written(ins, w):
    """the general registers (31 for SP) a word may write: capstone's view and the kit's (a64_lift.Lifter.writes)"""
    out = set()
    try:
        out = {g for g in (gpr(ins, r) for r in ins.regs_access()[1]) if g is not None}
    except capstone.CsError:
        pass
    return out | {r for r in RESERVED - {31} if a64_lift.Lifter.writes(w, r)}


def put(w, pos, r):
    return (w & ~(31 << pos)) | (r << pos)


# ---- the drawn instructions ---------------------------------------------------------------------------------------------
def fit(w, key, rng):
    """w with its registers made to keep to the scratch area and off the reserved registers (the module's notes), or None"""
    mem = (w >> 27) & 1 and not (w >> 25) & 1   # (op0 x1x0: loads and stores)
    base = None
    if mem:
        if (w & 0x3B000000) == 0x18000000:   # LDR (literal): reads the image
            return None
        base = rng.choice(PTRS + (31, 31))
        w = put(w, 5, base)
        ins = decode(w)
        if ins is None or form(ins) != key:
            return None
        m = mem_operand(ins)
        if m is None:
            return None
        if ins.writeback and base == 31:   # (SP moves only in the frame's own instructions)
            base = rng.choice(PTRS)
            w = put(w, 5, base)
        if m.mem.index:
            w = put(w, 16, IDX)
        if (w & 0xBE800000) == 0x0C800000 and (w >> 16) & 31 != 31:   # SIMD structure, post-index by a register
            w = put(w, 16, IDX)
        if (w & 0x3B200000) == 0x38000000 and (w >> 10) & 1:   # one register, pre- or post-index: imm9 a multiple of 16
            w &= ~(0xF << 12)
        if (w & 0x3A000000) == 0x28000000 and (w >> 23) & 1:   # a pair, pre- or post-index: imm7 a multiple of 4 units
            w &= ~(3 << 15)
    # (the fields that may name a register the word writes: Rd/Rt always; for a GPR load or store also Rt2 and Rs, which
    # capstone and the kit do not always report as written (an LSE op's Rt, a CAS's Rs). The base and index set above stay)
    fields = (0, 10, 16) if mem and not (w >> 26) & 1 else (0,)
    if mem and (base is not None) and ((w >> 16) & 31) == IDX:
        fields = tuple(p for p in fields if p != 16)
    for _ in range(8):
        ins = decode(w)
        if ins is None or form(ins) != key:
            return None
        bad = written(ins, w) & RESERVED
        bad |= {(w >> p) & 31 for p in fields} & (RESERVED - {31})
        if mem and ins.writeback:
            bad.discard(base)
            data = {w & 31} | ({(w >> 10) & 31} if (w & 0x3A000000) == 0x28000000 else set())
            if not (w >> 26) & 1 and base in data:   # (a GPR transfer register that is also the written-back base)
                bad.add(-1)
                w = put(w, 0, rng.choice(FREE_EVEN))
        if not bad:
            return w
        for p in fields:
            if (w >> p) & 31 in bad:
                w = put(w, p, rng.choice(FREE_EVEN))
        if bad & {31}:   # (SP written: Rd)
            w = put(w, 0, rng.choice(FREE_EVEN))
    return None


class Prescreen:
    """one instruction in Unicorn from a plain state: a word Unicorn rejects (or that faults there) is not drawn"""

    def __init__(self):
        uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        uc.ctl_set_cpu_model(A.UC_CPU_ARM64_MAX)
        uc.mem_map(BASE, PAGE)
        uc.mem_map(SCRATCH, SCRATCH_SIZE)
        self.uc = uc

    def ok(self, w):
        uc = self.uc
        for i in range(31):
            uc.reg_write(XREG[i], SCRATCH + 0x40000 if i in PTRS or i == 29 else 16 if i == IDX else 0x1234 + i)
        uc.reg_write(A.UC_ARM64_REG_SP, SCRATCH + SCRATCH_SIZE - 0x20000)
        uc.reg_write(A.UC_ARM64_REG_FPCR, 0)
        uc.mem_write(BASE, struct.pack("<I", w))
        try:
            uc.emu_start(BASE, BASE + 4, count=1)
        except unicorn.UcError:
            return False
        return uc.reg_read(A.UC_ARM64_REG_PC) == BASE + 4


def translates(words):
    """the words the translator handles (no UNHANDLED or TERMINATOR flag, nothing that halts or traps at run time):
    nx2/insn.py's translate, as the lift calls it"""
    texts, flags = a64emit.translate([(BASE, w) for w in words])
    return [w for w, t, f in zip(words, texts, flags) if not f and not any(b in t for b in test_leaf.BAD_TEXT)]


FP_TEMPLATES = {   # (single precision: the ops nx2/fastfp.py's FF_CONV makes fast; Rd | Rn << 5 | Rm << 16 | Ra << 10)
    "fadd": 0x1E202800, "fsub": 0x1E203800, "fmul": 0x1E200800, "fdiv": 0x1E201800, "fsqrt": 0x1E21C000,
    "fmadd": 0x1F000000, "fmsub": 0x1F008000, "fnmadd": 0x1F200000, "fnmsub": 0x1F208000,
    "fadd.4s": 0x4E20D400, "fsub.4s": 0x4EA0D400, "fmul.4s": 0x6E20DC00, "fmla.4s": 0x4E20CC00, "fmls.4s": 0x4EA0CC00,
    "fadd.2s": 0x0E20D400, "fsub.2s": 0x0EA0D400, "fmul.2s": 0x2E20DC00, "fmla.2s": 0x0E20CC00, "fmls.2s": 0x0EA0CC00,
}


class Pool:
    """the words the generator draws: test_insn_free's draw, fitted (fit), screened and split into memory and other ops"""

    def __init__(self, seed, per=6, tries=200000):
        known = set()
        if os.path.exists(test_insn_free.KNOWN):
            known = set(l.strip() for l in open(test_insn_free.KNOWN, encoding="utf-8")
                        if l.strip() and not l.startswith("#"))
        rng = random.Random(seed)
        drawn = test_insn_free.draw(per, rng, tries)
        self.forms = set()
        cands = []
        for (mn, arr), w in drawn:
            key = mn + (" (%s)" % ",".join(map(str, arr)) if arr else "")
            if key in known or mn in EXCLUSIVE or mn.startswith(UNICORN_LSE):
                continue
            f = fit(w, key, rng)
            if f is not None:
                cands.append((key, f))
        screen = Prescreen()
        cands = [(k, w) for k, w in cands if screen.ok(w)]
        ok = set(translates([w for _, w in cands]))
        cands = [(k, w) for k, w in cands if w in ok]
        self.mem = [w for k, w in cands if (w >> 27) & 1 and not (w >> 25) & 1]
        self.ops = [w for k, w in cands if not ((w >> 27) & 1 and not (w >> 25) & 1)]
        self.forms = {k for k, _ in cands}
        self.known_left_out = len(known)
        # (a frame's x29 as a base: the memory words with no writeback, re-based on it when a function has a frame)
        self.frame_mem = [w for w in self.mem if (w >> 5) & 31 != 31 and not decode(w).writeback]
        self.setters = sorted({flag_setter(rng) for _ in range(600)})
        fixed = [movz(r, v) for r in (CNT, CNT2) for v in range(1, 7)] + \
                [subs_imm(r, 1, setflags=s) for r in (CNT, CNT2) for s in (True, False)]
        every = self.mem + self.ops + self.setters + fixed
        texts, _ = a64emit.translate([(BASE, w) for w in every])   # (one batch: a call each costs a 16 MB buffer)
        self._masks = {w: a64_lift.flag_masks(t) for w, t in zip(every, texts)}
        self.fp = list(FP_TEMPLATES.values())
        for name, op in FP_TEMPLATES.items():
            w = fp_op(op, 1, 2, 3, 4)
            ins = decode(w)
            if ins is None or ins.mnemonic != name.split(".")[0] or not translates([w]):
                raise SystemExit("test_leaf_free: the float op %s (%08x) does not decode or translate" % (name, w))

    def masks(self, w):
        """(flags read, flags written) by a word: a64_lift.flag_masks of its translated C, the lifter's own view"""
        return self._masks[w]

    def word(self, rng, frame, defined):
        """a drawn word that reads no flag `defined` lacks (the AAPCS64: NZCV is undefined at an entry and after a call)"""
        while True:
            if rng.random() < 0.3:
                w = rng.choice(self.mem)
                if frame and rng.random() < 0.25 and self.frame_mem:
                    w0 = rng.choice(self.frame_mem)
                    w = put(w0, 5, 29)   # (through the frame pointer: the same flags)
                    self._masks[w] = self._masks[w0]
            else:
                w = rng.choice(self.ops)
            if not self.masks(w)[0] & ~defined:
                return w

    def setter(self, rng, defined):
        while True:
            w = rng.choice(self.setters)
            if not self.masks(w)[0] & ~defined:
                return w

    def float_op(self, rng):
        return fp_op(rng.choice(self.fp), *(rng.randrange(32) for _ in range(4)))


def fp_op(op, d, n, m, a):
    """a float op of FP_TEMPLATES with its registers: Rd, Rn, Rm (none for FSQRT), Ra (the FMADD family's)"""
    w = op | d | n << 5
    if op != FP_TEMPLATES["fsqrt"]:
        w |= m << 16
    if (op & 0xFF000000) == 0x1F000000:
        w |= a << 10
    return w


# ---- the made-up functions ----------------------------------------------------------------------------------------------
def movz(r, v):
    return 0xD2800000 | (v & 0xFFFF) << 5 | r


def subs_imm(r, v, sf=1, setflags=True, rd=None):
    return (sf << 31) | (0x71000000 if setflags else 0x51000000) | (v & 0xFFF) << 10 | r << 5 | (r if rd is None else rd)


def flag_setter(rng):
    """a compare that sets NZCV for a B.cond: CMP/CMN/TST of registers or an immediate, CCMP, FCMP"""
    n, m = rng.choice(FREE + list(PTRS) + [IDX]), rng.choice(FREE + [IDX])
    sf = rng.getrandbits(1)
    k = rng.randrange(6)
    if k == 0:
        return (sf << 31) | 0x6B00001F | m << 16 | n << 5                      # cmp xn, xm
    if k == 1:
        return (sf << 31) | 0x2B00001F | m << 16 | n << 5                      # cmn xn, xm
    if k == 2:
        return (sf << 31) | 0x6A00001F | m << 16 | n << 5                      # tst xn, xm
    if k == 3:
        return subs_imm(n, rng.randrange(4096), sf, rd=31)                    # cmp xn, #imm
    if k == 4:
        return (sf << 31) | 0x7A400800 | rng.randrange(32) << 16 | rng.randrange(14) << 12 | n << 5 | rng.randrange(16)  # ccmp
    return 0x1E202000 | (rng.getrandbits(1) << 22) | rng.randrange(32) << 16 | rng.randrange(32) << 5   # fcmp s/d


class Fn:
    """one made-up function: items ("w", word), ("l", label), ("b", kind, label, args); low: the block below its entry"""

    def __init__(self, image, name, counter):
        self.image, self.name, self.counter = image, name, counter
        self.items, self.low = [], []
        self.entry = image.label()
        self.frame = False

    def w(self, word):
        self.items.append(("w", word))

    def at(self, lab):
        self.items.append(("l", lab))

    def br(self, kind, lab, *args):
        self.items.append(("b", kind, lab, args))


class Image:
    """the made-up image: functions laid out from BASE, branches resolved, then an EdenImage over the words"""

    def __init__(self):
        self.nlabels = 0
        self.groups = []      # [(root Fn, [Fn, ...] the group's functions in layout order)]

    def label(self):
        self.nlabels += 1
        return self.nlabels

    def assemble(self):
        labels = {}
        pc = BASE
        layout = []
        self.spans = {}   # root's label -> (lo, hi) of its group's words
        for root, fns in self.groups:
            lo = pc
            for f in fns:
                for it in f.low + [("l", f.entry)] + f.items:
                    if it[0] == "l":
                        labels[it[1]] = pc
                    else:
                        layout.append((pc, it, f))
                        pc += 4
                for _ in range(4):   # (UDF #0 between the functions: never reached)
                    layout.append((pc, ("w", 0), None))
                    pc += 4
            self.spans[root.entry] = (lo, pc)
        words = []
        for pc, it, f in layout:
            if it[0] == "w":
                words.append(it[1])
                continue
            _, kind, lab, args = it
            off = labels[lab] - pc
            if kind == "bcond":
                words.append(0x54000000 | ((off >> 2) & 0x7FFFF) << 5 | args[0])
            elif kind == "cbz":
                sf, nz, rt = args
                words.append(sf << 31 | 0x34000000 | nz << 24 | ((off >> 2) & 0x7FFFF) << 5 | rt)
            elif kind == "tbz":
                bit, nz, rt = args
                words.append((bit >> 5) << 31 | 0x36000000 | nz << 24 | (bit & 31) << 19 | ((off >> 2) & 0x3FFF) << 5 | rt)
            elif kind == "b":
                words.append(0x14000000 | ((off >> 2) & 0x3FFFFFF))
            elif kind == "bl":
                words.append(0x94000000 | ((off >> 2) & 0x3FFFFFF))
        self.labels = labels
        self.words = words
        return words

    def eden(self):
        """an EdenImage without an exefs (tests/test_walk.py's way): the words, one code range, the functions' entries"""
        img = object.__new__(eden_image.EdenImage)
        nx_image.MAIN_BASE = BASE
        img.mem = bytearray(struct.pack("<%dI" % len(self.words), *self.words))
        img.end = BASE + len(img.mem)
        img.code = [(BASE, img.end, "main")]
        img.lookups()
        img.entries = {self.labels[f.entry] for _, fns in self.groups for f in fns}
        img.hooks, img.names, img.exports = {}, {}, {}
        return img


class Gen:
    def __init__(self, pool, rng):
        self.pool, self.rng = pool, rng
        self.shapes = collections.Counter()

    # (f.defined: the flags (a64_lift.FLAG_BIT mask) the code so far has set on every path. A word or a B.cond is only put
    # where what it reads is defined: all four at a root's entry (the state's), none at a callee's or after a BL returns)
    def put(self, f, w):
        f.w(w)
        f.defined |= self.pool.masks(w)[1]

    def straight(self, f, lo, hi):
        for _ in range(self.rng.randint(lo, hi)):
            self.put(f, self.pool.word(self.rng, f.frame, f.defined))

    def setter(self, f):
        self.put(f, self.pool.setter(self.rng, f.defined))

    def cond(self, f):
        """a condition for a B.cond, after a compare when the code so far leaves the flags it reads undefined"""
        c = self.rng.randrange(14)
        if a64_lift.COND_READS[c] & ~f.defined or self.rng.random() < 0.8:
            self.setter(f)
        return c

    def fwd(self, f, depth):
        """a forward conditional branch over a few instructions"""
        rng = self.rng
        skip = f.image.label()
        kind = rng.choice(("bcond", "bcond", "cbz", "tbz"))
        if kind == "bcond":
            f.br("bcond", skip, self.cond(f))
        elif kind == "cbz":
            f.br("cbz", skip, rng.getrandbits(1), rng.getrandbits(1), rng.choice(FREE + [IDX]))
        else:
            f.br("tbz", skip, rng.randrange(64), rng.getrandbits(1), rng.choice(FREE + [IDX]))
        self.shapes["forward " + kind] += 1
        d0 = f.defined
        self.inner(f, depth + 1)
        f.at(skip)
        f.defined &= d0

    def ifelse(self, f, depth):
        other, end = f.image.label(), f.image.label()
        f.br("bcond", other, self.cond(f))
        d0 = f.defined
        self.inner(f, depth + 1)
        f.br("b", end)
        d1, f.defined = f.defined, d0
        f.at(other)
        self.inner(f, depth + 1)
        f.at(end)
        f.defined &= d1
        self.shapes["if/else"] += 1

    def inner(self, f, depth):
        if depth < 2 and self.rng.random() < 0.25:
            self.fwd(f, depth)
        else:
            self.straight(f, 1, 5)

    def loop(self, f, depth, callee=None):
        rng, cnt = self.rng, f.counter
        self.put(f, movz(cnt, rng.randint(1, 6)))
        top = f.image.label()
        f.at(top)
        self.straight(f, 1, 5)
        if rng.random() < 0.4:
            self.fwd(f, depth + 1)
        call = callee is not None and rng.random() < 0.5
        if call:
            f.br("bl", callee.entry)
            f.defined = 0
            self.shapes["call in a loop"] += 1
        # (the loop's top is reached with the flags from before it and from the back-edge: SUBS sets all four; SUB + CBNZ
        # only where the body made no call, so the back-edge has at least the flags the body started with)
        if call or rng.random() < 0.5:
            self.put(f, subs_imm(cnt, 1))
            f.br("bcond", top, 1)   # b.ne
        else:
            self.put(f, subs_imm(cnt, 1, setflags=False))
            f.br("cbz", top, 1, 1, cnt)   # cbnz
        self.shapes["counted loop"] += 1

    def low(self, f):
        """a block below the entry: a conditional branch down to it, and a B back"""
        rng = self.rng
        down, back = f.image.label(), f.image.label()
        if rng.random() < 0.5:
            f.br("bcond", down, self.cond(f))
        else:
            f.br("cbz", down, rng.getrandbits(1), rng.getrandbits(1), rng.choice(FREE))
        f.at(back)
        f.low = [("l", down)] + [("w", self.pool.word(rng, False, f.defined)) for _ in range(rng.randint(1, 4))] + \
                [("b", "b", back, ())]
        self.shapes["block below the entry"] += 1

    def floats(self, f):
        for _ in range(self.rng.randint(8, 14)):
            f.w(self.pool.float_op(self.rng))   # (no flags)
        self.shapes["float run"] += 1

    def body(self, f, callee=None, tail=False, root=True):
        rng = self.rng
        f.defined = 15 if root else 0
        f.frame = callee is not None and not tail or rng.random() < 0.25
        locals_ = 0
        if f.frame:
            f.w(0xA9800000 | ((-4) & 0x7F) << 15 | 30 << 10 | 31 << 5 | 29)   # stp x29, x30, [sp, #-32]!
            f.w(0x910003FD)                                                   # mov x29, sp
            if rng.random() < 0.5:
                locals_ = 16 * rng.randint(1, 8)
                f.w(0xD1000000 | locals_ << 10 | 31 << 5 | 31)               # sub sp, sp, #locals
            self.shapes["frame"] += 1
        pieces = ["straight"] * 3 + ["fwd"] * 3 + ["ifelse", "loop", "loop", "floats"]
        if callee is not None and not tail:
            pieces += ["call"] * 2
        for _ in range(rng.randint(2, 6)):
            p = rng.choice(pieces)
            if p == "straight":
                self.straight(f, 2, 10)
            elif p == "fwd":
                self.fwd(f, 0)
            elif p == "ifelse":
                self.ifelse(f, 0)
            elif p == "loop":
                self.loop(f, 0, callee if callee is not None and not tail else None)
            elif p == "floats":
                self.floats(f)
            elif p == "call":
                f.br("bl", callee.entry)
                f.defined = 0
                self.shapes["call"] += 1
        if callee is not None and not tail and not any(it[0] == "b" and it[1] == "bl" for it in f.items):
            f.br("bl", callee.entry)
            f.defined = 0
            self.shapes["call"] += 1
        if rng.random() < 0.15:
            self.low(f)
        if f.frame:
            if locals_:
                f.w(0x91000000 | locals_ << 10 | 31 << 5 | 31)               # add sp, sp, #locals
            f.w(0xA8C00000 | (4 & 0x7F) << 15 | 30 << 10 | 31 << 5 | 29)       # ldp x29, x30, [sp], #32
        if tail:
            f.br("b", callee.entry)
            self.shapes["tail call"] += 1
        else:
            f.w(0xD65F03C0)                                                   # ret

    def group(self, image):
        rng = self.rng
        root = Fn(image, "root", CNT)
        fns = [root]
        callee = None
        r = rng.random()
        if r < 0.35:
            callee = Fn(image, "callee", CNT2)
        tail = callee is not None and rng.random() < 0.3
        self.body(root, callee, tail)
        if callee is not None:
            self.body(callee, root=False)
            fns.append(callee)
        image.groups.append((root, fns))
        return root, fns


# ---- the lift --------------------------------------------------------------------------------------------------------
def lift(img, hooked):
    """the lifted C of every function (a64_lift.Lifter's discovery and emit with nx2/lift.py's passes), as one text"""
    L = a64_lift.Lifter(img)
    L.discover()
    L.entry_hooks = {}
    for e, gate in hooked.items():   # (nx2/entry_hooks.py add()'s records, for the harness's hooks)
        L.entry_hooks[e] = entry_hooks.line(HOOK_GATE if gate else HOOK_ANY, gate)
        L.no_local.add(e)
    keys = {}
    for body, _ in L.funcs.values():   # (a64_lift.Lifter.write's texts: each word once, per pc where it reads the pc)
        for pc, (k, w) in body.items():
            if k[0] == "op":
                keys.setdefault((w, pc) if a64_lift.pc_relative(w) else w, (pc, w))
    order = list(keys)
    tx, fl = a64emit.translate([keys[x] for x in order])
    fpx = set()
    texts = dict(zip(order, zip((a64_lift.op_text(t, fpx) for t in tx), fl)))
    out = {}
    for e in sorted(L.funcs):
        text, _ = L.emit_function(e, texts)
        out[e] = text
    return L, out, fpx


HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
static const A64Fn T[] = {%(table)s};
void a64_trap(Ctx *c, uint64_t pc, uint32_t insn) { (void)pc; (void)insn; c->halted = 9; }
void a64_ret_mismatch(Ctx *c, uint64_t pc) { (void)pc; c->halted = 10; }
void recomp_unhandled(GuestContext *c, uint32_t i, uint64_t pc) { (void)i; (void)pc; c->halted = 7; }
void recomp_barrier(void) {}
void recomp_ic_ivau(GuestContext *c, uint64_t a, int v) { (void)c; (void)a; (void)v; }
uint64_t recomp_cntpct(GuestContext *c) { (void)c; return 0; }
uint64_t recomp_ldxr(GuestContext *c, uint64_t a, uint32_t s) { uint64_t v = 0; memcpy(&v, A64_PTR(a), s); c->excl_addr = a; c->excl_valid = 1; return v; }
uint32_t recomp_stxr(GuestContext *c, uint64_t a, uint32_t s, uint64_t v) { if (!c->excl_valid || c->excl_addr != a) return 1; c->excl_valid = 0; memcpy(A64_PTR(a), &v, s); return 0; }
void recomp_ldxp(GuestContext *c, uint64_t a, uint32_t s, uint64_t *lo, uint64_t *hi) { *lo = *hi = 0; memcpy(lo, A64_PTR(a), s); memcpy(hi, A64_PTR(a + s), s); c->excl_addr = a; c->excl_valid = 1; }
uint32_t recomp_stxp(GuestContext *c, uint64_t a, uint32_t s, uint64_t lo, uint64_t hi) { if (!c->excl_valid || c->excl_addr != a) return 1; c->excl_valid = 0; memcpy(A64_PTR(a), &lo, s); memcpy(A64_PTR(a + s), &hi, s); return 0; }
void recomp_clrex(GuestContext *c) { c->excl_valid = 0; }
/* loop polls (nx2/poll.py) fire on two of every three back-edges: they must change nothing (nx2/test_leaf.py's) */
static uint64_t polls;
static Ctx *poll_ctx;
void a64_poll_cur(void) { polls++; poll_ctx->poll = (polls %% 3) != 0; }
void a64_poll(Ctx *c) { c->poll = 0; a64_poll_cur(); }
/* the entry hooks (nx2/entry_hooks.py's splice): count and decline, so the lifted function runs on */
static uint64_t hook_calls;
int entry_sym_%(hook_any)s(Ctx *A64_NOESC c) { (void)c; hook_calls++; return 0; }
int entry_sym_%(hook_gate)s(Ctx *A64_NOESC c) { (void)c; hook_calls++; return 0; }
/* the fast float regions' clean ends (fast copy kept) and the others (exact copy run) */
static uint64_t ff_n[2];
int leaf_ff_count(int clean) { ff_n[clean != 0]++; return clean; }
uint8_t a64_dirty[A64_DIRTY_PAGES];   /* (A64_WRITE_TRACK's page marks) */

#define SCR_BASE %(scratch_base)dULL
#define SCR_SIZE %(scratch)dULL
static uint64_t page_hash(const uint8_t *p) {
    const uint64_t *w = (const uint64_t *)p; uint64_t a = 0, b = 0;
    for (uint64_t i = 0; i < 512; i++) { a += w[i] * (2 * i + 1); b += w[i] ^ (i * 0x9E3779B97F4A7C15ULL); }
    return a ^ b;
}
static void make_scratch(uint64_t seed, uint64_t *out) {
    for (uint64_t i = 0; i < SCR_SIZE / 8; i++) {
        uint64_t z = seed + (i + 1) * 0x9E3779B97F4A7C15ULL;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL; z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL; z ^= z >> 31;
        out[i] = (z & 3) == 0 ? ((SCR_BASE + (z >> 12) %% (SCR_SIZE - 256)) & ~7ULL) : z;
    }
}
int main(int argc, char **argv) {
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "ab");
    long skip = argc > 3 ? atol(argv[3]) : 0, k = 0;
    if (!in || !out) return 2;
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);   /* (a crash ends the process: no dialog) */
    if (VirtualAlloc(A64_PTR(SCR_BASE), SCR_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != A64_PTR(SCR_BASE)) return 4;
#else
    if (mmap(A64_PTR(SCR_BASE), SCR_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
        != (void *)A64_PTR(SCR_BASE)) return 4;
#endif
    uint8_t *p_scr = malloc(SCR_SIZE);
    static uint8_t state[%(state)d];
    unsigned idx; uint64_t seed;
    for (; fread(&idx, 4, 1, in) == 1 && fread(&seed, 8, 1, in) == 1 && fread(state, sizeof state, 1, in) == 1; k++) {
        if (k < skip) continue;
        make_scratch(seed, (uint64_t *)p_scr);
        memcpy(A64_PTR(SCR_BASE), p_scr, SCR_SIZE);
        for (uint64_t a = SCR_BASE; a < SCR_BASE + SCR_SIZE; a += 4096) a64_dirty[A64_DIRTY_AT(a)] = 0;
        Ctx c; memset(&c, 0, sizeof c);
        memcpy(c.x, state, 256); memcpy(&c.n, state + 256, 4);
        memcpy(&c.fpcr, state + 264, 8); memcpy(&c.fpsr, state + 272, 8); memcpy(c.vreg, state + 280, 512);
        memcpy(&c.tpidr_el0, state + 792, 8); memcpy(&c.tpidrro_el0, state + 800, 8);
        c.poll = 1; poll_ctx = &c; hook_calls = 0;
        T[idx](&c);
        memcpy(state, c.x, 256); memcpy(state + 256, &c.n, 4);
        memcpy(state + 264, &c.fpcr, 8); memcpy(state + 272, &c.fpsr, 8); memcpy(state + 280, c.vreg, 512);
        fwrite(&c.halted, 4, 1, out); fwrite(state, sizeof state, 1, out); fwrite(&hook_calls, 8, 1, out);
        uint32_t ndiff = 0; static uint64_t diff[3 * 256];
        for (uint64_t a = SCR_BASE; a < SCR_BASE + SCR_SIZE; a += 4096)
            if (memcmp(A64_PTR(a), p_scr + (a - SCR_BASE), 4096)) {
                diff[3 * ndiff] = a; diff[3 * ndiff + 1] = page_hash(A64_PTR(a)); diff[3 * ndiff + 2] = a64_dirty[A64_DIRTY_AT(a)];
                ndiff++;
            }
        fwrite(&ndiff, 4, 1, out); fwrite(diff, 24, ndiff, out);
        fflush(out);
    }
    fclose(out);
    fprintf(stderr, "polls %%llu fast %%llu exact %%llu\n", (unsigned long long)polls, (unsigned long long)ff_n[1],
            (unsigned long long)ff_n[0]);
    return 0;
}
"""


def build(tmp, texts, fpx, roots, cc, jobs=1):
    """the harness: the lifted C in `jobs` files (compiled that many at a time), the runtime pieces and the main loop"""
    a64_rtgen.write(tmp)
    with open(os.path.join(tmp, "a64_fpx.h"), "w", newline="\n") as f:
        f.write(a64_lift.fpx_header(fpx))
        if fastfp.fastfp_mode():   # (nx2/fastfp.py's Lifter.write: the fast regions' header after the kit's)
            f.write(fastfp.FASTFP_HEADER)
    rt = rtgen.write(os.path.join(tmp, "rt64"))
    decls = ['#include "a64.h"', "int leaf_ff_count(int clean);"] + ["void f_%08x(Ctx *A64_NOESC);" % e for e in sorted(texts)]
    es = sorted(texts)
    parts = [es[i::jobs] for i in range(jobs)]
    srcs = []
    for i, part in enumerate(parts):
        body = "\n".join(texts[e] for e in part)
        if not os.environ.get("A64_MARK_EACH"):
            body = a64_lift.mark_groups(body)   # (nx2/chunks.py edit_c's last step)
        # (the harness counts the fast regions' outcomes: the value a64_ff_end gives, passed through)
        body = body.replace("a64_ff_end(c, _ffm)", "leaf_ff_count(a64_ff_end(c, _ffm))")
        path = os.path.join(tmp, "code_%d.c" % i)
        open(path, "w", newline="\n").write("\n".join(decls) + "\n" + body)
        srcs.append(path)
    main = os.path.join(tmp, "harness.c")
    open(main, "w", newline="\n").write("\n".join(decls) + HARNESS % {
        "table": ",".join("f_%08x" % e for e in roots), "scratch": SCRATCH_SIZE, "scratch_base": SCRATCH,
        "state": STATE.size, "hook_any": HOOK_ANY, "hook_gate": HOOK_GATE})
    srcs += [main, os.path.join(tmp, "a64_suyu.c")]
    if cc:
        base = [shutil.which(cc) or cc]
    else:
        base = [toolchain.need(toolchain.find("clang"))] + toolchain.native_target()
    flags = ["-O1", "-g0", "-mcx16", "-march=" + host_cpu.host_march(), "-ffp-contract=off", "-fno-strict-aliasing",
             "-Wno-everything", "-DA64_POLLING", "-DA64_WRITE_TRACK", "-mllvm", "-capture-tracking-max-uses-to-explore=5000",
             "-I" + rt, "-I" + tmp, "-I" + os.path.join(kit.KIT, "rt")]
    objs, procs = [], []
    for s in srcs:
        o = s[:-2] + ".o"
        objs.append(o)
        procs.append(subprocess.Popen(base + flags + ["-c", s, "-o", o]))
        if len(procs) >= jobs:
            if procs.pop(0).wait():
                raise SystemExit("test_leaf_free: the compile failed")
    for p in procs:
        if p.wait():
            raise SystemExit("test_leaf_free: the compile failed")
    exe = os.path.join(tmp, "harness.exe")
    link = [] if cc else toolchain.native_link()
    subprocess.run(base + link + objs + ["-o", exe], check=True)
    return exe


# ---- the states and Unicorn -------------------------------------------------------------------------------------------
def rand_state(rng):
    x = []
    for i in range(31):
        r = rng.random()
        if i in PTRS:
            x.append(SCRATCH + 0x20000 + 16 * rng.randrange(0x60000 // 16))
        elif i == IDX:
            x.append(16 * rng.randrange(32))
        elif r < 0.3:
            x.append(SCRATCH + 8 * rng.randrange(SCRATCH_SIZE // 8))
        elif r < 0.65:
            x.append(rng.choice([0, 1, 2, 3, 4, 7, 8, 16, 31, 32, 63, 64, 100, 255, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF,
                                 1 << 63, M64, rng.randrange(1024)]))
        else:
            x.append(rng.getrandbits(64))
    x[30] = SENTINEL
    x.append(SCRATCH + SCRATCH_SIZE - 0x20000 - 16 * rng.randrange(256))   # sp
    v = []
    for _ in range(32):
        r = rng.random()
        if r < 0.25:
            v += [rng.getrandbits(64), rng.getrandbits(64)]
        elif r < 0.4:
            v += [struct.unpack("<Q", struct.pack("<d", rng.uniform(-1e3, 1e3)))[0] for _ in range(2)]
        else:
            lanes = [struct.unpack("<I", struct.pack("<f", rng.uniform(-100, 100)))[0] for _ in range(4)]
            v += [lanes[0] | lanes[1] << 32, lanes[2] | lanes[3] << 32]
    nzcv = [rng.getrandbits(1) for _ in range(4)]
    fpcr = FZ if rng.random() < 0.25 else 0
    fpsr = 0x10 if rng.random() < 0.5 else 0
    return x, nzcv, fpcr, fpsr, v, SCRATCH + 0x800, SCRATCH + 0x400


class Emu:
    """the image in Unicorn's "max" CPU, the scratch area and the sentinel page; counts the hooked functions' entries"""

    def __init__(self, words, hooked):
        uc = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
        uc.ctl_set_cpu_model(A.UC_CPU_ARM64_MAX)
        size = (4 * len(words) + PAGE - 1) & ~(PAGE - 1)
        uc.mem_map(BASE, size)
        uc.mem_write(BASE, struct.pack("<%dI" % len(words), *words))
        uc.mem_map(SCRATCH, SCRATCH_SIZE)
        uc.mem_map(SENTINEL, PAGE)
        self.uc, self.hooked, self.entries = uc, hooked, 0
        if hooked:
            uc.hook_add(unicorn.UC_HOOK_BLOCK, self._block, None, BASE, BASE + size - 1)

    def _block(self, uc, addr, size, data):
        gate = self.hooked.get(addr)
        if gate is not None and (not gate or uc.reg_read(A.UC_ARM64_REG_X2) >= gate):
            self.entries += 1

    def run(self, entry, st, scratch):
        uc = self.uc
        x, nzcv, fpcr, fpsr, v, tpidr, tpidrro = st
        uc.mem_write(SCRATCH, scratch)
        for i in range(31):
            uc.reg_write(XREG[i], x[i])
        uc.reg_write(A.UC_ARM64_REG_SP, x[31])
        uc.reg_write(A.UC_ARM64_REG_NZCV, nzcv[0] << 31 | nzcv[1] << 30 | nzcv[2] << 29 | nzcv[3] << 28)
        uc.reg_write(A.UC_ARM64_REG_FPCR, fpcr)
        uc.reg_write(A.UC_ARM64_REG_FPSR, fpsr)
        uc.reg_write(A.UC_ARM64_REG_TPIDR_EL0, tpidr)
        uc.reg_write(A.UC_ARM64_REG_TPIDRRO_EL0, tpidrro)
        for i in range(32):
            uc.reg_write(QREG[i], v[2 * i] | v[2 * i + 1] << 64)
        self.entries = 0
        try:
            uc.emu_start(entry, SENTINEL, count=400000)
            if uc.reg_read(A.UC_ARM64_REG_PC) != SENTINEL:
                return None
        except unicorn.UcError:
            return None
        ox = [uc.reg_read(XREG[i]) for i in range(31)] + [uc.reg_read(A.UC_ARM64_REG_SP)]
        ov = []
        for i in range(32):
            q = uc.reg_read(QREG[i])
            ov += [q & M64, q >> 64]
        now = np.frombuffer(bytes(uc.mem_read(SCRATCH, SCRATCH_SIZE)), dtype=np.uint8).reshape(-1, PAGE)
        before = np.frombuffer(scratch, dtype=np.uint8).reshape(-1, PAGE)
        pages = {SCRATCH + PAGE * int(i): test_leaf.page_hash(now[i].tobytes())
                 for i in np.nonzero((now != before).any(axis=1))[0]}
        return ox, ov, uc.reg_read(A.UC_ARM64_REG_FPSR), pages, self.entries


def run_harness(exe, inp, outp, n):
    """the native results of the n cases: [(halted, state values, hook calls, {page: (hash, marked)})], None for a case
    the harness crashed in (it starts again after it); and its stderr's counts"""
    if os.path.exists(outp):
        os.remove(outp)
    results, crashes, counts = [], {}, collections.Counter()
    while len(results) < n:
        r = subprocess.run([exe, inp, outp, str(len(results))], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=900)
        if r.returncode in (2, 4):
            raise SystemExit("test_leaf_free: the harness could not start (exit %d)" % r.returncode)
        data = open(outp, "rb").read() if os.path.exists(outp) else b""
        pos = 0
        rec = []
        while pos + 4 + STATE.size + 12 <= len(data):
            halted = struct.unpack_from("<i", data, pos)[0]
            vals = STATE.unpack_from(data, pos + 4)
            hooks, ndiff = struct.unpack_from("<QI", data, pos + 4 + STATE.size)
            at = pos + 4 + STATE.size + 12
            pages = {}
            for k in range(ndiff):
                a, h, m = struct.unpack_from("<QQQ", data, at + 24 * k)
                pages[a] = (h, m)
            rec.append((halted, vals, hooks, pages))
            pos = at + 24 * ndiff
        # (the file holds every record written so far, of this run and the ones before; the crashed cases are not in it)
        results = []
        it = iter(rec)
        for i in range(n):
            if i in crashes:
                results.append(None)
                continue
            nxt = next(it, None)
            if nxt is None:
                break
            results.append(nxt)
        for line in r.stderr.decode("utf-8", "replace").splitlines():
            parts = line.split()
            if parts[:1] == ["polls"]:
                for name, val in zip(parts[0::2], parts[1::2]):
                    counts[name] += int(val)
        if len(results) >= n:
            break
        if not r.returncode:
            raise SystemExit("test_leaf_free: the harness returned %d results of %d" % (len(results), n))
        crashes[len(results)] = r.returncode & 0xFFFFFFFF   # (the case it was in: the next one not written)
        results.append(None)
    return results, crashes, counts


def disasm(img_words, lo, hi, labels_at):
    out = []
    for pc in range(lo, hi, 4):
        w = img_words[(pc - BASE) // 4]
        ins = decode(w, pc)
        mark = ">" if pc in labels_at else " "
        out.append("   %s %08x: %08x  %s" % (mark, pc, w, "%s %s" % (ins.mnemonic, ins.op_str) if ins else "?"))
    return "\n".join(out)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--count", type=int, default=300, help="made-up root functions")
    p.add_argument("--states", type=int, default=4, help="random states each")
    p.add_argument("--seed", type=int, default=1)
    p.add_argument("--cc", help="the C compiler (default: the toolchain's clang, as nx2/test_leaf.py)")
    p.add_argument("--fpsr", action="store_true", help="FPSR's cumulative bits fail too")
    p.add_argument("--show", type=int, default=3, help="failing functions printed whole")
    p.add_argument("--show-c", action="store_true", help="and their lifted C")
    p.add_argument("--keep", action="store_true", help="keep the build folder")
    p.add_argument("--jobs", type=int, default=1, help="compiles at a time (1: the PC may be timing something)")
    a = p.parse_args()
    t0 = time.time()
    rng = random.Random(a.seed)
    pool = Pool(a.seed)
    print("pool: %d forms, %d memory and %d other words drawn (the %d forms of %s left out), %d float ops (%.0fs)" % (
        len(pool.forms), len(pool.mem), len(pool.ops), pool.known_left_out, os.path.basename(test_insn_free.KNOWN),
        len(pool.fp), time.time() - t0), flush=True)
    image = Image()
    gen = Gen(pool, rng)
    roots = [gen.group(image) for _ in range(a.count)]
    words = image.assemble()
    img = image.eden()
    entry = {id(f): image.labels[f.entry] for _, fns in image.groups for f in fns}
    hooked = {}
    for _, fns in image.groups:
        for f in fns:
            if rng.random() < 0.2:
                hooked[entry[id(f)]] = GATE if rng.random() < 0.5 else 0
    L, texts, fpx = lift(img, hooked)
    bad = [e for e, t in texts.items() if any(b in t for b in test_leaf.BAD_TEXT)]
    if bad:
        raise SystemExit("test_leaf_free: the generator made functions the lift cannot run here: %s" % ", ".join(
            "f_%08x" % e for e in bad[:8]))
    regions = sum(t.count("a64_ff_begin(") for t in texts.values())
    root_entries = [entry[id(r)] for r, _ in roots]
    ninsns = sum(len(L.funcs[e][0]) for e in L.funcs)
    print("%d made-up functions (%d roots, %d callees), %d instructions; lifted: %d fast float regions, %d entry hooks, "
          "%d entry gotos, %d loop polls, %d dead flag stores dropped (%.0fs)" % (
              len(L.funcs), len(roots), len(L.funcs) - len(roots), ninsns, regions, L.stats["entry_hooks"],
              L.stats["entry_gotos"], sum(t.count("A64_POLL(c)") for t in texts.values()), L.stats["dead_flag_stores"],
              time.time() - t0), flush=True)
    print("shapes: " + ", ".join("%s %d" % kv for kv in sorted(gen.shapes.items())), flush=True)
    tmp = tempfile.mkdtemp(prefix="leaf_free_")
    exe = build(tmp, texts, fpx, root_entries, a.cc, max(1, a.jobs))
    print("harness built in %s (%.0fs)" % (tmp, time.time() - t0), flush=True)
    emu = Emu(words, hooked)
    cases, expect, skipped = [], [], collections.Counter()
    for i, e in enumerate(root_entries):
        for _ in range(a.states):
            st = rand_state(rng)
            seed = rng.getrandbits(64)
            res = emu.run(e, st, test_leaf.scratch_words(seed).tobytes())
            if res is None:
                skipped[i] += 1
                continue
            cases.append((i, seed, st))
            expect.append(res)
    print("%d comparable cases, %d skipped (Unicorn faulted or did not return), %d roots with none (%.0fs)" % (
        len(cases), sum(skipped.values()), sum(1 for i in range(len(roots)) if skipped[i] == a.states),
        time.time() - t0), flush=True)
    inp, outp = os.path.join(tmp, "in.bin"), os.path.join(tmp, "out.bin")
    with open(inp, "wb") as f:
        for i, seed, st in cases:
            x, nzcv, fpcr, fpsr, v, tpidr, tpidrro = st
            f.write(struct.pack("<IQ", i, seed) + STATE.pack(*(x + nzcv + [fpcr, fpsr] + v + [tpidr, tpidrro])))
    got, crashes, counts = run_harness(exe, inp, outp, len(cases))
    fails = collections.defaultdict(list)
    fpsr_only, hook_calls = collections.Counter(), 0
    for k, ((i, seed, st), exp, res) in enumerate(zip(cases, expect, got)):
        ex_x, ex_v, ex_fpsr, ex_pages, ex_hooks = exp
        d = []
        if res is None:
            d.append("the harness crashed (exit %#x)" % crashes.get(k, 0))
        else:
            halted, vals, hooks, pages = res
            hook_calls += hooks
            if halted:
                d.append("halted %d" % halted)
            d += ["%s %#x != %#x" % ("sp" if r == 31 else "x%d" % r, vals[r], ex_x[r]) for r in range(32) if vals[r] != ex_x[r]]
            d += ["v%d.%s %#x != %#x" % (r // 2, "hi" if r & 1 else "lo", vals[38 + r], ex_v[r]) for r in range(64)
                  if vals[38 + r] != ex_v[r]]
            hashes = {pg: h for pg, (h, _) in pages.items()}
            if hashes != ex_pages:
                d.append("memory: pages %s" % sorted("%x" % pg for pg in set(hashes) ^ set(ex_pages)
                                                     or [pg for pg in hashes if hashes[pg] != ex_pages.get(pg)])[:4])
            unmarked = sorted(pg for pg, (_, m) in pages.items() if not m and pg < STACK_ZONE)
            if unmarked:
                d.append("written pages without their write-watch mark: %s" % ", ".join("%x" % pg for pg in unmarked[:4]))
            if hooks != ex_hooks:
                d.append("entry hooks called %d times, the hooked functions entered %d" % (hooks, ex_hooks))
            if (vals[37] & 0x9F) != (ex_fpsr & 0x9F):
                if a.fpsr:
                    d.append("fpsr %#x != %#x" % (vals[37], ex_fpsr))
                elif not d:
                    fpsr_only[i] += 1
        if d:
            fails[i].append((st, d))
    tested = {i for i, _, _ in cases}
    print("%d roots run, %d cases: %d roots pass every case, %d with differences; FPSR cumulative bits differ in %d cases "
          "(%s); entry hooks called %d times; fast float regions: fast copy kept %d times, exact copy run %d; "
          "loop polls %d (%.0fs)" % (
              len(tested), len(cases), len(tested) - len(fails), len(fails), sum(fpsr_only.values()),
              "failing with --fpsr" if a.fpsr else "reported apart, as nx2/test_leaf.py", hook_calls, counts["fast"],
              counts["exact"], counts["polls"], time.time() - t0))
    for n, i in enumerate(sorted(fails)):
        root, fns = image.groups[i]
        e = root_entries[i]
        st, d = fails[i][0]
        print("  FAIL f_%08x (%d/%d cases): %s" % (e, len(fails[i]), a.states - skipped[i], "; ".join(d[:6])))
        if n >= a.show:
            continue
        x, nzcv, fpcr, fpsr, v, _, _ = st
        lo, hi = image.spans[root.entry]
        starts = {image.labels[f.entry] for f in fns}
        print("    functions: %s; entry hooks: %s" % (", ".join("f_%08x" % s for s in sorted(starts)), ", ".join(
            "f_%08x%s" % (s, " (x2 >= %d)" % hooked[s] if hooked[s] else "") for s in sorted(starts) if s in hooked) or "none"))
        print(disasm(words, lo, hi, starts))
        print("    state: " + " ".join("x%d=%#x" % (r, x[r]) for r in range(31)) + " sp=%#x" % x[31])
        print("    nzcv=%d%d%d%d fpcr=%#x fpsr=%#x" % (tuple(nzcv) + (fpcr, fpsr)))
        print("    " + " ".join("v%d=%#x:%#x" % (r, v[2 * r + 1], v[2 * r]) for r in range(32)))
        if a.show_c:
            for s in sorted(starts):
                print(texts[s])
    ok = not fails and bool(tested)
    if ok and not a.keep:
        shutil.rmtree(tmp, ignore_errors=True)
    elif not ok:
        print("the build is kept in %s" % tmp)
    print("function check without the game: %s (%.0fs)" % ("ok" if ok else "FAIL", time.time() - t0))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
