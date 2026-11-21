/* FPX1's wrappers' fast path in assembly (host/asm/fpx.S; tests/test_fpx_asm.py): single-precision FMLA family, FADD,
   FSUB, FSQRT; double-precision FADD, FSUB (FMUL / FNMUL S, FDIV S, FMUL / FNMUL D and FMLA D stay C leaves).
   Lifted code declares them itself (a64_fpx.h, nx2/fpx_helpers.py: with A64_FPX_ASM, which
   nx2/build.py defines where it links this file); these are the declarations for C and C++ and, in a .S, the context's
   layout the kernels read, which a64_fpx.h checks against GuestContext (_Static_assert) */
#ifndef LSASM_FPX_H
#define LSASM_FPX_H
#include "../../gpu/asm/lsasm.h"

#define FPX_CTX_FPCR 800                /* offsetof(GuestContext, fpcr) */
#define FPX_CTX_FPSR 808                /* offsetof(GuestContext, fpsr) */
#define FPX_GATE_FPCR 0x106C8FF07       /* RECOMP_FPX_FPCR_MASK: every FPCR control bit but FZ, and the host's kill switch */

#ifndef __ASSEMBLER__
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* The wrappers' calls: the result's bits; when the fast path cannot prove the Arm result (the gate closed, or the
   result's or the operands' class), a tail jump to a64_fpx_rest_<op> (a64_fpx.h's C, defined once in a64_suyu.c), which
   may write c->fpsr */
struct GuestContext;
LSASM_ABI uint64_t a64_fpx_fma32_fma32(struct GuestContext* c, uint64_t a, uint64_t b, uint64_t z);   /* FMLA family S */
LSASM_ABI uint64_t a64_fpx_add32_add32(struct GuestContext* c, uint64_t a, uint64_t b);   /* FADD S */
LSASM_ABI uint64_t a64_fpx_sub32_sub32(struct GuestContext* c, uint64_t a, uint64_t b);   /* FSUB S */
LSASM_ABI uint64_t a64_fpx_sqrt32_sqrt32(struct GuestContext* c, uint64_t a);   /* FSQRT S */
LSASM_ABI uint64_t a64_fpx_add64_add64(struct GuestContext* c, uint64_t a, uint64_t b);   /* FADD D */
LSASM_ABI uint64_t a64_fpx_sub64_sub64(struct GuestContext* c, uint64_t a, uint64_t b);   /* FSUB D */
#ifdef __cplusplus
}
#endif
#endif

#endif
