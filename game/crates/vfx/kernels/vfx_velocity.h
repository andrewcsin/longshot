#ifndef VFX_VELOCITY_H
#define VFX_VELOCITY_H
#include <stdint.h>
/* The VFX_<name> guest addresses are defines that build.rs makes from src/layout.rs. */
#ifdef __cplusplus
extern "C" {
#endif

typedef const void *(*VelocityRead)(uint64_t address, uint64_t bytes);
typedef int (*VelocityWritable)(uint64_t address, uint64_t bytes);

typedef struct {
  uint64_t module, particle_context, emission, stack_top;
  unsigned flush_to_zero, stock_basis;
  VelocityRead read;
  VelocityWritable writable;
} VelocityCall;

typedef struct {
  uint64_t random_at, velocity_at, bounds_at;
  uint32_t random_state[4], velocity[3];
  int32_t lowest, highest;
  uint32_t continue_emission;
} VelocityResult;

/* Under FZ an executed product, fused step or quotient with exact magnitude in
   [2^-126 - 2^-150, 2^-126) requires VELOCITY_VALUE before any publication. */
enum VelocityReason {
  VELOCITY_DONE,
  VELOCITY_ISA,
  VELOCITY_RANGE,
  VELOCITY_ALIAS,
  VELOCITY_CONSTANT,
  VELOCITY_GENERATOR,
  VELOCITY_VALUE,
  VELOCITY_STORE
};

#define VELOCITY_GENERATOR_TABLE VFX_VELOCITY_GENERATOR_TABLE
#define VELOCITY_UNIT_METHOD VFX_VELOCITY_UNIT_METHOD
#define VELOCITY_SIGNED_METHOD VFX_VELOCITY_SIGNED_METHOD
#define VELOCITY_ORIGIN_CELL VFX_ORIGIN_CELL
#define VELOCITY_SINE_CELL VFX_SINE_CELL
#define VELOCITY_COSINE_CELL VFX_COSINE_CELL

enum VelocityLayout {
  VELOCITY_DIRECTION = 0x30, VELOCITY_ALL_SPEED = 0x38,
  VELOCITY_RADIAL_SPEED = 0x40, VELOCITY_DIFFUSION = 0x48,
  VELOCITY_DIRECTED_SPEED = 0x50, VELOCITY_CONE_ANGLE = 0x58,
  VELOCITY_SPACE = 0x60, VELOCITY_RANDOM_PERCENT = 0x68,
  VELOCITY_BINDING = 0x70, VELOCITY_BINDING_OFFSET = 8,
  VELOCITY_BINDING_TYPE = 0x14,
  VELOCITY_INDEX = 0, VELOCITY_STREAM = 8, VELOCITY_RECORD = 0x28,
  VELOCITY_POSITION = 0, VELOCITY_SHAPE = 0x0c, VELOCITY_SAMPLES = 0x18,
  VELOCITY_SET = 8, VELOCITY_EMITTER = 0x10, VELOCITY_EMISSION_GENERATOR = 0x18,
  VELOCITY_SET_BASIS = 0x70, VELOCITY_ALL_SCALE = 0x3a0,
  VELOCITY_DIRECTED_SCALE = 0x3a4,
  VELOCITY_SCALES = 0x530, VELOCITY_BASE_ANGLES = 0x538,
  VELOCITY_ANGULAR_RATES = 0x540, VELOCITY_RATE_FACTORS = 0x548,
  VELOCITY_ORIGIN = 0x30, VELOCITY_STATE = 8,
  VELOCITY_UNIT_SLOT = 0x20, VELOCITY_SIGNED_SLOT = 0x28,
  VELOCITY_STREAM_BASE = 0, VELOCITY_STRIDE = 0x10,
  VELOCITY_LOWEST = 0x20, VELOCITY_HIGHEST = 0x24
};

/* Answer with a complete publication plan. A zero optional destination omits
   its store. On decline leave the result untouched and set the reason. Guest
   views are read-only. */
int vfx_velocity(const VelocityCall *call, VelocityResult *result, int *reason);

#ifdef __cplusplus
}
#endif
#endif
