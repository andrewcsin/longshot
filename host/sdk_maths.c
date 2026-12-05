/* The lift resolves each SDK export by name and supplies its guest entry for check mode. */
#include "hos.h"
#include "../game/game.h"
#include "../game/crates/libm/maths.h"

ENTRY_HOOK_SYM_AT(powf, game_libm_active) { return game_libm_call(c, entry, LM_POWF); }
ENTRY_HOOK_SYM_AT(expf, game_libm_active) { return game_libm_call(c, entry, LM_EXPF); }
ENTRY_HOOK_SYM_AT(exp2f, game_libm_active) { return game_libm_call(c, entry, LM_EXP2F); }
ENTRY_HOOK_SYM_AT(sinf, game_libm_active) { return game_libm_call(c, entry, LM_SINF); }
ENTRY_HOOK_SYM_AT(cosf, game_libm_active) { return game_libm_call(c, entry, LM_COSF); }
ENTRY_HOOK_SYM_AT(sincosf, game_libm_active) { return game_libm_call(c, entry, LM_SINCOSF); }
ENTRY_HOOK_SYM_AT(acos, game_libm_active) { return game_libm_call(c, entry, LM_ACOS); }
ENTRY_HOOK_SYM_AT(acosf, game_libm_active) { return game_libm_call(c, entry, LM_ACOSF); }
ENTRY_HOOK_SYM_AT(atan2f, game_libm_active) { return game_libm_call(c, entry, LM_ATAN2F); }
ENTRY_HOOK_SYM_AT(logf, game_libm_active) { return game_libm_call(c, entry, LM_LOGF); }
ENTRY_HOOK_SYM_AT(log2f, game_libm_active) { return game_libm_call(c, entry, LM_LOG2F); }
ENTRY_HOOK_SYM_AT(log10f, game_libm_active) { return game_libm_call(c, entry, LM_LOG10F); }
ENTRY_HOOK_SYM_AT(atanf, game_libm_active) { return game_libm_call(c, entry, LM_ATANF); }
ENTRY_HOOK_SYM_AT(tanf, game_libm_active) { return game_libm_call(c, entry, LM_TANF); }
ENTRY_HOOK_SYM_AT(asinf, game_libm_active) { return game_libm_call(c, entry, LM_ASINF); }
