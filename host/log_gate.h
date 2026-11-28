/* (longshot) Whether the game writes its own longshot_log.txt over the stderr it was started with: the rule host/hos_main.c
   opens the log by, and host/hos_relaunch.c's restart passes that stderr on by (a game that wrote its own log is given
   none again: the new run opens its own). The includer has DWORD and FILE_TYPE_* (windows.h, or host/posix's).
   tests/test_log_open_failure.py and tests/test_restart_log.py compile it. */
#pragma once

#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* LONGSHOT_OWN_LOG=1: longshot-builder play says the game's stderr is nobody's to keep (its JSON relay's pipe, which the
   launcher reads only for the start-up's events; or a file of the launcher's from its shortcut). Read from the
   environment the game was started with, before longshot_env.txt (host/hos_main.c's start_own_log) */
static inline int hos_own_log_env(void) {
    const char *v = getenv("LONGSHOT_OWN_LOG");
    return v && !strcmp(v, "1");
}

/* err_kind: GetFileType of the stderr the game was started with (FILE_TYPE_UNKNOWN when it has none); prepare_only: a
   --prepare-shaders run, the builder's own subprocess, whose pipe the builder reads; own_log: hos_own_log_env() at the
   start. The game writes its own log when it has no stderr (an icon, /dev/null), when longshot-builder says its stderr is
   nobody's, and on Linux when its stderr is Steam's Gaming-mode log pipe (#1259, #1322: Steam's markers, and stdin not a
   terminal, as Steam starts what it starts). A stderr the player chose (a file, a terminal, `game | tee`) is left as it is */
static inline int hos_log_gate(DWORD err_kind, int prepare_only, int own_log) {
    if (err_kind == FILE_TYPE_UNKNOWN) return 1;
    if (prepare_only) return 0;
    if (own_log) return 1;
#ifndef _WIN32
    if (err_kind == FILE_TYPE_PIPE && (getenv("SteamGameId") || getenv("SteamAppId")) && !isatty(STDIN_FILENO)) return 1;
#endif
    return 0;
}
