/* host/broker_net.c and host/broker_net_frame.h driven from the command line, for tests/test_broker_net.py. Nothing here
   reaches the network: the link cases are refused before any address is looked up, or look up "localhost" alone.

     broker_net_test codec                       the frames and messages: round trips and every refusal, "codec ok <n>"
                                                 or "FAIL <what>" lines
     broker_net_test origin <url>                "ok <origin> <rest>", or "refused"
     broker_net_test granted <url> <any> [<origin>...]   1 or 0
     broker_net_test local <address>             1 or 0 (an IPv4 or IPv6 address as text)
     broker_net_test join <base> <location>      the joined URL, or "refused"
     broker_net_test headers <text>              "ok", or "refused <why>" ("\n" in the text is a newline)
     broker_net_test method <method> <has_body>  1 or 0
     broker_net_test link                        the in-process engine's answers to refused opens, one line an event;
                                                 "unavailable" when this system has no engine
     broker_net_test strict                      (Linux) the engine on a socket pair: a HELLO answered, then a malformed
                                                 frame ends the channel: "hello <version> <available>", "closed"
     broker_net_test peer <address> <lan>        1 when a connection to that address is refused
     broker_net_test clean <text> <keep_newlines>   the text the engine would send ("\n", "\t", "\xHH" in the text are
                                                 those bytes; in the output each byte below 0x20 or 0x7f is "<HH>")
     broker_net_test header <line>               the line the engine keeps (as clean shows it), or "dropped"
     broker_net_test resolve <host> <port> <addr>   the CURLOPT_RESOLVE entry, or "none"
     broker_net_test redirect <url> <status> <location> <method> <hop> <any> [<origin>...]
                                                 "follow <next> <method> <keep_body>", "answer" or "refused"
     broker_net_test sendcap <used> <n>          1 when the engine lets n more bytes go
     broker_net_test roll <window> <now> <rx> <tx>  the rate second after: "<window> <rx> <tx>"
     broker_net_test hop <url> <kind> <any> <lan> [<origin>...]   "<result> <address>" (bnet_hop_check)
     broker_net_test lenient                     (Linux) a game link on a socket pair, fed messages it cannot read: the
                                                 one connection fails, the link goes on; bnet_close's reason cleaned
     broker_net_test blocked                     (Linux) the in-process engine with a fetch stuck in its TLS handshake (a
                                                 local listener that never answers): a grant change closes it, closing the
                                                 link returns at once, a link opens again, bnet_shutdown quiesces
     broker_net_test broker                      (Linux) the link through bnet_use_broker to an engine in a child process
                                                 (broker_net_serve over a real socket pair): no broker, no link and no
                                                 engine; then link's cases answered from the child, which ends with the link
     broker_net_test nowait                      (Linux) the game's end of a broker's channel never blocks: sends into a
                                                 channel nobody reads are kept up to 16 MiB, then the link dies; kept
                                                 frames reach a broker that reads late, whole and in order
     broker_net_test pattern|endpoint <text>     (longshot/ipc, host/ipc_endpoint.h) "ok", or "refused <why>"
     broker_net_test match <pattern> <endpoint>  1 when the endpoint is one of the pattern's
     broker_net_test where <endpoint>            "<result> <path>" (bnet_ipc_resolve, from this environment)
     broker_net_test allowed <endpoint>          1 when this build's system mods declare it (bnet_ipc_allowed)
     broker_net_test ipc <dir>                   (Linux) the in-process engine's local connections to a fake peer at
                                                 <dir>/t-ipc-0 (XDG_RUNTIME_DIR=<dir>): queued sends, echo, the peer's and
                                                 the game's close, failed, unavailable, refused (grant, build, grammar),
                                                 the connection limit, the attempt rate, the bytes a second, a regrant
     broker_net_test ipcbroker <dir>             (Linux) the same through bnet_use_broker, the engine in a child process
     broker_net_test bound <dir>                 (Linux) the broker's engine keeps a grant to what the mod's own mod.json
                                                 declares: a grant the game made up (net:*, net.lan, a local endpoint, for
                                                 an id no manifest has) is refused, "bound <case> <result>" a line
   A broker's engine reads the mods' mod.json from BNET_TEST_MODS and BNET_TEST_SYSTEM (bgr_roots), which the check makes */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broker_grants.h"
#include "broker_net.h"
#include "broker_net_frame.h"
#include "ipc_endpoint.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#endif

static int fails, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { fails++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

/* ---- frames collected in memory ---- */

typedef struct {
    uint8_t *f[512];
    size_t n[512];
    int count;
} Frames;
static int collect(void *ctx, const uint8_t *frame, size_t size) {
    Frames *fs = (Frames *)ctx;
    if (fs->count >= 512) return 0;
    fs->f[fs->count] = (uint8_t *)malloc(size);
    memcpy(fs->f[fs->count], frame, size);
    fs->n[fs->count++] = size;
    return 1;
}
static void frames_free(Frames *fs) {
    for (int i = 0; i < fs->count; i++) free(fs->f[i]);
    fs->count = 0;
}

/* The message w holds, cut into frames and joined again on the other side: 1 with its fields in *m (bytes in *keep) */
static int round_trip(uint16_t type, uint32_t conn, BNetWriter *w, int from_engine, BNetMsg *m, uint8_t **keep, int *nframes) {
    Frames fs = {0};
    int ok = bnet_message_frames(type, conn, w->p, w->n, collect, &fs);
    free(w->p);
    w->p = NULL;
    BNetAsm a = {0};
    *keep = NULL;
    for (int i = 0; ok && i < fs.count; i++) {
        BNetFrame f;
        ok = bnet_frame_parse(fs.f[i], fs.n[i], from_engine, &f) == BNET_PARSE_OK && f.conn == conn;
        const int r = ok ? bnet_asm_feed(&a, &f) : -1;
        ok = r >= 0 && (r == 1) == (i == fs.count - 1);
    }
    if (nframes) *nframes = fs.count;
    frames_free(&fs);
    size_t len = 0;
    if (ok) *keep = bnet_asm_take(&a, &len);
    bnet_asm_free(&a);
    return ok && bnet_msg_parse(type, *keep, len, m);
}

static int str_is(BNetStr s, const char *t) { return s.n == strlen(t) && (!s.n || !memcmp(s.p, t, s.n)); }

/* A frame by hand: header fields and payload as given */
static size_t raw(uint8_t *out, unsigned type, unsigned flags, uint32_t length, uint32_t conn, unsigned chunk, size_t extra) {
    bnet_put16(out, (uint16_t)type);
    bnet_put16(out + 2, (uint16_t)flags);
    bnet_put32(out + 4, length);
    bnet_put32(out + 8, conn);
    out[12] = (uint8_t)chunk;
    memset(out + 13, 'x', extra);
    return 13 + extra;
}

static void codec(void) {
    BNetMsg *m = (BNetMsg *)malloc(sizeof *m);
    uint8_t *keep = NULL;
    int nf = 0;
    /* round trips, each type */
    {
        BNetWriter w = {0};
        bnet_wr32(&w, BNET_VERSION);
        CHECK(round_trip(BNET_M_HELLO, 0, &w, 0, m, &keep, NULL) && m->version == BNET_VERSION, "hello");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr32(&w, 7), bnet_wr8(&w, 0), bnet_wr8(&w, 1), bnet_wr16(&w, 2);
        bnet_wrcstr(&w, "wss://a.example"), bnet_wrcstr(&w, "https://b.example:8443");
        bnet_wr16(&w, 1), bnet_wrcstr(&w, "unix:$XDG_RUNTIME_DIR/x-{0-9}");
        bnet_wrcstr(&w, "mooki/fish");
        CHECK(round_trip(BNET_M_GRANT, 0, &w, 0, m, &keep, NULL) && m->mod == 7 && !m->any && m->lan && m->norigins == 2 &&
              str_is(m->origins[1], "https://b.example:8443") && m->nipc == 1 &&
              str_is(m->ipc[0], "unix:$XDG_RUNTIME_DIR/x-{0-9}") && str_is(m->id, "mooki/fish"), "grant");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr32(&w, 3), bnet_wr8(&w, BNET_FETCH), bnet_wr32(&w, 5000);
        bnet_wrcstr(&w, "https://a.example/x?y"), bnet_wrcstr(&w, "POST"), bnet_wrcstr(&w, ""),
            bnet_wrcstr(&w, "x-a: 1\nx-b: 2\n"), bnet_wrstr(&w, "\0\1\2", 3);
        CHECK(round_trip(BNET_M_OPEN, 9, &w, 0, m, &keep, NULL) && m->mod == 3 && m->kind == BNET_FETCH &&
              m->timeout_ms == 5000 && str_is(m->url, "https://a.example/x?y") && str_is(m->method, "POST") &&
              str_is(m->headers, "x-a: 1\nx-b: 2\n") && m->body.n == 3 && m->body.p[2] == 2, "open fetch");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr8(&w, 0), bnet_wrcstr(&w, "h\xC3\xA9llo");
        CHECK(round_trip(BNET_M_SEND, 4, &w, 0, m, &keep, NULL) && !m->binary && str_is(m->data, "h\xC3\xA9llo"), "send text");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr16(&w, 4001), bnet_wrcstr(&w, "bye");
        CHECK(round_trip(BNET_M_CLOSE, 4, &w, 0, m, &keep, NULL) && m->code == 4001 && str_is(m->reason, "bye"), "close");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr32(&w, BNET_VERSION), bnet_wr8(&w, 1);
        CHECK(round_trip(BNET_M_HELLO_R, 0, &w, 1, m, &keep, NULL) && m->available == 1, "hello reply");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr32(&w, BNET_OK), bnet_wr16(&w, 200), bnet_wrcstr(&w, "https://a.example/"), bnet_wrcstr(&w, ""),
            bnet_wrcstr(&w, "content-type: text/plain\n");
        CHECK(round_trip(BNET_M_OPENED, 4, &w, 1, m, &keep, NULL) && m->status == 200 &&
              str_is(m->headers, "content-type: text/plain\n"), "opened");
        free(keep);
    }
    {
        BNetWriter w = {0};
        bnet_wr32(&w, BNET_E_ADDRESS), bnet_wr16(&w, 1006), bnet_wrcstr(&w, "why");
        CHECK(round_trip(BNET_M_CLOSED, 4, &w, 1, m, &keep, NULL) && m->result == BNET_E_ADDRESS && m->code == 1006, "closed");
        free(keep);
    }
    /* a message of the largest size, cut into many frames and joined */
    {
        uint8_t *big = (uint8_t *)malloc(BNET_MESSAGE_MAX);
        for (size_t i = 0; i < BNET_MESSAGE_MAX; i++) big[i] = (uint8_t)(i * 7);
        BNetWriter w = {0};
        bnet_wr8(&w, 1), bnet_wrstr(&w, big, BNET_MESSAGE_MAX);
        const int ok = round_trip(BNET_M_DATA, 5, &w, 1, m, &keep, &nf);
        CHECK(ok && m->binary && m->data.n == BNET_MESSAGE_MAX && !memcmp(m->data.p, big, BNET_MESSAGE_MAX), "data 1 MiB");
        CHECK(nf == (int)((1 + 4 + BNET_MESSAGE_MAX + BNET_CHUNK_MAX - 1) / BNET_CHUNK_MAX), "data 1 MiB: its frames");
        free(keep);
        /* one byte more is refused whole: by the reader's limit, and by the assembler's */
        BNetWriter w2 = {0};
        bnet_wr8(&w2, 1), bnet_wr32(&w2, BNET_MESSAGE_MAX + 1), bnet_wr(&w2, big, BNET_MESSAGE_MAX), bnet_wr8(&w2, 0);
        Frames fs = {0};
        bnet_message_frames(BNET_M_DATA, 5, w2.p, w2.n, collect, &fs);
        free(w2.p);
        BNetAsm a = {0};
        int r = 0;
        for (int i = 0; i < fs.count && r >= 0; i++) {
            BNetFrame f;
            r = bnet_frame_parse(fs.f[i], fs.n[i], 1, &f);
            if (r == BNET_PARSE_OK) r = bnet_asm_feed(&a, &f);
        }
        CHECK(r == BNET_PARSE_OVERSIZE, "data past its size: refused by the assembler");
        bnet_asm_free(&a);
        frames_free(&fs);
        free(big);
    }
    /* frames that break the rules */
    {
        uint8_t b[BNET_FRAME_MAX + 64];
        BNetFrame f;
        CHECK(bnet_frame_parse(b, 7, 0, &f) == BNET_PARSE_SHORT, "short header");
        size_t n = raw(b, BNET_M_SEND, 0, 5 + 3, 1, 3, 3);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_OK, "a good frame");
        CHECK(bnet_frame_parse(b, n, 1, &f) == BNET_PARSE_TYPE, "the game's type at the game");
        CHECK(bnet_frame_parse(b, n - 1, 0, &f) == BNET_PARSE_LENGTH, "a length longer than what came");
        n = raw(b, BNET_M_SEND, 1, 5 + 3, 1, 3, 3);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_FLAGS, "header flags");
        n = raw(b, BNET_M_SEND, 0, 5 + 3, 1, 7, 3);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_FLAGS, "chunk bits");
        n = raw(b, 6, 0, 5, 1, 3, 0);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_TYPE, "type 6");
        n = raw(b, 0, 0, 5, 1, 3, 0);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_TYPE, "type 0");
        n = raw(b, 21, 0, 5, 1, 3, 0);
        CHECK(bnet_frame_parse(b, n, 1, &f) == BNET_PARSE_TYPE, "type 21");
        n = raw(b, BNET_M_OPEN, 0, 5, 0, 3, 0);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_CONN, "a connection's message on conn 0");
        n = raw(b, BNET_M_GRANT, 0, 5, 2, 3, 0);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_CONN, "a link's message on a connection");
        bnet_put16(b, BNET_M_SEND), bnet_put16(b + 2, 0), bnet_put32(b + 4, 4);
        CHECK(bnet_frame_parse(b, 12, 0, &f) == BNET_PARSE_SHORT, "a payload shorter than conn and chunk");
        n = raw(b, BNET_M_SEND, 0, BNET_PAYLOAD_MAX + 1, 1, 3, BNET_PAYLOAD_MAX + 1 - 5);
        CHECK(bnet_frame_parse(b, n, 0, &f) == BNET_PARSE_OVERSIZE, "a payload over 16 KiB");
        CHECK(bnet_frame_parse(b, BNET_FRAME_MAX + 1, 0, &f) == BNET_PARSE_OVERSIZE, "a datagram over the frame's size");
        CHECK(bnet_frame_put(b, sizeof b, BNET_M_SEND, 1, 3, b, BNET_CHUNK_MAX + 1) == 0, "put: a piece too big");
    }
    /* order */
    {
        uint8_t b[64];
        BNetFrame f;
        BNetAsm a = {0};
        size_t n = raw(b, BNET_M_SEND, 0, 5 + 2, 1, 0, 2);
        bnet_frame_parse(b, n, 0, &f);
        CHECK(bnet_asm_feed(&a, &f) == BNET_PARSE_ORDER, "a middle piece first");
        n = raw(b, BNET_M_SEND, 0, 5 + 2, 1, BNET_CHUNK_FIRST, 2);
        bnet_frame_parse(b, n, 0, &f);
        CHECK(bnet_asm_feed(&a, &f) == 0, "a first piece");
        CHECK(bnet_asm_feed(&a, &f) == BNET_PARSE_ORDER, "a second first piece");
        bnet_asm_free(&a);
        n = raw(b, BNET_M_SEND, 0, 5 + 2, 1, BNET_CHUNK_FIRST, 2);
        bnet_frame_parse(b, n, 0, &f);
        bnet_asm_feed(&a, &f);
        n = raw(b, BNET_M_CLOSE, 0, 5 + 2, 1, BNET_CHUNK_LAST, 2);
        bnet_frame_parse(b, n, 0, &f);
        CHECK(bnet_asm_feed(&a, &f) == BNET_PARSE_ORDER, "another type mid-message");
        bnet_asm_free(&a);
        /* a CLOSE past its size (2 + 4 + 123) in two pieces */
        uint8_t big[200];
        n = raw(big, BNET_M_CLOSE, 0, 5 + 100, 1, BNET_CHUNK_FIRST, 100);
        bnet_frame_parse(big, n, 0, &f);
        CHECK(bnet_asm_feed(&a, &f) == 0, "close: first piece");
        bnet_frame_parse(big, raw(big, BNET_M_CLOSE, 0, 5 + 100, 1, BNET_CHUNK_LAST, 100), 0, &f);
        CHECK(bnet_asm_feed(&a, &f) == BNET_PARSE_OVERSIZE, "close past its size");
        bnet_asm_free(&a);
    }
    /* fields that break their rules */
    {
        BNetWriter w = {0};
        bnet_wr32(&w, 1), bnet_wr8(&w, 0);
        CHECK(!bnet_msg_parse(BNET_M_HELLO, w.p, w.n, m), "bytes left over");
        free(w.p);
        BNetWriter g = {0};
        bnet_wr32(&g, 1), bnet_wr8(&g, 2), bnet_wr8(&g, 0), bnet_wr16(&g, 0);
        CHECK(!bnet_msg_parse(BNET_M_GRANT, g.p, g.n, m), "grant: any 2");
        free(g.p);
        BNetWriter g2 = {0};
        bnet_wr32(&g2, 1), bnet_wr8(&g2, 0), bnet_wr8(&g2, 0), bnet_wr16(&g2, BNET_ORIGINS_MAX + 1);
        CHECK(!bnet_msg_parse(BNET_M_GRANT, g2.p, g2.n, m), "grant: too many origins");
        free(g2.p);
        BNetWriter g3 = {0};
        bnet_wr32(&g3, 1), bnet_wr8(&g3, 0), bnet_wr8(&g3, 0), bnet_wr16(&g3, 0), bnet_wr16(&g3, BNET_IPC_PATTERNS_MAX + 1);
        CHECK(!bnet_msg_parse(BNET_M_GRANT, g3.p, g3.n, m), "grant: too many local endpoints");
        free(g3.p);
        BNetWriter g4 = {0};
        bnet_wr32(&g4, 1), bnet_wr8(&g4, 0), bnet_wr8(&g4, 0), bnet_wr16(&g4, 0);
        CHECK(!bnet_msg_parse(BNET_M_GRANT, g4.p, g4.n, m), "grant: version 1's, without its local endpoints");
        free(g4.p);
        BNetWriter g5 = {0};
        bnet_wr32(&g5, 1), bnet_wr8(&g5, 0), bnet_wr8(&g5, 0), bnet_wr16(&g5, 0), bnet_wr16(&g5, 0);
        CHECK(!bnet_msg_parse(BNET_M_GRANT, g5.p, g5.n, m), "grant: version 2's, without the mod's id");
        free(g5.p);
        BNetWriter g6 = {0};
        static char long_id[BNET_ID_MAX + 2];
        memset(long_id, 'a', BNET_ID_MAX + 1);
        bnet_wr32(&g6, 1), bnet_wr8(&g6, 0), bnet_wr8(&g6, 0), bnet_wr16(&g6, 0), bnet_wr16(&g6, 0), bnet_wrcstr(&g6, long_id);
        CHECK(!bnet_msg_parse(BNET_M_GRANT, g6.p, g6.n, m), "grant: an id past BNET_ID_MAX");
        free(g6.p);
        BNetWriter oi = {0};   /* (an IPC open with a method: refused) */
        bnet_wr32(&oi, 1), bnet_wr8(&oi, BNET_IPC), bnet_wr32(&oi, 0), bnet_wrcstr(&oi, "unix:/a"), bnet_wrcstr(&oi, "GET");
        for (int i = 0; i < 3; i++) bnet_wrcstr(&oi, "");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, oi.p, oi.n, m), "open: ipc with a method");
        free(oi.p);
        BNetWriter oj = {0};
        bnet_wr32(&oj, 1), bnet_wr8(&oj, BNET_IPC), bnet_wr32(&oj, 0), bnet_wrcstr(&oj, "unix:/a");
        for (int i = 0; i < 4; i++) bnet_wrcstr(&oj, "");
        CHECK(bnet_msg_parse(BNET_M_OPEN, oj.p, oj.n, m) && m->kind == BNET_IPC && str_is(m->url, "unix:/a"), "open: ipc");
        free(oj.p);
        BNetWriter o = {0};
        bnet_wr32(&o, 1), bnet_wr8(&o, 3), bnet_wr32(&o, 0);
        for (int i = 0; i < 5; i++) bnet_wrcstr(&o, "");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, o.p, o.n, m), "open: kind 3 (no such kind)");
        free(o.p);
        BNetWriter o2 = {0};
        bnet_wr32(&o2, 1), bnet_wr8(&o2, BNET_WEBSOCKET), bnet_wr32(&o2, 0), bnet_wrcstr(&o2, "wss://a"), bnet_wrcstr(&o2, ""),
            bnet_wrcstr(&o2, ""), bnet_wrcstr(&o2, ""), bnet_wrcstr(&o2, "body");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, o2.p, o2.n, m), "open: a WebSocket with a body");
        free(o2.p);
        BNetWriter o3 = {0};
        bnet_wr32(&o3, 1), bnet_wr8(&o3, BNET_FETCH), bnet_wr32(&o3, BNET_TIMEOUT_MAX_MS + 1);
        for (int i = 0; i < 5; i++) bnet_wrcstr(&o3, "");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, o3.p, o3.n, m), "open: a timeout too long");
        free(o3.p);
        BNetWriter o4 = {0};
        bnet_wr32(&o4, 1), bnet_wr8(&o4, BNET_FETCH), bnet_wr32(&o4, 0), bnet_wrstr(&o4, "https://a\0b", 11);
        for (int i = 0; i < 4; i++) bnet_wrcstr(&o4, "");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, o4.p, o4.n, m), "open: a NUL in the URL");
        free(o4.p);
        BNetWriter o5 = {0};
        bnet_wr32(&o5, 1), bnet_wr8(&o5, BNET_FETCH), bnet_wr32(&o5, 0), bnet_wrcstr(&o5, "https://a"), bnet_wrcstr(&o5, "GET"),
            bnet_wrcstr(&o5, ""), bnet_wrcstr(&o5, "x-a: 1\r\nx-b: 2\n"), bnet_wrcstr(&o5, "");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, o5.p, o5.n, m), "open: a CR in the headers");
        free(o5.p);
        BNetWriter s = {0};
        bnet_wr8(&s, 0), bnet_wrcstr(&s, "\xED\xA0\x80");
        CHECK(!bnet_msg_parse(BNET_M_SEND, s.p, s.n, m), "send: text with a surrogate");
        free(s.p);
        BNetWriter s2 = {0};
        bnet_wr8(&s2, 1), bnet_wrcstr(&s2, "\xED\xA0\x80");
        CHECK(bnet_msg_parse(BNET_M_SEND, s2.p, s2.n, m), "send: the same bytes as binary");
        free(s2.p);
        BNetWriter s3 = {0};
        bnet_wr8(&s3, 0), bnet_wr32(&s3, 10), bnet_wr(&s3, "abc", 3);
        CHECK(!bnet_msg_parse(BNET_M_SEND, s3.p, s3.n, m), "send: a length past the bytes");
        free(s3.p);
        BNetWriter r = {0};
        bnet_wr32(&r, 99), bnet_wr16(&r, 0), bnet_wrcstr(&r, ""), bnet_wrcstr(&r, ""), bnet_wrcstr(&r, "");
        CHECK(!bnet_msg_parse(BNET_M_OPENED, r.p, r.n, m), "opened: no such result");
        free(r.p);
        BNetWriter c = {0};
        bnet_wr16(&c, 1000), bnet_wrcstr(&c, "a\x01");
        CHECK(!bnet_msg_parse(BNET_M_CLOSE, c.p, c.n, m), "close: a control character");
        free(c.p);
    }
    CHECK(bnet_utf8_ok((const uint8_t *)"\xF0\x9F\x98\x80", 4) && !bnet_utf8_ok((const uint8_t *)"\xC0\x80", 2) &&
          !bnet_utf8_ok((const uint8_t *)"\xF4\x90\x80\x80", 4) && !bnet_utf8_ok((const uint8_t *)"\xE2\x82", 2), "utf-8");
    free(m);
    if (!fails) printf("codec ok %d\n", checks);
}

/* "\\n", "\\r", "\\t" and "\\xHH" made those bytes; the new length */
static size_t unescape(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (p[0] == '\\' && p[1] == 'n') *o++ = '\n', p++;
        else if (p[0] == '\\' && p[1] == 'r') *o++ = '\r', p++;
        else if (p[0] == '\\' && p[1] == 't') *o++ = '\t', p++;
        else if (p[0] == '\\' && p[1] == 'x' && p[2] && p[3]) {
            char hex[3] = {p[2], p[3], 0};
            *o++ = (char)strtol(hex, NULL, 16), p += 3;
        } else *o++ = *p;
    }
    *o = 0;
    return (size_t)(o - s);
}

/* A text with its control bytes shown as <HH> */
static void show(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) printf("<%02x>", c);
        else putchar(c);
    }
    putchar('\n');
}

static void print_event(const BNetEvent *ev) {
    printf("event %d conn %u result %s status %d code %d url %s reason %s\n", ev->type, ev->conn, bnet_result_name(ev->result),
           ev->status, ev->code, ev->url ? ev->url : "-", ev->reason ? ev->reason : "-");
}

static void sleep_a_bit(void) {
#ifdef _WIN32
    Sleep(10);
#else
    struct timespec t = {0, 10000000L};
    nanosleep(&t, NULL);
#endif
}

/* Opens an engine refuses before it looks anything up, and one to localhost (on this PC: refused without net.lan), over
   the link l. Each answer is an OPENED and a CLOSED; l is closed */
static int link_run(BNetLink *l) {
    const char *one[] = {"https://api.example.org"};
    const char *local[] = {"https://localhost:8443"};
    bnet_grant(l, 1, "test/one", 0, 0, one, 1, NULL, 0);
    bnet_grant(l, 2, "test/two", 0, 0, local, 1, NULL, 0);
    bnet_open(l, 1, 10, BNET_FETCH, "https://other.example.org/x", "GET", NULL, NULL, NULL, 0, 5000);   /* not granted */
    bnet_open(l, 1, 11, BNET_WEBSOCKET, "https://api.example.org/ws", NULL, NULL, NULL, NULL, 0, 5000);   /* scheme */
    bnet_open(l, 1, 12, BNET_FETCH, "https://api.example.org/", "GET", "host: evil.example\n", NULL, NULL, 0, 5000);
    bnet_open(l, 1, 13, BNET_FETCH, "https://api.example.org/", "GET", NULL, NULL, (const uint8_t *)"b", 1, 5000);
    bnet_open(l, 3, 14, BNET_FETCH, "https://api.example.org/", "GET", NULL, NULL, NULL, 0, 5000);   /* no grant at all */
    bnet_open(l, 2, 15, BNET_FETCH, "https://localhost:8443/", "GET", NULL, NULL, NULL, 0, 5000);   /* loopback */
    int closed = 0;
    for (int spins = 0; closed < 6 && spins < 1000; spins++) {
        BNetEvent ev;
        const int r = bnet_poll(l, &ev);
        if (r < 0) return printf("FAIL the link died\n"), bnet_link_close(l), 1;
        if (!r) {
            sleep_a_bit();
            continue;
        }
        print_event(&ev);
        closed += ev.type == BNET_EV_CLOSED;
        bnet_event_free(&ev);
    }
    bnet_link_close(l);
    printf("done %d\n", closed);
    return 0;
}
/* The in-process engine's answers */
static int link_cases(void) {
    if (!bnet_available()) return printf("unavailable\n"), 0;
    BNetLink *l = bnet_link_open();
    if (!l) return printf("FAIL no link\n"), 1;
    return link_run(l);
}

#ifdef __linux__
static void *serve(void *arg) {
    broker_net_serve((int)(intptr_t)arg);
    return NULL;
}
static int strict(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) return printf("FAIL socketpair\n"), 1;
    pthread_t t;
    pthread_create(&t, NULL, serve, (void *)(intptr_t)sv[1]);
    uint8_t frame[64], body[4];
    bnet_put32(body, BNET_VERSION);
    size_t n = bnet_frame_put(frame, sizeof frame, BNET_M_HELLO, 0, BNET_CHUNK_FIRST | BNET_CHUNK_LAST, body, 4);
    send(sv[0], frame, n, 0);
    uint8_t in[BNET_FRAME_MAX + 1];
    struct pollfd pf = {sv[0], POLLIN, 0};
    if (poll(&pf, 1, 5000) == 1) {
        const ssize_t got = recv(sv[0], in, sizeof in, 0);
        BNetFrame f;
        BNetMsg *m = (BNetMsg *)malloc(sizeof *m);
        if (got > 0 && bnet_frame_parse(in, (size_t)got, 1, &f) == BNET_PARSE_OK && f.type == BNET_M_HELLO_R &&
            bnet_msg_parse(f.type, f.data, f.n, m))
            printf("hello %u %d\n", m->version, m->available);
        free(m);
    }
    frame[2] = 1;   /* (header flags: not 0) */
    send(sv[0], frame, n, 0);
    if (poll(&pf, 1, 5000) == 1 && recv(sv[0], in, sizeof in, 0) == 0) printf("closed\n");
    pthread_join(t, NULL);
    close(sv[0]);
    return 0;
}
#endif

#ifdef __linux__
/* An engine's message, written on the engine's end of a socket pair */
static int put_fd(void *ctx, const uint8_t *frame, size_t size) { return send(*(int *)ctx, frame, size, 0) == (ssize_t)size; }
static void engine_says(int fd, uint16_t type, uint32_t conn, BNetWriter *w) {
    bnet_message_frames(type, conn, w->p, w->n, put_fd, &fd);
    free(w->p);
    w->p = NULL;
}
static void opened(int fd, uint32_t conn, const char *protocol, const char *headers) {
    BNetWriter w = {0};
    bnet_wr32(&w, BNET_OK), bnet_wr16(&w, 101), bnet_wrcstr(&w, "wss://a.example/"), bnet_wrcstr(&w, protocol),
        bnet_wrcstr(&w, headers);
    engine_says(fd, BNET_M_OPENED, conn, &w);
}
static int poll_one(BNetLink *l, BNetEvent *ev) {
    for (int i = 0; i < 500; i++) {
        const int r = bnet_poll(l, ev);
        if (r) return r;
        sleep_a_bit();
    }
    return 0;
}

static int lenient(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) return printf("FAIL socketpair\n"), 1;
    BNetLink *l = bnet_link_from_fd(sv[0]);
    uint8_t in[BNET_FRAME_MAX + 1];
    recv(sv[1], in, sizeof in, 0);   /* (its HELLO) */
    BNetWriter hr = {0};
    bnet_wr32(&hr, BNET_VERSION), bnet_wr8(&hr, 1);
    engine_says(sv[1], BNET_M_HELLO_R, 0, &hr);
    /* conn 5: a protocol with a tab (the game's reader refuses it); then its data and its CLOSED, which are dropped */
    opened(sv[1], 5, "a\tb", "");
    BNetWriter d = {0};
    bnet_wr8(&d, 0), bnet_wrcstr(&d, "late");
    engine_says(sv[1], BNET_M_DATA, 5, &d);
    BNetWriter c = {0};
    bnet_wr32(&c, BNET_OK), bnet_wr16(&c, 1000), bnet_wrcstr(&c, "");
    engine_says(sv[1], BNET_M_CLOSED, 5, &c);
    /* conn 6: a header value with DEL; conn 7: a header name with a tab; conn 8: fine */
    opened(sv[1], 6, "", "x-a: b\x7f\n");
    opened(sv[1], 7, "", "x\ta: b\n");
    opened(sv[1], 8, "chat", "x-a: b\n");
    for (int i = 0; i < 4; i++) {
        BNetEvent ev;
        const int r = poll_one(l, &ev);
        if (r <= 0) {
            printf("poll %d\n", r);
            break;
        }
        print_event(&ev);
        bnet_event_free(&ev);
    }
    BNetEvent ev;
    printf("then %d\n", bnet_poll(l, &ev));   /* (nothing more: 5's data and CLOSED were dropped) */
    /* what the game told the engine: a CLOSE for each connection that failed here */
    struct pollfd pf = {sv[1], POLLIN, 0};
    BNetMsg *m = (BNetMsg *)malloc(sizeof *m);
    while (poll(&pf, 1, 200) == 1) {
        const ssize_t got = recv(sv[1], in, sizeof in, 0);
        BNetFrame f;
        if (got > 0 && bnet_frame_parse(in, (size_t)got, 0, &f) == BNET_PARSE_OK && f.type == BNET_M_CLOSE &&
            bnet_msg_parse(f.type, f.data, f.n, m))
            printf("close-sent %u\n", f.conn);
        else break;
    }
    /* bnet_close's reason: what the engine's reader takes */
    bnet_close(l, 9, 1000, "a\x7f\tb");
    if (poll(&pf, 1, 1000) == 1) {
        const ssize_t got = recv(sv[1], in, sizeof in, 0);
        BNetFrame f;
        if (got > 0 && bnet_frame_parse(in, (size_t)got, 0, &f) == BNET_PARSE_OK && bnet_msg_parse(f.type, f.data, f.n, m))
            printf("reason ["), show((const char *)m->reason.p, m->reason.n);
        else printf("reason refused\n");
    }
    free(m);
    bnet_link_close(l);
    close(sv[1]);
    return 0;
}

static int blocked(void) {
    if (!bnet_available()) return printf("unavailable\n"), 0;
    const int lsock = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK), a.sin_port = 0;
    socklen_t al = sizeof a;
    if (lsock < 0 || bind(lsock, (struct sockaddr *)&a, sizeof a) || listen(lsock, 8) ||
        getsockname(lsock, (struct sockaddr *)&a, &al))
        return printf("FAIL listener\n"), 1;
    char origin[64], url[80];
    snprintf(origin, sizeof origin, "https://127.0.0.1:%d", ntohs(a.sin_port));
    snprintf(url, sizeof url, "%s/", origin);
    BNetLink *l = bnet_link_open();
    if (!l) return printf("unavailable\n"), 0;
    const char *mine[] = {origin}, *other[] = {"https://other.example"};
    bnet_grant(l, 1, "test/blocked", 0, 1, mine, 1, NULL, 0);
    bnet_open(l, 1, 1, BNET_FETCH, url, "GET", NULL, NULL, NULL, 0, 60000);
    struct timespec t = {0, 300000000L};
    nanosleep(&t, NULL);   /* (its thread is in the TLS handshake now: the listener never answers) */
    bnet_grant(l, 1, "test/blocked", 0, 1, other, 1, NULL, 0);   /* (the grant no longer covers it) */
    int result = -1;
    for (int i = 0; i < 1000 && result < 0; i++) {   /* (up to 10 s) */
        BNetEvent ev;
        const int r = bnet_poll(l, &ev);
        if (r < 0) break;
        if (r && ev.type == BNET_EV_CLOSED && ev.conn == 1) result = ev.result;
        if (r) bnet_event_free(&ev);
        else sleep_a_bit();
    }
    printf("regrant %s\n", result < 0 ? "none" : bnet_result_name(result));
    bnet_grant(l, 1, "test/blocked", 0, 1, mine, 1, NULL, 0);
    bnet_open(l, 1, 2, BNET_FETCH, url, "GET", NULL, NULL, NULL, 0, 60000);
    nanosleep(&t, NULL);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bnet_link_close(l);   /* (connection 2 is still stuck: this must not wait for it) */
    clock_gettime(CLOCK_MONOTONIC, &t1);
    printf("close_ms %ld\n", (long)((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000));
    BNetLink *again = bnet_link_open();
    printf("reopen %s\n", again ? "ok" : "failed");
    bnet_link_close(again);
    printf("shutdown %d\n", bnet_shutdown());
    close(lsock);
    return 0;
}
#endif

#ifdef __linux__
/* ---- the link to an engine in another process, as the broker serves it ---- */
static pid_t broker_child = -1;
static int broker_calls;
/* a "broker": a child process that serves the engine on its end of a socket pair, and the game's end */
static int fork_broker_channel(void) {
    broker_calls++;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) return -1;
    const pid_t pid = fork();
    if (pid < 0) return close(sv[0]), close(sv[1]), -1;
    if (pid == 0) {
        close(sv[0]);
        alarm(60);
        broker_net_serve(sv[1]);
        _exit(0);
    }
    close(sv[1]);
    broker_child = pid;
    return sv[0];
}
static int child_running(void) { return 1; }
static int none_running(void) { return 0; }
static int broker_case(void) {
    printf("available %d\n", bnet_available());   /* (this system's: the child's engine has the same libcurl) */
    bnet_use_broker(none_running, fork_broker_channel);
    BNetLink *none = bnet_link_open();
    printf("no-broker %s %d %d\n", none ? "link" : "none", bnet_available(), broker_calls);
    if (none) bnet_link_close(none);
    bnet_use_broker(child_running, fork_broker_channel);
    BNetLink *l = bnet_link_open();
    if (!l || broker_child <= 0) return printf("FAIL no link to the child\n"), 1;
    printf("child %d\n", broker_child != getpid());
    link_run(l);   /* (closes the link: the child's engine sees its channel end) */
    int status = -1, waited = 0;
    for (int i = 0; i < 500 && !waited; i++) {
        waited = waitpid(broker_child, &status, WNOHANG) == broker_child;
        if (!waited) sleep_a_bit();
    }
    if (!waited) kill(broker_child, SIGKILL), waitpid(broker_child, &status, 0);
    printf("child-ended %s\n", waited && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? "yes" : "no");
    return 0;
}

static int64_t ms_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
typedef struct { int fd, messages, bytes_ok; } Drain;
/* the late broker: reads the game's frames until the HELLO and 3 SENDs of 1 MiB came whole */
static void *drain(void *arg) {
    Drain *d = (Drain *)arg;
    static uint8_t in[BNET_FRAME_MAX + 1];
    size_t got_bytes = 0;
    d->bytes_ok = 1;
    for (int64_t until = ms_now() + 10000; d->messages < 4 && ms_now() < until;) {
        struct pollfd pf = {d->fd, POLLIN, 0};
        if (poll(&pf, 1, 100) != 1) continue;
        const ssize_t n = recv(d->fd, in, sizeof in, 0);
        BNetFrame f;
        if (n <= 0 || bnet_frame_parse(in, (size_t)n, 0, &f) != BNET_PARSE_OK) break;
        if (f.type == BNET_M_SEND) {
            got_bytes += f.n;
            if ((f.chunk & BNET_CHUNK_FIRST) && f.n > 5 && f.data[5] != (uint8_t)('a' + d->messages - 1)) d->bytes_ok = 0;   /* (in order) */
        }
        if (f.chunk & BNET_CHUNK_LAST) __atomic_add_fetch(&d->messages, 1, __ATOMIC_ACQ_REL);
    }
    if (got_bytes != 3 * ((1u << 20) + 5)) d->bytes_ok = 0;   /* (u8 binary, u32 length, then the data) */
    return NULL;
}
static int nowait(void) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) return printf("FAIL socketpair\n"), 1;
    BNetLink *l = bnet_link_from_fd(sv[0]);
    uint8_t *big = (uint8_t *)malloc(1u << 20);
    memset(big, 'x', 1u << 20);
    const int64_t t0 = ms_now();
    int kept = 0;
    for (int i = 0; i < 40 && bnet_send(l, 1, 1, big, 1u << 20); i++) kept++;   /* (nobody reads sv[1]) */
    const int64_t took = ms_now() - t0;
    BNetEvent ev;
    printf("kept %d ms %lld poll %d\n", kept, (long long)took, bnet_poll(l, &ev));
    bnet_link_close(l);
    close(sv[1]);

    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) return printf("FAIL socketpair\n"), 1;
    l = bnet_link_from_fd(sv[0]);
    int sent = 0;
    for (int i = 0; i < 3; i++) {
        big[0] = (uint8_t)('a' + i);
        sent += bnet_send(l, 1, 1, big, 1u << 20);
    }
    Drain d = {sv[1], 0, 0};
    pthread_t t;
    pthread_create(&t, NULL, drain, &d);
    for (int64_t until = ms_now() + 10000; ms_now() < until && __atomic_load_n(&d.messages, __ATOMIC_ACQUIRE) < 4;) {
        if (bnet_poll(l, &ev) < 0) break;   /* (each look sends what waits) */
        sleep_a_bit();
    }
    pthread_join(t, NULL);
    printf("late sent %d messages %d whole %d\n", sent, d.messages, d.bytes_ok);
    bnet_link_close(l);
    close(sv[1]);
    free(big);
    return 0;
}
#endif

#ifdef __linux__
/* ---- longshot/ipc: the engine's local connections to a fake peer (a Unix socket in a short folder: XDG_RUNTIME_DIR) ----
   The peer accepts every connection, each on a thread of its own: it echoes what comes, and on "quit" answers "bye" and
   closes; on "hold" it keeps the connection and reads nothing more. */
#include <sys/un.h>

static int peer_fd = -1;
static void *peer_conn(void *arg) {
    const int fd = (int)(intptr_t)arg;
    char b[70000];
    for (;;) {
        const ssize_t n = recv(fd, b, sizeof b, 0);
        if (n <= 0) break;
        if (n == 4 && !memcmp(b, "quit", 4)) {
            send(fd, "bye", 3, MSG_NOSIGNAL);
            break;
        }
        if (n == 4 && !memcmp(b, "hold", 4)) {
            sleep(30);
            break;
        }
        if (n < 1000) send(fd, b, (size_t)n, MSG_NOSIGNAL);   /* (the big sends of the rate case are dropped) */
    }
    close(fd);
    return NULL;
}
static void *peer_main(void *arg) {
    (void)arg;
    for (;;) {
        const int c = accept(peer_fd, NULL, NULL);
        if (c < 0) return NULL;
        pthread_t t;
        pthread_create(&t, NULL, peer_conn, (void *)(intptr_t)c);
        pthread_detach(t);
    }
}
static int peer_start(const char *dir) {
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/t-ipc-0", dir);
    unlink(a.sun_path);
    peer_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (peer_fd < 0 || bind(peer_fd, (struct sockaddr *)&a, sizeof a) || listen(peer_fd, 16)) return 0;
    pthread_t t;
    pthread_create(&t, NULL, peer_main, NULL);
    pthread_detach(t);
    return 1;
}

/* what the link said of each connection */
typedef struct {
    int opened, opened_result, closed, closed_result;
    char data[256];
    size_t ndata;
    char reason[256];
} IpcSeen;
static IpcSeen seen[128];
static void pump(BNetLink *l) {
    BNetEvent ev;
    for (int r; (r = bnet_poll(l, &ev)) == 1; bnet_event_free(&ev)) {
        if (ev.conn >= 128) continue;
        IpcSeen *s = &seen[ev.conn];
        if (ev.type == BNET_EV_OPENED) s->opened = 1, s->opened_result = ev.result;
        if (ev.type == BNET_EV_DATA && ev.binary)
            for (size_t i = 0; i < ev.len && s->ndata + 1 < sizeof s->data; i++) s->data[s->ndata++] = (char)ev.data[i];
        if (ev.type == BNET_EV_CLOSED)
            s->closed = 1, s->closed_result = ev.result, snprintf(s->reason, sizeof s->reason, "%s", ev.reason ? ev.reason : "");
    }
}
#define WAIT(l, cond, ms) do { for (int64_t until_ = ms_now() + (ms); !(cond) && ms_now() < until_;) { pump(l); sleep_a_bit(); } } while (0)

static int ipc_cases(const char *dir, int broker) {
    memset(seen, 0, sizeof seen);
    if (!peer_start(dir)) return printf("FAIL no peer at %s\n", dir), 1;
    bnet_ipc_allow_test("unix:$XDG_RUNTIME_DIR/t-ipc-{0-9}");
    bnet_ipc_allow_test("unix:$TMPDIR/t-ipc-{0-9}");
    if (broker) bnet_use_broker(child_running, fork_broker_channel);
    unsetenv("TMPDIR");   /* (the child, forked at the link's open, has none either) */
    BNetLink *l = bnet_link_open();
    if (!l) return printf("FAIL no link\n"), 1;
    const char *mine[] = {"unix:$XDG_RUNTIME_DIR/t-ipc-{0-9}", "unix:$XDG_RUNTIME_DIR/x-ipc-{0-9}", "unix:$TMPDIR/t-ipc-{0-9}"};
    bnet_grant(l, 1, "system/tipc", 0, 0, NULL, 0, mine, 3);
    bnet_grant(l, 2, "system/tipc", 0, 0, NULL, 0, mine, 1);
    bnet_grant(l, 3, "system/tipc", 0, 0, NULL, 0, mine, 1);
    bnet_grant(l, 4, "system/tipc", 0, 0, NULL, 0, mine, 1);
    const char *ep = "unix:$XDG_RUNTIME_DIR/t-ipc-0";

    /* sent before it is connected: queued, in order; echoed; the peer's close is a clean CLOSED */
    bnet_open(l, 1, 1, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
    bnet_send(l, 1, 1, (const uint8_t *)"hello", 5);
    WAIT(l, seen[1].ndata >= 5, 5000);
    CHECK(seen[1].opened && seen[1].opened_result == BNET_OK, "ipc: opened");
    CHECK(seen[1].ndata == 5 && !memcmp(seen[1].data, "hello", 5), "ipc: a send before it connected arrives, echoed back");
    bnet_send(l, 1, 1, (const uint8_t *)"quit", 4);
    WAIT(l, seen[1].closed, 5000);
    CHECK(seen[1].closed && seen[1].closed_result == BNET_OK && seen[1].ndata == 8 && !memcmp(seen[1].data + 5, "bye", 3),
          "ipc: the peer's last bytes, then its close: CLOSED ok");

    /* the game's own close */
    bnet_open(l, 1, 2, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
    WAIT(l, seen[2].opened, 5000);
    bnet_close(l, 2, 1000, "");
    WAIT(l, seen[2].closed, 5000);
    CHECK(seen[2].opened_result == BNET_OK && seen[2].closed && seen[2].closed_result == BNET_OK, "ipc: closed by the game");

    /* nothing there, an unset variable, not granted, not in the build's list, not an endpoint */
    bnet_open(l, 1, 3, BNET_IPC, "unix:$XDG_RUNTIME_DIR/t-ipc-5", NULL, NULL, NULL, NULL, 0, 2000);
    bnet_open(l, 1, 4, BNET_IPC, "unix:$TMPDIR/t-ipc-0", NULL, NULL, NULL, NULL, 0, 2000);
    bnet_open(l, 2, 5, BNET_IPC, "unix:$TMPDIR/t-ipc-0", NULL, NULL, NULL, NULL, 0, 2000);
    bnet_open(l, 1, 6, BNET_IPC, "unix:$XDG_RUNTIME_DIR/x-ipc-0", NULL, NULL, NULL, NULL, 0, 2000);
    bnet_open(l, 1, 7, BNET_IPC, "unix:$XDG_RUNTIME_DIR/../t-ipc-0", NULL, NULL, NULL, NULL, 0, 2000);
    bnet_open(l, 9, 8, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
    WAIT(l, seen[3].closed && seen[4].closed && seen[5].closed && seen[6].closed && seen[7].closed && seen[8].closed, 5000);
    CHECK(seen[3].opened_result == BNET_E_FAILED && seen[3].closed_result == BNET_E_FAILED, "ipc: nothing listens: failed");
    CHECK(seen[4].opened_result == BNET_E_UNAVAILABLE && strstr(seen[4].reason, "$TMPDIR"), "ipc: an unset variable: unavailable");
    CHECK(seen[5].opened_result == BNET_E_REFUSED, "ipc: an endpoint the mod was not granted: refused");
    CHECK(seen[6].opened_result == BNET_E_REFUSED && strstr(seen[6].reason, "this build"), "ipc: granted but not the build's: refused");
    CHECK(seen[7].opened_result == BNET_E_REFUSED, "ipc: not an endpoint: refused");
    CHECK(seen[8].opened_result == BNET_E_REFUSED, "ipc: a mod with no grant: refused");

    /* the connection limit: 4 held open, the 5th refused */
    for (uint32_t c = 10; c < 14; c++) {
        bnet_open(l, 2, c, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
        bnet_send(l, c, 1, (const uint8_t *)"hold", 4);
    }
    WAIT(l, seen[10].opened && seen[11].opened && seen[12].opened && seen[13].opened, 5000);
    bnet_open(l, 2, 14, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
    WAIT(l, seen[14].closed, 5000);
    CHECK(seen[13].opened_result == BNET_OK && seen[14].opened_result == BNET_E_LIMIT, "ipc: a fifth connection: limit");
    for (uint32_t c = 10; c < 14; c++) bnet_close(l, c, 1000, "");

    /* the attempt rate: 40 in 10 s, the 41st refused */
    for (uint32_t c = 20; c < 61; c++) {   /* (one at a time: each ends before the next, so none is the connection limit's) */
        bnet_open(l, 3, c, BNET_IPC, "unix:$XDG_RUNTIME_DIR/t-ipc-7", NULL, NULL, NULL, NULL, 0, 2000);
        WAIT(l, seen[c].closed, 5000);
    }
    int failed = 0;
    for (uint32_t c = 20; c < 60; c++) failed += seen[c].opened_result == BNET_E_FAILED;
    CHECK(failed == 40 && seen[60].opened_result == BNET_E_LIMIT, "ipc: the 41st attempt in 10 s: limit");

    /* bytes a second: past twice the rate in one second the engine closes it */
    bnet_open(l, 4, 70, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
    WAIT(l, seen[70].opened, 5000);
    static uint8_t big[BNET_IPC_MESSAGE_MAX];
    memset(big, 'z', sizeof big);
    for (int i = 0; i < 10; i++) bnet_send(l, 70, 1, big, sizeof big);
    WAIT(l, seen[70].closed, 5000);
    CHECK(seen[70].opened_result == BNET_OK && seen[70].closed_result == BNET_E_LIMIT, "ipc: past the bytes a second: limit");
    /* a grant taken back closes what it covered */
    bnet_open(l, 1, 71, BNET_IPC, ep, NULL, NULL, NULL, NULL, 0, 2000);
    bnet_send(l, 71, 1, (const uint8_t *)"hold", 4);
    WAIT(l, seen[71].opened, 5000);
    bnet_grant(l, 1, "system/tipc", 0, 0, NULL, 0, mine + 1, 1);
    WAIT(l, seen[71].closed, 5000);
    CHECK(seen[71].opened_result == BNET_OK && seen[71].closed_result == BNET_E_REFUSED, "ipc: a grant taken back closes it");

    bnet_link_close(l);
    if (broker && broker_child > 0) {
        int status = -1, waited = 0;
        for (int i = 0; i < 500 && !waited; i++) {
            waited = waitpid(broker_child, &status, WNOHANG) == broker_child;
            if (!waited) sleep_a_bit();
        }
        if (!waited) kill(broker_child, SIGKILL), waitpid(broker_child, &status, 0);
        CHECK(broker_child != getpid() && broker_calls == 1, "ipc: the connections went through the child's engine");
    }
    printf("%s %d checks, %d failed\n", fails ? "ipc FAIL" : "ipc ok", checks, fails);
    return fails != 0;
}
#endif

#ifdef __linux__
/* ---- the broker's engine bounds a grant by the mod's own manifest (M1): a game taken over cannot grant itself more ----
   Each open is to something no one answers (https://localhost:1, a socket at <dir>/t-ipc-3 nobody listens on): an open
   the engine lets through is tried and fails ("failed"; "unavailable" with no TLS library), one it refuses is "refused" */
static int bound_case(const char *dir) {
    (void)dir;
    memset(seen, 0, sizeof seen);
    bnet_ipc_allow_test("unix:$XDG_RUNTIME_DIR/t-ipc-{0-9}");
    bnet_use_broker(child_running, fork_broker_channel);
    BNetLink *l = bnet_link_open();
    if (!l) return printf("FAIL no link\n"), 1;
    const char *ep[] = {"unix:$XDG_RUNTIME_DIR/t-ipc-{0-9}"};
    const char *one[] = {"https://localhost:1"};
    /* a made-up mod: any server, the home network, and a local endpoint, with no manifest that declares them */
    bnet_grant(l, 1, "test/made-up", 1, 1, NULL, 0, NULL, 0);
    bnet_grant(l, 2, "system/made-up", 0, 0, NULL, 0, ep, 1);
    /* test/net's mod.json declares net.lan and https://localhost:1: kept; net:* beside them is wider: refused */
    bnet_grant(l, 3, "test/net", 0, 1, one, 1, NULL, 0);
    bnet_grant(l, 4, "test/net", 1, 1, one, 1, NULL, 0);
    /* a package's mod.json counts as a folder's; a folder in an owner's folder that is not at its id's place does not */
    bnet_grant(l, 5, "test/pkg", 0, 1, one, 1, NULL, 0);
    bnet_grant(l, 6, "test/c", 1, 1, NULL, 0, NULL, 0);
    /* a local endpoint: a system mod's that declares it (and the permission ipc), never a player's mod's */
    bnet_grant(l, 7, "system/tipc", 0, 0, NULL, 0, ep, 1);
    bnet_grant(l, 8, "test/net", 0, 0, NULL, 0, ep, 1);
    /* a mod added while the game runs (hot reload): its mod.json is read when its grant comes, not at the start */
    char path[600];
    snprintf(path, sizeof path, "%s/test/late", getenv("BNET_TEST_MODS") ? getenv("BNET_TEST_MODS") : ".");
    mkdir(path, 0755);
    snprintf(path + strlen(path), sizeof path - strlen(path), "/mod.json");
    FILE *f = fopen(path, "wb");
    if (f) fputs("{\"id\":\"test/late\",\"name\":\"Late\",\"version\":\"1.0.0\",\"api\":\"0.1\",\"runtime\":\"js\","
                 "\"entry\":\"main.js\",\"permissions\":[\"net.lan\"],\"net\":[\"https://localhost:1\"]}", f), fclose(f);
    bnet_grant(l, 9, "test/late", 0, 1, one, 1, NULL, 0);
    /* test/opt declares net:* among its optionalPermissions, which the player is asked only when the mod asks: the broker
       cannot tell that yes (mods.json's, which the game writes) from one made up, so it is outside the bound (audit N6);
       its required origin is in it */
    bnet_grant(l, 10, "test/opt", 1, 1, NULL, 0, NULL, 0);
    bnet_grant(l, 11, "test/opt", 0, 1, one, 1, NULL, 0);
    for (uint32_t c = 1; c <= 11; c++)
        if (c == 2 || c == 7 || c == 8) bnet_open(l, c, c, BNET_IPC, "unix:$XDG_RUNTIME_DIR/t-ipc-3", NULL, NULL, NULL, NULL, 0, 2000);
        else bnet_open(l, c, c, BNET_FETCH, "https://localhost:1/", "GET", NULL, NULL, NULL, 0, 5000);
    static const char *const names[] = {"", "made-up-any", "made-up-ipc", "declared", "wider", "package", "misplaced",
                                        "system-ipc", "player-ipc", "late", "optional-any", "required-beside-optional"};
    int all = 0;
    for (int64_t until = ms_now() + 15000; !all && ms_now() < until;) {
        pump(l);
        all = 1;
        for (uint32_t c = 1; c <= 11; c++) all &= seen[c].closed;
        if (!all) sleep_a_bit();
    }
    for (uint32_t c = 1; c <= 11; c++) {
        printf("bound %s %s\n", names[c], seen[c].closed ? bnet_result_name(seen[c].opened_result) : "none");
        if (seen[c].opened_result == BNET_E_REFUSED) printf("why %s %s\n", names[c], seen[c].reason);
    }
    bnet_link_close(l);
    if (broker_child > 0) {
        int status = -1, waited = 0;
        for (int i = 0; i < 500 && !waited; i++) {
            waited = waitpid(broker_child, &status, WNOHANG) == broker_child;
            if (!waited) sleep_a_bit();
        }
        if (!waited) kill(broker_child, SIGKILL), waitpid(broker_child, &status, 0);
    }
    return 0;
}
#endif

/* ---- longshot/ipc: the grammar (host/ipc_endpoint.h) and the engine's resolve ---- */
static int ipc_grammar(int argc, char **argv) {
    const char *cmd = argv[1];
    char why[200] = "";
    if (!strcmp(cmd, "pattern") && argc == 3) {
        if (ipc_pattern_ok(argv[2], why, sizeof why)) printf("ok\n");
        else printf("refused %s\n", why);
        return 0;
    }
    if (!strcmp(cmd, "endpoint") && argc == 3) return printf("%s\n", ipc_endpoint_ok(argv[2]) ? "ok" : "refused"), 0;
    if (!strcmp(cmd, "match") && argc == 4) return printf("%d\n", ipc_endpoint_matches(argv[2], argv[3])), 0;
    if (!strcmp(cmd, "where") && argc == 3) {
        char path[400];
        const int r = bnet_ipc_resolve(argv[2], path, sizeof path, why, sizeof why);
        printf("%s %s\n", bnet_result_name(r), r == BNET_OK ? path : "-");
        return 0;
    }
    if (!strcmp(cmd, "allowed") && argc == 3) return printf("%d\n", bnet_ipc_allowed(argv[2])), 0;
    return 2;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    /* (a broker's engine reads the mods' own mod.json: tests/test_broker_net.py's made-up folders) */
    bgr_roots(getenv("BNET_TEST_MODS"), getenv("BNET_TEST_SYSTEM"));
    const char *cmd = argv[1];
    if (!strcmp(cmd, "pattern") || !strcmp(cmd, "endpoint") || !strcmp(cmd, "match") || !strcmp(cmd, "where") ||
        !strcmp(cmd, "allowed"))
        return ipc_grammar(argc, argv);
    if (!strcmp(cmd, "codec")) return codec(), fails != 0;
    if (!strcmp(cmd, "origin") && argc == 3) {
        char o[300];
        const char *rest = NULL;
        if (bnet_origin_of(argv[2], o, sizeof o, &rest)) printf("ok %s %s\n", o, rest);
        else printf("refused\n");
        return 0;
    }
    if (!strcmp(cmd, "granted") && argc >= 4) {
        printf("%d\n", bnet_origin_granted(argv[2], atoi(argv[3]), (const char *const *)argv + 4, argc - 4));
        return 0;
    }
    if (!strcmp(cmd, "local") && argc == 3) {
        uint8_t a[16];
        if (inet_pton(AF_INET, argv[2], a) == 1) printf("%d\n", bnet_address_local(4, a));
        else if (inet_pton(AF_INET6, argv[2], a) == 1) printf("%d\n", bnet_address_local(6, a));
        else printf("bad\n");
        return 0;
    }
    if (!strcmp(cmd, "join") && argc == 4) {
        char out[BNET_URL_MAX + 1];
        if (bnet_url_join(argv[2], argv[3], out, sizeof out)) printf("%s\n", out);
        else printf("refused\n");
        return 0;
    }
    if (!strcmp(cmd, "headers") && argc == 3) {
        char why[200];
        unescape(argv[2]);
        if (bnet_headers_ok(argv[2], why, sizeof why)) printf("ok\n");
        else printf("refused %s\n", why);
        return 0;
    }
    if (!strcmp(cmd, "method") && argc == 4) {
        printf("%d\n", bnet_method_ok(argv[2], strlen(argv[2]), atoi(argv[3])));
        return 0;
    }
    if (!strcmp(cmd, "link")) return link_cases();
    if (!strcmp(cmd, "peer") && argc == 4) return printf("%d\n", bnet_peer_refused(argv[2], atoi(argv[3]))), 0;
    if (!strcmp(cmd, "clean") && argc == 4) {
        const size_t n = unescape(argv[2]);
        char out[256];
        const size_t k = bnet_clean(out, sizeof out, argv[2], n, atoi(argv[3]));
        show(out, k);
        return 0;
    }
    if (!strcmp(cmd, "header") && argc == 3) {
        const size_t n = unescape(argv[2]);
        char out[512];
        const int k = bnet_header_keep(argv[2], n, out, sizeof out);
        if (k > 0) show(out, (size_t)k);
        else printf("dropped\n");
        return 0;
    }
    if (!strcmp(cmd, "resolve") && argc == 5) {
        char out[400];
        if (bnet_resolve_entry(argv[2], atoi(argv[3]), argv[4], out, sizeof out)) printf("%s\n", out);
        else printf("none\n");
        return 0;
    }
    if (!strcmp(cmd, "redirect") && argc >= 8) {
        char method[BNET_METHOD_MAX + 1], next[BNET_URL_MAX + 1];
        snprintf(method, sizeof method, "%s", argv[5]);
        int keep = 1;
        const int r = bnet_redirect_step(argv[2], atoi(argv[3]), argv[4], atoi(argv[6]), atoi(argv[7]),
                                         (const char *const *)argv + 8, argc - 8, method, sizeof method, &keep, next, sizeof next);
        if (r < 0) printf("answer\n");
        else if (r == BNET_OK) printf("follow %s %s %d\n", next, method, keep);
        else printf("refused\n");
        return 0;
    }
    if (!strcmp(cmd, "sendcap") && argc == 4)
        return printf("%d\n", bnet_send_allowed(strtoull(argv[2], NULL, 10), (size_t)strtoull(argv[3], NULL, 10))), 0;
    if (!strcmp(cmd, "roll") && argc == 6) {
        uint64_t window = strtoull(argv[2], NULL, 10), used[2] = {strtoull(argv[4], NULL, 10), strtoull(argv[5], NULL, 10)};
        bnet_rate_roll(&window, used, strtoull(argv[3], NULL, 10));
        printf("%llu %llu %llu\n", (unsigned long long)window, (unsigned long long)used[0], (unsigned long long)used[1]);
        return 0;
    }
    if (!strcmp(cmd, "hop") && argc >= 6) {
        char host[260], addr[64], why[300];
        int port = 0;
        const int r = bnet_hop_check(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), (const char *const *)argv + 6,
                                     argc - 6, host, sizeof host, &port, addr, sizeof addr, why, sizeof why);
        printf("%s %s\n", bnet_result_name(r), r == BNET_OK ? addr : "-");
        return 0;
    }
#ifdef __linux__
    if (!strcmp(cmd, "strict")) return strict();
    if (!strcmp(cmd, "lenient")) return lenient();
    if (!strcmp(cmd, "blocked")) return blocked();
    if (!strcmp(cmd, "broker")) return broker_case();
    if (!strcmp(cmd, "nowait")) return nowait();
    if (!strcmp(cmd, "ipc") && argc == 3) return ipc_cases(argv[2], 0);
    if (!strcmp(cmd, "ipcbroker") && argc == 3) return ipc_cases(argv[2], 1);
    if (!strcmp(cmd, "bound") && argc == 3) return bound_case(argv[2]);
#endif
    return 2;
}
