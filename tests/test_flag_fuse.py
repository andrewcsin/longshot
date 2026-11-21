"""nx2/flag_fuse.py (A64_FLAG_FUSE), game-free: the V it computes and the conditions it fuses are bit-exact with suyu's
formulas, and a lift with it on runs as one with it off.

Two checks, in one C driver (tests/flag_fuse_test.c) compiled at -O2 with tests/test_fpx_sticky.py's compiler and
target (--cc/--cxx, $CC/$CXX, LONGSHOT_MINGW's, PATH, the build's own); none found fails the check. Every lift, runtime
and compile switch (A64_, HOS_, RX_) inherited from the shell is cleared first; the driver's edge operands are compiled
into it (flag_formulas.h):
  - formulas: for SUB and ADD at 64 and 32 bits, suyu's SetFlags text against native_text's (ADD: V from
    __builtin_add_overflow; SUB: left as it is), all four flags; and each of the 14 conditions read from the old flags
    through a64_lift.COND against cond_of() on the operands (the fused read), and against cond_const() under each of the
    16 immediate NZCVs (a CCMP's else). Operands: every pair of 24 edge values (0, 1, 2, INT32/INT64 MIN and MAX and their
    neighbours, UINT32_MAX, UINT64_MAX, 2^32, ...), and 4M random pairs, half of them near the edges;
  - lifted functions: hand-encoded guest words (SUBS/ADDS/ANDS, register, immediate, shifted and extended, W and X,
    CMP/CMN/TST, CCMP/CCMN register and immediate under all 16 NZCVs, FCMP/FCMPE S and D against a register and #0.0)
    followed by a reader (B.cond over all 14 conditions, CSEL/CSINC/CSNEG/FCSEL, a CCMP, a second compare and a chain
    of readers, a reader at a label two compares of other kinds reach (CMP X, CMN W), ADCS, which is not fused), lifted
    by a64_lift.Lifter.emit_function with nx2's installs as nx2/lift.py has them (nx2/fastfp.py's fast float regions
    too, nx2/guest_locals.py's install_plain, which installs flag_fuse), five ways: the switch off, on, on over #1871's
    subtraction V (nx2/cmpflags.py there: its two text replacements, SUBV below), and off and on with A64_LOCAL_REGS and
    A64_LOCAL_FLAGS (main's defaults). Each is run from the same 300 register states as the switch off, the locals' on
    against the locals' off (for the FCMPs
    every pair of 16 float edges: zeros, infinities, quiet and signalling NaNs, subnormals; then random bits; FPCR.FZ on or
    off): the whole context must match, FPSR too. A function that ends in BRK (a64_trap: every flag live) compares the
    flags too; one that ends in RET leaves them out, as the AAPCS64 does (the dead-flag pass drops them in either build).
  - fast float regions (the ff_ cases): a compare, FCMP, CSEL, FCSEL or B.cond among scalar FADD/FMUL, so a fast float
    region forms around the fused sites, the B.cond outside it (a lift of 2026-11-18 on the branch this comes from:
    regions holding part of a fused run left chunks with unbalanced braces). Each must hold a region; run with
    FPSR.IXC mostly set (the fast copy) from random normal floats, and edges now and then (NaNs, subnormals: the exact copy
    after the fast one). Eight float ops each side of a fused site: two regions of eight, fused; four each side (ff4_):
    one region of eight the switch off makes, so the run is left unfused and counted in fused_runs_kept_for_fastfp. Every
    ff case keeps as many fast float ops with the switch on as off (each build's regions and ops are printed). The
    switch-on build is lifted first, so a fresh Lifter's first function is a fused one;
  - an ADDS or CMN whose V is live at a BRK must carry __builtin_add_overflow in the emitted function with the switch on
    (the lift's op_text, not native_text alone); two CCMPs in a row, each with its own immediate NZCV (the second
    deciding on the first's fallback); with lifter comments on, a fused site's comment shows the guest's word;
  - the lift's driver: guest_locals.keep_context keeps a function no play session ran (and spliced, patched ones) in the
    context with only the switch on, and such a function is not fused; plan() reads a long label-free stretch of
    setters with no reader once, not once per setter;
  - the fast float prepass (flag_fuse.ff_regions_off), lifted only, each on a fresh Lifter: the first function lifted
    with the switch on is fused; a function that branches back to its own entry, lifted after another one, sees the
    dead flags the emitter sees (the CMP before that branch has all four dead); eight float ops, a guest store and a
    load, four float ops, a CMP, eight float ops and a B.cond (regions of eight and twelve with the switch off: the
    store/load cut) is left unfused, keeps its fast float ops and counts one run kept for a region; four float ops, a
    CMP, four and a B.cond counts one too. Every failure among these is printed before the check stops.
Each lifted case with an integer compare must have been fused (its text holds no flag read) with the switch on, over
suyu's V and over #1871's, or the check fails: the fusion silently not happening is a failure too. FCMP's flags are not
fused (A64_LOCAL_FLAGS has them). A function in Lifter.no_local (the ones the patches name) is written with the kit's
text: no fused local, no builtin, FCMP's context form. suyu's translator (a64emit.cpp) is built here at -O0 into a
temporary folder.

It had teeth on the branch this comes from (each broken by hand, then restored; not repeated for this port):
  - cond_of's signed GE for SUB made unsigned (`(%s)%s >= (%s)%s` with ty for s): the formula check fails (GE/LT/GT/LE);
  - add_v's V made __builtin_sub_overflow: both checks fail on V;
  - plan() not stopping at a label: the label case fails (the second compare's flags read where the first's reach);
  - cond_const's NZCV order swapped (n and z): the CCMP cases fail;
  - flag_fuse.install() no longer keeping fused sites out of fast float regions (its ff_eligible wrapper dropped): the
    ff_ cases fail (a region holding a fused compare saves and reads the context's flags).

    python -I -B tests/test_flag_fuse.py [--cc clang] [--cxx clang++]
"""
import argparse
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIT = os.path.join(ROOT, "third_party", "a64-kit")
sys.path.insert(0, os.path.join(ROOT, "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path)

SWITCHES = ("A64_", "HOS_", "RX_")   # (the lift's, the runtime's and the compile's: none inherited from the shell)

EDGES = [0, 1, 2, 3, 0x7FFFFFFE, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF, 0x100000000, 0x100000001,
         0x7FFFFFFFFFFFFFFE, 0x7FFFFFFFFFFFFFFF, 0x8000000000000000, 0x8000000000000001, 0xFFFFFFFFFFFFFFFE,
         0xFFFFFFFFFFFFFFFF, 0xFFFFFFFF80000000, 0x00000000FFFF0000, 0x123456789ABCDEF0, 0xFEDCBA9876543210, 1 << 31 | 1 << 63,
         0x0000000080000000]
# (#1871's subtraction V, nx2/cmpflags.py there, OLD -> NEW: the fused runs must recognise its SetFlags too, so the two can
# be compared in one build and either merged first)
SUBV = [("c->v=(int)((((_fa^_fb)&(_fa^_fr))>>63)&1);", "c->v=(int)(((_fr>>63)&1)^((int64_t)_fa<(int64_t)_fb));"),
        ("c->v=(int)((((_fa^_fb)&(_fa^_fr))>>31)&1);", "c->v=(int)(((_fr>>31)&1)^((int32_t)_fa<(int32_t)_fb));")]


def subv(text):
    for old, new in SUBV:
        text = text.replace(old, new)
    return text


def fpx_sticky():
    """tests/test_fpx_sticky.py, for its compiler and target selection (compiler, target_flags)"""
    spec = importlib.util.spec_from_file_location("fpx_sticky_tools", os.path.join(ROOT, "tests", "test_fpx_sticky.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def formula_cases(flag_fuse, a64_lift):
    """flag_formulas.h: per (op, width) the old SetFlags block and the new one (ADD: native_text's; SUB: #1871's, which
    native_text leaves as it is, as it leaves suyu's), the 14 fused conditions, cond_const"""
    out = []
    for op in ("sub", "add"):
        for ty, top in (("uint64_t", 63), ("uint32_t", 31)):
            tag = "%s%d" % (op, top + 1)
            cf = "_fa>=_fb" if op == "sub" else "_fr<_fa"
            vt = "" if op == "sub" else "(%s)~" % ty
            old = ("{ %s _fa=(%s)(a),_fb=(%s)(b),_fr=(%s)(r); c->z=(_fr==0); c->n=(int)((_fr>>%d)&1); c->c=(%s); "
                   "c->v=(int)(((%s(_fa^_fb)&(_fa^_fr))>>%d)&1); }" % (ty, ty, ty, ty, top, cf, vt, top))
            new = flag_fuse.native_text(old)
            if op == "add" and (new == old or "__builtin_add_overflow" not in new):
                raise SystemExit("flag fuse: native_text left suyu's ADDS shape alone: %s" % old)
            if op == "sub":
                if new != old or flag_fuse.native_text(subv(old)) != subv(old):
                    raise SystemExit("flag fuse: native_text changed a subtraction's SetFlags: %s" % new)
                new = subv(old)
                if new == old:
                    raise SystemExit("flag fuse: #1871's replacement no longer matches suyu's text: %s" % old)
            for text in (old, new):
                m = flag_fuse.SF.fullmatch(text)
                if not m or flag_fuse.kind_of(m) != (op, ty):
                    raise SystemExit("flag fuse: SF does not take %s as a %s at %s" % (text, op, ty))
            r = "a - b" if op == "sub" else "a + b"
            out.append("static void old_%s(Ctx *c, uint64_t a, uint64_t b) { uint64_t r = %s; %s }" % (tag, r, old))
            out.append("static void new_%s(Ctx *c, uint64_t a, uint64_t b) { uint64_t r = %s; %s }" % (tag, r, new))
            conds = ", ".join("(%s)" % flag_fuse.cond_of(op, ty, k) for k in range(14))
            out.append("static void fused_%s(uint64_t _ffa, uint64_t _ffb, int *o) { const int v[14] = { %s }; "
                       "memcpy(o, v, sizeof v); }" % (tag, conds))
    out.append("static void old_conds(Ctx *c, int *o) { const int v[14] = { %s }; memcpy(o, v, sizeof v); }"
               % ", ".join("(%s)" % a64_lift.COND[k] for k in range(14)))
    out.append("static const unsigned char cond_const_table[16][14] = { %s };" % ", ".join(
        "{ %s }" % ", ".join(str(flag_fuse.cond_const(k, f >> 3 & 1, f >> 2 & 1, f >> 1 & 1, f & 1)) for k in range(14))
        for f in range(16)))
    out.append("#define FORMULAS(X) X(sub64) X(sub32) X(add64) X(add32)")
    out.append("static const uint64_t edge[] = { %s };" % ", ".join("0x%016xull" % v for v in EDGES))
    return "\n".join(out)


def fl(n):
    """n scalar float ops: FADD s0, s0, s1 and FMUL s2, s2, s1 in turn"""
    return [0x1E212800 if i % 2 == 0 else 0x1E210842 for i in range(n)]


def enc_cases():
    """(name, words, ends in BRK) for the lifted check; registers: x1, x2 compare, x3, x4 a second compare, x5, x6 picks"""
    ret, brk = 0xD65F03C0, 0xD4200000
    sets = [("subs_x", 0xEB020020), ("subs_w", 0x6B020020), ("adds_x", 0xAB020020), ("adds_w", 0x2B020020),
            ("ands_x", 0xEA020020), ("ands_w", 0x6A020020), ("cmp_xi", 0xF100143F), ("cmp_wi", 0x7100143F),
            ("cmn_xi", 0xB100143F), ("cmn_wi", 0x3100143F), ("tst_xi", 0xF240003F), ("tst_wi", 0x7200003F),
            ("subs_x_lsl", 0xEB020C20), ("subs_x_uxtw", 0xEB224020), ("adds_x_uxtb", 0xAB220C20),
            ("subs_x_self", 0xEB020021), ("subs_w_one", 0x71000421)]
    cases = []
    for name, s in sets:
        for k in range(14):
            cases.append(("%s_b%d" % (name, k), [s, 0x54000060 | k, 0xD2800020, ret, 0xD2800040, ret], False))
            cases.append(("%s_bt%d" % (name, k), [s, 0x54000060 | k, 0xD2800020, brk, 0xD2800040, brk], True))
            cases.append(("%s_csel%d" % (name, k), [s, 0x9A8600A0 | k << 12, brk], True))
            # (a compare, then a select and a branch on the same flags, with an instruction between: one run)
            cases.append(("%s_chain%d" % (name, k), [s, 0xD28000E7, 0x9A8604A0 | k << 12, 0x54000060 | (k ^ 1),
                                                       0xD2800020, ret, 0xD2800040, ret], False))
    for k in range(14):
        cases.append(("csinc_w%d" % k, [0x6B020020, 0x1A8604A0 | k << 12, brk], True))
        cases.append(("csneg_x%d" % k, [0xEB020020, 0xDA8604A0 | k << 12, brk], True))
        # (two compares in one run: the second's operands)
        cases.append(("twice%d" % k, [0xEB02003F, 0x6B04007F, 0x54000060 | k, 0xD2800020, brk, 0xD2800040, brk], True))
        # (the reader at a label both compares reach, a CMP X and a CMN W: not fused there)
        cases.append(("label%d" % k, [0xEB02003F, 0x54000040, 0x3100147F, 0x9A8600A0 | k << 12, brk], True))
        # (ADCS reads C as a carry: not fused, the stores stay)
        cases.append(("adcs%d" % k, [0xEB02003F, 0xBA040060, 0x54000060 | k, 0xD2800020, brk, 0xD2800040, brk], True))
    # (FCMP/FCMPE S and D, against a register and #0.0: the driver gives v0-v2 float edges and FPCR.FZ on or off)
    for name, f in (("fcmp_s", 0x1E212000), ("fcmp_d", 0x1E612000), ("fcmp_s0", 0x1E202008), ("fcmpe_s", 0x1E212010),
                    ("fcmpe_d0", 0x1E602018)):
        for k in range(14):
            cases.append(("%s_b%d" % (name, k), [f, 0x54000060 | k, 0xD2800020, ret, 0xD2800040, ret], False))
            cases.append(("%s_bt%d" % (name, k), [f, 0x54000060 | k, 0xD2800020, brk, 0xD2800040, brk], True))
            cases.append(("%s_fcsel%d" % (name, k), [f, 0x1E220C20 | k << 12, brk], True))
            cases.append(("%s_ccmp%d" % (name, k), [f, 0xFA440064 | k << 12, 0x9A8600A0 | (k ^ 1) << 12, brk], True))
    for op, base in (("ccmp_x", 0xFA400000), ("ccmn_w", 0x3A400000), ("ccmp_xi", 0xFA400800 | 7 << 16)):
        rm = 0 if op.endswith("i") else 4 << 16
        for c1 in (0, 1, 3, 8, 11, 12):
            for nzcv in range(16):
                for k in range(14):
                    if (c1 + nzcv + k) % 3 and nzcv not in (0, 15):
                        continue   # (every NZCV, each condition after it, a third of the rest)
                    ccmp = base | rm | c1 << 12 | 3 << 5 | nzcv
                    cases.append(("%s_%d_%d_%d" % (op, c1, nzcv, k),
                                  [0xEB02003F, ccmp, 0x54000060 | k, 0xD2800020, brk, 0xD2800040, brk], True))
    # (two CCMPs in a row, each with an immediate NZCV of its own: the second reads the first's compare or its fallback)
    for c1, c2 in ((0, 1), (11, 0), (12, 3)):
        for n1, n2 in ((0b0100, 0b0010), (0b1001, 0b0110), (0, 15)):
            for k in (0, 1, 3, 10, 11, 12):
                first = 0xFA400000 | 4 << 16 | c1 << 12 | 3 << 5 | n1   # (CCMP x3, x4)
                second = 0xFA400000 | 2 << 16 | c2 << 12 | 1 << 5 | n2   # (CCMP x1, x2)
                cases.append(("ccmp2_%d_%d_%d_%d_%d" % (c1, c2, n1, n2, k),
                              [0xEB02003F, first, second, 0x54000060 | k, 0xD2800020, brk, 0xD2800040, brk], True))
    # (fast float regions: scalar FADD s0,s0,s1 and FMUL s2,s2,s1 around a compare's run; the driver gives v0-v2 floats.
    # Eight float ops each side: fused, two regions of eight. Four each side (ff4_): one region of eight, left unfused)
    cmp, fcmp = 0xEB02003F, 0x1E212000
    for k in range(14):
        csel, fcsel, b = 0x9A8600A0 | k << 12, 0x1E220C23 | k << 12, 0x54000060 | k
        cases.append(("ff_b%d" % k, fl(8) + [cmp] + fl(8) + [b, 0xD2800020, brk, 0xD2800040, brk], True))
        cases.append(("ff_csel%d" % k, fl(8) + [cmp] + fl(8) + [csel] + fl(8) + [brk], True))
        cases.append(("ff_fcsel%d" % k, fl(8) + [fcmp] + fl(4) + [fcsel] + fl(4) + [brk], True))
        cases.append(("ff_chain%d" % k, fl(8) + [cmp] + fl(8) + [csel] + fl(8) + [0x54000060 | (k ^ 1), 0xD2800020, brk,
                                                                                0xD2800040, brk], True))
        cases.append(("ff4_b%d" % k, fl(4) + [cmp] + fl(4) + [b, 0xD2800020, brk, 0xD2800040, brk], True))
        cases.append(("ff4_csel%d" % k, fl(4) + [cmp] + fl(4) + [csel, brk], True))
    return cases


class Img:
    def __init__(self, funcs):
        self.words = {}
        self.entries = set()
        self.hooks = {}
        self.names = {}
        for i, (_, words, _) in enumerate(funcs):
            e = 0x10000 + i * 0x100
            self.entries.add(e)
            for j, w in enumerate(words):
                self.words[e + 4 * j] = w

    def in_code(self, a):
        return a in self.words

    def word(self, a):
        return self.words[a]

    def read(self, a, n):
        return bytes(n)


def lifted_cases(a64emit, a64_lift, flag_fuse):
    cases = enc_cases()
    L = a64_lift.Lifter(Img(cases))
    L.discover()
    keys = {}
    for body, _ in L.funcs.values():
        for pc, (k, w) in body.items():
            if k[0] == "op":
                keys.setdefault((w, pc) if a64_lift.pc_relative(w) else w, (pc, w))
    order = list(keys)
    tx, fl = a64emit.translate([keys[x] for x in order])
    if any(fl):
        raise SystemExit("flag fuse: a64emit did not translate %s" % [hex(keys[x][1]) for x, f in zip(order, fl) if f])
    out, table, used = [], [], set()
    # (the switch on first, so a fresh Lifter's first function is a fused one; off; on over #1871's subtraction V; on and
    # off with main's locals: registers and flags as C locals)
    modes = (("on", {"A64_FLAG_FUSE": "1"}, False), ("off", {"A64_FLAG_FUSE": ""}, False),
             ("subv", {"A64_FLAG_FUSE": "1"}, True),
             ("local", {"A64_FLAG_FUSE": "1", "A64_LOCAL_REGS": "6", "A64_LOCAL_FLAGS": "1"}, False),
             ("local_off", {"A64_FLAG_FUSE": "", "A64_LOCAL_REGS": "6", "A64_LOCAL_FLAGS": "1"}, False))
    ff = {}   # (mode -> name -> (fast float regions, ops) of that case's function)
    for mode, env, sub_v in modes:
        with mock.patch.dict(os.environ, env):
            texts = dict(zip(order, zip((a64_lift.op_text(subv(t) if sub_v else t, used) for t in tx), fl)))
            for i, (name, _, _) in enumerate(cases):
                e = 0x10000 + i * 0x100
                before = (L.stats.get("ff_regions", 0), L.stats.get("ff_ops", 0),
                          L.stats.get("fused_runs_kept_for_fastfp", 0))
                text, _ = a64_lift.Lifter.emit_function(L, e, texts)
                ff.setdefault(mode, {})[name] = (L.stats.get("ff_regions", 0) - before[0], L.stats.get("ff_ops", 0) - before[1])
                fused = mode in ("on", "subv", "local")
                if mode in ("on", "subv") and not name.startswith(("label", "adcs", "fcmp", "ff_fcsel", "ff4_")) and \
                        a64_lift.FLAG_READ.search(text):
                    raise SystemExit("flag fuse: %s (%s) was not fused:\n%s" % (name, mode, text))
                if fused and name.startswith("ff4_") and ("_ffa" in text or (mode != "local" and
                                                                not a64_lift.FLAG_READ.search(text))):
                    raise SystemExit("flag fuse: %s (%s) was fused, cutting a fast float region:\n%s" % (name, mode, text))
                if mode in ("on", "subv") and name.startswith("ff4_") and \
                        L.stats.get("fused_runs_kept_for_fastfp", 0) - before[2] != 1:
                    raise SystemExit("flag fuse: %s (%s): its run left unfused for a region is not counted in "
                                     "fused_runs_kept_for_fastfp" % (name, mode))
                if not mode.startswith("local") and name.startswith("ff") and "A64_FF_ON(c)" not in text:
                    raise SystemExit("flag fuse: %s (%s) holds no fast float region:\n%s" % (name, mode, text))
                if fused and name.startswith(("adds_", "cmn_")) and "_bt" in name and "__builtin_add_overflow" not in text:
                    raise SystemExit("flag fuse: %s (%s): V live at the BRK, but no __builtin_add_overflow:\n%s"
                                     % (name, mode, text))
                out.append(text.replace("void f_%08x(" % e, "static void %s_%s(" % (mode, name), 1))
                if mode == "on" and name in ("fcmp_s_b0", "adds_x_b0", "cmp_xi_csel11"):
                    # A function the patches name (no_local) is written with the kit's text: the context-writing FCMP a
                    # patch anchors on, suyu's ADDS, no fused run. With and without local flags.
                    L.no_local.add(e)
                    try:
                        for flags in ("0", "1"):
                            with mock.patch.dict(os.environ, {"A64_LOCAL_FLAGS": flags}):
                                ops = (a64_lift.op_text(t, used) for t in tx)
                                plain, _ = L.emit_function(e, dict(zip(order, zip(ops, fl))))
                            if "_ffa" in plain or "__builtin_add_overflow" in plain or "a64_fcmp32k(" in plain or \
                                    (name.startswith("fcmp") and "a64_fcmp32(c," not in plain):
                                raise SystemExit("flag fuse: a function the patches name is not the kit's text:\n" + plain)
                    finally:
                        L.no_local.remove(e)
    for mode, off in (("on", "off"), ("subv", "off"), ("local", "local_off")):
        lost = [n for n in ff[mode] if n.startswith("ff") and ff[mode][n][1] != ff[off][n][1]]
        if lost:
            raise SystemExit("flag fuse: %s keeps fewer fast float ops than %s in %s" % (mode, off, lost[:6]))
    for mode in ff:
        print("fast float regions in the ff cases, %s: %d regions, %d float ops" % (
            mode, sum(r for n, (r, _) in ff[mode].items() if n.startswith("ff")),
            sum(o for n, (_, o) in ff[mode].items() if n.startswith("ff"))))
    # (lifter comments on: a fused site's comment shows the guest's word, not the key of its fused text)
    i = next(i for i, (name, _, _) in enumerate(cases) if name == "cmp_xi_csel11")
    e = 0x10000 + i * 0x100
    with mock.patch.dict(os.environ, {"A64_FLAG_FUSE": "1"}), mock.patch.object(L, "comments", True):
        text, _ = L.emit_function(e, dict(zip(order, zip((a64_lift.op_text(t, used) for t in tx), fl))))
    if "_ffa" not in text or "/* %08x: %08x */" % (e, 0xF100143F) not in text or \
            any(len(w) != 8 for w in re.findall(r"/\* [0-9a-f]{8}: ([0-9a-f]+) \*/", text)):
        raise SystemExit("flag fuse: with lifter comments, a fused site's comment is not the guest's word:\n" + text)
    for name, _, trap in cases:
        table.append('{ "%s", off_%s, on_%s, subv_%s, local_off_%s, local_%s, %d },' % ((name,) * 6 + (int(trap),)))
    if not L.stats.get("fused_flag_reads"):
        raise SystemExit("flag fuse: nothing was fused")
    return "\n".join(out) + "\nstatic const Case cases[] = {\n" + "\n".join(table) + "\n};\n", len(cases), used


def prepass_checks(a64emit, a64_lift):
    """flag_fuse's fast float prepass (ff_regions_off: the regions the switch off makes, which fuse() keeps whole) against
    the emitter, lifted only, each on a fresh Lifter; every failure is printed before the check stops"""
    ret, brk, cmp, b = 0xD65F03C0, 0xD4200000, 0xEB02003F, 0x54000060
    tail = [b, 0xD2800020, brk, 0xD2800040, brk]   # (B.EQ past a MOV and a BRK to another MOV and BRK)
    # (CMP x1, x2; B.EQ to the CMP x3, x4; MOV, RET; CMP x3, x4, whose flags only the entry's CMP overwrites; B to entry)
    loop = [cmp, b, 0xD2800020, ret, 0xEB04007F, 0x17FFFFFB]
    # (STR x5, [x6, #8], then LDR x7, [x6, #16]: the emitter starts a new region at a load after a store: fastfp.ff_split)
    store_load = fl(8) + [0xF90004C5, 0xF94008C7] + fl(4) + [cmp] + fl(8) + tail
    failed = []

    def lifter(*funcs):
        L = a64_lift.Lifter(Img([(str(i), w, True) for i, w in enumerate(funcs)]))
        L.discover()
        keys = {}
        for body, _ in L.funcs.values():
            for pc, (k, w) in body.items():
                if k[0] == "op":
                    keys.setdefault((w, pc) if a64_lift.pc_relative(w) else w, (pc, w))
        order = list(keys)
        tx, fls = a64emit.translate([keys[x] for x in order])
        return L, lambda: dict(zip(order, zip((a64_lift.op_text(t, set()) for t in tx), fls)))

    def emit(L, texts, i, on):
        """function i's text and (fast float regions, their ops, runs kept for a region), the switch on or off"""
        counts = ("ff_regions", "ff_ops", "fused_runs_kept_for_fastfp")
        with mock.patch.dict(os.environ, {"A64_FLAG_FUSE": "1" if on else ""}):
            before = [L.stats.get(k, 0) for k in counts]
            text, _ = L.emit_function(0x10000 + i * 0x100, texts())
        return text, tuple(L.stats.get(k, 0) - n for k, n in zip(counts, before))
    fused = re.compile(r"\b_ffa\b").search   # (a fused run's local; a region's deferred stores name theirs _ffa0...)
    # (a fresh Lifter's first function, the switch on: the prepass runs before the emitter sets Lifter.cur)
    L, texts = lifter(loop)
    try:
        text, _ = emit(L, texts, 0, True)
        if not fused(text):
            failed.append("a fresh Lifter's first function with the switch on was not fused:\n" + text)
    except AttributeError as x:
        failed.append("a fresh Lifter's first function with the switch on: AttributeError: %s" % x)
    # (the same function lifted after another: a branch back to its entry is a goto, so the CMP x3, x4 before it has all
    # four flags dead, in the prepass's analysis as in the emitter's)
    L, texts = lifter([0xD2800020, ret], loop)
    emit(L, texts, 0, False)
    z, seen, base = 0x10100 + 4 * 4, [], a64_lift.Lifter.dead_flags

    def dead_flags(self, body, pcs, texts):
        dead = base(self, body, pcs, texts)
        seen.append(dead.get(z, 0))
        return dead
    with mock.patch.object(a64_lift.Lifter, "dead_flags", dead_flags):
        text, _ = emit(L, texts, 1, True)
    if not fused(text) or len(seen) < 2 or any(d != 15 for d in seen):
        failed.append("a function branching back to its entry, lifted after another: dead flags at the CMP before the "
                      "branch, prepass then emitter, %s (15 each), fused: %s" % (seen, bool(fused(text))))
    # (eight float ops, a store and a load, four, a CMP, eight and a B.cond: regions of eight and twelve with the switch
    # off; fusing the CMP would leave the four between the load and the CMP too few for a region)
    L, texts = lifter(store_load)
    _, off = emit(L, texts, 0, False)
    text, on = emit(L, texts, 0, True)
    if off[:2] != (2, 20):
        failed.append("eight float ops, a store and a load, four, a CMP, eight: %d regions, %d float ops with the switch "
                      "off, not 2 and 20 (the store/load cut)" % off[:2])
    elif fused(text) or on[1] != off[1]:
        failed.append("eight float ops, a store and a load, four, a CMP, eight: %s, %d float ops fast with the switch "
                      "on, %d off:\n%s" % ("fused" if fused(text) else "left unfused", on[1], off[1], text))
    elif on[2] != 1:
        failed.append("eight float ops, a store and a load, four, a CMP, eight: left unfused, but %d runs counted in "
                      "fused_runs_kept_for_fastfp, not 1" % on[2])
    # (four float ops, a CMP, four and a B.cond: left unfused, and counted)
    L, texts = lifter(fl(4) + [cmp] + fl(4) + tail)
    emit(L, texts, 0, False)
    text4, on4 = emit(L, texts, 0, True)
    if fused(text4) or on4[2] != 1:
        failed.append("four float ops, a CMP, four: %s, %d runs counted in fused_runs_kept_for_fastfp, not 1"
                      % ("fused" if fused(text4) else "left unfused", on4[2]))
    for f in failed:
        print("flag fuse: prepass: " + f)
    if failed:
        raise SystemExit("flag fuse: FAILED: %d prepass checks" % len(failed))
    print("prepass: store, load: %d regions, %d float ops, switch off and on; runs kept for a region: %d (store, load), "
          "%d (four and four)" % (on[0], on[1], on[2], on4[2]))


def driver_checks(a64emit, a64_lift, flag_fuse, guest_locals):
    """the lift's driver (keep_context) with only the switch on, and plan()'s scan of a long stretch of setters"""
    words = {0x10000: [0xEB02003F, 0x54000060, 0xD2800020, 0xD4200000, 0xD2800040, 0xD4200000],   # (ran)
             0x10100: [0xEB02003F, 0x54000060, 0xD2800020, 0xD4200000, 0xD2800040, 0xD4200000]}   # (no play ran it)
    L = a64_lift.Lifter(Img([(hex(e), w, True) for e, w in sorted(words.items())]))
    L.discover()
    with mock.patch.dict(os.environ, {"A64_FLAG_FUSE": "", "A64_LOCAL_REGS": "0", "A64_LOCAL_FLAGS": "0"}):
        if guest_locals.keep_context(L, [], ran={0x10000}) or L.no_local:
            raise SystemExit("flag fuse: keep_context kept functions with nothing on")
    with mock.patch.dict(os.environ, {"A64_FLAG_FUSE": "1", "A64_LOCAL_REGS": "0", "A64_LOCAL_FLAGS": "0"}):
        lines = guest_locals.keep_context(L, [], ran={0x10000})
        if 0x10100 not in L.no_local or 0x10000 in L.no_local or not any("no play session ran" in x for x in lines):
            raise SystemExit("flag fuse: with only A64_FLAG_FUSE on, a function no play ran is not kept: %s" % lines)
        keys = {w: (pc, w) for body, _ in L.funcs.values() for pc, (k, w) in body.items() if k[0] == "op"}
        tx, fl = a64emit.translate(list(keys.values()))
        texts = dict(zip(keys, zip((a64_lift.op_text(t, set()) for t in tx), fl)))
        cold, _ = L.emit_function(0x10100, texts)
        hot, _ = L.emit_function(0x10000, texts)
        if "_ffa" in cold or "_ffa" not in hot:
            raise SystemExit("flag fuse: keep_context's function fused, or the other not:\n%s\n%s" % (cold, hot))
    # (plan(): a label-free stretch of n setters, no reader: each instruction classified about once, not n^2/2 times)
    n = 4000
    L2 = a64_lift.Lifter(Img([("stretch", [0xEB02003F] * n + [0xD65F03C0], False)]))
    L2.discover()
    t, f = a64emit.translate([(0x10000, 0xEB02003F)])
    calls = [0]
    base = flag_fuse.classify

    def counted(*a):
        calls[0] += 1
        return base(*a)
    with mock.patch.object(flag_fuse, "classify", counted):
        flag_fuse.plan(L2, 0x10000, {0xEB02003F: (t[0], f[0])})
    if calls[0] > 3 * n:
        raise SystemExit("flag fuse: plan() classified %d times for %d setters" % (calls[0], n))
    print("driver: keep_context with only A64_FLAG_FUSE on; plan(): %d classifications for %d setters" % (calls[0], n))


def build(cmd, what):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        sys.stdout.write(r.stdout + r.stderr)
        raise SystemExit("flag fuse: building %s failed" % what)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc")
    p.add_argument("--cxx")
    a = p.parse_args()
    for k in [k for k in os.environ if k.upper().startswith(SWITCHES)]:   # (A64_PACKED_FLAGS, HOS_NO_FASTFP...: none)
        del os.environ[k]
    fpx = fpx_sticky()
    cc = fpx.compiler(a.cc, "CC", ("clang", "gcc", "cc"), "clang")
    cxx = fpx.compiler(a.cxx, "CXX", ("clang++", "g++", "c++"), "clang++")
    if not cc or not cxx:   # (a failure, not a skip: run_all.py counts an exit 0 as a pass)
        raise SystemExit("flag fuse: FAILED: no %s compiler (--cc/--cxx, $CC/$CXX, LONGSHOT_MINGW, PATH, the build's own)"
                         % ("C" if not cc else "C++"))
    print("flag fuse: %s, %s" % (cc, cxx))
    tmp = tempfile.mkdtemp(prefix="flag_fuse_")
    try:
        dll = os.path.join(tmp, "a64emit.dll" if os.name == "nt" else "liba64emit.so")
        build([cxx] + fpx.target_flags(cxx, tmp) + ["-std=c++20", "-O0", "-shared", "-w", "-o", dll,
                                                    os.path.join(KIT, "lift", "a64emit.cpp")]
              + (["-static"] if os.name == "nt" else ["-fPIC"]), "a64emit")
        import build_emit
        build_emit.build = lambda force=False: dll   # (not a64emit.dll beside the source)
        import a64emit
        import a64_lift
        import a64_rtgen
        import insn
        import fastfp
        import flag_fuse
        import guest_locals
        import dead_flags
        import lift_fixes
        import suyu_rt_fixes
        os.environ["A64_FASTFP"] = "1"   # (fast float regions as a lift has them by default)
        os.environ.pop("A64_FASTFP_MIN", None)
        insn.install()   # (as nx2/lift.py installs them)
        fastfp.install()
        os.environ.update(A64_LOCAL_REGS="0", A64_LOCAL_FLAGS="0", A64_FLAG_FUSE="")   # (each mode sets its own)
        guest_locals.install()
        guest_locals.install_plain()   # (flag_fuse.install() inside, as in the lift)
        dead_flags.install()
        lift_fixes.install()
        suyu_rt_fixes.install()
        try:
            a64_rtgen.write(tmp)
            prepass_checks(a64emit, a64_lift)
            formulas = formula_cases(flag_fuse, a64_lift)
            lifted, n, used = lifted_cases(a64emit, a64_lift, flag_fuse)
            driver_checks(a64emit, a64_lift, flag_fuse, guest_locals)
        finally:
            if a64emit._lib is not None:   # (unloaded, so the folder can go)
                import _ctypes
                (_ctypes.FreeLibrary if os.name == "nt" else _ctypes.dlclose)(a64emit._lib._handle)
                a64emit._lib = None
        with open(os.path.join(tmp, "a64_fpx.h"), "w", newline="\n") as f:
            f.write(a64_lift.fpx_header(used) + a64_lift.FCMPK_HEADER + fastfp.FASTFP_HEADER)   # (as Lifter.write: local flags)
        with open(os.path.join(tmp, "flag_formulas.h"), "w", newline="\n") as f:
            f.write(formulas + "\n")
        with open(os.path.join(tmp, "flag_lifted.h"), "w", newline="\n") as f:
            f.write("typedef struct { const char *name; void (*off)(Ctx *); void (*on)(Ctx *); void (*subv)(Ctx *); "
                    "void (*local_off)(Ctx *); void (*local)(Ctx *); int trap; } Case;\n" + lifted)
        exe = os.path.join(tmp, "flag_fuse_test" + (".exe" if os.name == "nt" else ""))
        build([cc] + fpx.target_flags(cc, tmp) + ["-O2", "-fno-strict-aliasing", "-w", "-I" + tmp,
                                                  "-I" + os.path.join(KIT, "rt"),
                                                  os.path.join(ROOT, "tests", "flag_fuse_test.c"),
                                                  os.path.join(tmp, "a64_suyu.c"),   # (the exact float bodies)
                                                  "-o", exe], "the driver")
        r = subprocess.run([exe], capture_output=True, text=True)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            raise SystemExit("flag fuse: FAILED (exit %d)" % r.returncode)
        print("flag fuse: ok (%d lifted cases)" % n)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
