/* (longshot, Windows) The network broker on Windows (broker.h, docs/dev/reference/sandbox.md#windows): the outer process of
   host/sandbox_windows.c's relaunch. The game started it, made it the AppContainer's broker and started itself again inside
   the container; this process stays outside, holds what the confined game may not, and ends with the confined game's exit
   code once every process of its job has ended. The messages are host/broker_frame.h's, one to a message of a message-mode
   named pipe; what Linux hands beside a message is a handle duplicated into the client (broker_frame.h says which).

   What it does is limited by what it takes, as Linux's (host/broker.c):
   - opening: https links under the crash_issue= address and Longshot's pages; folders and .txt/.json/.log files
     under the game folder's logs\ and bug-reports\, links followed first; at most one a second (ShellExecuteW);
   - mods' network and local IPC: a message-mode pipe pair on which host/broker_net.c's engine is served on a thread of its
     own (WinHTTP; a local endpoint's named pipe opened here), one at a time (a build without the engine answers
     BROKER_E_NONE);
   - the trust file: a change of it kept only when it narrows it (a grant taken back), by the game side's reader
     (game/game.h game_trust_record);
   - a performance summary: to the perf_reports= address of the game folder's longshot_version.txt, read here before the game
     was started (never an address a client names), https only, no redirect, with the system's curl.exe; the file is the one
     the request names, opened as the client (impersonated), a plain file of at most 1 MiB, one at a time,
     64 a run; asked on a second connection of the client's (its side channel), so its wait never holds the game's;
   - a download (the Insert menu's Save my pipeline list): a file the client wrote in its own temp folder, opened as the
     client, at most 64 MiB, copied under a name of Longshot's (longshot-<...>.zip) into the player's Downloads folder
     (the shell's, else the profile folder) as <name>.new made fresh, never through a link, then renamed; the folder then
     opened when asked; one every 2 s and 16 a run;
   - controllers: one session of up to eight SDL gamepads, bounded snapshots and sensor/motor commands
     (pad_broker.h); no paths, device handles, raw reports, keyboard or mouse access.
   The session bus's filter is Linux's (BROKER_DBUS_PROXY is not served: hos_broker_dbus_proxy says
   HOS_BROKER_NOT_ON_WINDOWS).
   Only a client in this broker's AppContainer and its job is served: the pipe's DACL names the container's SID alone, and
   each client's process is checked again when it connects (its token's AppContainer SID, IsProcessInJob).

   The client's side (the confined game) is here too: hos_broker_launch connects to the pipe
   LONGSHOT_BROKER_PIPE names. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>   /* (SHGetKnownFolderPath: the Downloads folder) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broker.h"
#include "broker_frame.h"
#include "broker_grants.h"   /* (where the mods' own mod.toml are: each network grant is held to its mod's) */
#include "broker_trust.h"    /* (the profile's trust.json: a grant the confined game takes back, kept by the broker) */
#include "../game/game.h"    /* (game_trust_record: the change checked and written by the game side's reader) */
/* (mods' network: the engine's files come with it, game/DESIGN.md "The together step's network and IPC"; without them no net
   channel is served) */
#if defined(__has_include)
#if __has_include("broker_net.h")
#include "broker_net.h"
#define BROKER_HAS_NET 1
#endif
#endif
#ifndef BROKER_HAS_NET
#define BROKER_HAS_NET 0
#endif
#include <wchar.h>
#include "pad_broker.h"
#include "sandbox_win_plan.h"
#include "broker_files_windows.h"   /* (BROKER_FILE: the confined game's files, opened here and handed over) */

void hos_log(const char *fmt, ...);

#define CHANNELS_MAX 8
#define BUF_CAP (BROKER_HEADER + BROKER_PAYLOAD_MAX + 1)
#define PIPE_BUF_BYTES (64u << 10)
#define NET_PIPE_BYTES (1u << 20)   /* (a net channel's buffers: a fetch's body of up to 1 MB goes in frames of 16 KiB) */

/* the client's access to the broker's pipe: what its DACL gives the container (SBXW_PIPE_CLIENT_ACCESS), no more */
#define CLIENT_ACCESS (FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE)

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

/* =============================== the client's side: the confined game =============================== */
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
/* One request and its reply on a channel (*cp, held by lk): the reply's result, its data after the result in out (*out_n
   bytes); -1 no broker or no answer (the channel is let go: a reply that did not come in time leaves it out of step) */
static int request_in(HANDLE *cp, SRWLOCK *lk, uint16_t type, const void *payload, size_t n, void *out, size_t out_cap,
                      size_t *out_n, int timeout_ms) {
    if (out_n) *out_n = 0;
    AcquireSRWLockExclusive(lk);
    int r = -1;
    HANDLE c = *cp;
    /* (the reply's buffer is this call's own: the game's channel and the side channel hold different locks, so one shared
       buffer would let a summary's send on the renderer's thread overwrite a reply the game's thread reads) */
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
                const size_t k = data < out_cap ? data : out_cap;
                memcpy(out, f.payload + 4, k);
                *out_n = k;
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
static int request(uint16_t type, const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n, int timeout_ms) {
    return request_in(&chan, &chan_lock, type, payload, n, out, out_cap, out_n, timeout_ms);
}

/* A new connection to the pipe LONGSHOT_BROKER_PIPE names, greeted (BROKER_HELLO) on *cp under lk: 1 */
static int connect_pipe(HANDLE *cp, SRWLOCK *lk, uint32_t *capabilities, int controller_channel) {
    const char *name = getenv("LONGSHOT_BROKER_PIPE");
    if (!sbxw_pipe_name_ok(name)) return 0;
    wchar_t *w = wide_of(name);
    if (!w) return 0;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 3 && h == INVALID_HANDLE_VALUE; tries++) {
        /* (SECURITY_IMPERSONATION: the broker opens a summary as this process, so it reads only what this one can) */
        h = CreateFileW(w, CLIENT_ACCESS, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(w, 2000);
        else if (h == INVALID_HANDLE_VALUE) break;
    }
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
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
/* the game's channel: connected and greeted once */
static int connect_env_pipe(void) { return hos_broker_running() || connect_pipe(&chan, &chan_lock, &game_capabilities, 0); }
int hos_broker_has_pads(void) { return adopted && (game_capabilities & (1u << BROKER_PADS)) != 0; }

/* The side channel: a second connection of this process's, made at its first use, for the requests that wait for the
   network (a performance summary's send), so the game's own channel is never held while they do (as Linux's side_request) */
static HANDLE side = INVALID_HANDLE_VALUE;
static SRWLOCK side_lock = SRWLOCK_INIT, side_make = SRWLOCK_INIT;
static int side_request(uint16_t type, const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n, int timeout_ms) {
    AcquireSRWLockExclusive(&side_make);
    if (InterlockedCompareExchangePointer((PVOID *)&side, NULL, NULL) == INVALID_HANDLE_VALUE) connect_pipe(&side, &side_lock, NULL, 0);
    ReleaseSRWLockExclusive(&side_make);
    return request_in(&side, &side_lock, type, payload, n, out, out_cap, out_n, timeout_ms);
}

/* The controller poller alone owns this connection. Never wait behind a web
   request; a lost channel gives neutral input and a bounded reconnect rate. */
int hos_broker_pad_exchange(const BrokerPadRequest *payload, BrokerPadSnapshot *out) {
    static HANDLE pads = INVALID_HANDLE_VALUE;
    static SRWLOCK lock = SRWLOCK_INIT;
    static ULONGLONG retry;
    static int warned;
    size_t n = 0;
    if (GetTickCount64() < retry) return 0;
    if (pads == INVALID_HANDLE_VALUE) {
        if (!connect_pipe(&pads, &lock, NULL, 1)) {
            retry = GetTickCount64() + 1000;
            if (!warned) hos_log("hid: controller broker connection failed; retrying"), warned = 1;
            return 0;
        }
    }
    /* Opening Bluetooth devices can involve several 100 ms exchanges. The
       poller's device scan can take that long locally too; don't continually
       tear down a newly opened device before its first snapshot is ready. */
    int result = request_in(&pads, &lock, BROKER_PADS, payload, sizeof *payload, out, sizeof *out, &n, 5000);
    if (result != BROKER_OK || !broker_pad_snapshot_valid(out, n)) {
        drop_in(&pads);
        retry = GetTickCount64() + 1000;
        if (!warned) hos_log("hid: controller broker request failed (%d); retrying", result), warned = 1;
        return 0;
    }
    if (warned) hos_log("hid: controller broker recovered"), warned = 0;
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

/* The file channel: a connection of its own for BROKER_FILE (host/hos_file_windows.c), made at its first use. A request
   and its reply are one TransactNamedPipe (no polling: the broker answers an open at once, and a game's start opens many
   files); a broker gone breaks the pipe, and the call fails */
static HANDLE files = INVALID_HANDLE_VALUE;
static SRWLOCK files_lock = SRWLOCK_INIT;
int hos_broker_file(const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n) {
    *out_n = 0;
    if (!getenv("LONGSHOT_BROKER_PIPE")) return -1;
    AcquireSRWLockExclusive(&files_lock);
    if (files == INVALID_HANDLE_VALUE) {
        static SRWLOCK greet = SRWLOCK_INIT;
        static ULONGLONG retry;
        if (GetTickCount64() >= retry && !connect_pipe(&files, &greet, NULL, 0)) retry = GetTickCount64() + 1000;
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
    if (r < 0 && files != INVALID_HANDLE_VALUE) CloseHandle(files), files = INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&files_lock);
    free(frame), free(back);
    return r;
}

// doc: docs/dev/reference/sandbox.md#the-broker
int hos_broker_launch(const char *game_dir) {
    (void)game_dir;   /* (the broker is the outer process, started already: this only connects to it) */
    if (!connect_env_pipe()) return 0;
    adopted = 1;
    return 1;
}
int hos_broker_main(int argc, char **argv) { (void)argc, (void)argv; return -1; }   /* (no `--broker` process on Windows) */
char **hos_broker_exec_env(char **envp) { return envp; }
/* (no session bus on Windows: its filter is Linux's, host/broker_dbus.c; docs/dev/reference/sandbox.md#windows) */
int hos_broker_dbus_proxy(char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    return HOS_BROKER_NOT_ON_WINDOWS;
}
int hos_broker_perf_send(const char *path) {
    if (!hos_broker_running()) return -1;
    char *full = path ? whole_path(path) : NULL;
    if (!full) return 0;
    uint8_t out[8];
    size_t n = 0;
    const int r = side_request(BROKER_PERF_SEND, full, strlen(full), out, sizeof out, &n, 15000);
    free(full);
    if (r < 0 && !hos_broker_running()) return -1;
    return r == BROKER_OK && n >= 4 ? (int)broker_le32(out) : 0;
}
/* The bytes written to a file of this process's own temp folder (the confined game's TEMP: the user folder's temp\, which
   the container may write), made new: its whole path (UTF-8, malloc'd), NULL when it could not be written */
static char *temp_copy(const void *data, size_t size) {
    wchar_t dir[MAX_PATH + 1], file[MAX_PATH + 64];
    const DWORD k = GetTempPathW(MAX_PATH + 1, dir);
    if (!k || k > MAX_PATH) return NULL;
    static volatile LONG seq;
    _snwprintf(file, MAX_PATH + 64, L"%lslongshot-download-%lu-%lu.tmp", dir, (unsigned long)GetCurrentProcessId(),
               (unsigned long)InterlockedIncrement(&seq));
    file[MAX_PATH + 63] = 0;
    HANDLE h = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    int ok = 1;
    for (size_t at = 0; ok && at < size;) {
        DWORD w = 0;
        const DWORD chunk = (DWORD)(size - at > (1u << 20) ? (1u << 20) : size - at);
        ok = WriteFile(h, (const uint8_t *)data + at, chunk, &w, NULL) && w == chunk;
        at += w;
    }
    ok = CloseHandle(h) && ok;
    char *path = ok ? utf8_of(file) : NULL;
    if (!path) DeleteFileW(file);
    return path;
}
/* (the outer process, before the game starts in the container) the trust file the broker keeps the player's yes in */
static char trust_file[SBXW_PATH_MAX];
void hos_broker_trust_file(const char *path) { snprintf(trust_file, sizeof trust_file, "%s", path ? path : ""); }
static volatile LONG trust_records;
/* BROKER_TRUST, as host/broker.c's: a narrowing kept in trust_file (a grant taken back; code accepted and an unsafe grant
   added refused, game/game.h game_trust_record), BROKER_TRUST_RECORDS_MAX a run, said on stderr and shown to nobody. Every
   client is a process of the container's job (client_is_ours), so none is trusted more than the game: none may widen the file */
static int trust_record(const void *payload, size_t n) {
    char why[300];
    if (InterlockedIncrement(&trust_records) > BROKER_TRUST_RECORDS_MAX) return BROKER_E_BUSY;
    static SRWLOCK one = SRWLOCK_INIT;   /* (clients are served on threads of their own: one record at a time) */
    AcquireSRWLockExclusive(&one);
    const int r = game_trust_record(trust_file, payload, n, why, sizeof why);
    ReleaseSRWLockExclusive(&one);
    fprintf(stderr, "broker: trust: %s\n", why);
    if (r) InterlockedDecrement(&trust_records);
    return r == 0 ? BROKER_OK : r == 1 ? BROKER_E_POLICY : BROKER_E_FAILED;
}
int hos_broker_trust_set(const char *id, const char *key, const char *value) {
    if (!hos_broker_running()) return -1;
    char payload[BROKER_PAYLOAD_MAX];
    const size_t n = id && key && value ? broker_trust_request(payload, sizeof payload, id, key, value) : 0;
    return n && request(BROKER_TRUST, payload, n, NULL, 0, NULL, 5000) == BROKER_OK;
}

int hos_broker_save_download(const char *name, const void *data, size_t size, int show, char *dir, size_t cap, int *where) {
    if (dir && cap) dir[0] = 0;
    if (where) *where = 0;
    if (!hos_broker_running()) return -1;
    const size_t k = name ? strlen(name) : 0;
    if (!k || k > BROKER_DOWNLOAD_NAME_MAX || size > BROKER_DOWNLOAD_MAX || (size && !data)) return 0;
    /* (the file's bytes in a file the game may write, which the broker reads as the game: nothing it could not read itself) */
    char *path = temp_copy(data, size);
    if (!path) return 0;
    uint8_t req[BROKER_PAYLOAD_MAX], back[BROKER_PAYLOAD_MAX];
    const size_t m = broker_win_download_put(req, sizeof req, show, name, path);
    size_t n = 0;
    const int r = m ? request(BROKER_SAVE_DOWNLOAD, req, m, back, sizeof back - 1, &n, 10000) : BROKER_E_FRAME;
    wchar_t *w = wide_of(path);
    if (w) DeleteFileW(w);
    free(w), free(path);
    if (r < 0) return hos_broker_running() ? 0 : -1;
    char got[BROKER_PAYLOAD_MAX];
    int at = 0;
    if (r != BROKER_OK || !broker_download_reply_take(back, n, &at, got, sizeof got)) return 0;
    if (where) *where = at;
    if (dir && cap && strlen(got) < cap) memcpy(dir, got, strlen(got) + 1);
    return 1;
}

/* a handle the broker made in this process, from a reply's data: its value (an int: Windows' handles are 32 bits), -1 none */
static int handle_reply(uint16_t type, const void *payload, size_t n, int timeout_ms) {
    uint8_t data[16];
    size_t got = 0;
    uint64_t h = 0;
    if (request(type, payload, n, data, sizeof data, &got, timeout_ms) != BROKER_OK || !broker_handle_take(data, got, &h)) return -1;
    return (int)h;
}
int hos_broker_net_channel(void) {
    if (!hos_broker_running()) return -1;
    return handle_reply(BROKER_NET_CHANNEL, NULL, 0, 3000);
}
int hos_broker_open(const char *what) {
    if (!hos_broker_running()) return -1;
    const size_t n = what ? strlen(what) : 0;
    if (!n || n > BROKER_URL_MAX) return 0;
    return request(BROKER_OPEN, what, n, NULL, 0, NULL, 5000) == BROKER_OK;
}
/* ===================================================== the broker ===================================================== */
typedef struct {
    HANDLE pipe, process;   /* the client's instance of the pipe, its process (to duplicate handles into) */
    volatile LONG live;
} Client;

static Client clients[CHANNELS_MAX];
/* BROKER_FILE's rate: the whole game's, however many connections it makes (one made again starts no fresh budget) */
static BfileRate file_rate;
static volatile LONG live_clients, live_net, perf_sending, perf_sends, reached;
static SECURITY_ATTRIBUTES pipe_sa;
static wchar_t *pipe_wname;
static HANDLE the_job, game_process;
static PSID the_sid;
static ULONGLONG opened_at;
static SRWLOCK open_lock = SRWLOCK_INIT;
static char perf_reports[1024], issue_prefix[1024], roots[2][SBXW_PATH_MAX];
static SRWLOCK download_lock = SRWLOCK_INIT;
static int downloads;
static ULONGLONG saved_at;
static const char longshot_pages[] = "https://git.magicbean.dev/MagicBeanDev/Longshot/";

static void reply(HANDLE c, uint16_t type, int result, const void *data, size_t n) {
    uint8_t buf[BROKER_PAYLOAD_MAX];
    if (n > sizeof buf - 4) n = sizeof buf - 4;
    broker_put32(buf, (uint32_t)result);
    if (n) memcpy(buf + 4, data, n);
    win_send(c, (uint16_t)(type | BROKER_REPLY), buf, n + 4);
}
static void reply_handle(HANDLE c, uint16_t type, HANDLE in_client) {
    uint8_t v[8];
    broker_handle_put(v, (uint64_t)(uintptr_t)in_client);
    reply(c, type, BROKER_OK, v, 8);
}

#if BROKER_HAS_NET
/* A connected pair of pipe ends, the second for the client: a pipe of a name no one else knows, one instance, its DACL the
   default (this user's), connected here at once. message: message mode (a channel), else bytes */
static int pipe_pair(HANDLE *mine, HANDLE *theirs, int message, DWORD bytes) {
    static volatile LONG seq;
    wchar_t name[96];
    _snwprintf(name, 96, L"\\\\.\\pipe\\longshot-pair-%lu-%lu-%llx", (unsigned long)GetCurrentProcessId(),
               (unsigned long)InterlockedIncrement(&seq), (unsigned long long)GetTickCount64());
    name[95] = 0;
    const DWORD type = message ? PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE : PIPE_TYPE_BYTE | PIPE_READMODE_BYTE;
    HANDLE s = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, type | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                1, bytes, bytes, 0, NULL);
    if (s == INVALID_HANDLE_VALUE) return 0;
    HANDLE c = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (c == INVALID_HANDLE_VALUE) return CloseHandle(s), 0;
    if (!ConnectNamedPipe(s, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) return CloseHandle(s), CloseHandle(c), 0;
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (message && !SetNamedPipeHandleState(c, &mode, NULL, NULL)) return CloseHandle(s), CloseHandle(c), 0;
    *mine = s, *theirs = c;
    return 1;
}
/* h (this process's) moved into the client's process: its value there, NULL when it could not be (h is closed either way) */
static HANDLE give(Client *cl, HANDLE h) {
    HANDLE there = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), h, cl->process, &there, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE))
        return CloseHandle(h), NULL;
    return there;
}

/* ---- mods' network ---- */
static DWORD WINAPI net_thread(void *arg) {
    broker_net_serve_handle(arg);   /* (until the game closes its end: host/broker_net.c; it closes this one) */
    InterlockedDecrement(&live_net);
    return 0;
}
#endif
static int net_channel(Client *cl, HANDLE *in_client) {
#if !BROKER_HAS_NET
    (void)cl, (void)in_client, (void)live_net;
    return BROKER_E_NONE;   /* (no engine in this build) */
#else
    if (InterlockedIncrement(&live_net) > 1) return InterlockedDecrement(&live_net), BROKER_E_BUSY;
    HANDLE mine, theirs;
    /* (not gated on WinHTTP's WebSockets: the engine serves longshot/ipc's pipes without them, and refuses a fetch or a
       WebSocket itself, "unavailable", where they are missing) */
    if (!pipe_pair(&mine, &theirs, 1, NET_PIPE_BYTES)) return InterlockedDecrement(&live_net), BROKER_E_NONE;
    *in_client = give(cl, theirs);
    HANDLE t = *in_client ? CreateThread(NULL, 0, net_thread, mine, 0, NULL) : NULL;
    if (!t) return CloseHandle(mine), InterlockedDecrement(&live_net), BROKER_E_FAILED;
    CloseHandle(t);
    return BROKER_OK;
#endif
}

/* ---- opening a link or a folder ---- */
/* a path made whole and real (links followed): its handle, held open without FILE_SHARE_DELETE (so it can be neither
   renamed nor removed, nor another put in its place, while it is held), with real (UTF-8, its \\?\ dropped) and *is_dir;
   INVALID_HANDLE_VALUE when not */
static HANDLE real_path(const wchar_t *w, char *real, size_t cap, int *is_dir) {
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return h;
    wchar_t full[MAX_PATH * 4];
    BY_HANDLE_FILE_INFORMATION info;
    const DWORD n = GetFinalPathNameByHandleW(h, full, MAX_PATH * 4, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    const int have = GetFileInformationByHandle(h, &info);
    if (!n || n >= MAX_PATH * 4 || !have) return CloseHandle(h), INVALID_HANDLE_VALUE;
    char *u = utf8_of(full);
    const char *p = u && !strncmp(u, "\\\\?\\", 4) ? u + 4 : u;
    const int ok = p && strlen(p) < cap;
    if (ok) snprintf(real, cap, "%s", p);
    free(u);
    *is_dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!ok) return CloseHandle(h), INVALID_HANDLE_VALUE;
    return h;
}
/* A folder is opened by Explorer, never by ShellExecute on its name, and only one whose own name has no extension: were it
   swapped for a file after the check (a .lnk, a .url), Explorer would be handed a name no program is bound to. A file
   (.txt, .json, .log) goes to the viewer its extension names. Either way the object checked is held open, undeletable,
   until the viewer has been started */
static int folder_name_plain(const char *real) {
    const char *leaf = strrchr(real, '\\');
    return leaf && !strchr(leaf + 1, '.');
}
static int open_thing(const uint8_t *what, size_t n) {
    char text[BROKER_URL_MAX + 1];
    if (!n || n > BROKER_URL_MAX || memchr(what, 0, n)) return BROKER_E_FRAME;
    memcpy(text, what, n);
    text[n] = 0;
    AcquireSRWLockExclusive(&open_lock);   /* (one a second, checked first) */
    const ULONGLONG t = GetTickCount64();
    const int busy = opened_at && t - opened_at < 1000;
    ReleaseSRWLockExclusive(&open_lock);
    if (busy) return BROKER_E_BUSY;
    char target[SBXW_PATH_MAX + BROKER_URL_MAX];
    HANDLE held = INVALID_HANDLE_VALUE;
    int is_dir = 0;
    if (!strncmp(text, "https://", 8)) {
        const char *prefixes[] = {issue_prefix, longshot_pages};
        if (!broker_url_allowed(text, n, prefixes, 2)) return BROKER_E_POLICY;
        snprintf(target, sizeof target, "%s", text);
    } else {
        wchar_t *w = wide_of(text);
        const char *root_list[] = {roots[0], roots[1]};
        held = w ? real_path(w, target, SBXW_PATH_MAX, &is_dir) : INVALID_HANDLE_VALUE;
        free(w);
        if (held == INVALID_HANDLE_VALUE || !broker_win_path_allowed(target, is_dir, root_list, 2) ||
            (is_dir && !folder_name_plain(target))) {
            if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
            return BROKER_E_POLICY;
        }
    }
    AcquireSRWLockExclusive(&open_lock);
    const int busy2 = opened_at && GetTickCount64() - opened_at < 1000;
    if (!busy2) opened_at = GetTickCount64();
    ReleaseSRWLockExclusive(&open_lock);
    if (busy2) {
        if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
        return BROKER_E_BUSY;
    }
    wchar_t *w = wide_of(target);
    int ok = 0;
    if (w && is_dir) {
        wchar_t exe[MAX_PATH], line[SBXW_PATH_MAX + MAX_PATH + 8];
        const UINT k = GetWindowsDirectoryW(exe, MAX_PATH);
        if (k && k < MAX_PATH - 16 && wcslen(w) < SBXW_PATH_MAX) {
            wcscat(exe, L"\\explorer.exe");
            _snwprintf(line, sizeof line / sizeof line[0], L"\"%ls\" \"%ls\"", exe, w);
            line[sizeof line / sizeof line[0] - 1] = 0;
            STARTUPINFOW si = {sizeof si};
            PROCESS_INFORMATION pi;
            ok = CreateProcessW(exe, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi) != 0;
            if (ok) {
                WaitForInputIdle(pi.hProcess, 2000);   /* (the folder held until Explorer has read its line) */
                CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
            }
        }
    } else if (w) {
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ok = (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
    }
    free(w);
    if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
    return ok ? BROKER_OK : BROKER_E_FAILED;
}

/* ---- a file the client names ---- */
/* the file the client names, opened as the client: its handle (inheritable, for curl's input), or INVALID_HANDLE_VALUE */
static HANDLE open_as_client(HANDLE pipe, const wchar_t *path) {
    if (!ImpersonateNamedPipeClient(pipe)) return INVALID_HANDLE_VALUE;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (!RevertToSelf()) ExitProcess(3);   /* (never go on as the confined client) */
    return f;
}
/* A file the client names (a request's path), opened as the client: its handle, its size and whether it is a plain file on a
   disk (not a folder, a link or a device); INVALID_HANDLE_VALUE when the path is not one or cannot be opened */
static HANDLE client_file(Client *cl, const uint8_t *payload, size_t n, int *regular, long long *size) {
    char path[SBXW_PATH_MAX];
    *regular = 0, *size = 0;
    if (!broker_win_path_take(payload, n, path, sizeof path)) return INVALID_HANDLE_VALUE;
    wchar_t *w = wide_of(path);
    HANDLE f = w ? open_as_client(cl->pipe, w) : INVALID_HANDLE_VALUE;
    free(w);
    BY_HANDLE_FILE_INFORMATION info;
    const int have = f != INVALID_HANDLE_VALUE && GetFileType(f) == FILE_TYPE_DISK && GetFileInformationByHandle(f, &info);
    *regular = have && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
    *size = have ? (long long)info.nFileSizeHigh << 32 | info.nFileSizeLow : 0;
    return f;
}
/* The system's curl.exe (System32's: never one a folder of the game or the player's PATH has): 1 with its path */
static int system_curl(wchar_t *curl, size_t cap) {
    const UINT sys = GetSystemDirectoryW(curl, MAX_PATH);
    return cap >= MAX_PATH + 16 && sys && sys < MAX_PATH && GetFileAttributesW(wcscat(curl, L"\\curl.exe")) != INVALID_FILE_ATTRIBUTES;
}
/* curl (cmd, its whole command line) run with in as its input and its output read into buf (at most cap bytes, the rest
   dropped) until it ends or for wait_ms, when it is stopped (*got 0 then): 1 when it was started */
static int run_curl(const wchar_t *curl, const char *line, HANDLE in, char *buf, size_t cap, size_t *got, DWORD wait_ms);

/* ---- a performance summary ---- */
/* The summary the client names posted to the stamp's perf_reports= address, as gpu/vk/perf_curl.cpp posts it unconfined
   (and Linux's perf_send): BROKER_OK with the HTTP status in out (4 bytes), else why not */
static int perf_send(Client *cl, const uint8_t *payload, size_t n, uint8_t *out) {
    int regular = 0;
    long long size = 0;
    if (!n || n >= SBXW_PATH_MAX || memchr(payload, 0, n)) return BROKER_E_FRAME;
    HANDLE f = client_file(cl, payload, n, &regular, &size);
    const int busy = InterlockedCompareExchange(&perf_sending, 1, 0) != 0;
    int allowed = broker_perf_allowed(regular, size, perf_reports[0] != 0 && broker_url_clean(perf_reports, strlen(perf_reports)),
                                      busy, (int)perf_sends);
    wchar_t curl[MAX_PATH + 16];
    if (allowed == BROKER_OK && !system_curl(curl, sizeof curl / sizeof *curl)) allowed = BROKER_E_NONE;
    if (allowed != BROKER_OK) {
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        if (!busy) InterlockedExchange(&perf_sending, 0);
        return allowed;
    }
    InterlockedIncrement(&perf_sends);
    /* (the answer's body is not wanted: NUL, and the status alone on stdout) */
    char line[2048], buf[256];
    snprintf(line, sizeof line,
             "curl.exe --disable --silent --show-error --max-time 8 --connect-timeout 3 --proto =https "
             "--header \"Content-Type: application/json\" --user-agent longshot-perf --data-binary @- --output NUL "
             "--write-out \"\\n@@status %%{http_code}\" \"%s\"", perf_reports);
    size_t got = 0, body = 0;
    const int ran = run_curl(curl, line, f, buf, sizeof buf, &got, 12000);
    const int status = ran ? broker_curl_status(buf, got, &body) : 0;
    broker_put32(out, (uint32_t)status);
    CloseHandle(f);
    InterlockedExchange(&perf_sending, 0);
    return status ? BROKER_OK : BROKER_E_FAILED;
}

/* ---- a download ---- */
/* The player's Downloads folder, as the shell names it (FOLDERID_Downloads), else the profile folder (*where 1): 1 with it in
   out (UTF-8) and its wide form in wout */
static int downloads_dir(char *out, size_t cap, wchar_t *wout, size_t wcap, int *where) {
    static const GUID downloads_id = {0x374de290, 0x123f, 0x4565, {0x91, 0x64, 0x39, 0xc4, 0x92, 0x5e, 0x46, 0x7b}};
    PWSTR known = NULL;
    *where = 0;
    int ok = 0;
    if (SHGetKnownFolderPath(&downloads_id, 0, NULL, &known) == S_OK && known && wcslen(known) < wcap) {
        const DWORD at = GetFileAttributesW(known);
        if (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) wcscpy(wout, known), ok = 1;
    }
    CoTaskMemFree(known);
    if (!ok) {
        const DWORD k = GetEnvironmentVariableW(L"USERPROFILE", wout, (DWORD)wcap);
        const DWORD at = k && k < wcap ? GetFileAttributesW(wout) : INVALID_FILE_ATTRIBUTES;
        ok = at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
        *where = 1;
    }
    char *u = ok ? utf8_of(wout) : NULL;
    ok = u && strlen(u) < cap;
    if (ok) snprintf(out, cap, "%s", u);
    free(u);
    return ok;
}
/* A file the client wrote (named by its path, opened as the client) saved under its name in the player's Downloads folder,
   the folder then opened when asked: BROKER_OK with *where and the folder in dir, else why not. Only a name of Longshot's
   (broker_download_name_ok), never over a link or a file there (<name>.new made fresh, then renamed over the name), at most
   BROKER_DOWNLOAD_MAX, BROKER_DOWNLOADS_MAX a run and one every 2 s */
static int save_counted(HANDLE f, long long size, const char *name, char *dir, size_t cap, wchar_t *wdir, int show, int *where);
static int save_download(Client *cl, const uint8_t *payload, size_t n, char *dir, size_t cap, int *where) {
    char name[BROKER_DOWNLOAD_NAME_MAX + 1], path[SBXW_PATH_MAX];
    int show = 0, regular = 0;
    long long size = 0;
    const int parsed = broker_win_download_take(payload, n, &show, name, sizeof name, path, sizeof path);
    if (parsed != BROKER_OK) return parsed;
    const size_t k = strlen(name);
    HANDLE f = client_file(cl, payload + 2 + k, n - 2 - k, &regular, &size);
    if (f == INVALID_HANDLE_VALUE || !regular || size < 0 || (unsigned long long)size > BROKER_DOWNLOAD_MAX) {
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        return BROKER_E_POLICY;
    }
    AcquireSRWLockExclusive(&download_lock);
    const ULONGLONG t = GetTickCount64();
    const int busy = downloads >= BROKER_DOWNLOADS_MAX || (saved_at && t - saved_at < 2000);
    if (!busy) saved_at = t, downloads++;
    ReleaseSRWLockExclusive(&download_lock);
    wchar_t wdir[MAX_PATH * 4];
    if (busy) return CloseHandle(f), BROKER_E_BUSY;
    /* (from here a save that fails gives its count back: only one made uses up the run's) */
    const int r = save_counted(f, size, name, dir, cap, wdir, show, where);
    if (r != BROKER_OK) {
        AcquireSRWLockExclusive(&download_lock);
        downloads--;
        ReleaseSRWLockExclusive(&download_lock);
    }
    return r;
}
static int save_counted(HANDLE f, long long size, const char *name, char *dir, size_t cap, wchar_t *wdir, int show, int *where) {
    if (!downloads_dir(dir, cap, wdir, MAX_PATH * 4, where)) return CloseHandle(f), BROKER_E_NONE;
    wchar_t *wname = wide_of(name), wpath[MAX_PATH * 4 + 80], wpart[MAX_PATH * 4 + 90];
    if (!wname) return CloseHandle(f), BROKER_E_FAILED;
    _snwprintf(wpath, MAX_PATH * 4 + 80, L"%ls\\%ls", wdir, wname);
    _snwprintf(wpart, MAX_PATH * 4 + 90, L"%ls.new", wpath);
    wpath[MAX_PATH * 4 + 79] = 0, wpart[MAX_PATH * 4 + 89] = 0;
    free(wname);
    DeleteFileW(wpart);   /* (a save that stopped halfway; a link is removed, not followed) */
    HANDLE w = CreateFileW(wpart, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (w == INVALID_HANDLE_VALUE) return CloseHandle(f), BROKER_E_FAILED;
    enum { CHUNK = 1 << 16 };
    uint8_t *buf = (uint8_t *)malloc(CHUNK);
    int ok = buf != NULL;
    for (long long at = 0; ok && at < size;) {
        DWORD r = 0, wr = 0;
        ok = ReadFile(f, buf, CHUNK, &r, NULL) && r > 0 && WriteFile(w, buf, r, &wr, NULL) && wr == r;
        at += r;
    }
    free(buf);
    ok = CloseHandle(w) && ok;
    CloseHandle(f);
    ok = ok && MoveFileExW(wpart, wpath, MOVEFILE_REPLACE_EXISTING);
    if (!ok) return DeleteFileW(wpart), BROKER_E_FAILED;
    if (show) {   /* (the folder it went into: a folder, so the file manager, never a program) */
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        ShellExecuteW(NULL, L"open", wdir, NULL, NULL, SW_SHOWNORMAL);
    }
    return BROKER_OK;
}

static int run_curl(const wchar_t *curl, const char *line, HANDLE f, char *buf, size_t cap, size_t *out_got, DWORD wait_ms) {
    *out_got = 0;
    wchar_t *cmd = wide_of(line);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE rd = NULL, wr = NULL, nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, NULL);
    int started = 0;
    PROCESS_INFORMATION pi = {0};
    SIZE_T list_bytes = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &list_bytes);
    LPPROC_THREAD_ATTRIBUTE_LIST list = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(list_bytes);
    if (cmd && list && nul != INVALID_HANDLE_VALUE && CreatePipe(&rd, &wr, &inherit, 128u << 10) &&
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0) && SetHandleInformation(f, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) &&
        InitializeProcThreadAttributeList(list, 1, 0, &list_bytes)) {
        HANDLE pass[3] = {f, wr, nul};
        STARTUPINFOEXW si;
        memset(&si, 0, sizeof si);
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = f, si.StartupInfo.hStdOutput = wr, si.StartupInfo.hStdError = nul;
        si.lpAttributeList = list;
        started = UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass, sizeof pass, NULL, NULL) &&
                  CreateProcessW(curl, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, NULL,
                                 &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(list);
        CloseHandle(wr), wr = NULL;
        if (started) {
            size_t got = 0;
            const ULONGLONG until = GetTickCount64() + wait_ms;
            for (;;) {   /* (read as it comes, so curl never waits on a full pipe; to its end, or wait_ms) */
                DWORD avail = 0, k = 0;
                const BOOL alive = PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL);
                if (alive && avail) {
                    char tmp[4096];
                    if (!ReadFile(rd, tmp, avail < sizeof tmp ? avail : (DWORD)sizeof tmp, &k, NULL)) break;
                    const size_t room = cap - got, take = k < room ? k : room;
                    if (take) memcpy(buf + got, tmp, take), got += take;
                    continue;
                }
                if (!alive || GetTickCount64() > until) break;
                WaitForSingleObject(pi.hProcess, 20);
            }
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1), got = 0;
            *out_got = got;
            CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
        }
    }
    free(list), free(cmd);
    if (rd) CloseHandle(rd);
    if (wr) CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    return started;
}

/* client_is_ours already checked the job and AppContainer. Only the game image
   gets the controller capability, including its in-job relaunch of the same exe.
   Use the process handles held by the broker throughout the check. */
static int controller_game_process(HANDLE client) {
    if (GetProcessId(client) == GetProcessId(game_process)) return 1;
    wchar_t game_path[SBXW_PATH_MAX], client_path[SBXW_PATH_MAX];
    DWORD game_len = SBXW_PATH_MAX, client_len = SBXW_PATH_MAX;
    return QueryFullProcessImageNameW(game_process, PROCESS_NAME_NATIVE, game_path, &game_len) &&
           QueryFullProcessImageNameW(client, PROCESS_NAME_NATIVE, client_path, &client_len) &&
           game_len == client_len && !wmemcmp(game_path, client_path, game_len);
}

/* The first greeting may dedicate a new pipe to controller traffic.
   Four bytes is the ordinary greeting used by existing clients. */
static int controller_greeting(const BrokerFrame *f, int first, int game_client, int *dedicated) {
    const int wants_pads = f->length == 8 && broker_le32(f->payload + 4) == BROKER_PADS;
    if ((!wants_pads && f->length != 4) || broker_le32(f->payload) != BROKER_VERSION) return BROKER_E_FRAME;
    if (wants_pads && (!first || !game_client)) return BROKER_E_POLICY;
    *dedicated = wants_pads;
    return BROKER_OK;
}

/* ---- one client ---- */
static DWORD WINAPI client_thread(void *arg) {
    Client *cl = (Client *)arg;
    void *pads = NULL;
    int first = 1, controller_channel = 0;
    const int game_client = controller_game_process(cl->process);
    uint8_t *buf = (uint8_t *)malloc(BUF_CAP), *out = (uint8_t *)malloc(BROKER_PAYLOAD_MAX);
    while (buf && out) {
        BrokerFrame f;
        if (win_recv(cl->pipe, buf, BUF_CAP, 0, &f) != BROKER_PARSE_OK) break;   /* (gone, or a frame that broke the rules) */
        HANDLE given = NULL;
        int r;
        size_t n = 0;
        if (controller_channel != (f.type == BROKER_PADS)) {
            reply(cl->pipe, f.type, BROKER_E_POLICY, NULL, 0);
            break;
        }
        const int opening = first;
        first = 0;
        switch (f.type) {
        case BROKER_HELLO: {
            r = controller_greeting(&f, opening, game_client, &controller_channel);
            if (r != BROKER_OK) {
                reply(cl->pipe, f.type, r, NULL, 0);
                break;
            }
            uint8_t back[8];
            broker_put32(back, BROKER_VERSION);
            broker_put32(back + 4, (1u << BROKER_HELLO) | (1u << BROKER_OPEN) |
                                       (BROKER_HAS_NET ? 1u << BROKER_NET_CHANNEL : 0u) | (1u << BROKER_PERF_SEND) | (1u << BROKER_SAVE_DOWNLOAD) |
                                       (1u << BROKER_TRUST) | (game_client ? 1u << BROKER_PADS : 0u) |
                                       (bfw_root_count() ? 1u << BROKER_FILE : 0u));
            reply(cl->pipe, f.type, BROKER_OK, back, 8);
            break;
        }
        case BROKER_NET_CHANNEL:
            r = f.length ? BROKER_E_FRAME : net_channel(cl, &given);
            if (r == BROKER_OK) reply_handle(cl->pipe, f.type, given);
            else reply(cl->pipe, f.type, r, NULL, 0);
            break;
        case BROKER_PADS:
            r = hos_pad_broker_serve(&pads, f.payload, f.length, (BrokerPadSnapshot *)out);
            reply(cl->pipe, f.type, r, out, r == BROKER_OK ? offsetof(BrokerPadSnapshot, pads) +
                  ((BrokerPadSnapshot *)out)->count * sizeof(BrokerPadState) : 0);
            break;
        case BROKER_OPEN: reply(cl->pipe, f.type, open_thing(f.payload, f.length), NULL, 0); break;
        case BROKER_PERF_SEND:
            r = perf_send(cl, f.payload, f.length, out);
            reply(cl->pipe, f.type, r, out, r == BROKER_OK ? 4 : 0);
            break;
        case BROKER_SAVE_DOWNLOAD: {
            char dir[SBXW_PATH_MAX];
            int where = 0;
            dir[0] = 0;
            r = save_download(cl, f.payload, f.length, dir, sizeof dir, &where);
            n = r == BROKER_OK ? broker_download_reply_put(out, BROKER_PAYLOAD_MAX - 4, where, dir) : 0;
            reply(cl->pipe, f.type, r == BROKER_OK && !n ? BROKER_E_FAILED : r, out, n);
            break;
        }
        case BROKER_TRUST: reply(cl->pipe, f.type, trust_record(f.payload, f.length), NULL, 0); break;
        case BROKER_FILE:
            r = bfw_serve(cl->process, &file_rate, f.payload, f.length, out, BROKER_PAYLOAD_MAX, &n);
            reply(cl->pipe, f.type, r, out, n);
            if (r == BROKER_E_FRAME) goto gone;   /* (a request no Windows call makes: the channel is done) */
            break;
        default:   /* (BROKER_CHANNEL: a side channel connects by name; BROKER_DBUS_PROXY: Linux's bus) */
            reply(cl->pipe, f.type, f.length ? BROKER_E_FRAME : BROKER_E_POLICY, NULL, 0);
            break;
        }
    }
gone:
    hos_pad_broker_release(pads);
    free(buf), free(out);
    DisconnectNamedPipe(cl->pipe);   /* (no FlushFileBuffers: a client that stopped reading would hold this thread) */
    CloseHandle(cl->pipe), CloseHandle(cl->process);
    cl->pipe = cl->process = NULL;
    InterlockedExchange(&cl->live, 0);
    InterlockedDecrement(&live_clients);
    return 0;
}

/* Whether the client on this instance is the broker's: a process in its job whose token is in its AppContainer. Its process
   (for handles given to it) in *process */
static int client_is_ours(HANDLE pipe, HANDLE *process) {
    ULONG pid = 0;
    *process = NULL;
    if (!GetNamedPipeClientProcessId(pipe, &pid) || !pid) return 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_DUP_HANDLE, FALSE, pid);
    if (!p) return 0;
    BOOL in_job = FALSE;
    HANDLE token = NULL;
    int ours = IsProcessInJob(p, the_job, &in_job) && in_job && OpenProcessToken(p, TOKEN_QUERY, &token);
    if (ours) {
        uint8_t info[256];
        DWORD len = 0;
        const TOKEN_APPCONTAINER_INFORMATION *ac = (const TOKEN_APPCONTAINER_INFORMATION *)info;
        ours = GetTokenInformation(token, TokenAppContainerSid, info, sizeof info, &len) && ac->TokenAppContainer &&
               EqualSid(ac->TokenAppContainer, the_sid);
        CloseHandle(token);
    }
    if (!ours) return CloseHandle(p), 0;
    *process = p;
    return 1;
}
static HANDLE new_instance(int first) {
    return CreateNamedPipeW(pipe_wname, PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
                            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, CHANNELS_MAX + 1,
                            PIPE_BUF_BYTES, PIPE_BUF_BYTES, 0, &pipe_sa);
}
static DWORD WINAPI listen_thread(void *arg) {
    HANDLE next = (HANDLE)arg;   /* (the first instance, made before the game was started, so it finds the pipe there) */
    for (;;) {
        if (next == INVALID_HANDLE_VALUE) {
            next = new_instance(0);
            if (next == INVALID_HANDLE_VALUE) {
                Sleep(200);   /* (every instance taken: one is let go when its client goes) */
                continue;
            }
        }
        if (!ConnectNamedPipe(next, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(next), next = INVALID_HANDLE_VALUE;
            continue;
        }
        HANDLE process = NULL;
        int slot = -1;
        if (client_is_ours(next, &process))
            for (int i = 0; i < CHANNELS_MAX && slot < 0; i++)
                if (InterlockedCompareExchange(&clients[i].live, 1, 0) == 0) slot = i;
        if (slot < 0) {   /* (not ours, or too many: let go at once) */
            if (process) CloseHandle(process);
            DisconnectNamedPipe(next), CloseHandle(next), next = INVALID_HANDLE_VALUE;
            continue;
        }
        clients[slot].pipe = next, clients[slot].process = process;
        InterlockedExchange(&reached, 1);
        InterlockedIncrement(&live_clients);
        HANDLE t = CreateThread(NULL, 0, client_thread, &clients[slot], 0, NULL);
        if (t) CloseHandle(t);
        else {
            DisconnectNamedPipe(next), CloseHandle(next), CloseHandle(process);
            clients[slot].pipe = clients[slot].process = NULL;
            InterlockedExchange(&clients[slot].live, 0);
            InterlockedDecrement(&live_clients);
        }
        next = INVALID_HANDLE_VALUE;
    }
    return 0;
}

/* the folders and addresses this broker allows, from the game folder (read here, outside the container) */
static void read_policy(const char *game_dir) {
    static const char *const leaves[] = {"logs", "bug-reports"};
    /* (an organized folder's, #2708: its image in data\\, its logs and crash records in diagnostics\\) */
    char probe[SBXW_PATH_MAX + 32];
    snprintf(probe, sizeof probe, "%s\\data\\image.bin", game_dir);
    wchar_t *wp = wide_of(probe);
    const char *const in = wp && GetFileAttributesW(wp) != INVALID_FILE_ATTRIBUTES ? "diagnostics\\" : "";
    free(wp);
    for (int i = 0; i < 2; i++) {
        char path[SBXW_PATH_MAX + 16];
        snprintf(path, sizeof path, "%s\\%s%s", game_dir, in, leaves[i]);
        wchar_t *w = wide_of(path);
        int is_dir = 0;
        if (w) CreateDirectoryW(w, NULL);   /* (a root that is not there is no root, and nothing opens) */
        const HANDLE h = w ? real_path(w, roots[i], sizeof roots[i], &is_dir) : INVALID_HANDLE_VALUE;
        if (h == INVALID_HANDLE_VALUE || !is_dir) roots[i][0] = 0;
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        free(w);
    }
    char path[SBXW_PATH_MAX + 32];
    snprintf(path, sizeof path, "%s\\longshot_version.txt", game_dir);
    wchar_t *w = wide_of(path);
    HANDLE f = w ? CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    free(w);
    if (f == INVALID_HANDLE_VALUE) return;
    static char stamp[16 << 10];
    DWORD n = 0;
    ReadFile(f, stamp, sizeof stamp - 1, &n, NULL);
    CloseHandle(f);
    stamp[n] = 0;
    char issue[1024];
    if (!broker_stamp_address(stamp, "perf_reports", perf_reports, sizeof perf_reports)) perf_reports[0] = 0;
    if (broker_stamp_address(stamp, "crash_issue", issue, sizeof issue)) {
        issue[strcspn(issue, "?#")] = 0;
        snprintf(issue_prefix, sizeof issue_prefix, "%s", issue);
    }
}

int hos_broker_win_reached(void) { return InterlockedCompareExchange(&reached, 0, 0) != 0; }

int hos_broker_win_listen(const char *name, const char *user_sid, const char *container_sid, void **pipe) {
    char sddl[512];
    *pipe = INVALID_HANDLE_VALUE;
    if (!sbxw_pipe_name_ok(name) || !sbxw_pipe_sddl(sddl, sizeof sddl, user_sid, container_sid)) return 0;
    wchar_t *wsddl = wide_of(sddl);
    PSECURITY_DESCRIPTOR sd = NULL;
    const int made = wsddl && ConvertStringSecurityDescriptorToSecurityDescriptorW(wsddl, SDDL_REVISION_1, &sd, NULL);
    free(wsddl);
    if (!made) return 0;
    pipe_sa.nLength = sizeof pipe_sa, pipe_sa.lpSecurityDescriptor = sd, pipe_sa.bInheritHandle = FALSE;   /* (kept: every instance) */
    pipe_wname = wide_of(name);
    if (!pipe_wname) return 0;
    HANDLE h = new_instance(1);
    if (h == INVALID_HANDLE_VALUE) return 0;
    *pipe = h;
    return 1;
}

int hos_broker_win_serve(void *pipe, const char *name, void *job, void *game, const void *container_sid, const char *game_dir) {
    (void)name;
    the_job = (HANDLE)job, game_process = (HANDLE)game, the_sid = (PSID)container_sid;
    static int listening;   /* (a second serving, of a game started again on the same pipe and job, has its listener) */
    if (!listening) {
        read_policy(game_dir);
        bgr_roots_of_game(game_dir);   /* (the mods' manifests: read at each network grant, never taken from the game) */
        HANDLE t = CreateThread(NULL, 0, listen_thread, pipe, 0, NULL);
        if (t) CloseHandle(t), listening = 1;
    }
    /* (until every process of the job has gone (the game and a restart of it) and every client with them) */
    for (;;) {
        WaitForSingleObject((HANDLE)game, 250);
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION acct;
        const int asked = QueryInformationJobObject(the_job, JobObjectBasicAccountingInformation, &acct, sizeof acct, NULL);
        if ((!asked || acct.ActiveProcesses == 0) && InterlockedCompareExchange(&live_clients, 0, 0) == 0 &&
            WaitForSingleObject((HANDLE)game, 0) == WAIT_OBJECT_0)
            break;
    }
    DWORD code = 1;
    GetExitCodeProcess((HANDLE)game, &code);
#if BROKER_HAS_NET
    if (hos_broker_win_reached()) bnet_shutdown();   /* (a net channel still serving: its connections stopped, at most 2 s) */
#endif
    return (int)code;
}
#else
typedef int broker_windows_unused;   /* (Linux: host/broker.c) */
#endif
