/* The lift resolves each SDK export by name and supplies its guest entry for check mode. */
#include "hos.h"
#include "game.h"
#include "crates/libm/maths.h"

ENTRY_HOOK_SYM_AT(powf) { return game_libm_call(c, entry, LM_POWF); }
ENTRY_HOOK_SYM_AT(expf) { return game_libm_call(c, entry, LM_EXPF); }
ENTRY_HOOK_SYM_AT(exp2f) { return game_libm_call(c, entry, LM_EXP2F); }
ENTRY_HOOK_SYM_AT(sinf) { return game_libm_call(c, entry, LM_SINF); }
ENTRY_HOOK_SYM_AT(cosf) { return game_libm_call(c, entry, LM_COSF); }
ENTRY_HOOK_SYM_AT(sincosf) { return game_libm_call(c, entry, LM_SINCOSF); }
ENTRY_HOOK_SYM_AT(acos) { return game_libm_call(c, entry, LM_ACOS); }
ENTRY_HOOK_SYM_AT(acosf) { return game_libm_call(c, entry, LM_ACOSF); }
ENTRY_HOOK_SYM_AT(atan2f) { return game_libm_call(c, entry, LM_ATAN2F); }
ENTRY_HOOK_SYM_AT(logf) { return game_libm_call(c, entry, LM_LOGF); }
ENTRY_HOOK_SYM_AT(log2f) { return game_libm_call(c, entry, LM_LOG2F); }
ENTRY_HOOK_SYM_AT(log10f) { return game_libm_call(c, entry, LM_LOG10F); }
ENTRY_HOOK_SYM_AT(atanf) { return game_libm_call(c, entry, LM_ATANF); }
ENTRY_HOOK_SYM_AT(tanf) { return game_libm_call(c, entry, LM_TANF); }
ENTRY_HOOK_SYM_AT(asinf) { return game_libm_call(c, entry, LM_ASINF); }
