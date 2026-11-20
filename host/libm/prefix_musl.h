/* Renames the vendored musl routines so they do not clash with the CRT.
   -include this ahead of every file in host/libm/musl. atanf stays internal:
   atan2f calls it, and the game's atanf export is not hooked. */
#define acos libm_mu_acos
#define acosf libm_mu_acosf
#define atan2f libm_mu_atan2f
#define atanf libm_mu_atanf
#define fmodf libm_mu_fmodf
#define log10f libm_mu_log10f
