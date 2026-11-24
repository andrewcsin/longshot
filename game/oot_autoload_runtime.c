/* Skip title screen's live save selection and recovery (oot_autoload.c). */
#include "game_host.h"
#include "flags.h"
#include "oot_autoload.h"
#include <windows.h>

/* Once NormalTitle has opened, select a usable caption record through the game's blackboard. The stored slot ids need
   not match the six cards' list indices. game_call preserves the calling thread's context and pending scheduler kicks. */
int hos_oot_autoload_pick(unsigned slot) {
    Ctx *c = hos_ctx();
    if (!c) return -1;
    int opened = 0;
    if (!game_flag_bool(game_flags_mgr(), 0x3e302b4cu, &opened) || !opened) return 0;   /* UI_Debug_IsOpenedTitle */

    const uint64_t record = 0x833cd490ULL, find_struct = 0x809d3eb0ULL, set_int = 0x809d39e0ULL;
    if (!game_has(record) || !game_has(find_struct) || !game_has(set_int)) {
        hos_log("skip title: the save list's functions are unavailable");
        return -1;
    }
    const uint64_t captions = recomp_load64(c, 0x84e98e38ULL), blackboard = recomp_load64(c, 0x84ea42a8ULL);
    if (!captions || !blackboard) return 0;

    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;
    int ready = 0;
    for (unsigned i = 0; i < 6; i++) {
        uint64_t result = 0;
        recomp_store64_sp(c, sp + 0x40, 0);
        if (!game_call(c, record, sp, 3, (const uint64_t[]){captions, sp + 0x40, i}, &result)) return -1;
        if (!(result & 1)) break;
        ready = 1;
        const uint64_t item = recomp_load64(c, sp + 0x40);
        if (!item || recomp_load32(c, item + 4) != slot || !(recomp_load8(c, item + 640) & 2) ||
            recomp_load64(c, item + 240) == ~0ULL) continue;

        recomp_store64_sp(c, sp, 0);
        recomp_store32_sp(c, sp + 8, 0);
        recomp_store8_sp(c, sp + 12, 0);
        if (!game_call(c, find_struct, sp, 3, (const uint64_t[]){blackboard, sp, 0x46926d32u}, &result) || !(result & 1)) {
            hos_log("skip title: the game data has no CaptionData");
            return -1;
        }
        return game_call(c, set_int, sp, 4, (const uint64_t[]){blackboard, slot, sp, 0xd13d898bu}, NULL) ? 1 : -1;
    }
    if (!ready) return 0;
    hos_log("skip title: the save list has no usable record of slot_%02u", slot);
    return -1;
}

static DWORD WINAPI oot_autoload_no_save_thread(LPVOID unused) {
    (void)unused;
    if (!env_on("HOS_HEADLESS")) {
        MessageBoxA(NULL,
                    "Skip title screen did not find a compatible saved game. The setting has been turned off.\n\n"
                    "The normal title screen will open instead.",
                    "Longshot: Skip title screen", MB_OK | MB_ICONWARNING | MB_TOPMOST);
        hos_log("skip title: no-save warning acknowledged; continuing to the normal title screen");
    }
    return 0;
}

void hos_oot_autoload_no_save(void) {
    HANDLE thread = CreateThread(NULL, 0, oot_autoload_no_save_thread, NULL, 0, NULL);
    if (thread) CloseHandle(thread);
    else oot_autoload_no_save_thread(NULL);
}

static DWORD WINAPI oot_autoload_restart_thread(LPVOID unused) {
    (void)unused;
    if (!env_on("HOS_HEADLESS"))
        MessageBoxA(NULL,
                    "Skip title screen could not load the selected saved game. The setting has been turned off.\n\n"
                    "Choose OK to restart Longshot and open the normal title screen.",
                    "Longshot: Skip title screen", MB_OK | MB_ICONWARNING | MB_TOPMOST);
    hos_log("skip title: warning acknowledged; restarting with the normal title screen");
    hos_restart_game();
    return 0;
}

void hos_oot_autoload_restart(void) {
    HANDLE thread = CreateThread(NULL, 0, oot_autoload_restart_thread, NULL, 0, NULL);
    if (thread) CloseHandle(thread);
    else oot_autoload_restart_thread(NULL);
}
