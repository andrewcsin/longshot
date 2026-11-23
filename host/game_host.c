/* What host/game_host.h gives the game that the host had only inline, or had not at all: small functions over the host's
   own, for the game's Rust (game/crates/host-sys binds every function of game_host.h by its name; Rust cannot call a static
   inline or name a macro). Each says which host part it stands on. */
#include "game_host.h"
#include <stdlib.h>
#include <string.h>

/* The game folder, UTF-8, with its separator at the end ("" when it cannot be found): the executable's folder, or the
   folder above when the game is bin/longshot(.exe) beside image.bin (hos_paths.h's hos_game_path_*). Worked out once */
const char *hos_game_folder(void) {
    static char folder[MAX_PATH * 3];
    static volatile LONG state;   /* (0 not yet, 1 being worked out, 2 done) */
    if (InterlockedCompareExchange(&state, 0, 0) == 2) return folder;
    if (InterlockedCompareExchange(&state, 1, 0) != 0) {
        while (InterlockedCompareExchange(&state, 0, 0) != 2) Sleep(0);
        return folder;
    }
    char path[MAX_PATH * 3] = "";
#ifdef _WIN32
    wchar_t w[MAX_PATH];
    const DWORD n = hos_game_path_w(w, MAX_PATH);
    if (!n || n >= MAX_PATH || !WideCharToMultiByte(CP_UTF8, 0, w, -1, path, (int)sizeof path, NULL, NULL)) path[0] = 0;
#else
    const DWORD n = hos_game_path_a(path, MAX_PATH);
    if (!n || n >= MAX_PATH) path[0] = 0;
#endif
    size_t end = strlen(path);
    while (end && path[end - 1] != '/' && path[end - 1] != '\\') end--;
    memcpy(folder, path, end);
    folder[end] = 0;
    InterlockedExchange(&state, 2);
    return folder;
}
