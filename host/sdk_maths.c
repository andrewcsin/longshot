/* The lift resolves each SDK export by name and supplies its guest entry for check mode. */
#include "hos.h"
#include "../game/game.h"

ENTRY_HOOK_SYM_AT(powf, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_POWF); }
ENTRY_HOOK_SYM_AT(expf, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_EXPF); }
ENTRY_HOOK_SYM_AT(acos, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_ACOS); }
ENTRY_HOOK_SYM_AT(log2f, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_LOG2F); }
ENTRY_HOOK_SYM_AT(log10f, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_LOG10F); }
ENTRY_HOOK_SYM_AT(tanf, game_libm_active) { return game_libm_call(c, entry, GAME_LIBM_TANF); }
