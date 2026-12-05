/* Renames the vendored Arm routines so they do not clash with the CRT at link.
   -include this ahead of every file in vendor/or. USE_GLIBC_ABI=0 drops the
   strong aliases, which stringify the original name. */
/* glibc constructs vector declaration names from the scalar name in math.h. */
#ifdef __linux__
#include <math.h>
#endif
#define sinf libm_or_sinf
#define cosf libm_or_cosf
#define sincosf libm_or_sincosf
#define powf libm_or_powf
#define expf libm_or_expf
#define exp2f libm_or_exp2f
#define logf libm_or_logf
#define log2f libm_or_log2f
#define __sincosf_table libm_or_sincosf_table
#define __inv_pio4 libm_or_inv_pio4
#define __exp2f_data libm_or_exp2f_data
#define __logf_data libm_or_logf_data
#define __log2f_data libm_or_log2f_data
#define __powf_log2_data libm_or_powf_log2_data
#define __math_invalidf libm_or_math_invalidf
#define __math_oflowf libm_or_math_oflowf
#define __math_uflowf libm_or_math_uflowf
#define __math_may_uflowf libm_or_math_may_uflowf
#define __math_divzerof libm_or_math_divzerof
#define __math_check_oflowf libm_or_math_check_oflowf
#define __math_check_uflowf libm_or_math_check_uflowf
