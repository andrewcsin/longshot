/* (longshot, Windows) The confined game's side of what the builder serves it (broker.h, docs/dev/reference/sandbox.md#windows).
   There is no broker process: the builder (build_core::sandbox_windows) made three message-mode pipe pairs before it
   started the game, kept their server ends and passed the game theirs in its handle list alone (no name another process
   could open), listed in LONGSHOT_BUILDER_PIPES ("<main>,<pads>,<files>"). The messages are host/broker_frame.h's, one to a
   message:
   - the main connection: the greeting alone (BROKER_HELLO), which says what the builder serves (BROKER_PADS, BROKER_FILE);
   - the pads connection: one session of up to eight SDL gamepads, a bounded snapshot each poll and the sensor and motor
     commands (pad_broker.h; build_core::pads, SDL3 in the builder); no paths, device handles, raw reports, keyboard or
     mouse access;
   - the files connection: BROKER_FILE, a file of the sandbox's roots opened, listed, made, removed or renamed by the
     builder as the player, a handle duplicated into this process (host/hos_file_windows.c asks; build_core::files_windows).
   A pads or files connection that dropped is made again by the builder's `reconnect` (game/game.h game_builder_reconnect),
   at most once a second.

   Links, a performance summary, a download and mods' network are the builder's ops over the game's channel (game/game.h
   game_builder_*). */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broker.h"
#include "../game/game.h"    /* (game_builder_*: the builder's ops, over the game's channel) */
#include "sandbox.h"
#include "sandbox_win_plan.h"

void hos_log(const char *fmt, ...);


static wchar_t *wide_of(const char *s) {
    if (!s) return NULL;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc((size_t)n * sizeof *w) : NULL;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n) != n) free(w), w = NULL;
    return w;
}
static char *utf8_of(const wchar_t *w) {
    if (!w) return NULL;
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? (char *)malloc((size_t)n) : NULL;
    if (s && WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) != n) free(s), s = NULL;
    return s;
}

/* path made whole (GetFullPathNameW) as UTF-8: malloc'd, NULL when it cannot be or is longer than BROKER_URL_MAX */
static char *whole_path(const char *path) {
    wchar_t *w = wide_of(path), whole[MAX_PATH * 4];
    const DWORD k = w ? GetFullPathNameW(w, MAX_PATH * 4, whole, NULL) : 0;
    free(w);
    char *full = k && k < MAX_PATH * 4 ? utf8_of(whole) : NULL;
    if (full && strlen(full) > 4096) free(full), full = NULL;
    return full;
}

// doc: docs/dev/reference/sandbox.md#windows
int hos_broker_launch(const char *game_dir) {
    (void)game_dir;   /* (the builder serves the game: this only connects to it) */
    return game_builder_connect();
}
char **hos_broker_exec_env(char **envp) { return envp; }
/* (the builder posts it: the `perf_send` op of the game's channel, game/game.h game_builder_perf_send; the path made
   whole here, as the builder checks it against the game folder's perf_pending\) */
int hos_broker_perf_send(const char *path) {
    char *full = path ? whole_path(path) : NULL;
    if (!full) return 0;
    const int r = game_builder_perf_send(full);
    free(full);
    return r;
}
/* (the builder saves it: the `save_download` op of the game's channel, game/game.h game_builder_save_download, which
   hands it a temporary file's handle the builder duplicates out of this process) */
int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where) {
    return game_builder_save_download(name, data, size, show, dir, cap, where);
}
/* (the builder's engine: the `net_channel` op of the game's channel, game/game.h game_builder_net_channel, its pipe's end
   duplicated into this process; build_driver::net) */
int hos_broker_net_channel(void) { return game_builder_net_channel(); }
/* (the builder opens it: the `open` op of the game's channel, game/game.h game_builder_open) */
int hos_broker_open(const char *what) { return game_builder_open(what); }

/* (the pads' client, both systems: host/pad_remote.c) */
#else
typedef int broker_windows_unused;   /* (Linux: host/broker.c) */
#endif
