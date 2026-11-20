/* (longshot) f_8127a980 on host code: the "initial velocity" particle module's per-particle emit callback (vfx3; vtable
   0x84882e08 slot 0x358, called by the emission loop f_812618c0 once a new particle), bit for bit the game's.
   host/vfx_velocity.c has what it does, the rule it keeps and when it declines. Wired by host/oot_vfx.c (HOS_NATIVE_VFX).
   Include after hos.h (or a64.h): it needs Ctx. */
#ifndef VFX_VELOCITY_H
#define VFX_VELOCITY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* why a call ran lifted (VV_OK when it was done here) */
enum { VV_OK = 0, VV_NO_FMA, VV_FPX, VV_RANGE, VV_OVERLAP, VV_CONST, VV_RNG, VV_CLASS, VV_ZERO_LEN, VV_NREASONS };
/* the way the call went (bits; for counts and tests) */
enum { VV_PATH_YAXIS = 1, VV_PATH_FALLBACK = 2, VV_PATH_WORLD = 4, VV_PATH_SPREAD = 8, VV_PATH_DEGENERATE = 16,
       VV_PATH_STREAM = 32, VV_PATH_STORED = 64 };

/* The whole routine: x0 = the module, x1 = the per-particle context, x2 = the emission argument block, SP, x19-x30,
   v8-v14 and FPCR / FPSR from c; guest memory through the host's ranges. Returns 1 when it was done: the game's memory
   effects applied (its stack frame but the saved x30, the generator's state, the velocity through the module's
   output binding, the attribute stream's dirty range), x0 = 1, v8-v14's upper halves 0, FPSR and NZCV as the game
   leaves them; x1-x18, v0-v7 and v16-v31 are left as they were (dead at the only call site). Returns 0 when declined:
   nothing written, *why says why; the lifted routine must then run. path (may be NULL): VV_PATH_* bits. */
int vfx_velocity_8127a980(Ctx *c, int *why, int *path);

/* (tests) the constants of the image are compared once and the answer kept; forget it */
void vfx_velocity_reset_consts(void);
/* (tests) the pieces: Arm FRSQRTE (single precision, a positive normal input), FRINTA (single precision, scalar; any
   finite input), one TinyMT32 step of nn::util::TinyMt::GenerateRandomU32 on the four state words */
uint32_t vfx_velocity_frsqrte32(uint32_t x);
uint32_t vfx_velocity_frinta32(uint32_t x);
uint32_t vfx_velocity_tinymt32(uint32_t st[4]);

#ifdef __cplusplus
}
#endif
#endif
