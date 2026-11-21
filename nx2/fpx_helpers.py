"""(longshot) FPX1's outlined wrappers (a64_lift.fpx_header's a64_fpx_<op>) as leaves, and their fast paths in assembly
(host/asm/fpx.S), outside the vendored kit: install() wraps a64_lift.fpx_header, as nx2/suyu_rt_fixes.py wraps the
runtime's generator, and each substitution fails loudly when the kit's text no longer has the shape it expects.

Leaves (lift time, an experiment, off by default: A64_FPX_LEAF=1, also true, on or yes in any case; unset or any other
value: one function each, a64_fpx.h exactly as main writes it, and no assembly shape). The kit's
wrapper is one function: the gate, the fast path, then the rescues inside the gate (a64_fpx_sticky32, a64_fpx_fz_add32
..., and nx2/fpxkeep.py's a64_fpxk_*) and the exact body. In one function the rescues' registers made every call save
and restore 2-5 callee-saved registers before the fast path ran (clang 22, -O1 to -O3). Here a64_fpx_<op> is the gate
and the fast path alone, a leaf, which tail-calls a64_fpx_rest_<op> (the gate again, the rescues, the exact body) when
it cannot prove its result; a shape without rescues tail-calls the exact body itself. The fast path has no side effect,
so the rest taking the gate again is the same op. The hot functions' copies (a64_fpx_hot_<op>) fall back to the rest
directly.

Assembly (compile time: nx2/build.py's switch, in the standalone build): with all of ASM_SHAPES in the header, each of
their wrappers is declared there and defined in host/asm/fpx.S (an SSE2 and an AVX2+FMA body, by the build's CPU flags),
which jumps to the C rest where its fast path cannot prove the result; the rests are defined once, in a64_suyu.c
(A64_FPX_IMPL, nx2/suyu_rt_fixes.py). Without A64_FPX_ASM the header's C leaves are compiled instead, so one lift serves
both. Tests: tests/test_fpx_asm.py (the kernels against the C leaves and the exact bodies), tests/test_fpx_sticky.py (the
leaves, through the lifter's own route).
"""
import os
import re

import a64_lift
import fpxkeep   # (its rescues are in the wrappers this splits: install() after its own)


def _replace(text, old, new):
    n = text.count(old)
    if n != 1:
        raise SystemExit("fpx_helpers: %r found %d times (expected once): update nx2/fpx_helpers.py" % (old[:80], n))
    return text.replace(old, new)


# (the kit's wrapper and hot copy, as a64_lift.fpx_header writes them)
_WRAPPER = re.compile(r"^A64_FPX_FN uint64_t a64_fpx_(\w+)\(Ctx \*c, ([^)]*)\) \{ uint64_t v; if \(RECOMP_FPX_OPEN\(c\)\) \{ "
                      r"if \(RECOMP_LIKELY\((recomp_fpx_\w+\([^;]*?&v\))\)\) return v; (.*?)\} "
                      r"return (recomp_fpe_\w+\(c, [^;]*?\)); \}$", re.M)
_HOT = ("static inline __attribute__((always_inline)) uint64_t a64_fpx_hot_%s(Ctx *c, %s) { uint64_t v; "
        "if (RECOMP_FPX_OPEN(c) && RECOMP_LIKELY(%s)) return v; return %s; }")
# The wrappers host/asm/fpx.S has: single-precision FMLA family, FADD, FSUB and FSQRT; double FADD and FSUB. A header
# has the assembly form only with all of them (fpx.S jumps to each one's rest, so each rest must be defined). FMUL /
# FNMUL S, FDIV S and double FMUL / FNMUL and FMLA stay C leaves: their assembly measured no faster than the C leaf
# (double FMUL slower) in a micro-benchmark of the wrappers.
ASM_SHAPES = ("fma32_fma32", "add32_add32", "sub32_sub32", "sqrt32_sqrt32", "add64_add64", "sub64_sub64")
_FN_HEAD = "#ifndef A64_FPX_FN\n#define A64_FPX_FN static __attribute__((noinline))\n#endif\n"
ASM_PRELUDE = r"""#if defined(A64_FPX_ASM) && RECOMP_FPX_HOST == 2 && (defined(__x86_64__) || defined(_M_X64)) && \
    !defined(__EMSCRIPTEN__) && (defined(__GNUC__) || defined(__clang__))
#define A64_FPX_ASM_ON 1
_Static_assert(offsetof(Ctx, fpcr) == 800 && offsetof(Ctx, fpsr) == 808, "host/asm/fpx.S reads them there (fpx.h)");
_Static_assert(RECOMP_FPX_FPCR_MASK == UINT64_C(0x106C8FF07), "host/asm/fpx.S's gate (fpx.h FPX_GATE_FPCR)");
#if defined(LSASM_TEST_SYSV)
#define A64_FPX_ABI __attribute__((sysv_abi))   /* (tests/test_fpx_asm.py: the System V body, called on Windows) */
#else
#define A64_FPX_ABI
#endif
#else
#define A64_FPX_ASM_ON 0
#endif
#ifndef A64_FPX_REST_PROBE
#define A64_FPX_REST_PROBE() ((void)0) /* (tests/test_fpx_asm.py counts the calls past the fast path) */
#endif
"""


def leaf(header):
    """the kit's a64_fpx.h with every wrapper a leaf (and, with all of ASM_SHAPES, those in host/asm/fpx.S's form)"""
    wrappers = header.count("\nA64_FPX_FN uint64_t a64_fpx_")
    found = []
    asm = {m.group(1) for m in _WRAPPER.finditer(header)} >= set(ASM_SHAPES)

    def sub(m):
        name, params, fast, rescue, exact = m.groups()
        args = ", ".join(p.split()[-1] for p in params.split(", "))
        found.append((name, params, fast, args))
        body = "{ uint64_t v; A64_FPX_REST_PROBE(); if (RECOMP_FPX_OPEN(c)) { %s} return %s; }" % (rescue, exact)
        rest = "static __attribute__((noinline)) uint64_t a64_fpx_rest_%s(Ctx *c, %s) %s\n" % (name, params, body)
        if not rescue:   # (the exact body is the rest: called directly, but an assembly shape names a rest of its own)
            plain = ("A64_FPX_FN uint64_t a64_fpx_%s(Ctx *c, %s) { uint64_t v; if (RECOMP_LIKELY(RECOMP_FPX_OPEN(c) && %s)) "
                     "return v; return %s; }" % (name, params, fast, exact))
            plain = rest + plain if asm and name in ASM_SHAPES else plain
        else:
            plain = rest + ("A64_FPX_FN uint64_t a64_fpx_%s(Ctx *c, %s) { uint64_t v; if (RECOMP_LIKELY(RECOMP_FPX_OPEN(c) && "
                            "%s)) return v; return a64_fpx_rest_%s(c, %s); }" % (name, params, fast, name, args))
        if not (asm and name in ASM_SHAPES):
            return plain
        noesc = "Ctx *A64_NOESC c, " + params
        return ("#if A64_FPX_ASM_ON\n"
                "A64_FPX_ABI uint64_t a64_fpx_rest_%s(%s);\n"
                "A64_FPX_ABI uint64_t a64_fpx_%s(%s);   /* host/asm/fpx.S */\n"
                "#ifdef A64_FPX_IMPL\n"
                "A64_FPX_ABI __attribute__((noinline)) uint64_t a64_fpx_rest_%s(Ctx *c, %s) %s\n"
                "#endif\n"
                "#else\n%s\n#endif" % (name, noesc, name, noesc, name, params, body, plain))
    header = _WRAPPER.sub(sub, header)
    head = ASM_PRELUDE if asm else ASM_PRELUDE[ASM_PRELUDE.index("#ifndef A64_FPX_REST_PROBE"):]
    header = _replace(header, _FN_HEAD, _FN_HEAD + head)
    if len(found) != wrappers:
        raise SystemExit("fpx_helpers: %d of %d FPX wrappers in the expected form: update nx2/fpx_helpers.py"
                         % (len(found), wrappers))
    for name, params, fast, args in found:
        if "a64_fpx_rest_%s(" % name in header:
            header = _replace(header, _HOT % (name, params, fast, "a64_fpx_%s(c, %s)" % (name, args)),
                              _HOT % (name, params, fast, "a64_fpx_rest_%s(c, %s)" % (name, args)))
    return header


def leaf_on():
    """A64_FPX_LEAF (lift time): on with 1, true, on or yes (any case); unset or any other value off, main's wrappers"""
    return os.environ.get("A64_FPX_LEAF", "").strip().lower() in ("1", "true", "on", "yes")


def patch(header):
    return leaf(header) if leaf_on() else header


_installed = False


def install():
    """a64_lift.fpx_header wrapped: its header in the leaf form with A64_FPX_LEAF on (read at each call), else as it is.
    Once; nx2/lift.py runs it after nx2/fastvec.py's and
    nx2/fpxkeep.py's, which wrap the same function: fpxkeep's rescues (A64_FPXKEEP) are added to the kit's wrappers, so
    they must be there when the wrappers are split, and go into the rests (fpxkeep finds no kit wrapper in a leaf header)"""
    global _installed
    if _installed:
        return
    if not fpxkeep._installed:
        raise SystemExit("fpx_helpers: install() before nx2/fpxkeep.py's: its rescues would find no wrapper to edit "
                         "(nx2/lift.py's order: fpxkeep.install(), then fpx_helpers.install())")
    _installed = True
    base_header = a64_lift.fpx_header
    a64_lift.fpx_header = lambda used: patch(base_header(used))
