"""The network broker's messages (host/broker_frame.h; host/broker.c serves them, docs/dev/reference/sandbox.md#the-broker), with no broker
running:

- the framing: a whole frame parsed; a datagram shorter than a header, a length over the 16 KiB limit, a length that is not
  what came, flags set, an unknown type, a request where a reply is wanted (and the other way), a datagram cut by the
  receive buffer: each refused with its own code; a frame put and parsed back; a payload over the limit not put;
- over a real SOCK_SEQPACKET socket pair: a frame with an fd beside it, a datagram larger than the buffer (MSG_TRUNC), two
  fds beside one frame (refused, both closed), the sender's pid vouched for by the kernel (SO_PASSCRED), the peer gone, and
  nothing to read;
- Discord's frames: the handshake with a client id of digits only, SET_ACTIVITY and nothing else of the RPC's commands (not
  a second "cmd" key), Pong and Close passed; Ping, an unknown opcode and an oversized frame refused; from Discord, anything
  within the size; a stream cut into one-byte pieces put back together, and a header naming a frame too long refused;
- what the broker opens: https links under its prefixes only (not http, not a longer host that starts the same, no quotes,
  spaces or control characters); folders and .txt/.json/.log files under its roots only (not a .desktop file, not a
  sibling folder that starts the same);
- curl's status after the body (--write-out), and a body that holds the marker's text itself.

    python -I -B tests/test_broker_frame.py [--cc gcc]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the broker is Linux's for now (socket pairs, SCM_RIGHTS)"}

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include "broker_frame.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int failed;
#define CHECK(name, cond) do { if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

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
    /* (two fds beside one frame: refused, and both closed on this side) */
    {
        uint8_t frame[8];
        broker_frame_put(frame, sizeof frame, BROKER_OPEN, NULL, 0);
        struct iovec io = {frame, 8};
        union { struct cmsghdr h; char space[CMSG_SPACE(sizeof(int) * 2)]; } ctl;
        memset(&ctl, 0, sizeof ctl);
        struct msghdr m;
        memset(&m, 0, sizeof m);
        m.msg_iov = &io, m.msg_iovlen = 1, m.msg_control = &ctl, m.msg_controllen = sizeof ctl;
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET, c->cmsg_type = SCM_RIGHTS, c->cmsg_len = CMSG_LEN(sizeof(int) * 2);
        const int two[2] = {file, file};
        memcpy(CMSG_DATA(c), two, sizeof two);
        sendmsg(sv[0], &m, 0);
        int before = 0, after = 0;
        for (int k = 3; k < 1024; k++) before += fcntl(k, F_GETFD) != -1;
        CHECK("two fds refused", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_FLAGS && fd < 0);
        for (int k = 3; k < 1024; k++) after += fcntl(k, F_GETFD) != -1;
        CHECK("two fds closed", before == after);
    }
    /* (a malformed header over the socket) */
    {
        uint8_t bad[12];
        raw(bad, BROKER_OPEN, 0, 9, 4);
        send(sv[0], bad, sizeof bad, 0);
        CHECK("a length that lies, over the socket", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_LENGTH);
        send(sv[0], bad, 3, 0);
        CHECK("three bytes, over the socket", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == BROKER_PARSE_SHORT);
    }
    close(file);
    close(sv[0]);
    CHECK("the peer gone", broker_recv(sv[1], buf, sizeof buf, 0, &f, &fd, NULL) == 1);
    close(sv[1]);
}

static int dcheck(int to, unsigned op, const char *json) { return broker_discord_check(to, op, (const uint8_t *)json, (uint32_t)strlen(json)); }

static void discord(void) {
    CHECK("handshake", dcheck(1, 0, "{\"v\":1,\"client_id\":\"1570559772111933578\"}") == BROKER_DISCORD_PASS);
    CHECK("handshake not digits", dcheck(1, 0, "{\"v\":1,\"client_id\":\"15705x\"}") == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake empty id", dcheck(1, 0, "{\"v\":1,\"client_id\":\"\"}") == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake more keys", dcheck(1, 0, "{\"v\":1,\"client_id\":\"1\",\"x\":\"2\"}") == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("handshake 21 digits", dcheck(1, 0, "{\"v\":1,\"client_id\":\"123456789012345678901\"}") == BROKER_DISCORD_BAD_HANDSHAKE);
    CHECK("set activity", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"1\",\"args\":{\"pid\":1,\"activity\":{}}}") == BROKER_DISCORD_PASS);
    CHECK("another command", dcheck(1, 1, "{\"cmd\":\"AUTHORIZE\",\"args\":{}}") == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("a second cmd", dcheck(1, 1, "{\"cmd\":\"SET_ACTIVITY\",\"cmd\":\"AUTHORIZE\"}") == BROKER_DISCORD_NOT_ACTIVITY);
    CHECK("pong", dcheck(1, 4, "{}") == BROKER_DISCORD_PASS);
    CHECK("close", dcheck(1, 2, "") == BROKER_DISCORD_PASS);
    CHECK("ping from the game", dcheck(1, 3, "{}") == BROKER_DISCORD_BAD_OP);
    CHECK("unknown op", dcheck(1, 9, "{}") == BROKER_DISCORD_BAD_OP);
    CHECK("from discord anything", dcheck(0, 1, "{\"evt\":\"READY\"}") == BROKER_DISCORD_PASS && dcheck(0, 3, "") == BROKER_DISCORD_PASS);
    CHECK("from discord unknown op", dcheck(0, 7, "") == BROKER_DISCORD_BAD_OP);
    static uint8_t big[BROKER_DISCORD_FRAME_MAX + 1];
    memcpy(big, "{\"cmd\":\"SET_ACTIVITY\",", 22);
    CHECK("too big to discord", broker_discord_check(1, 1, big, BROKER_DISCORD_OUT_JSON_MAX + 1) == BROKER_DISCORD_TOO_BIG);
    CHECK("too big from discord", broker_discord_check(0, 1, big, BROKER_DISCORD_FRAME_MAX + 1) == BROKER_DISCORD_TOO_BIG);
    /* a stream a byte at a time: two frames back to back */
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

int main(void) {
    framing();
    socketpair_frames();
    discord();
    policy();
    curl_status();
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "driver.c", Path(tmp) / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    lines = out.stdout.splitlines()
    bad = [l for l in lines if l.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d" % out.returncode]))
    if len(lines) < 60:
        raise SystemExit("FAIL: only %d checks ran" % len(lines))
    print("PASS: %d checks of the broker's framing, its Discord relay's checks and its rule for what it opens" % len(lines))


if __name__ == "__main__":
    main()
