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
                                                 frame ends the channel: "hello <version> <available>", "closed" */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "broker_net.h"
#include "broker_net_frame.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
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
        CHECK(round_trip(BNET_M_GRANT, 0, &w, 0, m, &keep, NULL) && m->mod == 7 && !m->any && m->lan && m->norigins == 2 &&
              str_is(m->origins[1], "https://b.example:8443"), "grant");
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
        BNetWriter o = {0};
        bnet_wr32(&o, 1), bnet_wr8(&o, 2), bnet_wr32(&o, 0);
        for (int i = 0; i < 5; i++) bnet_wrcstr(&o, "");
        CHECK(!bnet_msg_parse(BNET_M_OPEN, o.p, o.n, m), "open: kind 2");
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

static void unescape(char *s) {
    char *o = s;
    for (char *p = s; *p; p++) {
        if (p[0] == '\\' && p[1] == 'n') *o++ = '\n', p++;
        else if (p[0] == '\\' && p[1] == 'r') *o++ = '\r', p++;
        else *o++ = *p;
    }
    *o = 0;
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

/* The in-process engine: opens it refuses before it looks anything up, and one to localhost (on this PC: refused without
   net.lan). Each answer is an OPENED and a CLOSED */
static int link_cases(void) {
    if (!bnet_available()) return printf("unavailable\n"), 0;
    BNetLink *l = bnet_link_open();
    if (!l) return printf("FAIL no link\n"), 1;
    const char *one[] = {"https://api.example.org"};
    const char *local[] = {"https://localhost:8443"};
    bnet_grant(l, 1, 0, 0, one, 1);
    bnet_grant(l, 2, 0, 0, local, 1);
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

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const char *cmd = argv[1];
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
#ifdef __linux__
    if (!strcmp(cmd, "strict")) return strict();
#endif
    return 2;
}
