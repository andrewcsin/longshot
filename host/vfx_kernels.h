/* (longshot) Native versions of the game's particle effect routines (NintendoWare vfx3), bit for bit the game's: the
   kernels behind HOS_NATIVE_VFX (host/oot_vfx.c wires them; host/vfx_kernels.c has the rule they keep). */
#ifndef VFX_KERNELS_H
#define VFX_KERNELS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* A guest range as a host pointer, or NULL when [a, a + n) is not plain guest memory (hos_guest_range). */
typedef void *(*VfxRange)(uint64_t a, uint64_t n);

/* f_81281850: the gravity module's per-emitter update (vfx3's emitter module next to GravityDirection /
   AirResistance). In: x0 = the module, x1 = the update context, s0 = the frame's time factor; fz = FPCR.FZ.
   Writes [x0+0x98] (powf(air resistance, s0)) and [x0+0x9c..0xa8) (the gravity step, in world or emitter
   coordinates). Returns 1 when the call was done (memory written, *fpsr_or = FPSR bits to OR in, *nzcv = the
   routine's final NZCV), 0 when declined (nothing written; *why = the reason, for counts). */
enum { VFX_OK = 0, VFX_NO_FMA, VFX_RANGE, VFX_ALIAS, VFX_CONST, VFX_CLASS, VFX_POWF, VFX_FPX, VFX_NREASONS };
int vfx_gravity_81281850(uint64_t x0, uint64_t x1, uint32_t s0, int fz, VfxRange range, uint32_t *fpsr_or,
                         uint32_t *nzcv, int *why);

/* f_81260600's float block (0x812608a4..0x81260e6c: the emitter's draw constants), as values. The hook
   (vfx_hook.c) reads the inputs from guest memory, does the routine's integer part, the copies, the stack frame and
   the module calls; this computes the 0x1d0-byte block the routine leaves at x24 and the bytes it leaves in its stack
   frame at sp+0x00..0x90 (the spills, then the two getters' words at 0x80..0x90). All words are raw bits. Returns 1,
   or 0 when a value is outside the class (nothing to write then; the call is declined). */
typedef struct {
    uint32_t e4, dc, e0, d4, d8;          /* emitter +0xe4, +0xdc, +0xe0, +0xd4, +0xd8 (copied) */
    uint32_t base[3], rate[3], k[3];      /* [[+0x538]], [[+0x540]], +0x548..: the angles = base + k * rate (degrees) */
    uint32_t base2[3], rate2[3], k2[3];   /* [[+0x558]], [[+0x560]], +0x568..: a vector the same way */
    uint32_t scale[3];                    /* [[+0x530]] */
    uint32_t m70[16];                     /* emitter set +0x70..+0xb0 (rows) */
    uint32_t m270[16];                    /* emitter set +0x270..+0x2b0 (copied) */
    uint32_t q2b0[4], q300[4];            /* emitter set +0x2b0, +0x300 (copied) */
    uint32_t g320[8];                     /* emitter set +0x320..+0x340 (the two getters) */
    uint32_t ea0[4];                      /* [x1]+0xea0 (a getter) */
    uint32_t c1, t1[4], c2, t2[4];        /* the sine / cosine coefficients ([0x84ca2be8], [0x84ca2bf0]) */
} VfxDrawIn;
int vfx_draw_block_81260600(const VfxDrawIn *in, uint8_t buf[0x1d0], uint8_t frame[0x90], int *why);

/* f_8125f0e0's emitter matrix block, a region: 0x8125f840..0x8125fad8 and its identical twin 0x8125fc7c..0x8125ff14
   (167 instructions each, no calls, no flags). In: x20 = the emitter, x24 (the game's is x20 + 0xac0). Writes the
   emitter's [x20+0xb00..0xb40) (the 4 x 16 bytes at x24, copied) and [x20+0xa80..0xac0) (the rotation-scale rows and the
   vector base2 + k2 * rate2). Returns 1 when done, 0 when declined (nothing written; *why). The registers the region
   leaves (x8-x12, v0-v7, v16-v22) are dead after it (read: the routine's tail sets each before it reads it). */
int vfx_emitter_rows_8125f840(uint64_t x20, uint64_t x24, VfxRange range, int *why);

/* The routine's constants are compared with the image's once and the answer kept (read-only data); (tests) forget it. */
void vfx_kernels_reset_consts(void);
int vfx_kernels_consts_ok(VfxRange range);   /* the image's constants as expected (kept once looked at) */

/* (tests) the bits of FRECPE (single precision) of a value in the kernels' class, as the kernels compute it */
uint32_t vfx_frecpe32(uint32_t x);

#ifdef __cplusplus
}
#endif
#endif
