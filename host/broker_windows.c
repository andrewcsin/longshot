/* (longshot, Windows) The network broker on Windows (broker.h, docs/dev/reference/sandbox.md#windows): the outer process of
   host/sandbox_windows.c's relaunch. The game started it, made it the AppContainer's broker and started itself again inside
   the container; this process stays outside, holds what the confined game may not, and ends with the confined game's exit
   code once every process of its job has ended. The messages are host/broker_frame.h's, one to a message of a message-mode
   named pipe; what Linux hands beside a message is a handle duplicated into the client (broker_frame.h says which).

   What it does is limited by what it takes, as Linux's (host/broker.c):
   - Discord: a stream (a byte-mode pipe pair, one end in the client) relayed frame by frame to \\.\pipe\discord-ipc-N, the
     game's side checked (the handshake and SET_ACTIVITY only), at most 2;
   - a crash report: to the crash_reports= address of the game folder's longshot_version.txt, read here before the game was
     started (never an address a client names), https only, no redirect, with the system's curl.exe; the file is the one the
     request names, opened as the client (impersonated), a plain file of at most 8 MiB, 3 a run, one at a time;
   - opening: https links under the crash window's issue address and Longshot's pages; folders and .txt/.json/.log files
     under the game folder's logs\ and bug-reports\, links followed first; at most one a second (ShellExecuteW);
   - mods' network: a message-mode pipe pair on which host/broker_net.c's engine is served on a thread of its own (WinHTTP),
     one at a time;
   - a performance summary: to the perf_reports= address of the stamp, as the crash report (https only, no redirect, the
     system's curl.exe), the file named by its path and opened as the client, a plain file of at most 1 MiB, one at a time,
     64 a run; asked on a second connection of the client's (its side channel), so its wait never holds the game's;
   - a download (the Insert menu's Save my pipeline list): a file the client wrote in its own temp folder, opened as the
     client, at most 64 MiB, copied under a name of Longshot's (longshot-<...>.zip) into the player's Downloads folder
     (the shell's, else the profile folder) as <name>.new made fresh, never through a link, then renamed; the folder then
     opened when asked; one every 2 s and 16 a run.
   The session bus's filter is Linux's (BROKER_DBUS_PROXY is not served: hos_broker_dbus_proxy says
   HOS_BROKER_NOT_ON_WINDOWS), and so is the systemd scope.
   Only a client in this broker's AppContainer and its job is served: the pipe's DACL names the container's SID alone, and
   each client's process is checked again when it connects (its token's AppContainer SID, IsProcessInJob).

   The client's side (the confined game, its crash window's helper) is here too: hos_broker_launch connects to the pipe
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
#include "broker_net.h"
#include "hos_crash_dialog.h"   /* (hos_crash_stamp_address: the stamp read as the crash window reads it) */
#include "sandbox_win_plan.h"

#define CHANNELS_MAX 8
#define STREAMS_MAX 2
#define CURL_OUT_MAX (64u << 10)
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

/* =============================== the client's side: the confined game, its crash window's helper =============================== */
static HANDLE chan = INVALID_HANDLE_VALUE;
static SRWLOCK chan_lock = SRWLOCK_INIT;
static int adopted;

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
    if (c != INVALID_HANDLE_VALUE && win_send(c, type, payload, n)) {
        static uint8_t buf[BUF_CAP];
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
            if (win_recv(c, buf, sizeof buf, 1, &f) != BROKER_PARSE_OK || f.type != (type | BROKER_REPLY) || f.length < 4) {
                drop_in(cp);
                break;
            }
            r = (int)broker_le32(f.payload);
            const size_t data = f.length - 4;
            if (out && out_n) {
                const size_t k = data < out_cap ? data : out_cap;
                memcpy(out, f.payload + 4, k);
                *out_n = k;
            }
            break;
        }
    } else if (c != INVALID_HANDLE_VALUE) {
        drop_in(cp);
    }
    ReleaseSRWLockExclusive(lk);
    return r;
}
static int request(uint16_t type, const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n, int timeout_ms) {
    return request_in(&chan, &chan_lock, type, payload, n, out, out_cap, out_n, timeout_ms);
}

/* A new connection to the pipe LONGSHOT_BROKER_PIPE names, greeted (BROKER_HELLO) on *cp under lk: 1 */
static int connect_pipe(HANDLE *cp, SRWLOCK *lk) {
    const char *name = getenv("LONGSHOT_BROKER_PIPE");
    if (!sbxw_pipe_name_ok(name)) return 0;
    wchar_t *w = wide_of(name);
    if (!w) return 0;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 3 && h == INVALID_HANDLE_VALUE; tries++) {
        /* (SECURITY_IMPERSONATION: the broker opens the crash report as this process, so it reads only what this one can) */
        h = CreateFileW(w, CLIENT_ACCESS, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IMPERSONATION, NULL);
        if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(w, 2000);
        else if (h == INVALID_HANDLE_VALUE) break;
    }
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(h, &mode, NULL, NULL)) return CloseHandle(h), 0;
    InterlockedExchangePointer((PVOID *)cp, h);
    uint8_t v[4], back[8];
    size_t n = 0;
    broker_put32(v, BROKER_VERSION);
    if (request_in(cp, lk, BROKER_HELLO, v, 4, back, sizeof back, &n, 3000) != BROKER_OK || n < 4 ||
        broker_le32(back) != BROKER_VERSION) {
        drop_in(cp);
        return 0;
    }
    return 1;
}
/* the game's channel: connected and greeted once */
static int connect_env_pipe(void) { return hos_broker_running() || connect_pipe(&chan, &chan_lock); }

/* The side channel: a second connection of this process's, made at its first use, for the requests that wait for the
   network (a performance summary's send), so the game's own channel is never held while they do (as Linux's side_request) */
static HANDLE side = INVALID_HANDLE_VALUE;
static SRWLOCK side_lock = SRWLOCK_INIT, side_make = SRWLOCK_INIT;
static int side_request(uint16_t type, const void *payload, size_t n, void *out, size_t out_cap, size_t *out_n, int timeout_ms) {
    AcquireSRWLockExclusive(&side_make);
    if (InterlockedCompareExchangePointer((PVOID *)&side, NULL, NULL) == INVALID_HANDLE_VALUE) connect_pipe(&side, &side_lock);
    ReleaseSRWLockExclusive(&side_make);
    return request_in(&side, &side_lock, type, payload, n, out, out_cap, out_n, timeout_ms);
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

// doc: docs/dev/reference/architecture.md#the-process-sandbox
int hos_broker_launch(const char *game_dir) {
    (void)game_dir;   /* (the broker is the outer process, started already: this only connects to it) */
    if (!connect_env_pipe()) return 0;
    adopted = 1;
    return 1;
}
int hos_broker_main(int argc, char **argv) { (void)argc, (void)argv; return -1; }   /* (no `--broker` process on Windows) */
int hos_broker_from_env(void) { return connect_env_pipe() ? 0 : -1; }
int hos_broker_child_channel(void) { return -1; }   /* (a child connects to the pipe by its name, which it inherits) */
char **hos_broker_exec_env(char **envp) { return envp; }
int hos_broker_own_scope(void) { return -1; }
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
int hos_broker_discord_open(int index) {
    if (index < 0 || index > 9 || !hos_broker_running()) return -1;
    const uint8_t i = (uint8_t)index;
    return handle_reply(BROKER_DISCORD_OPEN, &i, 1, 3000);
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
int hos_broker_crash_send(const char *path, char **body) {
    if (body) *body = NULL;
    if (!hos_broker_running()) return -1;
    char *full = path ? whole_path(path) : NULL;
    if (!full) return 0;
    static uint8_t out[BROKER_PAYLOAD_MAX];
    size_t n = 0;
    const int r = request(BROKER_CRASH_SEND, full, strlen(full), out, sizeof out, &n, 45000);
    free(full);
    if (r != BROKER_OK || n < 4) return r < 0 ? -1 : 0;
    const int status = (int)broker_le32(out);
    if (body) {
        *body = (char *)malloc(n - 4 + 1);
        if (*body) memcpy(*body, out + 4, n - 4), (*body)[n - 4] = 0;
    }
    return status;
}

/* ===================================================== the broker ===================================================== */
typedef struct {
    HANDLE pipe, process;   /* the client's instance of the pipe, its process (to duplicate handles into) */
    volatile LONG live;
} Client;

static Client clients[CHANNELS_MAX];
static volatile LONG live_clients, live_streams, live_net, sending, sends, perf_sending, perf_sends;
static SECURITY_ATTRIBUTES pipe_sa;
static wchar_t *pipe_wname;
static HANDLE the_job;
static PSID the_sid;
static char pinned_id[24];
static SRWLOCK pin_lock = SRWLOCK_INIT;
static ULONGLONG opened_at;
static SRWLOCK open_lock = SRWLOCK_INIT;
static char reports[1024], perf_reports[1024], issue_prefix[1024], roots[2][SBXW_PATH_MAX];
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

/* A connected pair of pipe ends, the second for the client: a pipe of a name no one else knows, one instance, its DACL the
   default (this user's), connected here at once. message: message mode (a channel), else bytes (Discord's stream) */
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

/* ---- Discord ---- */
typedef struct {
    HANDLE game, discord;
    BrokerDiscordReader from_game, from_discord;
} Stream;
static int pipe_write_all(HANDLE h, const uint8_t *p, size_t n) {
    while (n) {
        DWORD w = 0;
        if (!WriteFile(h, p, (DWORD)(n > 65536 ? 65536 : n), &w, NULL) || !w) return 0;
        p += w, n -= w;
    }
    return 1;
}
/* what is waiting on one side, passed on frame by frame: 0 when the stream is to close */
static int stream_pump(Stream *s, int from_game, int *moved) {
    HANDLE from = from_game ? s->game : s->discord, to = from_game ? s->discord : s->game;
    BrokerDiscordReader *r = from_game ? &s->from_game : &s->from_discord;
    DWORD avail = 0;
    if (!PeekNamedPipe(from, NULL, 0, NULL, &avail, NULL)) return 0;
    if (!avail) return 1;
    uint8_t chunk[4096];
    DWORD got = 0;
    if (!ReadFile(from, chunk, avail < sizeof chunk ? avail : (DWORD)sizeof chunk, &got, NULL) || !got) return 0;
    *moved = 1;
    size_t at = 0;
    while (at < got) {
        int done = 0;
        at += broker_discord_feed(r, chunk + at, got - at, &done);
        if (done < 0) return 0;
        if (!done) continue;
        AcquireSRWLockExclusive(&pin_lock);
        const int pass = broker_discord_check(from_game, r->op, r->body, r->len, pinned_id) == BROKER_DISCORD_PASS;
        ReleaseSRWLockExclusive(&pin_lock);
        if (!pass || !pipe_write_all(to, r->head, 8) || !pipe_write_all(to, r->body, r->len)) return 0;
        broker_discord_next(r);
    }
    return 1;
}
static DWORD WINAPI stream_thread(void *arg) {
    Stream *s = (Stream *)arg;
    for (;;) {
        int moved = 0;
        if (!stream_pump(s, 1, &moved) || !stream_pump(s, 0, &moved)) break;
        if (!moved) Sleep(10);   /* (as host/discord_rpc.c reads it: a few frames a minute) */
    }
    CloseHandle(s->game), CloseHandle(s->discord);
    free(s->from_game.body), free(s->from_discord.body), free(s);
    InterlockedDecrement(&live_streams);
    return 0;
}
static int discord_open(Client *cl, int index, HANDLE *in_client) {
    if (InterlockedIncrement(&live_streams) > STREAMS_MAX) return InterlockedDecrement(&live_streams), BROKER_E_BUSY;
    wchar_t name[48];
    _snwprintf(name, 48, L"\\\\.\\pipe\\discord-ipc-%d", index);
    name[47] = 0;
    /* (identification only, as host/discord_rpc.c: another program that made a pipe of this name cannot act as the broker) */
    HANDLE d = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
    if (d == INVALID_HANDLE_VALUE) return InterlockedDecrement(&live_streams), BROKER_E_NONE;
    Stream *s = (Stream *)calloc(1, sizeof *s);
    HANDLE theirs = NULL;
    if (s) s->from_game.body = (uint8_t *)malloc(BROKER_DISCORD_FRAME_MAX), s->from_discord.body = (uint8_t *)malloc(BROKER_DISCORD_FRAME_MAX);
    if (!s || !s->from_game.body || !s->from_discord.body || !pipe_pair(&s->game, &theirs, 0, PIPE_BUF_BYTES)) {
        if (s) free(s->from_game.body), free(s->from_discord.body), free(s);
        CloseHandle(d);
        InterlockedDecrement(&live_streams);
        return BROKER_E_FAILED;
    }
    s->discord = d;
    *in_client = give(cl, theirs);
    HANDLE t = *in_client ? CreateThread(NULL, 0, stream_thread, s, 0, NULL) : NULL;
    if (!t) {
        CloseHandle(s->game), CloseHandle(d);
        free(s->from_game.body), free(s->from_discord.body), free(s);
        InterlockedDecrement(&live_streams);
        return BROKER_E_FAILED;
    }
    CloseHandle(t);
    return BROKER_OK;
}

/* ---- mods' network ---- */
static DWORD WINAPI net_thread(void *arg) {
    broker_net_serve_handle(arg);   /* (until the game closes its end: host/broker_net.c; it closes this one) */
    InterlockedDecrement(&live_net);
    return 0;
}
static int net_channel(Client *cl, HANDLE *in_client) {
    if (InterlockedIncrement(&live_net) > 1) return InterlockedDecrement(&live_net), BROKER_E_BUSY;
    HANDLE mine, theirs;
    if (!bnet_available() || !pipe_pair(&mine, &theirs, 1, NET_PIPE_BYTES)) return InterlockedDecrement(&live_net), BROKER_E_NONE;
    *in_client = give(cl, theirs);
    HANDLE t = *in_client ? CreateThread(NULL, 0, net_thread, mine, 0, NULL) : NULL;
    if (!t) return CloseHandle(mine), InterlockedDecrement(&live_net), BROKER_E_FAILED;
    CloseHandle(t);
    return BROKER_OK;
}

/* ---- opening a link or a folder ---- */
/* a path made whole and real (links followed): 1 with real (UTF-8, its \\?\ dropped) and *is_dir */
static int real_path(const wchar_t *w, char *real, size_t cap, int *is_dir) {
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    wchar_t full[MAX_PATH * 4];
    BY_HANDLE_FILE_INFORMATION info;
    const DWORD n = GetFinalPathNameByHandleW(h, full, MAX_PATH * 4, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    const int have = GetFileInformationByHandle(h, &info);
    CloseHandle(h);
    if (!n || n >= MAX_PATH * 4 || !have) return 0;
    char *u = utf8_of(full);
    const char *p = u && !strncmp(u, "\\\\?\\", 4) ? u + 4 : u;
    const int ok = p && strlen(p) < cap;
    if (ok) snprintf(real, cap, "%s", p);
    free(u);
    *is_dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return ok;
}
static int open_thing(const uint8_t *what, size_t n) {
    char text[BROKER_URL_MAX + 1];
    if (!n || n > BROKER_URL_MAX || memchr(what, 0, n)) return BROKER_E_FRAME;
    memcpy(text, what, n);
    text[n] = 0;
    char target[SBXW_PATH_MAX + BROKER_URL_MAX];
    if (!strncmp(text, "https://", 8)) {
        const char *prefixes[] = {issue_prefix, longshot_pages};
        if (!broker_url_allowed(text, n, prefixes, 2)) return BROKER_E_POLICY;
        snprintf(target, sizeof target, "%s", text);
    } else {
        wchar_t *w = wide_of(text);
        int is_dir = 0;
        const char *root_list[] = {roots[0], roots[1]};
        const int ok = w && real_path(w, target, SBXW_PATH_MAX, &is_dir) && broker_win_path_allowed(target, is_dir, root_list, 2);
        free(w);
        if (!ok) return BROKER_E_POLICY;
    }
    AcquireSRWLockExclusive(&open_lock);
    const ULONGLONG t = GetTickCount64();
    const int busy = opened_at && t - opened_at < 1000;
    if (!busy) opened_at = t;
    ReleaseSRWLockExclusive(&open_lock);
    if (busy) return BROKER_E_BUSY;
    wchar_t *w = wide_of(target);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const int ok = w && (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
    free(w);
    return ok ? BROKER_OK : BROKER_E_FAILED;
}

/* ---- sending a crash report ---- */
/* the report the client names, opened as the client: its handle (inheritable, for curl's input), or INVALID_HANDLE_VALUE */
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

static int crash_send(Client *cl, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *out_n) {
    *out_n = 0;
    int regular = 0;
    long long size = 0;
    if (!n || n >= SBXW_PATH_MAX || memchr(payload, 0, n)) return BROKER_E_FRAME;
    HANDLE f = client_file(cl, payload, n, &regular, &size);
    const int busy = InterlockedCompareExchange(&sending, 1, 0) != 0;
    int allowed = broker_report_allowed(regular, size, reports[0] != 0 && broker_url_clean(reports, strlen(reports)), busy,
                                        (int)sends);
    wchar_t curl[MAX_PATH + 16];
    if (allowed == BROKER_OK && !system_curl(curl, sizeof curl / sizeof *curl)) allowed = BROKER_E_NONE;
    if (allowed != BROKER_OK) {
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        if (!busy) InterlockedExchange(&sending, 0);
        return allowed;
    }
    InterlockedIncrement(&sends);
    /* (as the crash window does: no redirect followed, at most 25 s, --disable first so no _curlrc of the player's adds a proxy,
       --insecure or an output of its own; the body and then the status on stdout. The address is the stamp's, checked for
       quotes, spaces and control characters by broker_url_clean, so it goes in quotes as it is) */
    char line[2048];
    snprintf(line, sizeof line,
             "curl.exe --disable --silent --show-error --max-time 25 --connect-timeout 10 --proto =https "
             "--header \"Content-Type: application/json\" --user-agent longshot-crash-report --data-binary @- --output - "
             "--write-out \"\\n@@status %%{http_code}\" \"%s\"", reports);
    char *buf = (char *)malloc(CURL_OUT_MAX);
    size_t got = 0;
    int result = BROKER_E_FAILED;
    if (buf && run_curl(curl, line, f, buf, CURL_OUT_MAX, &got, 35000)) {
        size_t body = 0;
        const int status = broker_curl_status(buf, got, &body);
        broker_put32(out, (uint32_t)status);
        if (body > cap - 4) body = cap - 4;
        if (body) memcpy(out + 4, buf, body);
        *out_n = 4 + body;
        result = status ? BROKER_OK : BROKER_E_FAILED;
    }
    free(buf);
    CloseHandle(f);
    InterlockedExchange(&sending, 0);
    return result;
}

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
    if (busy || !downloads_dir(dir, cap, wdir, MAX_PATH * 4, where)) {
        CloseHandle(f);
        return busy ? BROKER_E_BUSY : BROKER_E_NONE;
    }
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

/* ---- one client ---- */
static DWORD WINAPI client_thread(void *arg) {
    Client *cl = (Client *)arg;
    uint8_t *buf = (uint8_t *)malloc(BUF_CAP), *out = (uint8_t *)malloc(BROKER_PAYLOAD_MAX);
    while (buf && out) {
        BrokerFrame f;
        if (win_recv(cl->pipe, buf, BUF_CAP, 0, &f) != BROKER_PARSE_OK) break;   /* (gone, or a frame that broke the rules) */
        HANDLE given = NULL;
        int r;
        size_t n = 0;
        switch (f.type) {
        case BROKER_HELLO: {
            uint8_t back[8];
            broker_put32(back, BROKER_VERSION);
            broker_put32(back + 4, (1u << BROKER_HELLO) | (1u << BROKER_DISCORD_OPEN) | (1u << BROKER_OPEN) | (1u << BROKER_CRASH_SEND) |
                                       (1u << BROKER_NET_CHANNEL) | (1u << BROKER_PERF_SEND) | (1u << BROKER_SAVE_DOWNLOAD));
            reply(cl->pipe, f.type, f.length == 4 && broker_le32(f.payload) == BROKER_VERSION ? BROKER_OK : BROKER_E_FRAME, back, 8);
            break;
        }
        case BROKER_DISCORD_OPEN:
            r = f.length == 1 && f.payload[0] <= 9 ? discord_open(cl, f.payload[0], &given) : BROKER_E_FRAME;
            if (r == BROKER_OK) reply_handle(cl->pipe, f.type, given);
            else reply(cl->pipe, f.type, r, NULL, 0);
            break;
        case BROKER_NET_CHANNEL:
            r = f.length ? BROKER_E_FRAME : net_channel(cl, &given);
            if (r == BROKER_OK) reply_handle(cl->pipe, f.type, given);
            else reply(cl->pipe, f.type, r, NULL, 0);
            break;
        case BROKER_OPEN: reply(cl->pipe, f.type, open_thing(f.payload, f.length), NULL, 0); break;
        case BROKER_CRASH_SEND:
            r = crash_send(cl, f.payload, f.length, out, BROKER_PAYLOAD_MAX - 4, &n);
            reply(cl->pipe, f.type, r, out, n);
            break;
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
        default:   /* (BROKER_CHANNEL: a child connects by name; BROKER_OWN_SCOPE: systemd's; BROKER_DBUS_PROXY: Linux's bus) */
            reply(cl->pipe, f.type, f.length ? BROKER_E_FRAME : BROKER_E_POLICY, NULL, 0);
            break;
        }
    }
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
    for (int i = 0; i < 2; i++) {
        char path[SBXW_PATH_MAX + 16];
        snprintf(path, sizeof path, "%s\\%s", game_dir, leaves[i]);
        wchar_t *w = wide_of(path);
        int is_dir = 0;
        if (w) CreateDirectoryW(w, NULL);   /* (a root that is not there is no root, and nothing opens) */
        if (!w || !real_path(w, roots[i], sizeof roots[i], &is_dir) || !is_dir) roots[i][0] = 0;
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
    if (!hos_crash_stamp_address(stamp, "crash_reports", reports, sizeof reports)) reports[0] = 0;
    if (!hos_crash_stamp_address(stamp, "perf_reports", perf_reports, sizeof perf_reports)) perf_reports[0] = 0;
    if (hos_crash_stamp_address(stamp, "crash_issue", issue, sizeof issue)) {
        issue[strcspn(issue, "?#")] = 0;
        snprintf(issue_prefix, sizeof issue_prefix, "%s", issue);
    }
}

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
    the_job = (HANDLE)job, the_sid = (PSID)container_sid;
    read_policy(game_dir);
    HANDLE t = CreateThread(NULL, 0, listen_thread, pipe, 0, NULL);
    if (t) CloseHandle(t);
    /* (until every process of the job has gone (the game, a restart of it, its crash window) and every client with them) */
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
    bnet_shutdown();   /* (a net channel still serving: its connections stopped, at most 2 s) */
    return (int)code;
}
#else
typedef int broker_windows_unused;   /* (Linux: host/broker.c) */
#endif
