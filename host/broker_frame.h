/* (longshot) The network broker's messages (host/broker.c, docs/dev/reference/sandbox.md#the-broker), as plain C: their framing with its
   limits, the checks on the Discord frames it passes on, and its rule for what it opens in the browser or the file manager.
   tests/test_broker_frame.py builds this header alone and gives it malformed, oversized and hostile frames.

   A message is one datagram of a SOCK_SEQPACKET socket pair: an 8-byte header, then at most BROKER_PAYLOAD_MAX bytes.
     u16 type   (a request's; its reply has BROKER_REPLY set)
     u16 flags  (0: anything else is refused, so a later version can use them)
     u32 length (the payload's, which must be exactly what follows)
   little-endian. A reply's payload starts with an i32 result (0 done, else a BROKER_E_*), then what the request asked for.
   A file descriptor travels beside a message (SCM_RIGHTS), never in it: the payload of the crash report, a Discord stream, a
   new channel. A peer that sends a frame that breaks these rules loses its channel: the broker answers nothing more on it.

   Windows (host/broker_windows.c): a message is one message of a message-mode named pipe, framed the same. Nothing travels
   beside it, so what Linux hands beside a message goes another way: a stream or a channel the broker made is duplicated into
   the client's process (DuplicateHandle) and its value is the reply's data after the result, a u64 (broker_handle_put);
   the crash report and a performance summary are named by their path, the request's payload, and the broker opens them as
   the client (impersonating it, so it reads only what the confined game could); a download is a file the client wrote in
   its own temp folder, named the same way after the request's show and name (broker_win_download_put); a child process
   connects to the pipe itself, by the name in LONGSHOT_BROKER_PIPE, so BROKER_CHANNEL is not served there. The session
   bus's filter (BROKER_DBUS_PROXY) is Linux's: Windows has no session bus. */
#pragma once

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* (struct ucred; the host is built with -D_GNU_SOURCE on Linux, and the tests too) */
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "json_keys.h"

#define BROKER_VERSION 1u
#define BROKER_HEADER 8u
#define BROKER_PAYLOAD_MAX (16u << 10)    /* (16 KiB: a URL, a Discord answer; a crash report goes as a file) */
#define BROKER_REPLY 0x8000u
#define BROKER_URL_MAX 4096u
#define BROKER_DISCORD_FRAME_MAX (64u << 10)   /* (one Discord frame either way: discord_rpc.c's are under 2 KB) */
#define BROKER_DISCORD_OUT_JSON_MAX (16u << 10)

enum {
    BROKER_HELLO = 1,          /* u32 version -> u32 version, u32 what this broker does (1 << type for each type it takes) */
    BROKER_CHANNEL = 2,        /* -> a new channel (fd), for a child process such as the crash window's helper */
    BROKER_DISCORD_OPEN = 3,   /* u8 index 0..9 -> a stream (fd) the broker relays to Discord's discord-ipc-<index> */
    BROKER_OPEN = 4,           /* a URL or a path -> opened in the browser or the file manager, when the rule allows it */
    BROKER_CRASH_SEND = 5,     /* the report (fd, a plain file) -> i32 HTTP status, the answer's body */
    BROKER_OWN_SCOPE = 6,      /* -> the caller (by its socket's credentials) and the broker into a systemd scope of their own */
    BROKER_NET_CHANNEL = 7,    /* (the game's channel only, one at a time) -> a channel (fd; Windows: a handle) of mods' network
                                  engine, served by host/broker_net.c's broker_net_serve (broker_net_serve_handle) on a thread
                                  of the broker's (host/broker_net_frame.h, docs/dev/reference/broker-net.md) */
    BROKER_DBUS_PROXY = 8,     /* (the game's channel only) -> the path of the broker's filtered session bus socket
                                  (host/broker_dbus.c), the same at every ask; BROKER_E_NONE when there is no bus */
    BROKER_PERF_SEND = 9,      /* a performance summary (fd, a plain file; Windows: its path) -> i32 HTTP status; to the
                                  stamp's perf_reports= */
    BROKER_SAVE_DOWNLOAD = 10, /* u8 show, the file's name; the file (fd; Windows: broker_win_download_put) -> u8 where (0
                                  Downloads, 1 the home folder), u8 0, the folder it was saved in: copied there, the folder
                                  opened when show (broker_download_reply_put) */
    BROKER_TYPE_LAST = 10,
};
enum {
    BROKER_OK = 0,
    BROKER_E_FRAME = 1,     /* the frame broke the rules */
    BROKER_E_POLICY = 2,    /* not allowed */
    BROKER_E_NONE = 3,      /* nothing there (no Discord client, no address to send to) */
    BROKER_E_BUSY = 4,      /* a limit reached: too many channels, streams or sends */
    BROKER_E_FAILED = 5,    /* tried, and it failed */
};
enum {   /* what broker_frame_parse says of a datagram */
    BROKER_PARSE_OK = 0,
    BROKER_PARSE_SHORT = -1,      /* less than a header */
    BROKER_PARSE_OVERSIZE = -2,   /* a length over BROKER_PAYLOAD_MAX, or a datagram cut (MSG_TRUNC) */
    BROKER_PARSE_LENGTH = -3,     /* the length is not what came */
    BROKER_PARSE_FLAGS = -4,      /* flags not 0 */
    BROKER_PARSE_TYPE = -5,       /* a type this version does not know */
};

typedef struct {
    uint16_t type, flags;
    uint32_t length;
    const uint8_t *payload;
} BrokerFrame;

static inline uint32_t broker_le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void broker_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }

/* n bytes received (truncated: the datagram was longer than the buffer). replies: whether replies are what this side takes */
static inline int broker_frame_parse(const uint8_t *buf, size_t n, int truncated, int replies, BrokerFrame *f) {
    memset(f, 0, sizeof *f);
    if (truncated) return BROKER_PARSE_OVERSIZE;
    if (n < BROKER_HEADER) return BROKER_PARSE_SHORT;
    f->type = (uint16_t)(buf[0] | buf[1] << 8);
    f->flags = (uint16_t)(buf[2] | buf[3] << 8);
    f->length = broker_le32(buf + 4);
    if (f->length > BROKER_PAYLOAD_MAX || n > BROKER_HEADER + BROKER_PAYLOAD_MAX) return BROKER_PARSE_OVERSIZE;
    if (n - BROKER_HEADER != f->length) return BROKER_PARSE_LENGTH;
    if (f->flags) return BROKER_PARSE_FLAGS;
    const unsigned base = f->type & ~BROKER_REPLY;
    if (!!(f->type & BROKER_REPLY) != !!replies || base < 1 || base > BROKER_TYPE_LAST) return BROKER_PARSE_TYPE;
    f->payload = buf + BROKER_HEADER;
    return BROKER_PARSE_OK;
}
/* a frame into out (cap): its size, 0 when the payload is over the limit or out too small */
static inline size_t broker_frame_put(uint8_t *out, size_t cap, uint16_t type, const void *payload, size_t n) {
    if (n > BROKER_PAYLOAD_MAX || cap < BROKER_HEADER + n) return 0;
    out[0] = (uint8_t)type, out[1] = (uint8_t)(type >> 8), out[2] = out[3] = 0;
    broker_put32(out + 4, (uint32_t)n);
    if (n) memcpy(out + BROKER_HEADER, payload, n);
    return BROKER_HEADER + n;
}

/* ---- Discord: what the broker passes on ----
   Discord's IPC frame: <opcode u32 LE><length u32 LE><JSON>; Handshake 0, Frame 1, Close 2, Ping 3, Pong 4 (host/discord_rpc.c).
   To Discord the game may send the handshake ({"v":1,"client_id":"<digits>"}), SET_ACTIVITY and nothing else of the RPC's
   commands, a Pong and a Close. From Discord anything comes back, a frame at a time and within the size. */
enum { BROKER_DISCORD_HANDSHAKE = 0, BROKER_DISCORD_FRAME = 1, BROKER_DISCORD_CLOSE = 2, BROKER_DISCORD_PING = 3, BROKER_DISCORD_PONG = 4 };
enum { BROKER_DISCORD_PASS = 0, BROKER_DISCORD_BAD_OP = 1, BROKER_DISCORD_TOO_BIG = 2, BROKER_DISCORD_BAD_HANDSHAKE = 3,
       BROKER_DISCORD_NOT_ACTIVITY = 4 };

/* The handshake's application id: {"v":1,"client_id":"<1 to 20 digits>"} and nothing else (each key once, by any
   spelling of it): 1 with the id in id (21 bytes), 0 not a handshake the game sends */
static inline int broker_discord_handshake_id(const uint8_t *json, uint32_t len, char *id) {
    JsonKey keys[4];
    int v = -1, c = -1;
    const int n = json_top((const char *)json, len, keys, 4);
    if (n != 2 || json_key_count((const char *)json, len, "v", keys, 4, &v) != 1 ||
        json_key_count((const char *)json, len, "client_id", keys, 4, &c) != 1)
        return 0;
    if (keys[v].kind != JSON_NUMBER || keys[v].value_len != 1 || keys[v].value[0] != '1') return 0;
    const size_t k = strlen(keys[c].text);
    if (keys[c].kind != JSON_STRING || keys[c].text_long || k < 1 || k > 20) return 0;
    for (size_t i = 0; i < k; i++)
        if (keys[c].text[i] < '0' || keys[c].text[i] > '9') return 0;
    memcpy(id, keys[c].text, k + 1);
    return 1;
}
/* A frame from the game: SET_ACTIVITY and no other of Discord's commands. The JSON is checked whole: one object, its
   "cmd" once whatever its spelling ("cmd" is "cmd" to Discord's parser), and that the string SET_ACTIVITY */
static inline int broker_discord_activity(const uint8_t *json, uint32_t len) {
    JsonKey keys[16];
    int at = -1;
    if (json_key_count((const char *)json, len, "cmd", keys, 16, &at) != 1) return 0;
    return keys[at].kind == JSON_STRING && !keys[at].text_long && !strcmp(keys[at].text, "SET_ACTIVITY");
}
/* pinned: the application id of this broker's first handshake ("" none yet: it becomes the one), so a game taken over
   cannot speak as another application */
static inline int broker_discord_check(int to_discord, uint32_t op, const uint8_t *json, uint32_t len, char *pinned) {
    if (op > BROKER_DISCORD_PONG) return BROKER_DISCORD_BAD_OP;
    if (len > (to_discord ? BROKER_DISCORD_OUT_JSON_MAX : BROKER_DISCORD_FRAME_MAX)) return BROKER_DISCORD_TOO_BIG;
    if (!to_discord) return BROKER_DISCORD_PASS;
    if (op == BROKER_DISCORD_PING) return BROKER_DISCORD_BAD_OP;   /* (the game answers Pings; it does not send them) */
    if (op == BROKER_DISCORD_HANDSHAKE) {
        char id[24];
        if (!broker_discord_handshake_id(json, len, id)) return BROKER_DISCORD_BAD_HANDSHAKE;
        if (pinned && pinned[0] && strcmp(pinned, id)) return BROKER_DISCORD_BAD_HANDSHAKE;
        if (pinned && !pinned[0]) memcpy(pinned, id, strlen(id) + 1);
        return BROKER_DISCORD_PASS;
    }
    if (op == BROKER_DISCORD_FRAME) return broker_discord_activity(json, len) ? BROKER_DISCORD_PASS : BROKER_DISCORD_NOT_ACTIVITY;
    return BROKER_DISCORD_PASS;   /* (Close, Pong) */
}

/* A stream's frames one at a time: bytes go in as they come (broker_discord_feed), a whole frame comes out. The broker keeps
   one for each side of each stream */
typedef struct {
    uint8_t head[8];
    uint32_t got_head, parsed, op, len, got;
    uint8_t *body;   /* (BROKER_DISCORD_FRAME_MAX bytes, the caller's) */
} BrokerDiscordReader;
/* takes from data (n bytes) until a frame is whole: the bytes taken; *done 1 when a frame is whole (reader's op, len, body),
   -1 when its header names a frame too long (the stream is to be closed) */
static inline size_t broker_discord_feed(BrokerDiscordReader *r, const uint8_t *data, size_t n, int *done) {
    size_t used = 0;
    *done = 0;
    while (used < n && r->got_head < 8) r->head[r->got_head++] = data[used++];
    if (r->got_head < 8) return used;
    if (!r->parsed) {   /* (the header just completed) */
        r->op = broker_le32(r->head), r->len = broker_le32(r->head + 4), r->parsed = 1;
        if (r->len > BROKER_DISCORD_FRAME_MAX) return *done = -1, used;
    }
    size_t want = r->len - r->got;
    if (want > n - used) want = n - used;
    memcpy(r->body + r->got, data + used, want);
    r->got += (uint32_t)want, used += want;
    if (r->got == r->len) *done = 1;
    return used;
}
static inline void broker_discord_next(BrokerDiscordReader *r) { r->got_head = r->parsed = r->op = r->len = r->got = 0; }

/* ---- what the broker opens ----
   A URL: https only, and only under one of the prefixes the broker was given (the crash window's issue form, from the game
   folder's longshot_version.txt, read by the broker before the game was confined; Longshot's own pages). The prefix must end
   at a '/' or the URL's end, so https://example.org.evil/ is not https://example.org's. No control characters, no spaces,
   no quotes, at most BROKER_URL_MAX bytes.
   A local path (already made whole and real by the broker, links followed): a folder, or a .txt/.json/.log file, under one of
   the folders allowed (the game folder's logs/ and bug-reports/). Never anything else: xdg-open would run a program for a
   .desktop file or a script */
static inline int broker_url_clean(const char *s, size_t n) {
    if (!n || n > BROKER_URL_MAX) return 0;
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x21 || c == 0x7f || c == '"' || c == '\'' || c == '\\' || c == '`' || c == '<' || c == '>') return 0;
    }
    return 1;
}
static inline int broker_url_allowed(const char *url, size_t n, const char *const *prefixes, int nprefixes) {
    if (!broker_url_clean(url, n) || n < 9 || memcmp(url, "https://", 8)) return 0;
    for (int i = 0; i < nprefixes; i++) {
        const char *p = prefixes[i];
        const size_t k = p ? strlen(p) : 0;
        if (k < 9 || memcmp(p, "https://", 8) || k > n || memcmp(url, p, k)) continue;
        if (p[k - 1] == '/' || n == k || url[k] == '/' || url[k] == '?' || url[k] == '#') return 1;
    }
    return 0;
}
/* real: the path made whole (realpath); is_dir: it is a folder */
static inline int broker_path_allowed(const char *real, int is_dir, const char *const *roots, int nroots) {
    if (!real || real[0] != '/' || strstr(real, "/../") || strstr(real, "/./")) return 0;
    if (!broker_url_clean(real, strlen(real))) return 0;   /* (no space either: the crash window's folders have none) */
    for (int i = 0; i < nroots; i++) {
        const char *root = roots[i];
        const size_t k = root ? strlen(root) : 0;
        if (k < 2 || strncmp(real, root, k) || (real[k] != 0 && real[k] != '/')) continue;
        if (is_dir) return 1;
        const size_t n = strlen(real);
        return (n > 4 && (!strcmp(real + n - 4, ".txt") || !strcmp(real + n - 4, ".log"))) || (n > 5 && !strcmp(real + n - 5, ".json"));
    }
    return 0;
}

/* The status and the body of curl's output with --write-out "\n@@status %{http_code}" after the body: the status (0 none),
   *body_len the body's bytes (the line before the marker, without the newline curl's -w adds) */
static inline int broker_curl_status(const char *out, size_t n, size_t *body_len) {
    static const char mark[] = "\n@@status ";
    const size_t k = sizeof mark - 1;
    *body_len = 0;
    for (size_t i = n >= k ? n - k + 1 : 0; i-- > 0;) {
        if (memcmp(out + i, mark, k)) continue;
        int status = 0;
        for (size_t j = i + k; j < n && out[j] >= '0' && out[j] <= '9' && status < 1000; j++) status = status * 10 + (out[j] - '0');
        *body_len = i;
        return status >= 100 && status < 600 ? status : 0;
    }
    return 0;
}

/* ---- whom and what the broker serves ---- */
#define BROKER_SCOPES_MAX 4    /* systemd scopes made a run, at most */
#define BROKER_TREE_DEPTH 8    /* how far up from a pid its parents are followed to find the game */
/* Whether pid is the game (game_pid) or a process the game started (its child, grandchild...: the crash window's helper),
   following parent_of (the parent's pid, 0 when not known) at most BROKER_TREE_DEPTH steps. Never pid 1 or the broker */
static inline int broker_pid_in_tree(int pid, int game_pid, int self, int (*parent_of)(int pid, void *ctx), void *ctx) {
    if (pid <= 1 || game_pid <= 1 || pid == self) return 0;
    for (int i = 0, p = pid; i <= BROKER_TREE_DEPTH && p > 1; i++, p = parent_of(p, ctx))
        if (p == game_pid) return 1;
    return 0;
}
/* A crash report the broker would send: BROKER_OK or why not. regular: a plain file; size its bytes; address: the stamp has
   one; busy: a send in flight; sends: how many went this run */
#define BROKER_REPORT_MAX (8u << 20)
#define BROKER_SENDS_MAX 3
static inline int broker_report_allowed(int regular, long long size, int address, int busy, int sends) {
    if (!regular || size <= 0 || (unsigned long long)size > BROKER_REPORT_MAX) return BROKER_E_POLICY;
    if (!address) return BROKER_E_NONE;
    if (busy || sends >= BROKER_SENDS_MAX) return BROKER_E_BUSY;
    return BROKER_OK;
}

/* A performance summary the broker would send: as a crash report, but at most BROKER_PERF_MAX and BROKER_PERF_SENDS_MAX a run
   (gpu/vk/perf_report.cpp keeps 48 waiting at most) */
#define BROKER_PERF_MAX (1u << 20)
#define BROKER_PERF_SENDS_MAX 64
static inline int broker_perf_allowed(int regular, long long size, int address, int busy, int sends) {
    if (!regular || size <= 0 || (unsigned long long)size > BROKER_PERF_MAX) return BROKER_E_POLICY;
    if (!address) return BROKER_E_NONE;
    if (busy || sends >= BROKER_PERF_SENDS_MAX) return BROKER_E_BUSY;
    return BROKER_OK;
}

/* ---- a file saved in the player's Downloads folder ---- */
#define BROKER_DOWNLOAD_MAX (64u << 20)
#define BROKER_DOWNLOAD_NAME_MAX 64u
#define BROKER_DOWNLOADS_MAX 16
/* A name the broker saves under: "longshot-" then letters, digits, '-', '_' and '.', ending ".zip", no "..", at most
   BROKER_DOWNLOAD_NAME_MAX (the Insert menu's longshot-pipelines-<date>.zip) */
static inline int broker_download_name_ok(const char *name, size_t n) {
    if (n < 13 || n > BROKER_DOWNLOAD_NAME_MAX || strlen(name) != n || strncmp(name, "longshot-", 9) || strcmp(name + n - 4, ".zip") ||
        strstr(name, ".."))
        return 0;
    for (size_t i = 0; i < n; i++) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return 0;
    }
    return 1;
}
/* user-dirs.dirs' XDG_DOWNLOAD_DIR (text, the file's contents) with $HOME as home, as gpu/vk/pipeline_share.h reads it: 1
   with the folder in out; 0 when it has none, it is not whole, has a "..", or is the home folder itself */
static inline int broker_xdg_download_dir(const char *text, const char *home, char *out, size_t cap) {
    for (const char *line = text; line && *line;) {
        const char *end = strchr(line, '\n');
        const size_t n = end ? (size_t)(end - line) : strlen(line);
        size_t k = 0;
        while (k < n && (line[k] == ' ' || line[k] == '\t')) k++;
        if (n - k >= 16 && !strncmp(line + k, "XDG_DOWNLOAD_DIR", 16)) {
            const char *q0 = (const char *)memchr(line, '"', n), *q1 = NULL;
            for (const char *p = line + n; p > line; p--)
                if (p[-1] == '"') { q1 = p - 1; break; }
            if (!q0 || !q1 || q1 <= q0) return 0;
            const char *v = q0 + 1;
            const size_t vn = (size_t)(q1 - v);
            const int w = vn >= 5 && !strncmp(v, "$HOME", 5) ? snprintf(out, cap, "%s%.*s", home, (int)(vn - 5), v + 5)
                                                             : snprintf(out, cap, "%.*s", (int)vn, v);
            if (w < 0 || (size_t)w >= cap) return 0;
            size_t len = (size_t)w, hl = strlen(home);
            while (len > 1 && out[len - 1] == '/') out[--len] = 0;
            while (hl > 1 && home[hl - 1] == '/') hl--;
            if (!len || out[0] != '/' || (len == hl && !strncmp(out, home, hl)) || strstr(out, "/..")) return 0;
            return 1;
        }
        line = end ? end + 1 : NULL;
    }
    return 0;
}

/* ---- Windows: what travels in a message instead of beside it ---- */
static inline void broker_handle_put(uint8_t *p, uint64_t h) { broker_put32(p, (uint32_t)h), broker_put32(p + 4, (uint32_t)(h >> 32)); }
static inline uint64_t broker_handle_get(const uint8_t *p) { return broker_le32(p) | (uint64_t)broker_le32(p + 4) << 32; }
/* A handle's value as a client takes it from a reply's data (n bytes after the result): 1 with *h, 0 when the data is not one
   u64, or names no handle (0, or INVALID_HANDLE_VALUE's all ones), or one past what a handle can be (Windows' handles fit in
   32 bits, so they can be passed between 32- and 64-bit processes: anything above is not one the broker made) */
static inline int broker_handle_take(const uint8_t *data, size_t n, uint64_t *h) {
    *h = 0;
    if (n != 8) return 0;
    const uint64_t v = broker_handle_get(data);
    if (!v || v > 0xffffffffull || (v & 3)) return 0;   /* (a kernel handle's two low bits are 0) */
    *h = v;
    return 1;
}
/* What one ReadFile of a message-mode pipe said, as broker_recv says it: ok, its error when not (ERROR_MORE_DATA 234: the
   message was longer than the buffer; ERROR_BROKEN_PIPE 109, ERROR_PIPE_NOT_CONNECTED 233, ERROR_NO_DATA 232: the peer has
   gone), the bytes read. A zero-length message is the end, as on Linux */
static inline int broker_win_read_result(int ok, unsigned long err, size_t n, size_t cap, const uint8_t *buf, int replies,
                                         BrokerFrame *f) {
    memset(f, 0, sizeof *f);
    if (!ok && err == 234ul) return BROKER_PARSE_OVERSIZE;
    if (!ok) return 1;
    if (n == 0) return 1;
    return broker_frame_parse(buf, n, n >= cap, replies, f);
}
/* What the broker opens on Windows, as broker_path_allowed on Linux: real is the path made whole and real by the broker
   (GetFinalPathNameByHandleW, links followed; its "\\?\" dropped), a drive's: under one of the roots by NTFS's ASCII
   case folding, no "." or ".." part, no alternate stream (a ':' past the drive's), no character a name cannot have; a folder,
   or a .txt, .json or .log file (any case: ".TXT" is ".txt" to Windows) */
static inline int broker_win_path_allowed(const char *real, int is_dir, const char *const *roots, int nroots) {
    if (!real) return 0;
    if (!strncmp(real, "\\\\?\\", 4)) real += 4;
    const size_t n = strlen(real);
    if (n < 4 || !((real[0] >= 'A' && real[0] <= 'Z') || (real[0] >= 'a' && real[0] <= 'z')) || real[1] != ':' || real[2] != '\\')
        return 0;
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)real[i];
        if (c < 0x20 || c == 0x7f || c == '/' || c == '"' || c == '<' || c == '>' || c == '|' || c == '*' || c == '?' ||
            c == '`' || c == '\'' || (c == ':' && i != 1))
            return 0;
        if (c == '\\' && i + 1 < n && real[i + 1] == '\\') return 0;
        if (c == '\\') {
            const char *part = real + i + 1;
            const size_t m = strcspn(part, "\\");
            if ((m == 1 && part[0] == '.') || (m == 2 && part[0] == '.' && part[1] == '.')) return 0;
        }
    }
    for (int i = 0; i < nroots; i++) {
        const char *root = roots[i];
        const size_t k = root ? strlen(root) : 0;
        if (k < 4 || k > n) continue;
        size_t j = 0;
        for (; j < k; j++) {
            char a = real[j], b = root[j];
            if (a >= 'a' && a <= 'z') a = (char)(a - 32);
            if (b >= 'a' && b <= 'z') b = (char)(b - 32);
            if (a != b) break;
        }
        if (j != k || (real[k] != 0 && real[k] != '\\')) continue;
        if (is_dir) return 1;
        char ext[6] = {0};
        const char *dot = strrchr(real, '.');
        if (!dot || strchr(dot, '\\') || strlen(dot) > 5) return 0;
        for (size_t e = 0; dot[e]; e++) ext[e] = (char)(dot[e] >= 'A' && dot[e] <= 'Z' ? dot[e] + 32 : dot[e]);
        return !strcmp(ext, ".txt") || !strcmp(ext, ".log") || !strcmp(ext, ".json");
    }
    return 0;
}

/* A path in a request's payload (Windows' crash report and performance summary): 1 with it NUL-terminated in out, 0 when it
   is not one (empty, cap bytes or more, or holding a NUL) */
static inline int broker_win_path_take(const uint8_t *payload, size_t n, char *out, size_t cap) {
    if (!n || n >= cap || memchr(payload, 0, n)) return 0;
    memcpy(out, payload, n), out[n] = 0;
    return 1;
}
/* BROKER_SAVE_DOWNLOAD's payload on Windows: u8 show (0 or 1), u8 the name's length, the name (broker_download_name_ok), then
   the path (UTF-8) of the file the client wrote in its own temp folder, which the broker opens as the client. Its length, 0
   when the name is not one of Longshot's, the path is empty or holds a NUL, or it does not fit */
static inline size_t broker_win_download_put(uint8_t *out, size_t cap, int show, const char *name, const char *path) {
    const size_t k = name ? strlen(name) : 0, pl = path ? strlen(path) : 0;
    if (!broker_download_name_ok(name ? name : "", k) || !pl || pl > BROKER_URL_MAX || 2 + k + pl > cap ||
        2 + k + pl > BROKER_PAYLOAD_MAX)
        return 0;
    out[0] = (uint8_t)!!show, out[1] = (uint8_t)k;
    memcpy(out + 2, name, k);
    memcpy(out + 2 + k, path, pl);
    return 2 + k + pl;
}
/* It taken apart by the broker: BROKER_OK with *show, name (NUL-terminated, name_cap > BROKER_DOWNLOAD_NAME_MAX) and path;
   BROKER_E_FRAME for a payload that is not one (show not 0 or 1, a length past the payload, no path, a NUL, a path of
   path_cap bytes or more); BROKER_E_POLICY for a name not Longshot's */
static inline int broker_win_download_take(const uint8_t *p, size_t n, int *show, char *name, size_t name_cap, char *path,
                                           size_t path_cap) {
    if (n < 3 || p[0] > 1) return BROKER_E_FRAME;
    const size_t k = p[1];
    if (2 + k >= n || k >= name_cap || memchr(p + 2, 0, k)) return BROKER_E_FRAME;
    memcpy(name, p + 2, k), name[k] = 0;
    if (!broker_win_path_take(p + 2 + k, n - 2 - k, path, path_cap)) return BROKER_E_FRAME;
    if (!broker_download_name_ok(name, k)) return BROKER_E_POLICY;
    *show = p[0];
    return BROKER_OK;
}
/* The download's answer's data after the result, both systems: u8 where (0 Downloads, 1 the home folder), u8 0, the folder.
   Put: its length (0 when it does not fit); take: 1 with *where and the folder (NUL-terminated), 0 when it is not one */
static inline size_t broker_download_reply_put(uint8_t *out, size_t cap, int where, const char *dir) {
    const size_t k = dir ? strlen(dir) : 0;
    if (!k || 2 + k > cap || 2 + k > BROKER_PAYLOAD_MAX - 4) return 0;
    out[0] = (uint8_t)!!where, out[1] = 0;
    memcpy(out + 2, dir, k);
    return 2 + k;
}
static inline int broker_download_reply_take(const uint8_t *data, size_t n, int *where, char *dir, size_t cap) {
    if (n < 3 || data[0] > 1 || data[1] || n - 2 >= cap || memchr(data + 2, 0, n - 2)) return 0;
    *where = data[0];
    memcpy(dir, data + 2, n - 2), dir[n - 2] = 0;
    return 1;
}

#ifdef __linux__
#include <errno.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>
/* One datagram from a SOCK_SEQPACKET channel into buf (cap >= BROKER_HEADER + BROKER_PAYLOAD_MAX + 1), with the fd beside it
   (*fd, -1 none; a second one, or anything but one fd, is closed and the frame refused): what broker_frame_parse says, or 1
   when the peer has gone (end of file), 2 when there was nothing to read (EAGAIN, EINTR). pid (may be NULL): the sender's
   process id as the kernel vouches for it (SCM_CREDENTIALS, on a socket with SO_PASSCRED), 0 when none came */
static inline int broker_recv(int sock, uint8_t *buf, size_t cap, int replies, BrokerFrame *f, int *fd, int *pid) {
    *fd = -1;
    if (pid) *pid = 0;
    struct iovec io = {buf, cap};
    union { struct cmsghdr h; char space[CMSG_SPACE(sizeof(int) * 4) + CMSG_SPACE(sizeof(struct ucred))]; } ctl;
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = &ctl, m.msg_controllen = sizeof ctl;
    const ssize_t n = recvmsg(sock, &m, MSG_CMSG_CLOEXEC | MSG_DONTWAIT);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 2 : 1;
    int fds = 0, bad = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS && c->cmsg_len >= CMSG_LEN(sizeof(struct ucred))) {
            struct ucred u;
            memcpy(&u, CMSG_DATA(c), sizeof u);
            if (pid) *pid = (int)u.pid;
            continue;
        }
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) { bad = 1; continue; }
        const int count = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < count; i++) {
            int one;
            memcpy(&one, CMSG_DATA(c) + i * sizeof(int), sizeof one);
            if (fds++ == 0) *fd = one;
            else close(one), bad = 1;
        }
    }
    /* (0 bytes: the end, or a zero-length datagram, which SOCK_SEQPACKET cannot tell apart; either way the channel is done,
       and an fd that came with it is closed here, never left open) */
    if (n == 0) {
        if (*fd >= 0) close(*fd), *fd = -1;
        return 1;
    }
    const int truncated = (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) != 0 || (size_t)n >= cap;
    int r = broker_frame_parse(buf, (size_t)n, truncated, replies, f);
    if (r == BROKER_PARSE_OK && bad) r = BROKER_PARSE_FLAGS;
    if (r != BROKER_PARSE_OK && *fd >= 0) close(*fd), *fd = -1;
    return r;
}
/* One frame, with fd beside it when fd >= 0: 1 sent whole */
static inline int broker_send(int sock, uint16_t type, const void *payload, size_t n, int fd) {
    uint8_t buf[BROKER_HEADER + BROKER_PAYLOAD_MAX];
    const size_t len = broker_frame_put(buf, sizeof buf, type, payload, n);
    if (!len) return 0;
    struct iovec io = {buf, len};
    union { struct cmsghdr h; char space[CMSG_SPACE(sizeof(int))]; } ctl;
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io, m.msg_iovlen = 1;
    if (fd >= 0) {
        memset(&ctl, 0, sizeof ctl);
        m.msg_control = &ctl, m.msg_controllen = sizeof ctl;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    for (;;) {
        const ssize_t w = sendmsg(sock, &m, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        return w == (ssize_t)len;
    }
}
#endif
