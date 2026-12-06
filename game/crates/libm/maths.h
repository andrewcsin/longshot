/* The array indices are the Rust hook's export numbers. game/game.h gives the host the wired ones (GAME_LIBM_*). */
#ifndef LONGSHOT_LIBM_H
#define LONGSHOT_LIBM_H
#include <stdint.h>

enum LibmExport {
    LM_POWF, LM_EXPF, LM_EXP2F, LM_SINF, LM_COSF, LM_SINCOSF, LM_ACOS, LM_ACOSF,
    LM_ATAN2F, LM_LOGF, LM_LOG2F, LM_LOG10F, LM_ATANF, LM_TANF, LM_ASINF, LM_COUNT
};
enum LibmResult {
    LM_ANSWER, LM_CPU, LM_FPCR, LM_TRIVIAL, LM_NAN_INPUT, LM_SUBNORMAL_INPUT,
    LM_NAN_OUTPUT, LM_TINY_OUTPUT
};
/* Scalar bits in a and b. Only the low 32 bits of a float argument are significant.
   sincosf returns sine and cosine in separate words. No guest memory is accessed. */
int ls_libm_eval(unsigned id, uint64_t fpcr, uint64_t a, uint64_t b, uint64_t out[2]);
#endif
