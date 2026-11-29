/* (longshot, Windows) The confined game's side of what the builder serves it (broker.h, docs/dev/reference/sandbox.md#windows).
   There is no broker process: the builder (build_core::sandbox_windows) made three message-mode pipe pairs before it
   started the game, kept their server ends and passed the game theirs in its handle list alone (no name another process
   could open), listed in LONGSHOT_BROKER_HANDLES ("<main>,<pads>,<files>"). The messages are host/broker_frame.h's, one to a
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
#include "broker_frame.h"
#include "pad_broker.h"
#include "sandbox.h"
#include "sandbox_win_plan.h"

void hos_log(const char *fmt, ...);

#define BUF_CAP (BROKER_HEADER + BROKER_PAYLOAD_MAX + 1)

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

/* One frame written whole to a message-mode pipe: 1 sent */
static int win_send(HANDLE h, uint16_t type, const void *payload, size_t n) {
    uint8_t buf[BROKER_HEADER + BROKER_PAYLOAD_MAX];
    const size_t len = broker_frame_put(buf, sizeof buf, type, payload, n);
    DWORD done = 0;
    return len && WriteFile(h, buf, (DWORD)len, &done, NULL) && done == len;
}
/* One message read (blocking): what broker_win_read_result says (BROKER_PARSE_OK, a parse error, or 1 the peer has gone) */
static int win_recv(HANDLE h, uint8_t *buf, size_t cap, int replies, BrokerFrame *f) {
    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf, (DWORD)cap, &got, NULL);
    return broker_win_read_result(ok != 0, ok ? 0ul : (unsigned long)GetLastError(), got, cap, buf, replies, f);
}

static HANDLE chan = INVALID_HANDLE_VALUE;
static SRWLOCK chan_lock = SRWLOCK_INIT;
static int adopted;
static uint32_t game_capabilities;

int hos_broker_running(void) { return InterlockedCompareExchangePointer((PVOID *)&chan, NULL, NULL) != INVALID_HANDLE_VALUE; }
int hos_broker_adopted(void) { return adopted; }

static void drop_in(HANDLE *cp) {
    HANDLE c = InterlockedExchangePointer((PVOID *)cp, INVALID_HANDLE_VALUE);
    if (c != INVALID_HANDLE_VALUE) CloseHandle(c);
}
/* One request and its reply on a connection (*cp, held by lk): the reply's result, its data after the result in out (*out_n
   bytes); -1 no builder or no answer (the connection is let go: a reply that did not come in time leaves it out of step) */
static int request_in(HANDLE *cp, SRWLOCK *lk, uint16_t type, const void *payload, size_t n, void *out, size_t out_cap,
                      size_t *out_n, int timeout_ms) {
    if (out_n) *out_n = 0;
    AcquireSRWLockExclusive(lk);
    int r = -1;
    HANDLE c = *cp;
    uint8_t *buf = c != INVALID_HANDLE_VALUE ? (uint8_t *)malloc(BUF_CAP) : NULL;
    if (!buf) {
        ReleaseSRWLockExclusive(lk);
        return -1;
    }
    if (win_send(c, type, payload, n)) {
        const ULONGLONG until = GetTickCount64() + (ULONGLONG)timeout_ms;
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(c, NULL, 0, NULL, &avail, NULL)) {
                drop_in(cp);
                break;
            }
            if (!avail) {
                if (GetTickCount64() >= until) {
                    drop_in(cp);
                    break;
                }
                Sleep(2);
                continue;
            }
            BrokerFrame f;
            if (win_recv(c, buf, BUF_CAP, 1, &f) != BROKER_PARSE_OK || f.type != (type | BROKER_REPLY) || f.length < 4) {
                drop_in(cp);
                break;
            }
            r = (int)broker_le32(f.payload);
            const size_t data = f.length - 4;
            if (out && out_n) {
                if (data > out_cap) {
                    drop_in(cp);
                    r = -1;
                    break;
                }
                memcpy(out, f.payload + 4, data);
                *out_n = data;
            }
            break;
        }
    } else {
        drop_in(cp);
    }
    ReleaseSRWLockExclusive(lk);
    free(buf);
    return r;
}

/* The game end of slot's connection (BROKER_WIN_MAIN...: host/broker.h): the first time, the one the builder listed in
   LONGSHOT_BROKER_HANDLES (sbxw_handle_text's form) at the start; after, a new one from the builder's `reconnect` (the
   connection dropped: the builder made a new pair and duplicated its end into this process). NULL when there is none */
static HANDLE slot_handle(int slot) {
    static volatile LONG taken[BROKER_WIN_SLOTS];
    if (slot < 0 || slot >= BROKER_WIN_SLOTS) return NULL;
    if (InterlockedExchange(&taken[slot], 1)) {
        const long long h = slot == BROKER_WIN_MAIN ? -1 : game_builder_reconnect(slot);
        return h > 0 ? (HANDLE)(uintptr_t)h : NULL;
    }
    char list[BROKER_WIN_SLOTS * 24];
    const DWORD ln = GetEnvironmentVariableA(BROKER_WIN_HANDLES_ENV, list, sizeof list);
    if (!ln || ln >= sizeof list) return NULL;
    char *at = list;
    for (int i = 0; i < slot && at; i++) at = strchr(at, ','), at = at ? at + 1 : NULL;
    if (!at) return NULL;
    char one[24];
    const size_t k = strcspn(at, ",");
    if (k >= sizeof one) return NULL;
    memcpy(one, at, k), one[k] = 0;
    uint64_t value = 0;
    return sbxw_handle_parse(one, &value) ? (HANDLE)(uintptr_t)value : NULL;
}
/* slot's connection made and greeted (BROKER_HELLO) on *cp under lk: 1 */
static int connect_pipe_slot(int slot, HANDLE *cp, SRWLOCK *lk, uint32_t *capabilities, int controller_channel) {
    const HANDLE h = slot_handle(slot);
    if (!h) return 0;
    SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);   /* (nothing this game starts has it) */
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(h, &mode, NULL, NULL)) return CloseHandle(h), 0;
    InterlockedExchangePointer((PVOID *)cp, h);
    uint8_t v[8], back[8];
    size_t n = 0;
    broker_put32(v, BROKER_VERSION);
    broker_put32(v + 4, BROKER_PADS);
    if (request_in(cp, lk, BROKER_HELLO, v, controller_channel ? 8 : 4, back, sizeof back, &n, 3000) != BROKER_OK || n < 4 ||
        broker_le32(back) != BROKER_VERSION) {
        drop_in(cp);
        return 0;
    }
    if (capabilities) *capabilities = n >= 8 ? broker_le32(back + 4) : 0;
    return 1;
}
int hos_broker_has_pads(void) { return adopted && (game_capabilities & (1u << BROKER_PADS)) != 0; }

/* The controller poller alone owns this connection. A lost connection gives neutral input and a reconnect at most once a
   second */
int hos_broker_pad_exchange(const BrokerPadRequest *payload, BrokerPadSnapshot *out) {
    static HANDLE pads = INVALID_HANDLE_VALUE;
    static SRWLOCK lock = SRWLOCK_INIT;
    static ULONGLONG retry;
    static int warned;
    size_t n = 0;
    if (GetTickCount64() < retry) return 0;
    if (pads == INVALID_HANDLE_VALUE) {
        if (!connect_pipe_slot(BROKER_WIN_PADS, &pads, &lock, NULL, 1)) {
            retry = GetTickCount64() + 1000;
            if (!warned) hos_log("hid: the builder's controller connection failed; retrying"), warned = 1;
            return 0;
        }
    }
    /* Opening Bluetooth devices can involve several 100 ms exchanges, and the builder's device scan can take that long: a
       newly opened device is not torn down before its first snapshot */
    int result = request_in(&pads, &lock, BROKER_PADS, payload, sizeof *payload, out, sizeof *out, &n, 5000);
    if (result != BROKER_OK || !broker_pad_snapshot_valid(out, n)) {
        drop_in(&pads);
        retry = GetTickCount64() + 1000;
        if (!warned) hos_log("hid: the builder's controller request failed (%d); retrying", result), warned = 1;
        return 0;
    }
    if (warned) hos_log("hid: the builder's controllers recovered"), warned = 0;
    retry = 0;
    return 1;
}

/* path made whole (GetFullPathNameW) as UTF-8: malloc'd, NULL when it cannot be or is longer than BROKER_URL_MAX */
static char *whole_path(const char *path) {
    wchar_t *w = wide_of(path), whole[MAX_PATH * 4];
    const DWORD k = w ? GetFullPathNameW(w, MAX_PATH * 4, whole, NULL) : 0;
    free(w);
    char *full = k && k < MAX_PATH * 4 ? utf8_of(whole) : NULL;
    if (full && strlen(full) > BROKER_URL_MAX) free(full), full = NULL;
    return full;
}

/* The files connection (host/hos_file_windows.c), made at its first use. A request and its reply are one TransactNamedPipe
   (no polling: the builder answers an open at once, and a game's start opens many files); a builder gone breaks the pipe,
   and the call fails. One that dropped is made again at most once a second */
static HANDLE files = INVALID_HANDLE_VALUE;
static SRWLOCK files_lock = SRWLOCK_INIT;
int hos_broker_file(const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n) {
    *out_n = 0;
    if (!getenv(BROKER_WIN_HANDLES_ENV)) return -1;
    AcquireSRWLockExclusive(&files_lock);
    static ULONGLONG retry;
    if (files == INVALID_HANDLE_VALUE && GetTickCount64() >= retry) {
        static SRWLOCK greet = SRWLOCK_INIT;
        if (!connect_pipe_slot(BROKER_WIN_FILES, &files, &greet, NULL, 0)) retry = GetTickCount64() + 1000;
    }
    int r = -1;
    uint8_t *frame = files != INVALID_HANDLE_VALUE ? (uint8_t *)malloc(BUF_CAP) : NULL, *back = frame ? (uint8_t *)malloc(BUF_CAP) : NULL;
    const size_t fn = back ? broker_frame_put(frame, BUF_CAP, BROKER_FILE, payload, n) : 0;
    DWORD got = 0;
    if (fn && TransactNamedPipe(files, frame, (DWORD)fn, back, BUF_CAP, &got, NULL)) {
        BrokerFrame f;
        if (broker_frame_parse(back, got, 0, 1, &f) == BROKER_PARSE_OK && f.type == (BROKER_FILE | BROKER_REPLY) && f.length >= 4 &&
            f.length - 4 <= out_cap) {
            r = (int)broker_le32(f.payload);
            memcpy(out, f.payload + 4, f.length - 4);
            *out_n = f.length - 4;
        }
    }
    /* (no answer, or one that broke the form: the builder drops a connection that sent one, so this one is done) */
    if ((r < 0 || r == BROKER_E_FRAME) && files != INVALID_HANDLE_VALUE) {
        CloseHandle(files), files = INVALID_HANDLE_VALUE;
        retry = GetTickCount64() + 1000;
    }
    ReleaseSRWLockExclusive(&files_lock);
    free(frame), free(back);
    return r;
}

// doc: docs/dev/reference/sandbox.md#windows
int hos_broker_launch(const char *game_dir) {
    (void)game_dir;   /* (the builder serves the game: this only connects to it) */
    if (!hos_broker_running() && !connect_pipe_slot(BROKER_WIN_MAIN, &chan, &chan_lock, &game_capabilities, 0)) return 0;
    adopted = 1;
    return 1;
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
