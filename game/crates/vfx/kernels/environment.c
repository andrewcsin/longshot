#include <xmmintrin.h>
#include "vfx_gravity.h"

/* The kit's power helper can set host sticky flags. Preserve the caller's
   environment even when gravity declines after evaluating the power. */
int gravity_with_environment(const GravityCall *call, GravityResult *result, int *reason) {
    unsigned saved = _mm_getcsr();
    int answer = vfx_gravity(call, result, reason);
    _mm_setcsr(saved);
    return answer;
}

int vfx_fast_build(void) {
#if defined(__AVX2__) && defined(__FMA__) && defined(__BMI2__) && defined(__BMI__) && defined(__LZCNT__) && defined(__F16C__) && defined(__MOVBE__)
    return 1;
#else
    return 0;
#endif
}
