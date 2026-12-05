/* Renames the vendored musl routines so they do not clash with the CRT.
   -include this ahead of every file in vendor/musl. atan2f calls atanf;
   tanf calls __tandf and __rem_pio2f, and that calls __rem_pio2_large. */
/* glibc constructs vector declaration names from the scalar name in math.h. */
#ifdef __linux__
#include <math.h>
float libm_mu_atanf(float);
#endif
#define acos libm_mu_acos
#define acosf libm_mu_acosf
#define asinf libm_mu_asinf
#define atan2f libm_mu_atan2f
#define atanf libm_mu_atanf
#define log10f libm_mu_log10f
#define tanf libm_mu_tanf
#define __tandf libm_mu_tandf
#define __rem_pio2f libm_mu_rem_pio2f
#define __rem_pio2_large libm_mu_rem_pio2_large
