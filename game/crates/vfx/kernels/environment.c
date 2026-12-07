#include <xmmintrin.h>
#include "vfx_gravity.h"

/* Gravity runs at the default control word, where its kit proved it, whatever control
   word the caller's thread has (a game thread's FTZ and DAZ follow FPCR.FZ). The kit's
   power helper can set host sticky flags. Put the caller's whole register back, also
   when gravity declines after evaluating the power. */
int gravity_with_environment(const GravityCall *call, GravityResult *result, int *reason) {
    unsigned saved = _mm_getcsr();
    _mm_setcsr((saved & 0x3fu) | 0x1f80u);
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

/* Guest arithmetic assumes masked exceptions, nearest-even and gradual host underflow. */
int vfx_host_fp_plain(void) {
    return (_mm_getcsr() & 0xffc0u) == 0x1f80u;
}

/* The control word of a game thread: the default, with FTZ and DAZ set while FPCR.FZ is
   (LONGSHOT_FP_NATIVE, a64_fpn_mxcsr in host/hos_thread.c), or the default whatever FZ
   is (the switch off). Gravity enters its kernel at the default word. Velocity sets its
   own word where FZ is set and, with FZ clear, runs under the caller's, which this
   accepts only at the default. Any other word (a rounding mode, an unmasked exception,
   FTZ or DAZ alone or against FZ) declines. */
int vfx_host_fp_game(int fz) {
    unsigned control = _mm_getcsr() & 0xffc0u;
    return control == 0x1f80u || (fz && control == 0x9fc0u);
}

/* Independent diagnostic scan of the entry ring. Candidate write grants and
   output counts do not participate in choosing the comparison range. */
#include <string.h>
int vfx_live_count(const unsigned char *rows, int capacity, int first, int last,
                   uint32_t clock, int flush) {
    unsigned saved = _mm_getcsr();
    _mm_setcsr((saved & ~0x8040u) | (flush ? 0x8040u : 0));
    int count = 0;
    float now;
    memcpy(&now, &clock, 4);
    for (int i = first;; i = i + 1 == capacity ? 0 : i + 1) {
        float birth;
        int32_t life;
        memcpy(&birth, rows + (uint64_t)i * 8, 4);
        memcpy(&life, rows + (uint64_t)i * 8 + 4, 4);
        volatile float age = now - birth;
        if (birth >= 0.0f && age >= 0.0f && age < (float)life) {
            count = last >= i ? last - i + 1 : (capacity - i) + last + 1;
            break;
        }
        if (i == last) break;
    }
    _mm_setcsr(saved);
    return count;
}
