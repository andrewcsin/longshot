"""Changes to suyu's runtime header (a64-kit/lift/a64_rtgen.py's a64_suyu.h), applied by wrapping a64_rtgen.runtime_h.

1. FPX1's binary32 FMA, FRECPS and FRSQRTS fast paths (recomp_fpx_fma32, _recps32, _rsqrts32) use the host's fused
   multiply-add on an x86-64 host that has one (RECOMP_FPX_FMA64: x86-64-v3), as they do on an AArch64 host. suyu's
   header gives that to AArch64 alone, and an x86-64-v3 build computed them in binary64 and rounded twice, falling
   back to the exact body on every binary32 midpoint. One fused operation rounds once, so the result is the same where
   both keep it (tests/test_fpx_sticky.py's "fast" run), and the midpoints are kept too.

2. A correctly rounded FMA for x86-64 hosts without one (nx2/fma_soft.h), in front of the exact bodies recomp_fpe_fma32 and
   recomp_fpe_fma64 of the generated runtime (a64_suyu.c, wrapping a64_rtgen.runtime_c). On an x86-64-v2 build (a CPU
   without AVX2/FMA3) FPX1 has no double-precision FMA fast path and the single-precision one needs the flags set
   already, so most guest FMADD/FMSUB/FNMADD/FNMSUB/FMLA reached the exact bodies' multi-word integer arithmetic (about
   180 ns a call). The early exit gives the same value and the same FPSR in the common case (tests/test_fma_soft.py) and
   leaves every other case to the exact body. Off with HOS_FMA_FAST=0; compiled out where RECOMP_FPX_FMA64 holds.

3. FRECPE and FRSQRTE S and D (recomp_fp_estimate, a64_suyu.c, one call a lane): a normal input whose estimate is a
   normal number is one read of a constant table (ESTIMATE_C); the rest takes suyu's body, kept as
   recomp_fp_estimate_exact, which computes each table entry from Arm's formula on first use (the input's classes, the
   lazy table, the exponent's division; that lazy table is suyu's as on main, plain stores that two threads can make
   to one entry at once, now reached only by the inputs outside the constant table's domain). tests/test_fp_estimate.py
   checks the two against each other. A64_NO_EST_TABLE=1 at lift time: suyu's body alone; unset or 0: the table;
   anything else stops the lift.

Each change is a text substitution required to match exactly once, so a refreshed a64-kit that moved these lines fails
here loudly.
"""
import os

import a64_rtgen

_FMA_GUARD = "#if RECOMP_FPX_HOST == 1\n"
SUBST = [(sig + _FMA_GUARD, sig + "#if RECOMP_FPX_HOST == 1 || RECOMP_FPX_FMA64\n") for sig in (
    "static RECOMP_INLINE int recomp_fpx_fma32(uint64_t a, uint64_t b, uint64_t z, uint32_t fz, uint64_t* v) {\n",
    "static RECOMP_INLINE int recomp_fpx_recps32(uint64_t a, uint64_t b, uint32_t fz, uint64_t* v) {\n",
    "static RECOMP_INLINE int recomp_fpx_rsqrts32(uint64_t a, uint64_t b, uint32_t fz, uint64_t* v) {\n")]


def patch(h):
    for old, new in SUBST:
        n = h.count(old)
        if n != 1:
            raise SystemExit("suyu_rt_fixes: %r found %d times in a64_suyu.h (expected once): update nx2/suyu_rt_fixes.py"
                             % (old[:70], n))
        h = h.replace(old, new)
    return h


_INCLUDE = '#include "a64.h"\n'
_FMA_HEAD = "RECOMP_FPE_COLD uint64_t recomp_fpe_fma%d(GuestContext* c,uint64_t _a,uint64_t _b,uint64_t _z){uint64_t _v=0;\n"
_FMA_EARLY = ("#if RECOMP_FMA_SOFT\n{ int _ix; if (recomp_fma_soft_on() && !(c->fpcr & RECOMP_FPX_FPCR_MASK) && "
              "recomp_fma_soft%d(_a, _b, _z, &_v, &_ix)) { RECOMP_FMA_SOFT_PROBE(%d); if (_ix) c->fpsr |= 16; return _v; } }\n"
              "#endif\n")


def fma_soft_text():
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "fma_soft.h"), encoding="utf-8") as f:
        return f.read()


_EST_SIG = "uint64_t recomp_fp_estimate(GuestContext* c,uint64_t bits,unsigned width,int rsqrt){\n"
_EST_EXACT = "static RECOMP_NOINLINE uint64_t recomp_fp_estimate_exact(GuestContext* c,uint64_t bits,unsigned width,int rsqrt){\n"


def _recip_estimate(scaled):   # (scaled: the 9-bit significand, 256-511; the exact body's formula)
    return (((1 << 19) // (2 * scaled + 1) + 1) // 2) & 255


def _rsqrt_estimate(a):   # (a: the exact body's 10-bit value, 257-511 odd or 514-1022 even)
    lo, hi = 512, 1024
    while lo + 1 < hi:
        mid = (lo + hi) // 2
        lo, hi = (mid, hi) if a * mid * mid < (1 << 28) else (lo, mid)
    return ((lo + 1) // 2) & 255


def _table(values):
    return ", ".join("%d" % v for v in values)


# (the estimate of the significand 1.f: FRECPE's by f's top 8 bits; FRSQRTE's by the unbiased exponent's parity, even
# first, and f's top 7 bits, the only ones it reads: a = 2*(128 + f7) + 1, or 2*((256 + f8) | 1) = 514 + 4*f7)
ESTIMATE_C = r"""
/* (longshot, nx2/suyu_rt_fixes.py) A normal input whose estimate is normal: FRECPE below the top three binades (biased
   exponent e at most 252 / 2044: the result's is 253 - e / 2045 - e), FRSQRTE of a positive one (the result's is
   floor((bias - 1 - (e - bias)) / 2) + bias). No flag is raised there. The rest: the exact body above. */
static const uint8_t recomp_est_recip8[256] = {%s};
static const uint8_t recomp_est_rsqrt7[2][128] = {{%s}, {%s}};
uint64_t recomp_fp_estimate(GuestContext* c,uint64_t bits,unsigned width,int rsqrt){
    if (width == 32) {
        const uint32_t e = (uint32_t)(bits >> 23) & 0xffu;
        if (!rsqrt) {
            if (e - 1u < 252u)
                return (bits & 0x80000000u) | (uint64_t)(253u - e) << 23 | (uint64_t)recomp_est_recip8[(bits >> 15) & 255u] << 15;
        } else if (!(bits & 0x80000000u) && e - 1u < 254u) {
            return (uint64_t)((380u - e) >> 1) << 23 | (uint64_t)recomp_est_rsqrt7[~e & 1u][(bits >> 16) & 127u] << 15;
        }
    } else {
        const uint32_t e = (uint32_t)(bits >> 52) & 0x7ffu;
        if (!rsqrt) {
            if (e - 1u < 2044u)
                return (bits & UINT64_C(0x8000000000000000)) | (uint64_t)(2045u - e) << 52 |
                       (uint64_t)recomp_est_recip8[(bits >> 44) & 255u] << 44;
        } else if (!(bits >> 63) && e - 1u < 2046u) {
            return (uint64_t)((3068u - e) >> 1) << 52 | (uint64_t)recomp_est_rsqrt7[~e & 1u][(bits >> 45) & 127u] << 44;
        }
    }
    return recomp_fp_estimate_exact(c, bits, width, rsqrt);
}
""" % (_table(_recip_estimate(s) for s in range(256, 512)), _table(_rsqrt_estimate(257 + 2 * f) for f in range(128)),
       _table(_rsqrt_estimate(514 + 4 * f) for f in range(128)))


def est_table_on():
    """A64_NO_EST_TABLE (lift time): unset, empty or "0" the table, "1" suyu's body alone; anything else stops the lift
    with a message, so a typo cannot leave the table on unnoticed"""
    v = os.environ.get("A64_NO_EST_TABLE", "").strip()
    if v in ("", "0"):
        return True
    if v == "1":
        return False
    raise SystemExit("A64_NO_EST_TABLE=%s: 1 (suyu's body alone) or 0 (the table)" % os.environ.get("A64_NO_EST_TABLE"))


def patch_c(c):
    """the generated runtime C with nx2/fma_soft.h and its early exits in the two FMA exact bodies, and (est_table_on) the
    estimates' table in front of suyu's body"""
    subst = [(_INCLUDE, _INCLUDE + fma_soft_text())]
    table = est_table_on()
    for w, probe in ((32, 0), (64, 1)):
        subst.append((_FMA_HEAD % w, _FMA_HEAD % w + _FMA_EARLY % (w, probe)))
    if table:
        subst.append((_EST_SIG, _EST_EXACT))
    for old, new in subst:
        n = c.count(old)
        if n != 1:
            raise SystemExit("suyu_rt_fixes: %r found %d times in a64_suyu.c (expected once): update nx2/suyu_rt_fixes.py"
                             % (old[:70], n))
        c = c.replace(old, new)
    if table:
        end = c.find("\n}\n", c.find("recomp_fp_estimate_exact(")) + 3   # (after the exact body: it is called by name)
        c = c[:end] + ESTIMATE_C + c[end:]
    return c


_installed = False


def install():
    global _installed
    if _installed:
        return
    _installed = True
    base_runtime_h = a64_rtgen.runtime_h
    a64_rtgen.runtime_h = lambda: patch(base_runtime_h())
    base_runtime_c = a64_rtgen.runtime_c
    a64_rtgen.runtime_c = lambda: patch_c(base_runtime_c())
