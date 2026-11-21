/* FPX1's wrappers (host/asm/fpx.h) of single-precision FMLA family, FADD, FSUB and FSQRT and double-precision FADD and
   FSUB: the fast path of a64_fpx.h's a64_fpx_<op> (the six of nx2/fpx_helpers.py ASM_SHAPES), the C's tests as written
   in recomp_fpx_<op> (lift/suyu/arm64_to_c.h, nx2/suyu_rt_fixes.py), and the rest of the wrapper (its rescues, the
   exact body) by a tail jump to the C. The gate: IXC already set, no FPCR control bit but FZ (RECOMP_FPX_OPEN). Kept
   (each kernel's tests below): a result above the smallest normal and finite (RECOMP_FPX_BIG32), or a finite product
   of a zero; under FZ no subnormal operand. No exception flag is read from MXCSR: under the gate only IXC could be new,
   and it is already set.
   Why assembly: the C's tests take more instructions than these. FMUL / FNMUL S, FDIV S and double FMUL / FNMUL and
   FMLA are left to the C leaves: in a micro-benchmark of the wrappers their assembly was no faster than the C leaf
   (double FMUL slower). A leaf with no frame: the arguments stay in the caller's convention's registers for the tail
   jump (no LSASM_ARGS), and only rax, r10, r11 and xmm0-xmm2 are written. The AVX2 body is the FMA one (one fused
   rounding, as the C at x86-64-v3); the SSE2 body computes FMA in binary64 (the product exact, one rounding),
   declining a binary32 midpoint, as the C below x86-64-v3. */
#include "fpx.h"

#if LSASM_WIN64
#define CTX rcx
#define A rdx
#define A32 edx
#define B r8
#define B32 r8d
#define Z r9
#define Z32 r9d
#else
#define CTX rdi
#define A rsi
#define A32 esi
#define B rdx
#define B32 edx
#define Z rcx
#define Z32 ecx
#endif

/* the gate (r10: fpcr after it), else the rest */
.macro FPX_GATE rest
    test byte ptr [CTX + FPX_CTX_FPSR], 16
    jz \rest
    mov r10, qword ptr [CTX + FPX_CTX_FPCR]
    movabs r11, FPX_GATE_FPCR
    test r10, r11
    jnz \rest
.endm
/* r11d: x a nonzero subnormal ((x << 1) - 1 below 0x00ffffff, RECOMP_FPX_SUBN32): carry set */
.macro FPX_SUBN x
    lea r11d, [\x + \x - 1]
    cmp r11d, 0xffffff
.endm
/* eax holds t, the return value (computed there: no move after the result, ~1 cycle of a dependent chain): returned
   when kept (big; or a finite product of a zero), else the rest */
.macro FPX_KEEP rest
    lea r11d, [rax + rax - 0x1000002]   /* (2|t| - 2*0x800001 below 2*0x7effffff: RECOMP_FPX_BIG32) */
    cmp r11d, 0xfdfffffe
    jae 3f
    ret
3:  test A32, 0x7fffffff
    jz 4f
    test B32, 0x7fffffff
    jnz \rest
4:  lea r11d, [rax + rax]               /* (finite: 2|t| below 2*0x7f800000) */
    cmp r11d, 0xff000000
    jae \rest
    ret
.endm
/* eax = a op b (addss, subss), one rounding at either level */
.macro FPX_OP2 op
#if defined(__AVX2__) && defined(__FMA__)
    vmovd xmm0, A32
    vmovd xmm1, B32
    v\op xmm0, xmm0, xmm1
    vmovd eax, xmm0
#else
    movd xmm0, A32
    movd xmm1, B32
    \op xmm0, xmm1
    movd eax, xmm0
#endif
.endm
/* a sum or difference (recomp_fpx_add32 / _sub32): finite (RECOMP_FPX_FIN32), and under FZ no subnormal operand and
   the result big or zero (RECOMP_FPX_FZSUM32: below the smallest normal a sum is exact, but FZ would flush it) */
.macro FPX_SUM op, rest
    FPX_GATE 9f
    FPX_OP2 \op
    lea r11d, [rax + rax]
    cmp r11d, 0xff000000
    jae 9f
    bt r10d, 24                         /* FZ */
    jc 5f
    ret
5:  FPX_SUBN A
    jb 9f
    FPX_SUBN B
    jb 9f
    lea r11d, [rax + rax - 0x1000002]
    cmp r11d, 0xfdfffffe
    jb 6f
    test eax, 0x7fffffff
    jnz 9f
6:  ret
9:  jmp \rest
.endm

LSASM_FUNC a64_fpx_fma32_fma32
    LSASM_END_PROLOGUE
    FPX_GATE 9f
#if defined(__AVX2__) && defined(__FMA__)
    vmovd xmm0, A32
    vmovd xmm1, B32
    vmovd xmm2, Z32
    vfmadd231ss xmm2, xmm0, xmm1        /* a * b + z, rounded once */
    vmovd eax, xmm2
#else
    movd xmm0, A32
    cvtss2sd xmm0, xmm0
    movd xmm1, B32
    cvtss2sd xmm1, xmm1
    mulsd xmm0, xmm1                    /* (exact) */
    movd xmm1, Z32
    cvtss2sd xmm1, xmm1
    addsd xmm0, xmm1
    movq r11, xmm0
    and r11d, 0x1fffffff                /* a binary32 midpoint (RECOMP_FPX_MIDPOINT): rounding again could differ */
    cmp r11d, 0x10000000
    je 9f
    cvtsd2ss xmm0, xmm0
    movd eax, xmm0
#endif
    bt r10d, 24                         /* FZ */
    jc 5f
1:  FPX_KEEP 9f
5:  FPX_SUBN A
    jb 9f
    FPX_SUBN B
    jb 9f
    FPX_SUBN Z
    jae 1b
9:  jmp a64_fpx_rest_fma32_fma32
LSASM_ENDFUNC a64_fpx_fma32_fma32

LSASM_FUNC a64_fpx_add32_add32
    LSASM_END_PROLOGUE
    FPX_SUM addss, a64_fpx_rest_add32_add32
LSASM_ENDFUNC a64_fpx_add32_add32

LSASM_FUNC a64_fpx_sub32_sub32
    LSASM_END_PROLOGUE
    FPX_SUM subss, a64_fpx_rest_sub32_sub32
LSASM_ENDFUNC a64_fpx_sub32_sub32

/* a square root (recomp_fpx_sqrt32): a zero is itself; else a positive finite operand (and under FZ not subnormal),
   whose root is normal and raises only IXC */
LSASM_FUNC a64_fpx_sqrt32_sqrt32
    LSASM_END_PROLOGUE
    FPX_GATE 9f
    test A32, 0x7fffffff
    jz 2f
    lea r11d, [A - 1]                   /* ((uint32_t)a - 1 below 0x7f7fffff: positive, finite, nonzero) */
    cmp r11d, 0x7f7fffff
    jae 9f
    bt r10d, 24                         /* FZ */
    jnc 1f
    FPX_SUBN A
    jb 9f
1:
#if defined(__AVX2__) && defined(__FMA__)
    vmovd xmm0, A32
    vsqrtss xmm0, xmm0, xmm0
    vmovd eax, xmm0
#else
    movd xmm0, A32
    sqrtss xmm0, xmm0
    movd eax, xmm0
#endif
    ret
2:  mov rax, A
    ret
9:  jmp a64_fpx_rest_sqrt32_sqrt32
LSASM_ENDFUNC a64_fpx_sqrt32_sqrt32

/* ---- binary64 (recomp_fpx_add64 / _sub64): the binary32 tests on the doubled bits, with 64-bit
   bounds (r10 holds fpcr only until the FZ test, then the bounds) ---- */
/* x a nonzero subnormal (RECOMP_FPX_SUBN64): carry set */
.macro FPX_SUBN64 x
    lea r11, [\x + \x - 1]
    movabs r10, 0x001fffffffffffff
    cmp r11, r10
.endm
/* rax finite (RECOMP_FPX_FIN64), else \rest */
.macro FPX_FIN64 rest
    lea r11, [rax + rax]
    movabs r10, 0xffe0000000000000
    cmp r11, r10
    jae \rest
.endm
/* rax above the smallest normal and finite (RECOMP_FPX_BIG64): carry set */
.macro FPX_BIG64
    lea r11, [rax + rax]
    movabs r10, 0x0020000000000002
    sub r11, r10
    movabs r10, 0xffbffffffffffffe
    cmp r11, r10
.endm
/* rax = a op b in binary64 */
.macro FPX_OP2D op
#if defined(__AVX2__) && defined(__FMA__)
    vmovq xmm0, A
    vmovq xmm1, B
    v\op xmm0, xmm0, xmm1
    vmovq rax, xmm0
#else
    movq xmm0, A
    movq xmm1, B
    \op xmm0, xmm1
    movq rax, xmm0
#endif
.endm
/* a sum or difference: finite; under FZ no subnormal operand and the result big or zero (RECOMP_FPX_FZSUM64) */
.macro FPX_SUM64 op, rest
    FPX_GATE 9f
    bt r10d, 24                         /* FZ */
    jc 5f
    FPX_OP2D \op
    FPX_FIN64 9f
    ret
5:  FPX_SUBN64 A
    jb 9f
    FPX_SUBN64 B
    jb 9f
    FPX_OP2D \op
    FPX_FIN64 9f
    FPX_BIG64
    jb 6f
    lea r11, [rax + rax]
    test r11, r11
    jnz 9f
6:  ret
9:  jmp \rest
.endm

LSASM_FUNC a64_fpx_add64_add64
    LSASM_END_PROLOGUE
    FPX_SUM64 addsd, a64_fpx_rest_add64_add64
LSASM_ENDFUNC a64_fpx_add64_add64

LSASM_FUNC a64_fpx_sub64_sub64
    LSASM_END_PROLOGUE
    FPX_SUM64 subsd, a64_fpx_rest_sub64_sub64
LSASM_ENDFUNC a64_fpx_sub64_sub64
