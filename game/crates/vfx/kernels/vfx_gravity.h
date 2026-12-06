#ifndef VFX_GRAVITY_H
#define VFX_GRAVITY_H
#include <stdint.h>
/* The VFX_<name> guest addresses are defines that build.rs makes from src/layout.rs. */
#ifdef __cplusplus
extern "C" {
#endif

/* All addresses are unsigned guest byte addresses. resolve returns a read-only
   host view. writable validates a destination without granting write access. */
typedef const void *(*GravityRead)(uint64_t address, uint64_t length);
typedef int (*GravityWritable)(uint64_t address, uint64_t length);

typedef struct {
    uint64_t module, context, stack_top;
    uint32_t time_bits;
    unsigned flush_to_zero;
    GravityRead resolve;
    GravityWritable writable;
} GravityCall;

typedef struct {
    uint32_t air_multiplier;
    uint32_t step[3];
} GravityResult;

/* Under FZ a product, fused step or power narrowing with exact magnitude in
   [2^-126 - 2^-150, 2^-126) requires an untouched GRAVITY_VALUE decline (GRAVITY_POWER also applies
   when the power helper cannot guarantee the narrowing). */
enum GravityReason {
    GRAVITY_DONE, GRAVITY_ISA, GRAVITY_RANGE, GRAVITY_STORE,
    GRAVITY_ALIAS, GRAVITY_CONSTANT, GRAVITY_VALUE, GRAVITY_POWER,
    GRAVITY_REASON_COUNT
};

#define GRAVITY_DIRECTION     0x30u
#define GRAVITY_STRENGTH      0x38u
#define GRAVITY_RESISTANCE    0x40u
#define GRAVITY_SPACE         0x48u
#define GRAVITY_OUTPUT        0x98u
#define GRAVITY_SET           0x08u
#define GRAVITY_EMITTER       0x10u
#define GRAVITY_BASIS         0x70u
#define GRAVITY_SCALES        0x530u
#define GRAVITY_ANGLE_BASE    0x538u
#define GRAVITY_ANGLE_RATE    0x540u
#define GRAVITY_ANGLE_FACTOR  0x548u
#define GRAVITY_ORIGIN        0x30u
#define GRAVITY_ORIGIN_CELL VFX_ORIGIN_CELL
#define GRAVITY_SINE_CELL VFX_SINE_CELL
#define GRAVITY_COSINE_CELL VFX_COSINE_CELL
#define GRAVITY_CYCLE_LOW VFX_CYCLE_LOW
#define GRAVITY_CYCLE_HIGH VFX_CYCLE_HIGH
#define GRAVITY_REVERSE_LOW VFX_REVERSE_LOW
#define GRAVITY_REVERSE_HIGH VFX_REVERSE_HIGH
#define GRAVITY_ROTATION_P VFX_ROTATION_P
#define GRAVITY_ROTATION_Q VFX_ROTATION_Q
#define GRAVITY_ROTATION_C VFX_ROTATION_C
#define GRAVITY_ROTATION_D VFX_ROTATION_D
#define GRAVITY_POWER_LOG VFX_POWER_LOG
#define GRAVITY_POWER_EXP VFX_POWER_EXP
#define GRAVITY_POWER_LIMIT VFX_POWER_LIMIT

/* Provided scalar support function. The ordinary positive finite power uses
   Arm optimized-routines v23.01. See SPEC.md for its domain and shortcuts. */
float gravity_library_power(float base, float exponent);

/* Return one and fill result on success. On decline set only reason. */
int vfx_gravity(const GravityCall *call, GravityResult *result, int *reason);

#ifdef __cplusplus
}
#endif
#endif
