"""The network broker's messages (host/broker_frame.h; host/broker.c serves them, docs/dev/reference/sandbox.md#the-broker), with no broker
running:

- the framing: a whole frame parsed; a datagram shorter than a header, a length over the 16 KiB limit, a length that is not
  what came, flags set, an unknown type, a request where a reply is wanted (and the other way), a datagram cut by the
  receive buffer: each refused with its own code; a frame put and parsed back; a payload over the limit not put;
- over a real SOCK_SEQPACKET socket pair: a frame with an fd beside it, a datagram larger than the buffer (MSG_TRUNC), two
  fds beside one frame (refused, both closed), a zero-length datagram with an fd (the channel done, the fd closed), the
  sender's pid vouched for by the kernel (SO_PASSCRED), the peer gone, and nothing to read;
- host/json_keys.h: top-level keys decoded ("\\u0063md" is "cmd"), every malformed document refused (trailing text, a bad
  escape, a lone surrogate, a control character, a leading zero, nesting too deep);
- Discord's frames: the handshake with a client id of digits only and nothing else, pinned to the first id; SET_ACTIVITY
  and nothing else of the RPC's commands, by any spelling of "cmd" and not twice; Pong and Close passed; Ping, an unknown
  opcode and an oversized frame refused; from Discord, anything within the size; a stream cut into one-byte pieces put back
  together, and a header naming a frame too long refused;
- what the broker opens: https links under its prefixes only; folders and .txt/.json/.log files under its roots only;
- whom it serves: a pid in the game's tree only; a crash report only a plain file under 8 MiB, three a run, one at a time;
- host/broker.c itself, built with HOS_BROKER_TEST (the programs it would start only recorded): open_thing on links, paths,
  a link out of the roots and the rate limit; crash_send's file checks and its curl to the stamp's address only; own_scope
  for the game, a child of it, and not its parent or pid 1; a net channel for the game's channel only, one at a time,
  served by mods' network engine on a thread of the broker's (its HELLO answered), and another once it closed; a
  performance summary's curl to the stamp's perf_reports= address only, a plain file under 1 MiB, one at a time; a file
  saved in the player's Downloads folder (user-dirs.dirs' or ~/Downloads) under a name of Longshot's only, never over a
  link, the folder opened after, one every 2 s; the names and the user-dirs.dirs reading themselves;
- the Windows broker's messages, which name a file instead of handing it beside the message (host/broker_windows.c,
  shared code here): a path payload taken (empty, a NUL, too long refused); a download's request put and taken back (show,
  the name, the path), a name not Longshot's refused on both sides, a show past 1, a name's length past the payload, no
  path and a NUL refused as frames; the download's answer (where, the folder) put and taken, and broken answers refused;
- MkwVkHost's version 36: the broker's three functions after the render-target recipes, then the world layer's two last,
  in the struct and in host/rx_backend.c's table;
- curl's status after the body (--write-out), and a body that holds the marker's text itself.

    python -I -B tests/test_broker_frame.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the broker is Linux's for now (socket pairs, SCM_RIGHTS)"}

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include "broker_frame.h"
#include "broker_net_frame.h"
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failed;
#define CHECK(name, cond) do { if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

/* host/broker.c's, built with HOS_BROKER_TEST */
int open_thing(const uint8_t *what, size_t n);
int crash_send(int c, int fd);
int own_scope(int pid);
int net_channel(int c);
int perf_send(int c, int fd);
int save_download(const uint8_t *payload, size_t n, int fd, char *dir, size_t cap, int *where);
void hos_broker_test_setup(int game, const char *game_dir);
void hos_broker_test_open_again(void);
void hos_broker_test_game_channel(int c);
static char last_run[8192];
static int runs;
pid_t hos_broker_test_run(const char *path, char *const *argv, int in, int out) {
    (void)in, (void)out;
    size_t n = (size_t)snprintf(last_run, sizeof last_run, "%s", path);
    for (int i = 1; argv[i] && n < sizeof last_run; i++) n += (size_t)snprintf(last_run + n, sizeof last_run - n, " %s", argv[i]);
    runs++;
    return 4242;
}

static size_t raw(uint8_t *b, unsigned type, unsigned flags, unsigned len, size_t body) {
    b[0] = (uint8_t)type, b[1] = (uint8_t)(type >> 8), b[2] = (uint8_t)flags, b[3] = (uint8_t)(flags >> 8);
    broker_put32(b + 4, len);
    memset(b + 8, 'x', body);
    return 8 + body;
}

static void framing(void) {
    static uint8_t b[BROKER_HEADER + BROKER_PAYLOAD_MAX + 64];
    BrokerFrame f;
    size_t n = raw(b, BROKER_OPEN, 0, 5, 5);
    CHECK("whole", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_OK && f.type == BROKER_OPEN && f.length == 5 && f.payload == b + 8);
    CHECK("short", broker_frame_parse(b, 7, 0, 0, &f) == BROKER_PARSE_SHORT);
    CHECK("empty", broker_frame_parse(b, 0, 0, 0, &f) == BROKER_PARSE_SHORT);
    n = raw(b, BROKER_OPEN, 0, BROKER_PAYLOAD_MAX + 1, 4);
    CHECK("length over the limit", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_OVERSIZE);
    n = raw(b, BROKER_OPEN, 0, 0xFFFFFFFFu, 4);
    CHECK("length 4 GiB", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_OVERSIZE);
    n = raw(b, BROKER_OPEN, 0, BROKER_PAYLOAD_MAX, BROKER_PAYLOAD_MAX);
    CHECK("length at the limit", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_OK);
    n = raw(b, BROKER_OPEN, 0, BROKER_PAYLOAD_MAX + 8, BROKER_PAYLOAD_MAX + 8);
    CHECK("datagram over the limit", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_OVERSIZE);
    n = raw(b, BROKER_OPEN, 0, 10, 4);
    CHECK("length more than came", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_LENGTH);
    n = raw(b, BROKER_OPEN, 0, 2, 4);
    CHECK("length less than came", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_LENGTH);
    n = raw(b, BROKER_OPEN, 1, 0, 0);
    CHECK("flags", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_FLAGS);
    n = raw(b, 0, 0, 0, 0);
    CHECK("type 0", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_TYPE);
    n = raw(b, BROKER_TYPE_LAST + 1, 0, 0, 0);
    CHECK("type unknown", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_TYPE);
    n = raw(b, BROKER_OPEN | BROKER_REPLY, 0, 0, 0);
    CHECK("a reply where a request is wanted", broker_frame_parse(b, n, 0, 0, &f) == BROKER_PARSE_TYPE);
    CHECK("a reply where a reply is wanted", broker_frame_parse(b, n, 0, 1, &f) == BROKER_PARSE_OK);
    n = raw(b, BROKER_OPEN, 0, 0, 0);
    CHECK("a request where a reply is wanted", broker_frame_parse(b, n, 0, 1, &f) == BROKER_PARSE_TYPE);
    CHECK("cut", broker_frame_parse(b, n, 1, 0, &f) == BROKER_PARSE_OVERSIZE);
    uint8_t out[64];
    const size_t put = broker_frame_put(out, sizeof out, BROKER_HELLO, "\1\0\0\0", 4);
    CHECK("put and parse back", put == 12 && broker_frame_parse(out, put, 0, 0, &f) == BROKER_PARSE_OK && broker_le32(f.payload) == 1);
    CHECK("put over the limit", broker_frame_put(b, sizeof b, BROKER_OPEN, b, BROKER_PAYLOAD_MAX + 1) == 0);
    CHECK("put into too small a buffer", broker_frame_put(out, sizeof out, BROKER_OPEN, b, 100) == 0);
}

static int open_fds(void) {
    int n = 0;
    for (int k = 3; k < 1024; k++) n += fcntl(k, F_GETFD) != -1;
    return n;
}
static void send_fds(int sock, const void *data, size_t n, int fd, int count) {
    struct iovec io = {(void *)data, n};
    union { struct cmsghdr h; char space[CMSG_SPACE(sizeof(int) * 2)]; } ctl;
    memset(&ctl, 0, sizeof ctl);
    struct msghdr m;
    memset(&m, 0, sizeof m);
    m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = &ctl, m.msg_controllen = CMSG_SPACE(sizeof(int) * count);
    struct cmsghdr *c = CMSG_FIRSTHDR(&m);
    c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int) * count);
    const int two[2] = {fd, fd};
    memcpy(CMSG_DATA(c), two, sizeof(int) * count);
    sendmsg(sock, &m, 0);
}

static void socketpair_frames(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) { printf("FAIL socketpair\n"); failed = 1; return; }
    const int on = 1;
    setsockopt(sv[1], SOL_SOCKET, SO_PASSCRED, &on, sizeof on);
    static uint8_t buf[BROKER_HEADER + BROKER_PAYLOAD_MAX + 1], big[BROKER_HEADER + BROKER_PAYLOAD_MAX + 512];
    BrokerFrame f;
    int fd = -1, pid = 0;
    CHECK("nothing to read", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, &pid) == 2);
    const int file = open("/dev/null", O_RDONLY | O_CLOEXEC);
    CHECK("send with an fd", broker_send(sv[0], BROKER_CRASH_SEND, NULL, 0, file));
    const int r = broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, &pid);
    CHECK("an fd beside a frame", r == BROKER_PARSE_OK && f.type == BROKER_CRASH_SEND && fd >= 0 && fd != file);
    CHECK("the sender's pid", pid == (int)getpid());
    if (fd >= 0) close(fd);
    const size_t n = raw(big, BROKER_OPEN, 0, BROKER_PAYLOAD_MAX + 200, BROKER_PAYLOAD_MAX + 200);
    CHECK("an oversized datagram goes", send(sv[0], big, n, 0) == (ssize_t)n);
    CHECK("an oversized datagram is cut and refused", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_OVERSIZE && fd < 0);
    {
        uint8_t frame[8];
        broker_frame_put(frame, sizeof frame, BROKER_OPEN, NULL, 0);
        send_fds(sv[0], frame, 8, file, 2);
        const int before = open_fds();
        CHECK("two fds refused", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_FLAGS && fd < 0);
        CHECK("two fds closed", open_fds() == before);
    }
    {
        uint8_t bad[12];
        raw(bad, BROKER_OPEN, 0, 9, 4);
        send(sv[0], bad, sizeof bad, 0);
        CHECK("a length that lies, over the socket", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_LENGTH);
        send(sv[0], bad, 3, 0);
        CHECK("three bytes, over the socket", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_SHORT);
    }
    {   /* (a zero-length datagram with an fd: the channel is done, and the fd is not left open) */
        send_fds(sv[0], "", 0, file, 1);
        const int before = open_fds();
        CHECK("zero length with an fd", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == 1 && fd < 0);
        CHECK("zero length's fd closed", open_fds() == before);
    }
    close(file);
    close(sv[0]);
    CHECK("the peer gone", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == 1);
    close(sv[1]);
}

static int top(const char *json) {
    JsonKey k[8];
    return json_top(json, strlen(json), k, 8);
}
static void json(void) {
    JsonKey k[8];
    CHECK("json object", top("{\"a\":1,\"b\":[1,2,{\"c\":null}],\"d\":\"x\"}") == 3);
    CHECK("json empty object", top("{}") == 0 && top(" { } ") == 0);
    CHECK("json escape decoded", json_top("{\"\\u0063md\":1}", 14, k, 8) == 1 && !strcmp(k[0].key, "cmd"));
    CHECK("json surrogate pair", top("{\"\\ud83d\\ude00\":1}") == 1);
    CHECK("json lone surrogate", top("{\"\\ud83d\":1}") == -1 && top("{\"\\ude00\":1}") == -1);
    CHECK("json trailing text", top("{\"a\":1} x") == -1 && top("{\"a\":1}{}") == -1);
    CHECK("json not an object", top("[1]") == -1 && top("\"a\"") == -1 && top("") == -1);
    CHECK("json bad escape", top("{\"a\\q\":1}") == -1);
    CHECK("json control character", top("{\"a\nb\":1}") == -1);
    CHECK("json leading zero", top("{\"a\":01}") == -1 && top("{\"a\":-0.5e+3}") == 1);
    CHECK("json trailing comma", top("{\"a\":1,}") == -1 && top("{\"a\":[1,]}") == -1);
    CHECK("json unclosed", top("{\"a\":[1,2}") == -1 && top("{\"a\":\"x}") == -1);
    char deep[200] = "{\"a\":";
    for (int i = 0; i < 40; i++) strcat(deep, "[");
    for (int i = 0; i < 40; i++) strcat(deep, "]");
    strcat(deep, "}");
    CHECK("json too deep", top(deep) == -1);
    CHECK("json bom", top("\xEF\xBB\xBF{\"a\":1}") == 1);
    int first = -1;
    const char *twice = "{\"cmd\":1,\"cmd\":2}";
    CHECK("json key twice", json_key_count(twice, strlen(twice), "cmd", k, 8, &first) == 2 && first == 0);
    char longkey[160] = "{\"cmd";
    for (int i = 0; i < 80; i++) strcat(longkey, "x");
    strcat(longkey, "\":1}");
    CHECK("json long key never equals", json_key_count(longkey, strlen(longkey), "cmd", k, 8, NULL) == 0 && k[0].long_key);
    char many[600] = "{";
    for (int i = 0; i < 20; i++) snprintf(many + strlen(many), sizeof many - strlen(many), "%s\"k%d\":1", i ? "," : "", i);
    strcat(many, ",\"cmd\":2}");
    CHECK("json more keys than looked at", json_key_count(many, strlen(many), "cmd", k, 8, NULL) == -1);
}

static int dcheck(int to, unsigned op, const char *json, char *pinned) { return broker_discord_check(to, op, (const uint8_t *)json, (uint32_t)strlen(json), pinned); }

static void discord(void) {
    char pin[24] = "";
    CHECK("handshake", dcheck(1, 0, "{\"v\":1,\"client_id\":\"1570559772111933578\"}", pin) == BROKER_DISCORD_PASS);
    CHECK("handshake pins the id", !strcmp(pin, "1570559772111933578"));
    CHECK("handshake the same id again", dcheck(1, 0, "{\"v\":1,\"client_id\":\"1570559772111933578\"}", pin) == BROKER_DISCORD_PASS);
    CHECK("handshake another id", dcheck(1, 0, "{\"v\":1,\"client_id\":\"42\"}", pin) == BROKER_DISCORD_BAD_HANDSHAKE);
    char none[24] = "";
    CHECK("handshake keys in another order", dcheck(1, 0, "{\"client_id\":\"42\",\"v\":1}", none) == BROKER_DISCORD_PASS);
    CHECK("handshake not digits", dcheck(1, 0, "{\"v\":1,\"client_id\":\"15705x\"}", NULL) == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake empty id", dcheck(1, 0, "{\"v\":1,\"client_id\":\"\"}", NULL) == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake more keys", dcheck(1, 0, "{\"v\":1,\"client_id\":\"1\",\"x\":\"2\"}", NULL) == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake id twice", dcheck(1, 0, "{\"client_id\":\"1\",\"client_\\u0069d\":\"2\"}", NULL) == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake version 2", dcheck(1, 0, "{\"v\":2,\"client_id\":\"1\"}", NULL) == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake 21 digits", dcheck(1, 0, "{\"v\":1,\"client_id\":\"123456789012345678901\"}", NULL) == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("set activity", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"1\",\"args\":{\"pid\":1,\"activity\":{}}}", NULL) == BROKER_DISCORD_PASS);
    CHECK("set activity, cmd later", dcheck(1, 1, "{\"nonce\":\"1\",\"args\":{},\"cmd\":\"SET_ACTIVITY\"}", NULL) == BROKER_DISCORD_PASS);
    CHECK("another command", dcheck(1, 1, "{\"cmd\":\"AUTHORIZE\",\"args\":{}}", NULL) == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("a second cmd", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\",\"cmd\":\"AUTHORIZE\"}", NULL) == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("a second cmd spelled with an escape", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\",\"\\u0063md\":\"AUTHORIZE\"}", NULL) == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("cmd escaped alone", dcheck(1, 1, "{\"\\u0063md\":\"SET_ACTIVITY\"}", NULL) == BROKER_DISCORD_PASS);
    CHECK("the value escaped", dcheck(1, 1, "{\"cmd\":\"SET_\\u0041CTIVITY\"}", NULL) == BROKER_DISCORD_PASS);
    CHECK("a cmd that is not a string", dcheck(1, 1, "{\"cmd\":[\"SET_ACTIVITY\"]}", NULL) == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("not JSON after a good head", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\",}", NULL) == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("trailing second object", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\"}{\"cmd\":\"AUTHORIZE\"}", NULL) == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("pong", dcheck(1, 4, "{}", NULL) == BROKER_DISCORD_PASS);
    CHECK("close", dcheck(1, 2, "", NULL) == BROKER_DISCORD_PASS);
    CHECK("ping from the game", dcheck(1, 3, "{}", NULL) == BROKER_DISCORD_BAD_OP);
    CHECK("unknown op", dcheck(1, 9, "{}", NULL) == BROKER_DISCORD_BAD_OP);
    CHECK("from discord anything", dcheck(0, 1, "{\"evt\":\"READY\"}", NULL) == BROKER_DISCORD_PASS && dcheck(0, 3, "", NULL) == BROKER_DISCORD_PASS);
    CHECK("from discord unknown op", dcheck(0, 7, "", NULL) == BROKER_DISCORD_BAD_OP);
    static uint8_t big[BROKER_DISCORD_FRAME_MAX + 1];
    memcpy(big, "{\"cmd\":\"SET_ACTIVITY\",", 22);
    CHECK("too big to discord", broker_discord_check(1, 1, big, BROKER_DISCORD_OUT_JSON_MAX + 1, NULL) == BROKER_DISCORD_TOO_BIG);
    CHECK("too big from discord", broker_discord_check(0, 1, big, BROKER_DISCORD_FRAME_MAX + 1, NULL) == BROKER_DISCORD_TOO_BIG);
    static uint8_t body[BROKER_DISCORD_FRAME_MAX];
    BrokerDiscordReader r;
    memset(&r, 0, sizeof r);
    r.body = body;
    uint8_t s[64];
    size_t n = 0;
    broker_put32(s + n, 0), broker_put32(s + n + 4, 3), memcpy(s + n + 8, "abc", 3), n += 11;
    broker_put32(s + n, 1), broker_put32(s + n + 4, 0), n += 8;
    int frames = 0, ok = 1;
    for (size_t i = 0; i < n; i++) {
        int done = 0;
        const size_t used = broker_discord_feed(&r, s + i, 1, &done);
        ok &= used == 1;
        if (done == 1) {
            ok &= frames == 0 ? (r.op == 0 && r.len == 3 && !memcmp(r.body, "abc", 3)) : (r.op == 1 && r.len == 0);
            frames++;
            broker_discord_next(&r);
        }
    }
    CHECK("a stream a byte at a time", ok && frames == 2);
    memset(&r, 0, sizeof r);
    r.body = body;
    broker_put32(s, 1), broker_put32(s + 4, BROKER_DISCORD_FRAME_MAX + 1);
    int done = 0;
    broker_discord_feed(&r, s, 8, &done);
    CHECK("a header naming a frame too long", done == -1);
}

static void policy(void) {
    const char *prefixes[] = {"https://git.example.org/Org/Repo/issues/12", "https://pages.example.org/Longshot/"};
#define URL(u) broker_url_allowed(u, strlen(u), prefixes, 2)
    CHECK("the issue", URL("https://git.example.org/Org/Repo/issues/12"));
    CHECK("the issue with a query", URL("https://git.example.org/Org/Repo/issues/12?body=x%20y"));
    CHECK("the pages", URL("https://pages.example.org/Longshot/a/b"));
    CHECK("another issue", !URL("https://git.example.org/Org/Repo/issues/123"));
    CHECK("http", !URL("http://git.example.org/Org/Repo/issues/12"));
    CHECK("a longer host", !URL("https://pages.example.org.evil.net/Longshot/"));
    CHECK("a space", !URL("https://pages.example.org/Longshot/a b"));
    CHECK("a quote", !URL("https://pages.example.org/Longshot/a\"b"));
    CHECK("a newline", !URL("https://pages.example.org/Longshot/a\nb"));
    CHECK("file", !URL("file:///etc/passwd"));
    const char *none[] = {NULL, ""};
    CHECK("no prefix", !broker_url_allowed("https://x.org/", 14, none, 2));
    const char *roots[] = {"/g/logs", "/g/bug-reports"};
    CHECK("the logs folder", broker_path_allowed("/g/logs", 1, roots, 2));
    CHECK("a report", broker_path_allowed("/g/bug-reports/pending/report-1.txt", 0, roots, 2));
    CHECK("a json", broker_path_allowed("/g/bug-reports/sent/a.json", 0, roots, 2));
    CHECK("a .desktop", !broker_path_allowed("/g/logs/x.desktop", 0, roots, 2));
    CHECK("a script", !broker_path_allowed("/g/logs/run.sh", 0, roots, 2));
    CHECK("a sibling", !broker_path_allowed("/g/logs2/a.txt", 0, roots, 2) && !broker_path_allowed("/g/logs2", 1, roots, 2));
    CHECK("the game folder", !broker_path_allowed("/g", 1, roots, 2));
    CHECK("dot dot", !broker_path_allowed("/g/logs/../image.bin", 0, roots, 2));
    CHECK("relative", !broker_path_allowed("g/logs", 1, roots, 2));
    CHECK("report ok", broker_report_allowed(1, 100, 1, 0, 0) == BROKER_OK);
    CHECK("report not a plain file", broker_report_allowed(0, 100, 1, 0, 0) == BROKER_E_POLICY);
    CHECK("report empty", broker_report_allowed(1, 0, 1, 0, 0) == BROKER_E_POLICY);
    CHECK("report too big", broker_report_allowed(1, (8 << 20) + 1, 1, 0, 0) == BROKER_E_POLICY);
    CHECK("report no address", broker_report_allowed(1, 100, 0, 0, 0) == BROKER_E_NONE);
    CHECK("report busy", broker_report_allowed(1, 100, 1, 1, 0) == BROKER_E_BUSY);
    CHECK("report fourth", broker_report_allowed(1, 100, 1, 0, 3) == BROKER_E_BUSY);
}

/* a made-up process tree: 100 the game, 101 its child, 102 a grandchild, 50 the game's parent, 7 unrelated */
static int fake_parent(int pid, void *ctx) {
    (void)ctx;
    switch (pid) { case 100: return 50; case 101: return 100; case 102: return 101; case 50: return 1; case 7: return 1; case 200: return 200; }
    return 0;
}
static void tree(void) {
    CHECK("tree the game", broker_pid_in_tree(100, 100, 999, fake_parent, NULL));
    CHECK("tree a child", broker_pid_in_tree(101, 100, 999, fake_parent, NULL) && broker_pid_in_tree(102, 100, 999, fake_parent, NULL));
    CHECK("tree the game's parent", !broker_pid_in_tree(50, 100, 999, fake_parent, NULL));
    CHECK("tree unrelated", !broker_pid_in_tree(7, 100, 999, fake_parent, NULL));
    CHECK("tree pid 1", !broker_pid_in_tree(1, 100, 999, fake_parent, NULL));
    CHECK("tree the broker", !broker_pid_in_tree(999, 999, 999, fake_parent, NULL));
    CHECK("tree a loop ends", !broker_pid_in_tree(200, 100, 999, fake_parent, NULL));
}

static void curl_status(void) {
    size_t body = 0;
    const char a[] = "{\"ok\":true}\n@@status 201";
    CHECK("status", broker_curl_status(a, strlen(a), &body) == 201 && body == 11);
    const char b[] = "x\n@@status 999 \n@@status 500";
    CHECK("the last marker", broker_curl_status(b, strlen(b), &body) == 500 && body == strlen(b) - 13);
    const char c[] = "no marker";
    CHECK("no status", broker_curl_status(c, strlen(c), &body) == 0 && body == 0);
    const char d[] = "\n@@status 000";
    CHECK("no answer", broker_curl_status(d, strlen(d), &body) == 0);
}

/* host/broker.c's own handlers, over a game folder made in game_dir */
static void broker_c(const char *game_dir) {
    char path[4096];
    hos_broker_test_setup((int)getpid(), game_dir);
#define OPEN(s) open_thing((const uint8_t *)(s), strlen(s))
    runs = 0;
    CHECK("broker opens the issue", OPEN("https://git.example.org/O/R/issues/7?title=x") == BROKER_OK && runs == 1 &&
                                        strstr(last_run, "xdg-open https://git.example.org/O/R/issues/7?title=x"));
    CHECK("broker rate limit", OPEN("https://git.example.org/O/R/issues/7") == BROKER_E_BUSY && runs == 1);
    hos_broker_test_open_again();
    CHECK("broker another issue", OPEN("https://git.example.org/O/R/issues/8") == BROKER_E_POLICY);
    CHECK("broker Longshot's pages", OPEN("https://git.magicbean.dev/MagicBeanDev/Longshot/wiki") == BROKER_OK);
    hos_broker_test_open_again();
    snprintf(path, sizeof path, "%s/logs", game_dir);
    CHECK("broker the logs folder", OPEN(path) == BROKER_OK);
    hos_broker_test_open_again();
    snprintf(path, sizeof path, "%s/logs/x.desktop", game_dir);
    CHECK("broker a .desktop", OPEN(path) == BROKER_E_POLICY);
    snprintf(path, sizeof path, "%s/logs/out.txt", game_dir);
    CHECK("broker a link out of the roots", OPEN(path) == BROKER_E_POLICY);   /* (out.txt is a link to the game folder's image) */
    snprintf(path, sizeof path, "%s/image.bin", game_dir);
    CHECK("broker the game folder's file", OPEN(path) == BROKER_E_POLICY);
    CHECK("broker a NUL", open_thing((const uint8_t *)"https://x\0y", 11) == BROKER_E_FRAME);
    /* crash reports */
    snprintf(path, sizeof path, "%s/logs", game_dir);
    int dir = open(path, O_RDONLY | O_DIRECTORY);
    CHECK("broker a folder is no report", crash_send(-1, dir) == BROKER_E_POLICY);
    close(dir);
    snprintf(path, sizeof path, "%s/bug-reports/big.json", game_dir);
    int big = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    ftruncate(big, (9 << 20));
    CHECK("broker a report too big", crash_send(-1, big) == BROKER_E_POLICY);
    close(big);
    snprintf(path, sizeof path, "%s/bug-reports/r.json", game_dir);
    FILE *f = fopen(path, "w");
    fputs("{\"x\":1}", f);
    fclose(f);
    int rep = open(path, O_RDONLY);
    runs = 0;
    CHECK("broker a report goes", crash_send(-1, rep) == -1 && runs == 1);
    CHECK("broker curl to the stamp's address", strstr(last_run, "--proto =https") && strstr(last_run, "--disable") &&
                                                  strlen(last_run) > 30 && !strcmp(last_run + strlen(last_run) - 30, "https://api.example.org/crash1"));
    CHECK("broker one at a time", crash_send(-1, rep) == BROKER_E_BUSY);
    close(rep);
    /* scopes */
    runs = 0;
    CHECK("broker scope for the game", own_scope((int)getpid()) == BROKER_OK && runs == 1 && strstr(last_run, "busctl"));
    CHECK("broker scope again is no new scope", own_scope((int)getpid()) == BROKER_OK && runs == 1);
    const pid_t child = fork();
    if (child == 0) { pause(); return; }
    CHECK("broker scope for a child of the game", own_scope((int)child) == BROKER_OK && runs == 2);
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    CHECK("broker no scope for the game's parent", own_scope((int)getppid()) == BROKER_E_POLICY);
    CHECK("broker no scope for pid 1", own_scope(1) == BROKER_E_POLICY);
    /* mods' network: a channel for the game's own channel, one at a time, served on a thread of the broker's */
    CHECK("broker no net channel for another channel", net_channel(7) == -BROKER_E_POLICY);
    hos_broker_test_game_channel(7);
    const int nc = net_channel(7);
    CHECK("broker a net channel for the game", nc >= 0);
    CHECK("broker one net channel at a time", net_channel(7) == -BROKER_E_BUSY);
    uint8_t hello[64], body[4], in[BNET_FRAME_MAX + 1];
    bnet_put32(body, BNET_VERSION);
    const size_t hn = bnet_frame_put(hello, sizeof hello, BNET_M_HELLO, 0, BNET_CHUNK_FIRST | BNET_CHUNK_LAST, body, 4);
    int answered = 0;
    if (nc >= 0 && send(nc, hello, hn, 0) == (ssize_t)hn) {
        struct pollfd pf = {nc, POLLIN, 0};
        BNetFrame bf;
        const ssize_t got = poll(&pf, 1, 5000) == 1 ? recv(nc, in, sizeof in, 0) : -1;
        answered = got > 0 && bnet_frame_parse(in, (size_t)got, 1, &bf) == BNET_PARSE_OK && bf.type == BNET_M_HELLO_R;
    }
    CHECK("broker the net channel's engine answers", answered);
    if (nc >= 0) close(nc);
    int again = -1;
    for (int i = 0; i < 200 && again < 0; i++) {   /* (the engine's thread sees the channel end, then the next may come) */
        again = net_channel(7);
        if (again < 0) { struct timespec t = {0, 10000000L}; nanosleep(&t, NULL); }
    }
    CHECK("broker a net channel again once the last closed", again >= 0);
    if (again >= 0) close(again);
    /* performance summaries */
    snprintf(path, sizeof path, "%s/perf_pending/1.json", game_dir);
    FILE *pf = fopen(path, "w");
    fputs("{\"s\":1}", pf);
    fclose(pf);
    int sum = open(path, O_RDONLY);
    runs = 0;
    CHECK("broker a summary goes", perf_send(-1, sum) == -1 && runs == 1);
    CHECK("broker its curl to the stamp's perf address", strstr(last_run, "--proto =https") && strstr(last_run, "--disable") &&
                                                         strlen(last_run) > 28 && !strcmp(last_run + strlen(last_run) - 28, "https://api.example.org/perf"));
    CHECK("broker one summary at a time", perf_send(-1, sum) == BROKER_E_BUSY);
    close(sum);
    /* a file saved in Downloads */
    char where_dir[4096];
    int where = -1;
    const char zipdata[] = "PK\3\4 a zip";
    const int mf = memfd_create("t", 0);
    write(mf, zipdata, sizeof zipdata);
    uint8_t req[80];
    const char *good = "longshot-pipelines-2026-11-20.zip";
    req[0] = 1;
    memcpy(req + 1, good, strlen(good));
    runs = 0;
    CHECK("broker a download saved", save_download(req, 1 + strlen(good), mf, where_dir, sizeof where_dir, &where) == BROKER_OK &&
                                     where == 0 && strstr(where_dir, "/home/Downloads") && runs == 1 && strstr(last_run, "xdg-open "));
    snprintf(path, sizeof path, "%s/%s", where_dir, good);
    struct stat zs;
    CHECK("broker the download's bytes", stat(path, &zs) == 0 && zs.st_size == (off_t)sizeof zipdata);
    CHECK("broker one download every 2 s", save_download(req, 1 + strlen(good), mf, where_dir, sizeof where_dir, &where) == BROKER_E_BUSY);
    hos_broker_test_open_again();
    snprintf(path, sizeof path, "%s/%s.new", where_dir, good);
    symlink("/etc/passwd-not-here", path);   /* (a link where the part file goes: removed, not followed) */
    req[0] = 0;
    runs = 0;
    CHECK("broker a download over a link's place, the folder not opened", save_download(req, 1 + strlen(good), mf, where_dir,
                                                                          sizeof where_dir, &where) == BROKER_OK && runs == 0);
    hos_broker_test_open_again();
    const char *bad_names[] = {"pipelines.zip", "longshot-../x.zip", "longshot-a/b.zip", "longshot-x.exe", "longshot-a b.zip",
                               "longshot-.zip.desktop", NULL};
    int refused = 1;
    for (int i = 0; bad_names[i]; i++) {
        memcpy(req + 1, bad_names[i], strlen(bad_names[i]));
        refused &= save_download(req, 1 + strlen(bad_names[i]), mf, where_dir, sizeof where_dir, &where) == BROKER_E_POLICY;
    }
    CHECK("broker only Longshot's names", refused);
    memcpy(req + 1, good, strlen(good));
    CHECK("broker a download of no file", save_download(req, 1 + strlen(good), -1, where_dir, sizeof where_dir, &where) == BROKER_E_POLICY);
    close(mf);
}

static void downloads_text(void) {
    char out[512];
    CHECK("xdg the Downloads line", broker_xdg_download_dir("# x\nXDG_DOWNLOAD_DIR=\"$HOME/Téléchargements\"\n", "/home/p", out, sizeof out) &&
                                    !strcmp(out, "/home/p/Téléchargements"));
    CHECK("xdg an absolute folder", broker_xdg_download_dir("XDG_DOWNLOAD_DIR=\"/data/dl/\"", "/home/p", out, sizeof out) && !strcmp(out, "/data/dl"));
    CHECK("xdg the home itself is none", !broker_xdg_download_dir("XDG_DOWNLOAD_DIR=\"$HOME/\"", "/home/p", out, sizeof out));
    CHECK("xdg a relative folder is none", !broker_xdg_download_dir("XDG_DOWNLOAD_DIR=\"dl\"", "/home/p", out, sizeof out));
    CHECK("xdg a .. is none", !broker_xdg_download_dir("XDG_DOWNLOAD_DIR=\"$HOME/../x\"", "/home/p", out, sizeof out));
    CHECK("xdg no line", !broker_xdg_download_dir("XDG_MUSIC_DIR=\"$HOME/Music\"\n", "/home/p", out, sizeof out));
    CHECK("names", broker_download_name_ok("longshot-pipelines-2026-11-20.zip", 33) && !broker_download_name_ok("longshot-a.zi", 13) &&
                   !broker_download_name_ok("longshot-a.zip\0x", 16));
    CHECK("perf allowed", broker_perf_allowed(1, 10, 1, 0, 0) == BROKER_OK && broker_perf_allowed(1, (1 << 20) + 1, 1, 0, 0) == BROKER_E_POLICY &&
                          broker_perf_allowed(1, 10, 0, 0, 0) == BROKER_E_NONE && broker_perf_allowed(1, 10, 1, 0, 64) == BROKER_E_BUSY &&
                          broker_perf_allowed(0, 10, 1, 0, 0) == BROKER_E_POLICY);
}

static void windows_messages(void) {
    char path[64], name[BROKER_DOWNLOAD_NAME_MAX + 1], longp[BROKER_URL_MAX + 2];
    const uint8_t p1[] = "C:\\Users\\p\\x.json";
    CHECK("win path taken", broker_win_path_take(p1, sizeof p1 - 1, path, sizeof path) && !strcmp(path, (const char *)p1));
    CHECK("win path empty", !broker_win_path_take(p1, 0, path, sizeof path));
    CHECK("win path with a NUL", !broker_win_path_take((const uint8_t *)"a\0b", 3, path, sizeof path));
    CHECK("win path too long for its buffer", !broker_win_path_take(p1, sizeof p1 - 1, path, 8));
    static uint8_t req[BROKER_PAYLOAD_MAX + 64];
    const char *tmp = "C:\\Users\\p\\AppData\\Roaming\\Longshot\\temp\\longshot-download-1-1.tmp";
    const size_t n = broker_win_download_put(req, sizeof req, 1, "longshot-pipelines-2026-11-20.zip", tmp);
    CHECK("win download put", n == 2 + 33 + strlen(tmp) && req[0] == 1 && req[1] == 33);
    int show = -1;
    CHECK("win download taken back", broker_win_download_take(req, n, &show, name, sizeof name, path, sizeof path) == BROKER_E_FRAME);
    char wide[512];
    CHECK("win download taken back whole", broker_win_download_take(req, n, &show, name, sizeof name, wide, sizeof wide) == BROKER_OK &&
                                               show == 1 && !strcmp(name, "longshot-pipelines-2026-11-20.zip") && !strcmp(wide, tmp));
    CHECK("win download put: a name not Longshot's", !broker_win_download_put(req, sizeof req, 0, "evil.exe", tmp) &&
                                                         !broker_win_download_put(req, sizeof req, 0, "longshot-..\\x.zip", tmp));
    CHECK("win download put: no path", !broker_win_download_put(req, sizeof req, 0, "longshot-a.zip", ""));
    memset(longp, 'a', sizeof longp - 1), longp[sizeof longp - 1] = 0;
    CHECK("win download put: a path past BROKER_URL_MAX", !broker_win_download_put(req, sizeof req, 0, "longshot-a.zip", longp));
    CHECK("win download put: no room", !broker_win_download_put(req, 20, 0, "longshot-a.zip", tmp));
    uint8_t bad[80];
    size_t k = broker_win_download_put(bad, sizeof bad, 0, "longshot-a.zip", "C:\\t.tmp");
    bad[0] = 2;
    CHECK("win download take: show past 1", broker_win_download_take(bad, k, &show, name, sizeof name, wide, sizeof wide) == BROKER_E_FRAME);
    bad[0] = 0, bad[1] = 200;
    CHECK("win download take: a name's length past the payload",
          broker_win_download_take(bad, k, &show, name, sizeof name, wide, sizeof wide) == BROKER_E_FRAME);
    bad[1] = 14;
    CHECK("win download take: no path", broker_win_download_take(bad, 2 + 14, &show, name, sizeof name, wide, sizeof wide) == BROKER_E_FRAME);
    bad[k - 2] = 0;
    CHECK("win download take: a NUL in the path", broker_win_download_take(bad, k, &show, name, sizeof name, wide, sizeof wide) == BROKER_E_FRAME);
    bad[k - 2] = 'm', memcpy(bad + 2, "longshot-a.exe", 14);
    CHECK("win download take: a name not Longshot's is policy", broker_win_download_take(bad, k, &show, name, sizeof name, wide, sizeof wide) ==
                                                                   BROKER_E_POLICY);
    CHECK("win download take: short", broker_win_download_take(bad, 2, &show, name, sizeof name, wide, sizeof wide) == BROKER_E_FRAME);
    uint8_t back[600];
    int where = -1;
    const size_t m = broker_download_reply_put(back, sizeof back, 1, "C:\\Users\\p");
    CHECK("download reply put and taken", m == 2 + 10 && broker_download_reply_take(back, m, &where, wide, sizeof wide) && where == 1 &&
                                              !strcmp(wide, "C:\\Users\\p"));
    CHECK("download reply: no folder", !broker_download_reply_put(back, sizeof back, 0, "") && !broker_download_reply_take(back, 2, &where, wide, sizeof wide));
    back[1] = 1;
    CHECK("download reply: its second byte is 0", !broker_download_reply_take(back, m, &where, wide, sizeof wide));
    back[1] = 0, back[0] = 7;
    CHECK("download reply: where is 0 or 1", !broker_download_reply_take(back, m, &where, wide, sizeof wide));
    back[0] = 0;
    CHECK("download reply: the folder past the buffer", !broker_download_reply_take(back, m, &where, wide, 5));
}

int main(int argc, char **argv) {
    windows_messages();
    framing();
    socketpair_frames();
    json();
    discord();
    policy();
    tree();
    curl_status();
    downloads_text();
    if (argc > 1) broker_c(argv[1]);
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "driver.c", tmp / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-DHOS_BROKER_TEST", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "host"),
                        str(src), str(ROOT / "host/broker.c"), str(ROOT / "host/broker_net.c"),
                        str(ROOT / "host/broker_dbus.c"), "-o", str(exe), "-pthread", "-ldl"],
                       check=True, timeout=120)
        game = tmp / "game"
        (game / "logs").mkdir(parents=True)
        (game / "bug-reports").mkdir()
        (game / "perf_pending").mkdir()
        (tmp / "home/Downloads").mkdir(parents=True)
        (game / "image.bin").write_bytes(b"x")
        (game / "logs" / "x.desktop").write_text("[Desktop Entry]\n", encoding="utf-8")
        os.symlink(game / "image.bin", game / "logs" / "out.txt")
        (game / "longshot_version.txt").write_text(
            "version=test\ncrash_reports=https://api.example.org/crash1\ncrash_issue=https://git.example.org/O/R/issues/7?labels=crash\n"
            "perf_reports=https://api.example.org/perf\n",
            encoding="utf-8")
        env = {k: v for k, v in os.environ.items() if not k.startswith("XDG_")}
        env["HOME"] = str(tmp / "home")
        out = subprocess.run([str(exe), str(game)], capture_output=True, text=True, timeout=60, env=env)
    # (version 36: the broker's three functions in MkwVkHost after the render-target recipes, then the world layer's two
    #  (gpu/vk/mod_world.h), and in host/rx_backend.c's vk_host, which fills it by position)
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    host = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    if int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) < 36 or re.findall(r"\(\*(\w+)\)", host)[-6:] != [
            "gfx_recipe", "broker_perf_send", "broker_save_download", "broker_open", "world_take", "world_give"]:
        raise SystemExit("FAIL: vk_api.h: MkwVkHost's broker functions are not version 36's, before the world layer's")
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    table = re.sub(r"/\*.*?\*/", "", backend[backend.index("static const MkwVkHost vk_host = {"):], flags=re.S)
    table = table[:table.index("};")]
    names = [v.strip() for v in table.split(",") if re.fullmatch(r"\w+", v.strip())]
    if names[-6:] != ["modrt_gfx_recipe", "hos_broker_perf_send", "hos_broker_save_download", "hos_broker_open",
                      "modrt_world_take", "modrt_world_give"]:
        raise SystemExit("FAIL: host/rx_backend.c: vk_host does not end with the broker's three, then the world layer's "
                         "two (%r)" % names[-7:])
    lines = out.stdout.splitlines()
    bad = [l for l in lines if l.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d" % out.returncode]))
    if len(lines) < 120:
        raise SystemExit("FAIL: only %d checks ran" % len(lines))
    print("PASS: %d checks of the broker's framing, its JSON, its Discord relay's checks and its rules for what it opens, "
          "sends and scopes" % len(lines))


if __name__ == "__main__":
    main()
