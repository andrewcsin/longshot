"""(longshot, experiment) RX_FP_NATIVE: the lifted code's float ops as plain host ops, with no FPSR bookkeeping.

The lift keeps Arm's float results bit for bit, FPSR's cumulative flags included: every FPX1 guard computes the native result
and keeps it only when it provably raised no flag FPSR lacks; the fast float regions (nx2/fastfp.py) run their ops in an MXCSR
window as asm volatile and fall back to an exact copy of the region. The game reads FPSR in no function play runs (its MRS
FPSR are in libc's fenv routines). Its FPCR is round to nearest with no DN; FZ is set and cleared by the game itself
(f_8169d350, a setFlushToZero play runs), so the host thread's MXCSR follows it here (FTZ and DAZ, set at each MSR FPCR).
Then SSE's add, sub, mul, div, sqrt and FMA give Arm's value but for a NaN's encoding (and, under FZ, a result rounded up to
exactly 2^-126, where x86 detects tininess after rounding and Arm before). This measures what dropping the layer is worth: a
copy of the lift's two float headers with every keep test true, the regions' ops plain intrinsics and their MXCSR window and
guards gone, put ahead of the lift's on the include path. Conversions, min/max, compares and the FRECPE/FRSQRTE estimates
are left exact.

A ceiling, not a product: FPSR's flags and NaN encodings are no longer Arm's, and nothing checks that the game never reads
them. Known gap: a thread starts with its creator's FPCR (hos_thread.c) but the host's default MXCSR, so a thread created
with FZ on runs without FTZ until it next writes FPCR. Host code a guest thread runs sees its FTZ/DAZ too.
RX_FP_NATIVE=0 builds the lift's headers as they are."""
import os
import re

HEADERS = ("a64_suyu.h", "a64_fpx.h")


def on(environ=os.environ):
    return environ.get("RX_FP_NATIVE", "1").strip().lower() not in ("0", "off", "false", "no", "")


ONE = r"\1 1"
SUYU = [
    (r"^(#define RECOMP_FPX_OPEN\(c\)).*$", r"\1 ((void)(c), 1)", 1),
    (r"^(#define RECOMP_FPX_FIN(?:32|64)\(t\)).*$", ONE, 2),
    (r"^(#define RECOMP_FPX_BIG(?:32|64)\(t\))(?:.*\\\n)*.*$", ONE, 2),
    (r"^(#define RECOMP_FPX_KEEP(?:32|64)\(t, a, b\))(?:.*\\\n)*.*$", ONE, 2),
    (r"^(#define RECOMP_FPX_KEEPDIV(?:32|64)\(t, a\)).*$", ONE, 2),
    (r"^(#define RECOMP_FPX_FZOK(?:32|64)\(a, b\)).*$", ONE, 2),
    (r"^(#define RECOMP_FPX_FZSUM(?:32|64)\(t, a, b\))(?:.*\\\n)*.*$", ONE, 2),
    (r"^(#define RECOMP_FPX_MIDPOINT\(s\)).*$", r"\1 0", 1),
    # FZ: the game sets it (f_8169d350, its setFlushToZero, which play runs), so the host thread's MXCSR follows FPCR.FZ
    # (FTZ and DAZ: Arm's FZ flushes subnormal operands and results). Every lifted MSR FPCR ends in
    # `| (c->fpcr & RECOMP_FPX_INHIBIT);`: the token closes that expression and calls the sync after the write.
    (r"^#define RECOMP_FPX_INHIBIT \(UINT64_C\(1\) << 32\)$",
     "#define RECOMP_FPX_INHIBIT_BIT (UINT64_C(1) << 32)\n"
     "#define RECOMP_FPX_INHIBIT RECOMP_FPX_INHIBIT_BIT); a64_fpn_mxcsr(c\n"
     "static inline __attribute__((always_inline)) void a64_fpn_mxcsr(const GuestContext *c) {\n"
     "#if defined(__x86_64__) || defined(_M_X64)\n"
     "    unsigned m;\n"
     "    __asm__ volatile(\"stmxcsr %0\" : \"=m\"(m));\n"
     "    m = ((uint32_t)c->fpcr & 0x01000000u) ? (m | 0x8040u) : (m & ~0x8040u);\n"
     "    __asm__ volatile(\"ldmxcsr %0\" : : \"m\"(m));\n"
     "#else\n"
     "    (void)c;\n"
     "#endif\n"
     "}", 1),
    (r"^(#define RECOMP_FPX_FPCR_MASK \(UINT64_C\(0x06C8FF07\) \| )RECOMP_FPX_INHIBIT\)$", r"\1RECOMP_FPX_INHIBIT_BIT)", 1),
]
OP = ("#define A64_FF_OP(ins, d, a, b) ((d) = (ins)[0] == 'a' ? _mm_add_ps((a), (b)) : (ins)[0] == 's' ? "
      "_mm_sub_ps((a), (b)) : (ins)[0] == 'm' ? _mm_mul_ps((a), (b)) : _mm_div_ps((a), (b)))")
FN = r"static inline __attribute__\(\(always_inline\)\) "
FPX = [
    (r"^(A64_VX int a64_vx_none\(__m128i bad, int k\)) \{.*\}$", r"\1 { (void)bad; (void)k; return 1; }", 1),
    (r'^#define A64_FF_OP\(ins, d, a, b\) __asm__ volatile\("v".*$', OP, 1),
    (r'^#define A64_FF_SQRT\(d, a\) __asm__ volatile\("vsqrtss.*$', "#define A64_FF_SQRT(d, a) ((d) = _mm_sqrt_ps(a))", 1),
    (r'__asm__ volatile\("vfmadd231ss %2, %1, %0" : "\+x"\(r\) : "x"\((a64_ff_ss\(a\))\), "x"\((a64_ff_ss\(b\))\)\);',
     r"r = _mm_fmadd_ss(\1, \2, r);", 1),
    ("(" + FN + r"unsigned a64_ff_begin\(const Ctx \*c\) \{)", r"\1 (void)c; return 0;", 1),
    ("(" + FN + r"int a64_ff_end\(Ctx \*c, unsigned m\) \{)", r"\1 (void)c; (void)m; return 1;", 1),
    ("(" + FN + r"void a64_ff_spoil_\(void\) \{)", r"\1 return;", 1),
    ("(" + FN + r"void a64_ff_guard_\(uint64_t v, int tiny\) \{)", r"\1 (void)v; (void)tiny; return;", 1),
    ("(" + FN + r"void a64_ff_vguard_\(__m128 r, int k, int tiny\) \{)", r"\1 (void)r; (void)k; (void)tiny; return;", 1),
]


def patched(name, text):
    for pat, rep, want in SUYU if name == "a64_suyu.h" else FPX:
        text, n = re.subn(pat, lambda m, rep=rep: m.expand(rep), text, flags=re.M)
        if n != want:
            raise SystemExit("RX_FP_NATIVE: %s: %r matched %d times, not %d (the lift's header changed)" % (name, pat, n, want))
    return "/* RX_FP_NATIVE (nx2/fp_native.py): a copy with the FPSR bookkeeping taken out */\n" + text


def write(gen, out):
    """The native copies of gen's float headers in out; returns out"""
    os.makedirs(out, exist_ok=True)
    for name in HEADERS:
        with open(os.path.join(gen, name), encoding="utf-8") as f:
            text = patched(name, f.read())
        dst = os.path.join(out, name)
        if not os.path.isfile(dst) or open(dst, encoding="utf-8").read() != text:
            with open(dst, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
    return out
