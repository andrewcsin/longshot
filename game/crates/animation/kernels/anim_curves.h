/* anim_curves.h: host kernel for one bone's animation curves evaluated at a frame (NintendoWare g3d's curve layout):
   each curve's value at the frame, wrapped into the curve's span, and each curve's cache record brought up to date.
   What it computes: SPEC.md; the contract: INTERFACE.md. */
#ifndef ANIM_CURVES_H
#define ANIM_CURVES_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ANIM_MEM_DEFINED
#define ANIM_MEM_DEFINED
/* guest memory: a guest address and a byte count to a host pointer to all of those bytes, or NULL (not readable) */
typedef void *(*AnimMem)(uint64_t addr, uint64_t n);
#endif

/* The library's evaluator dispatch, given by the caller. The four *_table fields are guest addresses of 8-byte words
   (the "table words"), each holding the guest address of a table of 16-byte entries whose first 8 bytes are a function
   word. A search slot accepts a search word. A value slot accepts any of the nine cubic, linear and step words,
   using that word's key layout and formula (SPEC.md, "Dispatch"). */
typedef struct AnimCurveLib {
    uint64_t search_table, cubic_table, linear_table, step_table;
    uint64_t search_f32, search_s16, search_u8;   /* key searches: frames as floats, as s16 in 1/32, as u8 */
    uint64_t cubic_f32, cubic_u16, cubic_u8;      /* cubic segments: keys as floats, u16 codes, u8 codes */
    uint64_t linear_f32, linear_u16, linear_u8;   /* linear segments */
    uint64_t step_f32, step_u16, step_u8;         /* step (constant) segments */
} AnimCurveLib;

#define ANIM_MAX_CURVES 255
/* What the routine writes, for the caller to store in order: for i = 0 .. n-1, first the record (if changed[i]) to
   cache + 32 i, then the value val[i] (4 bytes) to result + off[i]. */
typedef struct AnimCurvesPlan {
    uint32_t n;                          /* curves */
    uint8_t rec[ANIM_MAX_CURVES][32];    /* all 32 bytes, retaining every byte the curve left untouched */
    uint8_t changed[ANIM_MAX_CURVES];    /* 1 where the record's bytes differ from before the call, else 0 */
    uint32_t off[ANIM_MAX_CURVES];       /* where each value goes: result + off */
    float val[ANIM_MAX_CURVES];          /* each curve's value */
} AnimCurvesPlan;

/* One bone's curves: anim (the bone's animation header), result (its values), cache (its curves' 32-byte cache
   records): guest addresses; frame: the frame to evaluate at. Reads guest memory only through mem; writes only *plan.
   1: done, *plan holds every write of the call (plan->n = 0: nothing to write); 0: declined (plan contents undefined). */
int anim_bone_curves(AnimMem mem, const AnimCurveLib *lib, uint64_t anim, uint64_t result, uint64_t cache, float frame,
                     AnimCurvesPlan *plan);

#ifdef __cplusplus
}
#endif
#endif
