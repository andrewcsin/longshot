/* (longshot, Windows) The broker's file service (host/broker_files_windows.c; its rules: host/broker_files.h) */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "broker_files.h"

/* the roots, set before the broker serves (never changed while it does): path in the plan's form, access an SBXW_* of
   host/sandbox_win_plan.h. 1 when added (its real path found: it, or a file root's folder, is there) */
void bfw_roots_clear(void);
int bfw_root(const char *path, int access);
int bfw_root_count(void);
/* one BROKER_FILE request (payload, n) of the client whose process is client (a HANDLE with PROCESS_DUP_HANDLE): its
   result (BROKER_OK, BROKER_E_POLICY, BROKER_E_BUSY, BROKER_E_FAILED; BROKER_E_FRAME for a request that breaks the form,
   whose channel is then dropped), the reply's data in out (cap at least 48) *out_n bytes: the Win32 error first */
int bfw_serve(void *client, BfileRate *rate, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *out_n);
