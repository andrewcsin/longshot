/* tests/test_fpx_asm.py's reference: the C wrappers host/asm/fpx.S stands in for (a64_fpx.h's leaf form, built without
   A64_FPX_ASM), called by name from tests/fpx_asm_test.c */
#include "a64.h"
uint64_t ref_mul32_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t z) { return a64_fpx_mul32_fma32(c, a, b, z); }
uint64_t ref_fma32_fma32(Ctx *c, uint64_t a, uint64_t b, uint64_t z) { return a64_fpx_fma32_fma32(c, a, b, z); }
uint64_t ref_add32_add32(Ctx *c, uint64_t a, uint64_t b) { return a64_fpx_add32_add32(c, a, b); }
uint64_t ref_sub32_sub32(Ctx *c, uint64_t a, uint64_t b) { return a64_fpx_sub32_sub32(c, a, b); }
uint64_t ref_div32_div32(Ctx *c, uint64_t a, uint64_t b) { return a64_fpx_div32_div32(c, a, b); }
uint64_t ref_sqrt32_sqrt32(Ctx *c, uint64_t a) { return a64_fpx_sqrt32_sqrt32(c, a); }
uint64_t ref_add64_add64(Ctx *c, uint64_t a, uint64_t b) { return a64_fpx_add64_add64(c, a, b); }
uint64_t ref_sub64_sub64(Ctx *c, uint64_t a, uint64_t b) { return a64_fpx_sub64_sub64(c, a, b); }
uint64_t ref_mul64_fma64(Ctx *c, uint64_t a, uint64_t b, uint64_t z) { return a64_fpx_mul64_fma64(c, a, b, z); }
uint64_t ref_fma64_fma64(Ctx *c, uint64_t a, uint64_t b, uint64_t z) { return a64_fpx_fma64_fma64(c, a, b, z); }
