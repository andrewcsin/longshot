"""The broker's filter of the session bus (host/dbus_proxy.h, host/broker_dbus.c; docs/dev/reference/sandbox.md#the-session-bus):

- the D-Bus wire format read strictly: a whole message parsed; a wrong endianness byte, protocol version, type, flag or
  serial, a body or fields' array over the size, a field running past its array, a string with no NUL or a NUL inside,
  a field twice or of the wrong type, a path, interface, member or bus name that is not one, padding that is not zero,
  file descriptors announced, a body without a signature, a missing field the type needs: each refused, never read past
  the message; every truncation of a good message and every one-byte change of it parsed without reading outside it;
- the list: Hello once and first, SDL's screensaver and portal inhibit, gamemode's calls for the caller's own process,
  nothing else (AddMatch, RequestName, other destinations, other paths, other signatures); the calls waiting and the rate
  bounded; from the bus only the reply to a call let through, once;
- the error the filter answers with, parsed back; the authentication's two sides (EXTERNAL for this uid only, no file
  descriptors, BEGIN after OK only, the bytes after BEGIN kept); the session bus's address;
- host/broker_dbus.c itself, between a stand-in session bus and a client on the filter's socket: authenticated, Hello and
  Inhibit let through and answered, AddMatch and a call for another process answered AccessDenied, a signal and a reply
  to nothing dropped, a malformed message ending the connection.

    python -I -B tests/test_dbus_proxy.py [--cc gcc]
"""
import argparse
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the filter is the Linux broker's (UNIX sockets)"}

ROOT = Path(__file__).resolve().parents[1]

DRIVER = r"""
#include "dbus_proxy.h"
#include "broker_dbus.h"
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int failed, checks;
#define CHECK(name, cond) do { checks++; if (cond) printf("ok %s\n", name); else { printf("FAIL %s\n", name); failed = 1; } } while (0)

/* ---- a message builder (little- or big-endian) ---- */
typedef struct { const char *path, *iface, *member, *dest, *sig, *error; uint32_t reply; } Fields;
static void put32e(DbpOut *o, uint32_t v, int big) {
    dbp_pad(o, 4);
    uint8_t b[4];
    for (int i = 0; i < 4; i++) b[i] = (uint8_t)(big ? v >> (24 - 8 * i) : v >> (8 * i));
    dbp_put(o, b, 4);
}
static void str_field(DbpOut *o, uint8_t code, char t, const char *s, int big) {
    const uint8_t head[4] = {code, 1, (uint8_t)t, 0};
    dbp_pad(o, 8);
    dbp_put(o, head, 4);
    put32e(o, (uint32_t)strlen(s), big);
    dbp_put(o, s, strlen(s) + 1);
}
static size_t build(uint8_t *out, size_t cap, int big, uint8_t type, uint8_t flags, uint32_t serial, const Fields *f,
                    const void *body, size_t body_len) {
    DbpOut o = {out, cap, 0, 0};
    const uint8_t fixed[4] = {big ? 'B' : 'l', type, flags, 1};
    dbp_put(&o, fixed, 4);
    put32e(&o, (uint32_t)body_len, big);
    put32e(&o, serial, big);
    put32e(&o, 0, big);
    if (f->path) str_field(&o, DBP_F_PATH, 'o', f->path, big);
    if (f->iface) str_field(&o, DBP_F_INTERFACE, 's', f->iface, big);
    if (f->member) str_field(&o, DBP_F_MEMBER, 's', f->member, big);
    if (f->error) str_field(&o, DBP_F_ERROR_NAME, 's', f->error, big);
    if (f->dest) str_field(&o, DBP_F_DESTINATION, 's', f->dest, big);
    if (f->reply) {
        const uint8_t h[4] = {DBP_F_REPLY_SERIAL, 1, 'u', 0};
        dbp_pad(&o, 8);
        dbp_put(&o, h, 4);
        put32e(&o, f->reply, big);
    }
    if (f->sig) {
        const uint8_t h[4] = {DBP_F_SIGNATURE, 1, 'g', 0};
        dbp_pad(&o, 8);
        dbp_put(&o, h, 4);
        const uint8_t k = (uint8_t)strlen(f->sig);
        dbp_put(&o, &k, 1);
        dbp_put(&o, f->sig, k + 1u);
    }
    const size_t fend = o.n;
    dbp_pad(&o, 8);
    dbp_put(&o, body, body_len);
    if (o.bad) return 0;
    const uint32_t fl = (uint32_t)(fend - 16);
    for (int i = 0; i < 4; i++) out[12 + i] = (uint8_t)(big ? fl >> (24 - 8 * i) : fl >> (8 * i));
    return o.n;
}
static const Fields HELLO = {"/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", "org.freedesktop.DBus", NULL, NULL, 0};
static const Fields INHIBIT = {"/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", "Inhibit", "org.freedesktop.ScreenSaver", "ss", NULL, 0};
static size_t inhibit_body(uint8_t *b) {   /* ("longshot", "Playing") */
    DbpOut o = {b, 64, 0, 0};
    dbp_put32(&o, 8), dbp_put(&o, "longshot", 9), dbp_put32(&o, 7), dbp_put(&o, "Playing", 8);
    return o.n;
}

static int parse(const uint8_t *b, size_t n, DbpMsg *m) {
    size_t total = 0;
    const int r = dbp_msg_size(b, n, &total);
    if (r != DBP_OK) return r;
    return dbp_msg_parse(b, total, m);
}

static void format(void) {
    static uint8_t b[DBP_MSG_MAX + 64], body[64];
    DbpMsg m;
    const size_t bl = inhibit_body(body);
    size_t n = build(b, sizeof b, 0, DBP_METHOD_CALL, 0, 7, &INHIBIT, body, bl);
    CHECK("a whole call", parse(b, n, &m) == DBP_OK && m.serial == 7 && dbp_is(m.member, "Inhibit") && dbp_is(m.sig, "ss") &&
                          m.body_len == bl && m.total == n);
    const size_t nb = build(b + 4096, 4096, 1, DBP_METHOD_CALL, 0, 7, &INHIBIT, body, bl);
    CHECK("big-endian too", nb && parse(b + 4096, nb, &m) == DBP_OK && m.big && m.serial == 7);
    size_t total = 0;
    CHECK("not whole: more", dbp_msg_size(b, 10, &total) == DBP_NEED && dbp_msg_size(b, n - 1, &total) == DBP_NEED);
    CHECK("no bytes: more", dbp_msg_size(b, 0, &total) == DBP_NEED);
    /* every truncation, and every byte changed, parsed within the message (a sanitizer build reads nothing outside it) */
    int bounded = 1;
    for (size_t k = 0; k < n; k++) {
        uint8_t *cut = (uint8_t *)malloc(k ? k : 1);
        memcpy(cut, b, k);
        if (dbp_msg_size(cut, k, &total) == DBP_OK) bounded = 0;   /* (a cut message is never whole) */
        if (dbp_msg_parse(cut, k, &m) == DBP_OK) bounded = 0;
        free(cut);
    }
    CHECK("every truncation refused", bounded);
    int changed_ok = 1;
    for (size_t k = 0; k < n; k++)
        for (int bit = 0; bit < 8; bit++) {
            uint8_t *c = (uint8_t *)malloc(n);
            memcpy(c, b, n);
            c[k] ^= (uint8_t)(1u << bit);
            size_t t = 0;
            if (dbp_msg_size(c, n, &t) == DBP_OK && t <= n) {
                const int r = dbp_msg_parse(c, t, &m);
                if (r == DBP_OK && (m.body_at > t || m.body_at + m.body_len != t)) changed_ok = 0;
            }
            free(c);
        }
    CHECK("every bit flipped parsed within the message", changed_ok);
#define BAD(name, k, v, want) do { uint8_t c[4096]; memcpy(c, b, n); c[k] = (v); CHECK(name, parse(c, n, &m) == (want)); } while (0)
    BAD("endianness", 0, 'x', DBP_E_ENDIAN);
    BAD("version", 3, 2, DBP_E_VERSION);
    BAD("type 0", 1, 0, DBP_E_TYPE);
    BAD("type 5", 1, 5, DBP_E_TYPE);
    BAD("an unknown flag", 2, 0x8, DBP_E_FLAGS);
    {
        uint8_t c[4096];
        memcpy(c, b, n);
        memset(c + 8, 0, 4);
        CHECK("serial 0", parse(c, n, &m) == DBP_E_SERIAL);
        memcpy(c, b, n);
        c[4] = 0, c[5] = 0, c[6] = 0x10, c[7] = 0;   /* (a body of 1 MiB) */
        CHECK("a body over the size", dbp_msg_size(c, n, &total) == DBP_E_SIZE);
        memcpy(c, b, n);
        c[12] = 0xff, c[13] = 0xff, c[14] = 0xff, c[15] = 0xff;
        CHECK("a fields' array over the size", dbp_msg_size(c, n, &total) == DBP_E_SIZE);
        memcpy(c, b, n);
        c[4] = 0xff, c[5] = 0xff, c[6] = 0xff, c[7] = 0xff;
        CHECK("lengths that would overflow", dbp_msg_size(c, n, &total) == DBP_E_SIZE);
    }
    Fields f = INHIBIT;
    uint8_t c[4096];
    size_t k;
    f.path = "/org//x"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a path with an empty element", parse(c, k, &m) == DBP_E_NAME);
    f.path = "/org/x/"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a path ending in /", parse(c, k, &m) == DBP_E_NAME);
    f.path = "org/x"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a relative path", parse(c, k, &m) == DBP_E_NAME);
    f = INHIBIT; f.iface = "ScreenSaver"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("an interface of one element", parse(c, k, &m) == DBP_E_NAME);
    f.iface = "org.1x"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("an interface element starting with a digit", parse(c, k, &m) == DBP_E_NAME);
    f = INHIBIT; f.member = "In.hibit"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a member with a dot", parse(c, k, &m) == DBP_E_NAME);
    f = INHIBIT; f.dest = "org..x"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a destination with an empty element", parse(c, k, &m) == DBP_E_NAME);
    f.dest = ":1.42"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a unique name is a name", parse(c, k, &m) == DBP_OK);
    f = INHIBIT; f.sig = "a"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a signature that is not one", parse(c, k, &m) == DBP_E_SIGNATURE);
    f.sig = "(s"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a struct not closed", parse(c, k, &m) == DBP_E_SIGNATURE);
    f.sig = "{ss}"; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a dict entry outside an array", parse(c, k, &m) == DBP_E_SIGNATURE);
    f.sig = NULL; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a body with no signature", parse(c, k, &m) == DBP_E_SIGNATURE);
    f = INHIBIT; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, NULL, 0);
    CHECK("a signature with no body", parse(c, k, &m) == DBP_E_SIGNATURE);
    f = INHIBIT; f.member = NULL; k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &f, body, bl);
    CHECK("a call with no member", parse(c, k, &m) == DBP_E_MISSING);
    Fields r = {NULL, NULL, NULL, NULL, NULL, NULL, 0};
    k = build(c, sizeof c, 0, DBP_METHOD_RETURN, 0, 1, &r, NULL, 0);
    CHECK("a return with no reply serial", parse(c, k, &m) == DBP_E_MISSING);
    r.error = "org.x.Err"; r.reply = 3; r.sig = NULL; k = build(c, sizeof c, 0, DBP_ERROR, 0, 1, &r, NULL, 0);
    CHECK("an error", parse(c, k, &m) == DBP_OK && m.has_reply && m.reply_serial == 3 && dbp_is(m.error, "org.x.Err"));
    Fields sg = {"/a", NULL, "Changed", NULL, NULL, NULL, 0};
    k = build(c, sizeof c, 0, DBP_SIGNAL, 0, 1, &sg, NULL, 0);
    CHECK("a signal with no interface", parse(c, k, &m) == DBP_E_MISSING);
    /* the fields' bytes, by hand */
    k = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &HELLO, NULL, 0);
    CHECK("Hello", parse(c, k, &m) == DBP_OK);
    {
        uint8_t d[4096];
        memcpy(d, c, k);
        d[16 + 1] = 2;   /* (the path field's variant: a signature of two types) */
        CHECK("a field of two types", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        d[16 + 2] = 's';   /* (the path field as a string) */
        CHECK("a field of the wrong type", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        d[16 + 4] = 0xff;   /* (the path's length past the array) */
        CHECK("a string past the fields", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        d[16 + 8 + 3] = 0;   /* (a NUL inside the path) */
        CHECK("a NUL inside a string", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        d[16 + 8 + 21] = 'x';   /* (the path's NUL) */
        CHECK("a string with no NUL", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        d[16 + 8 + 22] = 1;   /* (the padding after the path) */
        CHECK("padding that is not zero", parse(d, k, &m) == DBP_E_PAD);
        memcpy(d, c, k);
        d[16 + 32] = DBP_F_PATH;   /* (the interface field's code as the path's: twice) */
        CHECK("a field twice", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        d[16] = 0;
        CHECK("a field of code 0", parse(d, k, &m) == DBP_E_FIELD);
        memcpy(d, c, k);
        const uint32_t fl = dbp_u32(c + 12, 0) - 1;   /* (the array one byte short: the last field runs past it) */
        d[12] = (uint8_t)fl, d[13] = (uint8_t)(fl >> 8);
        CHECK("a field running past the array", parse(d, k, &m) != DBP_OK);
    }
    {   /* file descriptors announced */
        DbpOut o = {c, sizeof c, 0, 0};
        const size_t base = build(c, sizeof c, 0, DBP_METHOD_CALL, 0, 1, &HELLO, NULL, 0);
        o.n = base;   /* (fields end 8-aligned here, the body is empty: a UNIX_FDS field appended) */
        const uint8_t h[4] = {DBP_F_UNIX_FDS, 1, 'u', 0};
        dbp_put(&o, h, 4);
        dbp_put32(&o, 1);
        const uint32_t fl = (uint32_t)(o.n - 16);
        c[12] = (uint8_t)fl, c[13] = (uint8_t)(fl >> 8), c[14] = 0, c[15] = 0;
        CHECK("file descriptors announced", parse(c, o.n, &m) == DBP_E_FDS);
    }
}

static int allow(DbpState *s, const Fields *f, uint8_t flags, uint32_t serial, const void *body, size_t bl, uint64_t now) {
    uint8_t c[4096];
    DbpMsg m;
    const size_t k = build(c, sizeof c, 0, DBP_METHOD_CALL, flags, serial, f, body, bl);
    if (parse(c, k, &m) != DBP_OK) return -1;
    const char *why;
    return dbp_from_game(s, &m, now, &why);
}
static int from_bus(DbpState *s, uint8_t type, uint32_t reply) {
    uint8_t c[512];
    DbpMsg m;
    Fields f = {type == DBP_SIGNAL ? "/a" : NULL, type == DBP_SIGNAL ? "org.x" : NULL, type == DBP_SIGNAL ? "Changed" : NULL,
                NULL, NULL, type == DBP_ERROR ? "org.x.Err" : NULL, reply};
    const size_t k = build(c, sizeof c, 0, type, 0, 99, &f, NULL, 0);
    if (parse(c, k, &m) != DBP_OK) return -1;
    return dbp_from_bus(s, &m);
}
static void policy(void) {
    DbpState s;
    memset(&s, 0, sizeof s);
    s.pid = 4242;
    uint8_t body[64];
    const size_t bl = inhibit_body(body);
    CHECK("the first call must be Hello", allow(&s, &INHIBIT, 0, 1, body, bl, 1000) == DBP_BREAK);
    memset(&s, 0, sizeof s), s.pid = 4242;
    CHECK("Hello first", allow(&s, &HELLO, 0, 1, NULL, 0, 1000) == DBP_FORWARD);
    CHECK("Hello once", allow(&s, &HELLO, 0, 2, NULL, 0, 1000) == DBP_DENY);
    CHECK("its reply back", from_bus(&s, DBP_METHOD_RETURN, 1) == DBP_FORWARD);
    CHECK("a reply only once", from_bus(&s, DBP_METHOD_RETURN, 1) == DBP_DROP);
    CHECK("the screensaver's Inhibit", allow(&s, &INHIBIT, 0, 3, body, bl, 1000) == DBP_FORWARD);
    CHECK("an error answering it back", from_bus(&s, DBP_ERROR, 3) == DBP_FORWARD);
    CHECK("a reply to nothing dropped", from_bus(&s, DBP_METHOD_RETURN, 77) == DBP_DROP);
    CHECK("a signal dropped", from_bus(&s, DBP_SIGNAL, 0) == DBP_DROP);
    uint8_t cookie[4] = {5, 0, 0, 0};
    Fields un = {"/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", "UnInhibit", "org.freedesktop.ScreenSaver", "u", NULL, 0};
    CHECK("UnInhibit", allow(&s, &un, 0, 4, cookie, 4, 1000) == DBP_FORWARD);
    Fields f = INHIBIT;
    f.dest = ":1.7";
    CHECK("Inhibit to another destination", allow(&s, &f, 0, 5, body, bl, 1000) == DBP_DENY);
    f = INHIBIT, f.path = "/ScreenSaver";
    CHECK("Inhibit on another path", allow(&s, &f, 0, 5, body, bl, 1000) == DBP_DENY);
    f = INHIBIT, f.iface = NULL;
    CHECK("Inhibit with no interface", allow(&s, &f, 0, 5, body, bl, 1000) == DBP_DENY);
    f = INHIBIT, f.sig = "s";
    CHECK("Inhibit of another signature", allow(&s, &f, 0, 5, body, 13, 1000) == DBP_DENY);
    Fields match = {"/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch", "org.freedesktop.DBus", "s", NULL, 0};
    uint8_t rule[32];
    DbpOut o = {rule, sizeof rule, 0, 0};
    dbp_put32(&o, 11), dbp_put(&o, "type='sig'", 11);
    CHECK("no AddMatch (no signal subscribed)", allow(&s, &match, 0, 6, rule, o.n, 1000) == DBP_DENY);
    Fields own = {"/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName", "org.freedesktop.DBus", "s", NULL, 0};
    CHECK("no name owned", allow(&s, &own, 0, 7, rule, o.n, 1000) == DBP_DENY);
    Fields sys = {"/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", "StartTransientUnit", "org.freedesktop.systemd1", NULL, NULL, 0};
    CHECK("no other service", allow(&s, &sys, 0, 8, NULL, 0, 1000) == DBP_DENY);
    Fields portal = {"/org/freedesktop/portal/desktop", "org.freedesktop.portal.Inhibit", "Inhibit", "org.freedesktop.portal.Desktop", "sua{sv}", NULL, 0};
    uint8_t pb[32];
    DbpOut po = {pb, sizeof pb, 0, 0};
    dbp_put32(&po, 0), dbp_put(&po, "", 1), dbp_put32(&po, 8), dbp_put32(&po, 0);
    CHECK("the portal's Inhibit", allow(&s, &portal, 0, 9, pb, po.n, 1000) == DBP_FORWARD);
    Fields close_req = {"/org/freedesktop/portal/desktop/request/1_7/t1", "org.freedesktop.portal.Request", "Close", "org.freedesktop.portal.Desktop", NULL, NULL, 0};
    CHECK("the portal request's Close", allow(&s, &close_req, 0, 10, NULL, 0, 1000) == DBP_FORWARD);
    close_req.path = "/org/freedesktop/portal/desktop/session/1_7/t1";
    CHECK("no Close of anything else", allow(&s, &close_req, 0, 11, NULL, 0, 1000) == DBP_DENY);
    Fields gm = {"/com/feralinteractive/GameMode", "com.feralinteractive.GameMode", "RegisterGame", "com.feralinteractive.GameMode", "i", NULL, 0};
    uint8_t me[4] = {0x92, 0x10, 0, 0}, other[4] = {1, 0, 0, 0};   /* (4242, and pid 1) */
    CHECK("gamemode for the game's own process", allow(&s, &gm, 0, 12, me, 4, 1000) == DBP_FORWARD);
    CHECK("gamemode for another process", allow(&s, &gm, 0, 13, other, 4, 1000) == DBP_DENY);
    gm.member = "UnregisterGame";
    CHECK("gamemode's UnregisterGame", allow(&s, &gm, 0, 14, me, 4, 1000) == DBP_FORWARD);
    gm.member = "RegisterGameByPID";
    gm.sig = "ii";
    uint8_t two[8] = {0x92, 0x10, 0, 0, 1, 0, 0, 0};
    CHECK("no RegisterGameByPID", allow(&s, &gm, 0, 15, two, 8, 1000) == DBP_DENY);
    /* the bounds: calls waiting, and the rate */
    DbpState w;
    memset(&w, 0, sizeof w);
    allow(&w, &HELLO, DBP_NO_REPLY, 1, NULL, 0, 5000);
    int forwarded = 0;
    for (int i = 0; i < 40; i++) forwarded += allow(&w, &un, 0, (uint32_t)(10 + i), cookie, 4, 5000) == DBP_FORWARD;
    CHECK("at most DBP_PENDING_MAX calls waiting", forwarded == DBP_PENDING_MAX);
    memset(&w, 0, sizeof w);
    allow(&w, &HELLO, DBP_NO_REPLY, 1, NULL, 0, 5000);
    forwarded = 0;
    for (int i = 0; i < 40; i++) forwarded += allow(&w, &un, DBP_NO_REPLY, (uint32_t)(10 + i), cookie, 4, 5000) == DBP_FORWARD;
    CHECK("at most DBP_CALLS_PER_SEC calls a second", forwarded == DBP_CALLS_PER_SEC - 1);
    CHECK("the next second, more", allow(&w, &un, DBP_NO_REPLY, 99, cookie, 4, 6001) == DBP_FORWARD);
    /* something other than a call from the game ends it */
    uint8_t c[256];
    DbpMsg m;
    Fields r = {NULL, NULL, NULL, NULL, NULL, NULL, 3};
    const size_t k = build(c, sizeof c, 0, DBP_METHOD_RETURN, 0, 1, &r, NULL, 0);
    const char *why;
    CHECK("the game answers no call", parse(c, k, &m) == DBP_OK && dbp_from_game(&s, &m, 1000, &why) == DBP_BREAK);
}

static void error_reply(void) {
    uint8_t e[512];
    DbpMsg m;
    const size_t k = dbp_error_reply(e, sizeof e, 5, 42, ":1.9", "org.freedesktop.DBus.Error.AccessDenied", "no");
    CHECK("the error parses back", k && parse(e, k, &m) == DBP_OK && m.type == DBP_ERROR && m.reply_serial == 42 && m.serial == 5 &&
                                   dbp_is(m.error, "org.freedesktop.DBus.Error.AccessDenied") && dbp_is(m.dest, ":1.9") &&
                                   dbp_is(m.sig, "s") && m.body_len == 4 + 3 && !memcmp(m.body + 4, "no", 3));
    CHECK("an error that does not fit", dbp_error_reply(e, 40, 5, 42, NULL, "org.x.E", "no") == 0);
}

static int auth_run(const char *in, size_t n, unsigned uid, char *out, size_t *left, int *state) {
    DbpAuth a;
    memset(&a, 0, sizeof a);
    a.uid = uid;
    memcpy(a.guid, "0123456789abcdef0123456789abcdef", 33);
    size_t out_n = 0;
    out[0] = 0;
    const size_t used = dbp_auth_feed(&a, (const uint8_t *)in, n, out, 512, &out_n);
    out[out_n] = 0;
    *left = n - used, *state = a.state;
    return (int)used;
}
static void auth(void) {
    char out[513];
    size_t left;
    int state;
    /* libdbus: AUTH EXTERNAL <"1000" in hex>, NEGOTIATE_UNIX_FD, BEGIN, then the first message's bytes */
    const char libdbus[] = "\0AUTH EXTERNAL 31303030\r\nNEGOTIATE_UNIX_FD\r\nBEGIN\r\nl\1\0\1";
    auth_run(libdbus, sizeof libdbus - 1, 1000, out, &left, &state);
    CHECK("libdbus's way", state == DBP_AUTH_BEGUN && left == 4 &&
                           !strcmp(out, "OK 0123456789abcdef0123456789abcdef\r\nERROR no file descriptors through this bus\r\n"));
    /* sd-bus: AUTH EXTERNAL with no identity, DATA, then BEGIN */
    const char sdbus[] = "\0AUTH EXTERNAL\r\nDATA\r\nBEGIN\r\n";
    auth_run(sdbus, sizeof sdbus - 1, 1000, out, &left, &state);
    CHECK("sd-bus's way", state == DBP_AUTH_BEGUN && left == 0 && !strcmp(out, "DATA\r\nOK 0123456789abcdef0123456789abcdef\r\n"));
    const char other[] = "\0AUTH EXTERNAL 30\r\n";   /* (uid 0) */
    auth_run(other, sizeof other - 1, 1000, out, &left, &state);
    CHECK("another user's id rejected", state == DBP_AUTH_LINES_ && !strcmp(out, "REJECTED EXTERNAL\r\n"));
    const char mech[] = "\0AUTH DBUS_COOKIE_SHA1 31303030\r\nAUTH\r\n";
    auth_run(mech, sizeof mech - 1, 1000, out, &left, &state);
    CHECK("EXTERNAL only", !strcmp(out, "REJECTED EXTERNAL\r\nREJECTED EXTERNAL\r\n"));
    const char early[] = "\0BEGIN\r\n";
    auth_run(early, sizeof early - 1, 1000, out, &left, &state);
    CHECK("BEGIN before OK ends it", state == DBP_AUTH_FAILED);
    const char nonul[] = "AUTH EXTERNAL 31303030\r\n";
    auth_run(nonul, sizeof nonul - 1, 1000, out, &left, &state);
    CHECK("no NUL first ends it", state == DBP_AUTH_FAILED);
    const char bare[] = "\0AUTH EXTERNAL 31303030\n";
    auth_run(bare, sizeof bare - 1, 1000, out, &left, &state);
    CHECK("a line without \\r ends it", state == DBP_AUTH_FAILED);
    char longline[600];
    longline[0] = 0;
    memset(longline + 1, 'A', 590);
    auth_run(longline, 591, 1000, out, &left, &state);
    CHECK("a line over the size ends it", state == DBP_AUTH_FAILED);
    char many[1024];
    size_t mn = 1;
    many[0] = 0;
    for (int i = 0; i < 20; i++) memcpy(many + mn, "AUTH\r\n", 6), mn += 6;
    auth_run(many, mn, 1000, out, &left, &state);
    CHECK("too many lines end it", state == DBP_AUTH_FAILED);
    const char ctl[] = "\0AUTH \1EXTERNAL\r\n";
    auth_run(ctl, sizeof ctl - 1, 1000, out, &left, &state);
    CHECK("a control byte ends it", state == DBP_AUTH_FAILED);
    char guid[33];
    CHECK("the bus's OK", dbp_auth_ok_line("OK 0123456789abcdef0123456789abcdef", 35, guid) && !strcmp(guid, "0123456789abcdef0123456789abcdef"));
    CHECK("the bus's other answers", !dbp_auth_ok_line("REJECTED EXTERNAL", 17, guid) && !dbp_auth_ok_line("OK 0123", 7, guid) &&
                                     !dbp_auth_ok_line("OK 0123456789abcdef0123456789abcdeg", 35, guid));
}

static void address(void) {
    char p[108], a[300];
    int abs = -1;
    CHECK("unix:path", dbp_bus_address("unix:path=/run/user/1000/bus", p, sizeof p, &abs) && !strcmp(p, "/run/user/1000/bus") && !abs);
    CHECK("a guid after it", dbp_bus_address("unix:path=/run/user/1000/bus,guid=abc", p, sizeof p, &abs) && !strcmp(p, "/run/user/1000/bus"));
    CHECK("escapes", dbp_bus_address("unix:path=/tmp/a%20b", p, sizeof p, &abs) && !strcmp(p, "/tmp/a b"));
    CHECK("abstract", dbp_bus_address("unix:abstract=/tmp/dbus-X", p, sizeof p, &abs) && !strcmp(p, "/tmp/dbus-X") && abs == 1);
    CHECK("the first unix entry", dbp_bus_address("tcp:host=x,port=1;unix:path=/b", p, sizeof p, &abs) && !strcmp(p, "/b"));
    CHECK("none", !dbp_bus_address("tcp:host=x,port=1", p, sizeof p, &abs) && !dbp_bus_address("", p, sizeof p, &abs) &&
                  !dbp_bus_address(NULL, p, sizeof p, &abs) && !dbp_bus_address("unix:path=relative", p, sizeof p, &abs));
    CHECK("a bad escape", !dbp_bus_address("unix:path=/a%2", p, sizeof p, &abs) && !dbp_bus_address("unix:path=/a%00", p, sizeof p, &abs));
    CHECK("the filter's address", dbp_address_of("/run/user/1000/longshot-bus-7/bus", a, sizeof a) &&
                                  !strcmp(a, "unix:path=/run/user/1000/longshot-bus-7/bus"));
    CHECK("escaped where it must be", dbp_address_of("/tmp/a b,c", a, sizeof a) && !strcmp(a, "unix:path=/tmp/a%20b%2cc"));
}

/* ---- host/broker_dbus.c between a stand-in bus and a client ---- */
static int fake_bus = -1;
static int bus_signal_sent;
static void *bus_main(void *arg) {
    (void)arg;
    const int c = accept(fake_bus, NULL, NULL);
    if (c < 0) return NULL;
    uint8_t ch;
    /* "\0AUTH EXTERNAL <hex>\r\n", then "BEGIN\r\n" */
    int lines = 0;
    while (lines < 2 && recv(c, &ch, 1, 0) == 1)
        if (ch == '\n' && ++lines == 1) send(c, "OK 0123456789abcdef0123456789abcdef\r\n", 37, 0);
    static uint8_t buf[DBP_MSG_MAX];
    size_t have = 0;
    for (;;) {
        const ssize_t got = recv(c, buf + have, sizeof buf - have, 0);
        if (got <= 0) break;
        have += (size_t)got;
        size_t total;
        while (dbp_msg_size(buf, have, &total) == DBP_OK) {
            DbpMsg m;
            if (dbp_msg_parse(buf, total, &m) != DBP_OK) { close(c); return NULL; }
            uint8_t out[512];
            if (!bus_signal_sent) {   /* (a signal and a reply to nothing first: the filter drops both) */
                Fields s = {"/org/x", "org.x", "Changed", NULL, NULL, NULL, 0};
                send(c, out, build(out, sizeof out, 0, DBP_SIGNAL, 0, 900, &s, NULL, 0), 0);
                Fields r = {NULL, NULL, NULL, NULL, NULL, NULL, 12345};
                send(c, out, build(out, sizeof out, 0, DBP_METHOD_RETURN, 0, 901, &r, NULL, 0), 0);
                bus_signal_sent = 1;
            }
            Fields r = {NULL, NULL, NULL, NULL, "u", NULL, m.serial};
            const uint8_t v[4] = {(uint8_t)m.serial, 0, 0, 0};   /* (the answer: the call's serial as a u32) */
            send(c, out, build(out, sizeof out, 0, DBP_METHOD_RETURN, 0, 1000 + m.serial, &r, v, 4), 0);
            memmove(buf, buf + total, have - total);
            have -= total;
        }
    }
    close(c);
    return NULL;
}
static int read_msg(int fd, uint8_t *buf, size_t cap, DbpMsg *m) {
    size_t have = 0, total = 0;
    for (;;) {
        if (have && dbp_msg_size(buf, have, &total) == DBP_OK) return dbp_msg_parse(buf, total, m) == DBP_OK;
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 3000) != 1) return 0;
        const ssize_t got = recv(fd, buf + have, cap - have, 0);
        if (got <= 0) return 0;
        have += (size_t)got;
    }
}
static void live(const char *run) {
    char bus[200], env[300];
    snprintf(bus, sizeof bus, "%s/longshot-test-bus-%ld", run, (long)getpid());   /* (a socket's path: under 108 bytes) */
    unlink(bus);
    snprintf(env, sizeof env, "unix:path=%s", bus);
    setenv("DBUS_SESSION_BUS_ADDRESS", env, 1);
    setenv("XDG_RUNTIME_DIR", run, 1);
    fake_bus = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", bus);
    if (bind(fake_bus, (struct sockaddr *)&a, sizeof a) || listen(fake_bus, 4)) { CHECK("live: a stand-in bus", 0); return; }
    pthread_t t;
    pthread_create(&t, NULL, bus_main, NULL);
    char path[256], again[256];
    CHECK("live: the filter starts", hos_broker_dbus_start(path, sizeof path) == 1 && !strncmp(path, run, strlen(run)));
    CHECK("live: the same filter at the next ask", hos_broker_dbus_start(again, sizeof again) == 1 && !strcmp(path, again));
    const int g = socket(AF_UNIX, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    CHECK("live: the game connects", connect(g, (struct sockaddr *)&a, sizeof a) == 0);
    char uid[16], hello_line[64], hex[40] = "";
    snprintf(uid, sizeof uid, "%u", (unsigned)getuid());
    for (size_t i = 0; uid[i]; i++) snprintf(hex + 2 * i, sizeof hex - 2 * i, "%02x", (unsigned char)uid[i]);
    const int hl = snprintf(hello_line, sizeof hello_line, "%cAUTH EXTERNAL %s\r\n", 0, hex);
    send(g, hello_line, (size_t)hl, 0);
    char ok[64] = "";
    struct pollfd p = {g, POLLIN, 0};
    const ssize_t okn = poll(&p, 1, 3000) == 1 ? recv(g, ok, sizeof ok - 1, 0) : -1;
    if (okn > 0) ok[okn] = 0;
    CHECK("live: authenticated with the bus's guid", !strcmp(ok, "OK 0123456789abcdef0123456789abcdef\r\n"));
    static uint8_t msg[DBP_MSG_MAX], in[DBP_MSG_MAX];
    size_t k = build(msg, sizeof msg, 0, DBP_METHOD_CALL, 0, 1, &HELLO, NULL, 0);
    send(g, "BEGIN\r\n", 7, 0);
    send(g, msg, k, 0);
    DbpMsg m;
    CHECK("live: Hello answered", read_msg(g, in, sizeof in, &m) && m.type == DBP_METHOD_RETURN && m.reply_serial == 1);
    uint8_t body[64];
    const size_t bl = inhibit_body(body);
    k = build(msg, sizeof msg, 0, DBP_METHOD_CALL, 0, 2, &INHIBIT, body, bl);
    send(g, msg, k, 0);
    CHECK("live: Inhibit answered by the bus", read_msg(g, in, sizeof in, &m) && m.type == DBP_METHOD_RETURN && m.reply_serial == 2);
    Fields match = {"/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch", "org.freedesktop.DBus", "s", NULL, 0};
    uint8_t rule[32];
    DbpOut o = {rule, sizeof rule, 0, 0};
    dbp_put32(&o, 11), dbp_put(&o, "type='sig'", 11);
    k = build(msg, sizeof msg, 0, DBP_METHOD_CALL, 0, 3, &match, rule, o.n);
    send(g, msg, k, 0);
    CHECK("live: AddMatch answered AccessDenied by the filter", read_msg(g, in, sizeof in, &m) && m.type == DBP_ERROR &&
                                                                 m.reply_serial == 3 && dbp_is(m.error, "org.freedesktop.DBus.Error.AccessDenied"));
    Fields gm = {"/com/feralinteractive/GameMode", "com.feralinteractive.GameMode", "RegisterGame", "com.feralinteractive.GameMode", "i", NULL, 0};
    const int32_t me = (int32_t)getpid(), init = 1;
    k = build(msg, sizeof msg, 0, DBP_METHOD_CALL, 0, 4, &gm, &init, 4);
    send(g, msg, k, 0);
    CHECK("live: gamemode for another process denied", read_msg(g, in, sizeof in, &m) && m.type == DBP_ERROR && m.reply_serial == 4);
    k = build(msg, sizeof msg, 0, DBP_METHOD_CALL, 0, 5, &gm, &me, 4);
    send(g, msg, k, 0);
    CHECK("live: gamemode for this process let through", read_msg(g, in, sizeof in, &m) && m.type == DBP_METHOD_RETURN && m.reply_serial == 5);
    CHECK("live: the bus's signal and stray reply never came", bus_signal_sent);
    k = build(msg, sizeof msg, 0, DBP_METHOD_CALL, 0, 6, &INHIBIT, body, bl);
    msg[3] = 9;   /* (a protocol version that is not one) */
    send(g, msg, k, 0);
    char end;
    CHECK("live: a malformed message ends the connection", poll(&p, 1, 3000) == 1 && recv(g, &end, 1, 0) == 0);
    close(g);
    unlink(bus);
}

int main(int argc, char **argv) {
    format();
    policy();
    error_reply();
    auth();
    address();
    if (argc > 1) live(argv[1]);
    printf("checks %d\n", checks);
    return failed;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src, exe = tmp / "driver.c", tmp / "driver"
        src.write_text(DRIVER, encoding="utf-8")
        cmd = [args.cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers",
               "-I", str(ROOT / "host"), str(src), str(ROOT / "host/broker_dbus.c"), "-o", str(exe), "-pthread"]
        # (with the sanitizers where the compiler has them: a read outside a message is a failure, not a chance)
        sanitized = subprocess.run(cmd + ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"], capture_output=True,
                                   timeout=120).returncode == 0
        if not sanitized:
            subprocess.run(cmd, check=True, timeout=120)
        # (the sockets' folder: the user's own runtime folder, as the broker has it, when its path is short enough for a
        # socket's; else a private folder of this check's)
        run = os.environ.get("XDG_RUNTIME_DIR", "")
        if not (run.startswith("/") and len(run) < 40 and os.path.isdir(run) and os.stat(run).st_uid == os.getuid()):
            run = made = tempfile.mkdtemp(prefix="dbp")
        else:
            made = None
        try:
            out = subprocess.run([str(exe), run], capture_output=True, text=True, timeout=60)
        finally:
            if made:
                shutil.rmtree(made, ignore_errors=True)
    lines = out.stdout.splitlines()
    bad = [l for l in lines if l.startswith("FAIL")]
    if bad or out.returncode:
        raise SystemExit("FAIL: " + "; ".join(bad or ["the driver ended with %d: %s" % (out.returncode, out.stderr[-2000:])]))
    ran = sum(1 for l in lines if l.startswith("ok "))
    if ran < 90:
        raise SystemExit("FAIL: only %d checks ran" % ran)
    print("PASS: %d checks of the bus filter's format, its list, its error, its authentication and its loop%s" %
          (ran, "" if sanitized else " (no sanitizers here)"))


if __name__ == "__main__":
    main()
