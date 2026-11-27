/* (longshot, Windows) A process watched as its debugger while it loads (host/sandbox_diag_windows.c): the confined game's
   probe, when Windows could not load the game (host/sandbox_win_diag.h). */
#pragma once
#include <windows.h>
#include "sandbox_win_diag.h"

/* The process (pid) this thread created with DEBUG_ONLY_THIS_PROCESS watched until it ends, or for timeout_ms, when it
   is stopped: its modules, the DLL initialisations entered and what they returned, its exceptions and its debug strings
   (the loader's snaps, turned on before the loader runs) into d */
void hos_sbx_diag_watch(HANDLE process, DWORD pid, DWORD timeout_ms, SbxwDiag *d);
