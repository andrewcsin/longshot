"""nx2/flag_fuse.py (A64_FLAG_FUSE), game-free: the V it computes and the conditions it fuses are bit-exact with suyu's
formulas, and a lift with it on runs as one with it off.

Two checks, in one C driver (tests/flag_fuse_test.c) compiled with gcc (or --cc) at -O2:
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
    too, nx2/guest_locals.py's install_plain, which installs flag_fuse), four ways: the switch off, on, on over #1871's
    subtraction V (nx2/cmpflags.py there: its two text replacements, SUBV below), and on with A64_LOCAL_REGS and
    A64_LOCAL_FLAGS (main's defaults). Each is run from the same 300 register states as the switch off (for the FCMPs
    every pair of 16 float edges: zeros, infinities, quiet and signalling NaNs, subnormals; then random bits; FPCR.FZ on or
    off): the whole context must match, FPSR too. A function that ends in BRK (a64_trap: every flag live) compares the
    flags too; one that ends in RET leaves them out, as the AAPCS64 does (the dead-flag pass drops them in either build).
  - fast float regions (the ff_ cases): a compare, FCMP, CSEL, FCSEL or B.cond among a dozen scalar FADD/FMUL, so a fast
    float region forms around the fused sites, the B.cond outside it (a lift of 2026-11-18 on the branch this comes from:
    regions holding part of a fused run left chunks with unbalanced braces). Each must hold a region; run with
    FPSR.IXC mostly set (the fast copy) from random normal floats, and edges now and then (NaNs, subnormals: the exact copy
    after the fast one).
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

    python -I -B tests/test_flag_fuse.py [--cc gcc] [--cxx g++]

Skipped (exit 0) without a C and a C++ compiler.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KIT = os.path.join(ROOT, "third_party", "a64-kit")
sys.path.insert(0, os.path.join(ROOT, "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path)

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


def skip(why):
    print("flag fuse: skipped (%s)" % why)
    sys.exit(0)


def find(given, env, names):
    for c in (given, os.environ.get(env)):
        if c:
            return c
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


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
    return "\n".join(out)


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
    # (fast float regions: scalar FADD s0,s0,s1 and FMUL s2,s2,s1 around a compare's run; the driver gives v0-v2 floats)
    def fl(n):
        return [0x1E212800 if i % 2 == 0 else 0x1E210842 for i in range(n)]
    cmp, fcmp = 0xEB02003F, 0x1E212000
    for k in range(14):
        csel, fcsel, b = 0x9A8600A0 | k << 12, 0x1E220C23 | k << 12, 0x54000060 | k
        cases.append(("ff_b%d" % k, fl(8) + [cmp] + fl(4) + [b, 0xD2800020, brk, 0xD2800040, brk], True))
        cases.append(("ff_csel%d" % k, fl(8) + [cmp] + fl(4) + [csel] + fl(4) + [brk], True))
        cases.append(("ff_fcsel%d" % k, fl(8) + [fcmp] + fl(4) + [fcsel] + fl(4) + [brk], True))
        cases.append(("ff_chain%d" % k, fl(8) + [cmp] + fl(4) + [csel] + fl(4) + [0x54000060 | (k ^ 1), 0xD2800020, brk,
                                                                                0xD2800040, brk], True))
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
    # (the switch off; on; on over #1871's subtraction V; on with main's locals: registers and flags as C locals)
    modes = (("off", {"A64_FLAG_FUSE": ""}, False), ("on", {"A64_FLAG_FUSE": "1"}, False),
             ("subv", {"A64_FLAG_FUSE": "1"}, True),
             ("local", {"A64_FLAG_FUSE": "1", "A64_LOCAL_REGS": "6", "A64_LOCAL_FLAGS": "1"}, False))
    for mode, env, sub_v in modes:
        with mock.patch.dict(os.environ, env):
            texts = dict(zip(order, zip((a64_lift.op_text(subv(t) if sub_v else t, used) for t in tx), fl)))
            for i, (name, _, _) in enumerate(cases):
                e = 0x10000 + i * 0x100
                text, _ = a64_lift.Lifter.emit_function(L, e, texts)
                if mode in ("on", "subv") and not name.startswith(("label", "adcs", "fcmp", "ff_fcsel")) and \
                        a64_lift.FLAG_READ.search(text):
                    raise SystemExit("flag fuse: %s (%s) was not fused:\n%s" % (name, mode, text))
                if mode != "local" and name.startswith("ff_") and "A64_FF_ON(c)" not in text:
                    raise SystemExit("flag fuse: %s (%s) holds no fast float region:\n%s" % (name, mode, text))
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
    for name, _, trap in cases:
        table.append('{ "%s", off_%s, on_%s, subv_%s, local_%s, %d },' % (name, name, name, name, name, int(trap)))
    if not L.stats.get("fused_flag_reads"):
        raise SystemExit("flag fuse: nothing was fused")
    return "\n".join(out) + "\nstatic const Case cases[] = {\n" + "\n".join(table) + "\n};\n", len(cases), used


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
    cc = find(a.cc, "CC", ("gcc", "cc", "clang"))
    cxx = find(a.cxx, "CXX", ("g++", "c++", "clang++"))
    if not cc or not cxx:
        skip("no C or C++ compiler")
    tmp = tempfile.mkdtemp(prefix="flag_fuse_")
    try:
        dll = os.path.join(tmp, "a64emit.dll" if os.name == "nt" else "liba64emit.so")
        build([cxx, "-std=c++20", "-O0", "-shared", "-w", "-o", dll, os.path.join(KIT, "lift", "a64emit.cpp")]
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
            formulas = formula_cases(flag_fuse, a64_lift)
            lifted, n, used = lifted_cases(a64emit, a64_lift, flag_fuse)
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
                    "void (*local)(Ctx *); int trap; } Case;\n" + lifted)
        exe = os.path.join(tmp, "flag_fuse_test" + (".exe" if os.name == "nt" else ""))
        build([cc, "-O2", "-fno-strict-aliasing", "-w", "-I" + tmp, "-I" + os.path.join(KIT, "rt"),
               os.path.join(ROOT, "tests", "flag_fuse_test.c"), os.path.join(tmp, "a64_suyu.c"),   # (the exact float bodies)
               "-o", exe], "the driver")
        edges = struct.pack("<%dQ" % len(EDGES), *EDGES)
        with open(os.path.join(tmp, "edges.bin"), "wb") as f:
            f.write(edges)
        r = subprocess.run([exe, os.path.join(tmp, "edges.bin")], capture_output=True, text=True)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            raise SystemExit("flag fuse: FAILED (exit %d)" % r.returncode)
        print("flag fuse: ok (%d lifted cases)" % n)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
