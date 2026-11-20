/* (longshot) The broker's filter of the session bus (host/broker_dbus.c, docs/dev/reference/sandbox.md#the-session-bus), as
   plain C: the D-Bus wire format read with strict bounds, the few calls the confined game may make, the authentication's
   two sides, and the error the filter answers a refused call with. tests/test_dbus_proxy.py builds this header alone and
   gives it malformed, oversized and hostile messages.

   What reaches this code from the game is untrusted: a game whose script runtime was taken over writes what it likes on
   its socket. Every length is checked against what came before it is used, every offset stays inside the message, and a
   message that breaks the format ends the game's connection. What comes from the bus is checked the same way.

   The calls let through (DBP_ALLOWED): SDL's screensaver inhibit (org.freedesktop.ScreenSaver Inhibit and UnInhibit, and
   the portal's org.freedesktop.portal.Inhibit with its Request's Close) and gamemode's com.feralinteractive.GameMode
   RegisterGame and UnregisterGame for the game's own process; and the bus's Hello, once, first. Nothing else: no AddMatch
   (no signal is subscribed), no other destination, no name owned; a refused call is answered with
   org.freedesktop.DBus.Error.AccessDenied so the caller does not wait for it. From the bus only the replies to the calls
   let through come back; signals and calls from others are dropped. No file descriptor is passed either way. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define DBP_MSG_MAX (64u << 10)   /* a message either way (the calls let through and their replies are under 1 KiB) */
#define DBP_LINE_MAX 256u         /* an authentication line */
#define DBP_AUTH_LINES 16         /* lines before BEGIN, at most */
#define DBP_PENDING_MAX 16        /* calls let through and not answered yet, per connection */
#define DBP_CALLS_PER_SEC 20      /* calls let through a second, per connection */
#define DBP_NAME_MAX 255u

enum { DBP_METHOD_CALL = 1, DBP_METHOD_RETURN = 2, DBP_ERROR = 3, DBP_SIGNAL = 4 };
enum { DBP_NO_REPLY = 0x1, DBP_NO_AUTO_START = 0x2, DBP_INTERACTIVE = 0x4 };
enum {   /* header fields */
    DBP_F_PATH = 1, DBP_F_INTERFACE = 2, DBP_F_MEMBER = 3, DBP_F_ERROR_NAME = 4, DBP_F_REPLY_SERIAL = 5, DBP_F_DESTINATION = 6,
    DBP_F_SENDER = 7, DBP_F_SIGNATURE = 8, DBP_F_UNIX_FDS = 9, DBP_F_LAST = 9
};
enum {   /* what dbp_msg_size and dbp_msg_parse say */
    DBP_OK = 0,
    DBP_NEED = 1,             /* not whole yet */
    DBP_E_ENDIAN = -1,        /* not 'l' or 'B' */
    DBP_E_VERSION = -2,       /* not protocol version 1 */
    DBP_E_TYPE = -3,          /* a message type 0 or past SIGNAL */
    DBP_E_FLAGS = -4,         /* a flag this filter does not know */
    DBP_E_SERIAL = -5,        /* serial 0 */
    DBP_E_SIZE = -6,          /* over DBP_MSG_MAX (or the header's lengths overflow) */
    DBP_E_FIELD = -7,         /* a header field malformed, of the wrong type, twice, or running past the fields' array */
    DBP_E_NAME = -8,          /* a path, interface, member, error or bus name that is not one */
    DBP_E_PAD = -9,           /* padding that is not zero */
    DBP_E_MISSING = -10,      /* a field the message's type needs is not there */
    DBP_E_FDS = -11,          /* file descriptors announced: none are passed */
    DBP_E_SIGNATURE = -12,    /* a body with no signature, or a signature with no body, or one that is not a signature */
};

/* A string of the message: p points into it (NUL-terminated there), n its length; p NULL when the field is not there */
typedef struct {
    const char *p;
    uint32_t n;
} DbpStr;

typedef struct {
    int big;                       /* 'B': big-endian */
    uint8_t type, flags;
    uint32_t serial, body_len;
    size_t body_at, total;         /* where the body starts; the message's whole size */
    DbpStr path, iface, member, error, dest, sender, sig;
    int has_reply;
    uint32_t reply_serial;
    const uint8_t *body;
} DbpMsg;

static inline uint32_t dbp_u32(const uint8_t *p, int big) {
    return big ? (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]
               : (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}
static inline size_t dbp_align(size_t at, size_t a) { return (at + a - 1) & ~(a - 1); }

/* ---- names (the D-Bus specification's rules, ASCII only) ---- */
static inline int dbp_alpha_(int c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static inline int dbp_digit(int c) { return c >= '0' && c <= '9'; }
/* an object path: "/" or "/a/b_1", elements of [A-Za-z0-9_] and no empty one */
static inline int dbp_path_ok(const char *s, size_t n) {
    if (!n || s[0] != '/') return 0;
    if (n == 1) return 1;
    if (s[n - 1] == '/') return 0;
    for (size_t i = 1; i < n; i++) {
        const int c = (unsigned char)s[i];
        if (c == '/') {
            if (s[i - 1] == '/') return 0;
        } else if (!dbp_alpha_(c) && !dbp_digit(c)) {
            return 0;
        }
    }
    return 1;
}
/* an interface or error name: two or more elements of [A-Za-z_][A-Za-z0-9_]*, joined by '.', at most 255 */
static inline int dbp_iface_ok(const char *s, size_t n) {
    if (!n || n > DBP_NAME_MAX) return 0;
    int elements = 1;
    for (size_t i = 0; i < n; i++) {
        const int c = (unsigned char)s[i];
        const int start = i == 0 || s[i - 1] == '.';
        if (c == '.') {
            if (start) return 0;
            elements++;
        } else if (start ? !dbp_alpha_(c) : !dbp_alpha_(c) && !dbp_digit(c)) {
            return 0;
        }
    }
    return s[n - 1] != '.' && elements >= 2;
}
/* a member: [A-Za-z_][A-Za-z0-9_]*, at most 255 */
static inline int dbp_member_ok(const char *s, size_t n) {
    if (!n || n > DBP_NAME_MAX || !dbp_alpha_((unsigned char)s[0])) return 0;
    for (size_t i = 1; i < n; i++)
        if (!dbp_alpha_((unsigned char)s[i]) && !dbp_digit((unsigned char)s[i])) return 0;
    return 1;
}
/* a bus name: a unique one (":1.42", elements may start with a digit) or a well-known one (no element starts with one), of
   [A-Za-z0-9_-] elements, two or more, at most 255 */
static inline int dbp_bus_name_ok(const char *s, size_t n) {
    if (!n || n > DBP_NAME_MAX) return 0;
    const int unique = s[0] == ':';
    size_t i = unique;
    int elements = 1;
    if (i >= n) return 0;
    for (; i < n; i++) {
        const int c = (unsigned char)s[i];
        const int start = i == (size_t)unique || s[i - 1] == '.';
        if (c == '.') {
            if (start) return 0;
            elements++;
        } else if (!dbp_alpha_(c) && !dbp_digit(c) && c != '-') {
            return 0;
        } else if (start && !unique && dbp_digit(c)) {
            return 0;
        }
    }
    return s[n - 1] != '.' && elements >= 2;
}
/* a signature: at most 255 of the type codes, with its arrays, structs and dict entries whole (nesting at most 32) */
static inline int dbp_signature_ok(const char *s, size_t n) {
    if (n > 255) return 0;
    char open[64];
    int depth = 0, arrays = 0;
    for (size_t i = 0; i < n; i++) {
        const char c = s[i];
        if (c == 'a') {
            if (++arrays > 32) return 0;
            continue;
        }
        if (c == '(' || c == '{') {
            if (depth >= 32) return 0;
            if (c == '{' && (i == 0 || s[i - 1] != 'a')) return 0;   /* (a dict entry only as an array's element) */
            open[depth++] = c;
            arrays = 0;
            continue;
        }
        if (c == ')' || c == '}') {
            if (!depth || open[depth - 1] != (c == ')' ? '(' : '{') || s[i - 1] == open[depth - 1] || s[i - 1] == 'a') return 0;
            depth--;
            arrays = 0;
            continue;
        }
        if (!strchr("ybnqiuxtdsoghv", c) || !c) return 0;
        arrays = 0;
    }
    return depth == 0 && (n == 0 || s[n - 1] != 'a');
}

/* ---- the message ---- */

/* The size of the message that starts at b (n bytes there so far): DBP_OK with *total, DBP_NEED for more, or why not. Only
   the fixed header and the fields' length are read */
static inline int dbp_msg_size(const uint8_t *b, size_t n, size_t *total) {
    *total = 0;
    if (n < 1) return DBP_NEED;
    if (b[0] != 'l' && b[0] != 'B') return DBP_E_ENDIAN;
    if (n < 16) return DBP_NEED;
    const int big = b[0] == 'B';
    if (b[3] != 1) return DBP_E_VERSION;
    const uint64_t body = dbp_u32(b + 4, big), fields = dbp_u32(b + 12, big);
    if (body > DBP_MSG_MAX || fields > DBP_MSG_MAX) return DBP_E_SIZE;
    const uint64_t all = dbp_align(16 + (size_t)fields, 8) + body;
    if (all > DBP_MSG_MAX) return DBP_E_SIZE;
    *total = (size_t)all;
    return n >= all ? DBP_OK : DBP_NEED;
}

/* A string at *at of the fields (a u32 length, the bytes, a NUL) inside [0, end): DBP_OK and *at past it */
static inline int dbp_read_str(const uint8_t *b, size_t end, size_t *at, int big, DbpStr *out) {
    size_t p = dbp_align(*at, 4);
    if (p + 4 > end) return DBP_E_FIELD;
    for (size_t i = *at; i < p; i++)
        if (b[i]) return DBP_E_PAD;
    const uint32_t len = dbp_u32(b + p, big);
    p += 4;
    if (len > end - p || end - p - len < 1) return DBP_E_FIELD;
    if (b[p + len] != 0 || memchr(b + p, 0, len)) return DBP_E_FIELD;
    out->p = (const char *)b + p, out->n = len;
    *at = p + len + 1;
    return DBP_OK;
}

/* The whole message at b (n >= its size from dbp_msg_size): every field read and checked, into m. DBP_OK or why not */
static inline int dbp_msg_parse(const uint8_t *b, size_t n, DbpMsg *m) {
    memset(m, 0, sizeof *m);
    size_t total = 0;
    int r = dbp_msg_size(b, n, &total);
    if (r != DBP_OK) return r == DBP_NEED ? DBP_E_SIZE : r;
    m->big = b[0] == 'B';
    m->type = b[1], m->flags = b[2];
    if (m->type < DBP_METHOD_CALL || m->type > DBP_SIGNAL) return DBP_E_TYPE;
    if (m->flags & ~(DBP_NO_REPLY | DBP_NO_AUTO_START | DBP_INTERACTIVE)) return DBP_E_FLAGS;
    m->body_len = dbp_u32(b + 4, m->big);
    m->serial = dbp_u32(b + 8, m->big);
    if (!m->serial) return DBP_E_SERIAL;
    const size_t end = 16 + (size_t)dbp_u32(b + 12, m->big);
    unsigned seen = 0;
    for (size_t at = 16; at < end;) {
        const size_t start = dbp_align(at, 8);   /* (each field a struct: 8-aligned, the gap zero) */
        if (start >= end) return DBP_E_FIELD;
        for (size_t i = at; i < start; i++)
            if (b[i]) return DBP_E_PAD;
        at = start;
        if (end - at < 4) return DBP_E_FIELD;
        const uint8_t code = b[at], siglen = b[at + 1];
        if (siglen != 1 || b[at + 3] != 0) return DBP_E_FIELD;   /* (every field's variant holds a single basic type) */
        const char t = (char)b[at + 2];
        at += 4;
        if (code == 0) return DBP_E_FIELD;
        if (code <= DBP_F_LAST) {
            if (seen & (1u << code)) return DBP_E_FIELD;
            seen |= 1u << code;
        }
        static const char want[] = {0, 'o', 's', 's', 's', 'u', 's', 's', 'g', 'u'};
        if (code <= DBP_F_LAST && t != want[code]) return DBP_E_FIELD;
        if (t == 's' || t == 'o') {
            DbpStr s;
            if ((r = dbp_read_str(b, end, &at, m->big, &s)) != DBP_OK) return r;
            switch (code) {
            case DBP_F_PATH: if (!dbp_path_ok(s.p, s.n)) return DBP_E_NAME; m->path = s; break;
            case DBP_F_INTERFACE: if (!dbp_iface_ok(s.p, s.n)) return DBP_E_NAME; m->iface = s; break;
            case DBP_F_MEMBER: if (!dbp_member_ok(s.p, s.n)) return DBP_E_NAME; m->member = s; break;
            case DBP_F_ERROR_NAME: if (!dbp_iface_ok(s.p, s.n)) return DBP_E_NAME; m->error = s; break;
            case DBP_F_DESTINATION: if (!dbp_bus_name_ok(s.p, s.n)) return DBP_E_NAME; m->dest = s; break;
            case DBP_F_SENDER: if (!dbp_bus_name_ok(s.p, s.n)) return DBP_E_NAME; m->sender = s; break;
            default: break;   /* (a field this version does not know: skipped, as the specification says) */
            }
        } else if (t == 'g') {
            if (at >= end) return DBP_E_FIELD;
            const uint8_t k = b[at];
            if ((size_t)k + 2 > end - at || b[at + 1 + k] != 0) return DBP_E_FIELD;
            if (!dbp_signature_ok((const char *)b + at + 1, k)) return DBP_E_SIGNATURE;
            if (code == DBP_F_SIGNATURE) m->sig.p = (const char *)b + at + 1, m->sig.n = k;
            at += 2 + (size_t)k;
        } else if (t == 'u' || t == 'i') {
            const size_t p = dbp_align(at, 4);
            if (p + 4 > end) return DBP_E_FIELD;
            for (size_t i = at; i < p; i++)
                if (b[i]) return DBP_E_PAD;
            const uint32_t v = dbp_u32(b + p, m->big);
            if (code == DBP_F_REPLY_SERIAL) {
                if (!v) return DBP_E_FIELD;
                m->has_reply = 1, m->reply_serial = v;
            }
            if (code == DBP_F_UNIX_FDS && v) return DBP_E_FDS;
            at = p + 4;
        } else if (t == 'y') {
            at += 1;
        } else {
            return DBP_E_FIELD;   /* (a field of another type: none is defined, and none is taken) */
        }
        if (at > end) return DBP_E_FIELD;
    }
    const size_t body_at = dbp_align(end, 8);
    for (size_t i = end; i < body_at; i++)
        if (b[i]) return DBP_E_PAD;
    m->body_at = body_at, m->total = total, m->body = b + body_at;
    if (m->body_len && !m->sig.p) return DBP_E_SIGNATURE;
    if (!m->body_len && m->sig.n) return DBP_E_SIGNATURE;
    switch (m->type) {
    case DBP_METHOD_CALL: if (!m->path.p || !m->member.p) return DBP_E_MISSING; break;
    case DBP_SIGNAL: if (!m->path.p || !m->iface.p || !m->member.p) return DBP_E_MISSING; break;
    case DBP_ERROR: if (!m->error.p || !m->has_reply) return DBP_E_MISSING; break;
    case DBP_METHOD_RETURN: if (!m->has_reply) return DBP_E_MISSING; break;
    }
    return DBP_OK;
}

/* ---- the calls let through ---- */
typedef struct {
    const char *dest, *path, *iface, *member, *sig;
    int path_prefix;   /* path is a prefix (the portal's requests: one path each) */
    int own_pid;       /* the body is one int32, the caller's own process id */
} DbpCall;
static const DbpCall DBP_ALLOWED[] = {
    /* SDL's screensaver inhibit (SDL_DBus_ScreensaverInhibit), outside a Flatpak and inside one */
    {"org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", "Inhibit", "ss", 0, 0},
    {"org.freedesktop.ScreenSaver", "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", "UnInhibit", "u", 0, 0},
    {"org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Inhibit", "Inhibit", "sua{sv}", 0, 0},
    {"org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop/request/", "org.freedesktop.portal.Request", "Close", "", 1, 0},
    /* gamemode (libgamemode, gamemoderun), for the game's own process only */
    {"com.feralinteractive.GameMode", "/com/feralinteractive/GameMode", "com.feralinteractive.GameMode", "RegisterGame", "i", 0, 1},
    {"com.feralinteractive.GameMode", "/com/feralinteractive/GameMode", "com.feralinteractive.GameMode", "UnregisterGame", "i", 0, 1},
};
#define DBP_ALLOWED_N ((int)(sizeof DBP_ALLOWED / sizeof *DBP_ALLOWED))

static inline int dbp_is(DbpStr s, const char *text) { return s.p && s.n == strlen(text) && !memcmp(s.p, text, s.n); }
static inline int dbp_starts(DbpStr s, const char *text) { const size_t k = strlen(text); return s.p && s.n > k && !memcmp(s.p, text, k); }

/* One connection's state: Hello once and first, the calls waiting for their replies, the rate */
typedef struct {
    int hello;
    int pid;                               /* the game's process, as the kernel says (SO_PEERCRED) */
    uint32_t pending[DBP_PENDING_MAX];
    int npending;
    uint64_t second;                       /* the rate's second (ms), and the calls let through in it */
    int calls;
} DbpState;

enum { DBP_FORWARD = 0, DBP_DENY = 1, DBP_DROP = 2, DBP_BREAK = 3 };

/* What becomes of a message from the game (m parsed whole; now in ms): DBP_FORWARD to the bus, DBP_DENY answered with an
   error (when the caller wants a reply), DBP_BREAK the connection ends. *why: for the log */
static inline int dbp_from_game(DbpState *s, const DbpMsg *m, uint64_t now, const char **why) {
    *why = "";
    if (m->type != DBP_METHOD_CALL) return *why = "the game sent something other than a call", DBP_BREAK;
    const int hello = dbp_is(m->dest, "org.freedesktop.DBus") && dbp_is(m->path, "/org/freedesktop/DBus") &&
                      dbp_is(m->iface, "org.freedesktop.DBus") && dbp_is(m->member, "Hello") && !m->sig.n;
    if (!s->hello) {
        if (!hello) return *why = "the first call was not Hello", DBP_BREAK;
        s->hello = 1;
    } else if (hello) {
        return *why = "Hello again", DBP_DENY;
    } else {
        const DbpCall *c = NULL;
        for (int i = 0; i < DBP_ALLOWED_N && !c; i++) {
            const DbpCall *a = &DBP_ALLOWED[i];
            if (dbp_is(m->dest, a->dest) && dbp_is(m->iface, a->iface) && dbp_is(m->member, a->member) &&
                (a->path_prefix ? dbp_starts(m->path, a->path) : dbp_is(m->path, a->path)) &&
                (m->sig.p ? m->sig.n == strlen(a->sig) && !memcmp(m->sig.p, a->sig, m->sig.n) : !a->sig[0]))
                c = a;
        }
        if (!c) return *why = "not a call the filter lets through", DBP_DENY;
        if (c->own_pid) {
            if (m->body_len != 4) return *why = "a body that is not one int32", DBP_DENY;
            const int32_t pid = (int32_t)dbp_u32(m->body, m->big);
            if (s->pid <= 0 || pid != s->pid) return *why = "another process's id", DBP_DENY;
        }
    }
    if (now - s->second >= 1000 || now < s->second) s->second = now, s->calls = 0;
    if (s->calls >= DBP_CALLS_PER_SEC) return *why = "too many calls a second", DBP_DENY;
    if (!(m->flags & DBP_NO_REPLY)) {
        if (s->npending >= DBP_PENDING_MAX) return *why = "too many calls waiting for their replies", DBP_DENY;
        s->pending[s->npending++] = m->serial;
    }
    s->calls++;
    return DBP_FORWARD;
}
/* What becomes of a message from the bus: DBP_FORWARD (the reply to a call let through, once) or DBP_DROP */
static inline int dbp_from_bus(DbpState *s, const DbpMsg *m) {
    if ((m->type != DBP_METHOD_RETURN && m->type != DBP_ERROR) || !m->has_reply) return DBP_DROP;
    for (int i = 0; i < s->npending; i++)
        if (s->pending[i] == m->reply_serial) {
            s->pending[i] = s->pending[--s->npending];
            return DBP_FORWARD;
        }
    return DBP_DROP;
}

/* ---- the error the filter answers a refused call with ---- */
typedef struct {
    uint8_t *p;
    size_t cap, n;
    int bad;
} DbpOut;
static inline void dbp_put(DbpOut *o, const void *d, size_t k) {
    if (!k) return;
    if (o->bad || !d || k > o->cap - o->n) { o->bad = 1; return; }
    memcpy(o->p + o->n, d, k);
    o->n += k;
}
static inline void dbp_pad(DbpOut *o, size_t a) {
    static const uint8_t zero[8] = {0};
    const size_t to = dbp_align(o->n, a);
    dbp_put(o, zero, to - o->n);
}
static inline void dbp_put32(DbpOut *o, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    dbp_pad(o, 4);
    dbp_put(o, b, 4);
}
static inline void dbp_put_str_field(DbpOut *o, uint8_t code, char type, const char *s) {
    const uint8_t head[4] = {code, 1, (uint8_t)type, 0};
    dbp_pad(o, 8);
    dbp_put(o, head, 4);
    dbp_put32(o, (uint32_t)strlen(s));
    dbp_put(o, s, strlen(s) + 1);
}
/* An ERROR message (little-endian) answering reply_serial: name, and text as its one string argument; dest the caller's
   unique name (NULL: none). Its size, 0 when it does not fit cap */
static inline size_t dbp_error_reply(uint8_t *out, size_t cap, uint32_t serial, uint32_t reply_serial, const char *dest,
                                     const char *name, const char *text) {
    DbpOut o = {out, cap, 0, 0};
    const uint8_t fixed[4] = {'l', DBP_ERROR, DBP_NO_REPLY, 1};
    dbp_put(&o, fixed, 4);
    dbp_put32(&o, 0);   /* (the body's length, below) */
    dbp_put32(&o, serial);
    dbp_put32(&o, 0);   /* (the fields' length, below) */
    const size_t fields = o.n;
    dbp_put_str_field(&o, DBP_F_ERROR_NAME, 's', name);
    dbp_pad(&o, 8);
    const uint8_t rs[4] = {DBP_F_REPLY_SERIAL, 1, 'u', 0};
    dbp_put(&o, rs, 4);
    dbp_put32(&o, reply_serial);
    dbp_put_str_field(&o, DBP_F_SENDER, 's', "org.freedesktop.DBus");
    if (dest) dbp_put_str_field(&o, DBP_F_DESTINATION, 's', dest);
    dbp_pad(&o, 8);
    const uint8_t sig[4] = {DBP_F_SIGNATURE, 1, 'g', 0};
    dbp_put(&o, sig, 4);
    const uint8_t s1[3] = {1, 's', 0};
    dbp_put(&o, s1, 3);
    const size_t fields_end = o.n;
    dbp_pad(&o, 8);
    const size_t body = o.n;
    dbp_put32(&o, (uint32_t)strlen(text));
    dbp_put(&o, text, strlen(text) + 1);
    if (o.bad) return 0;
    const uint32_t blen = (uint32_t)(o.n - body), flen = (uint32_t)(fields_end - fields);
    for (int i = 0; i < 4; i++) out[4 + i] = (uint8_t)(blen >> (8 * i)), out[12 + i] = (uint8_t)(flen >> (8 * i));
    return o.n;
}

/* ---- the authentication ----
   The game's side (the filter is its server): a NUL, then lines ending in "\r\n" (RFC 4422 SASL as D-Bus has it). EXTERNAL
   only, for this user's own id (the kernel already said who connected); no file descriptors (NEGOTIATE_UNIX_FD is answered
   ERROR); at most DBP_AUTH_LINES lines of DBP_LINE_MAX bytes, then BEGIN. The bytes after BEGIN are the first message */
enum { DBP_AUTH_NUL = 0, DBP_AUTH_LINES_ = 1, DBP_AUTH_DATA = 2, DBP_AUTH_OK = 3, DBP_AUTH_BEGUN = 4, DBP_AUTH_FAILED = -1 };
typedef struct {
    int state, lines;
    unsigned uid;
    char guid[33];          /* the bus's own (32 hex digits), as the filter's OK says it */
    char line[DBP_LINE_MAX];
    size_t len;
} DbpAuth;

static inline int dbp_hex_digit(int c) { return dbp_digit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
/* EXTERNAL's identity: empty (the server takes the kernel's word), or this uid as decimal digits in hex */
static inline int dbp_auth_identity_ok(const char *hex, size_t n, unsigned uid) {
    if (!n) return 1;
    char want[16], got[16];
    const int k = snprintf(want, sizeof want, "%u", uid);
    if (n % 2 || n / 2 != (size_t)k) return 0;
    for (size_t i = 0; i < n / 2; i++) {
        const int hi = dbp_hex_digit((unsigned char)hex[2 * i]), lo = dbp_hex_digit((unsigned char)hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        got[i] = (char)(hi << 4 | lo);
    }
    return !memcmp(got, want, (size_t)k);
}
static inline void dbp_auth_say(char *out, size_t cap, size_t *out_n, const char *a, const char *b) {
    const int k = snprintf(out + *out_n, cap - *out_n, "%s%s\r\n", a, b ? b : "");
    if (k > 0 && (size_t)k < cap - *out_n) *out_n += (size_t)k;
}
/* One line (without its "\r\n") */
static inline void dbp_auth_line(DbpAuth *a, const char *l, size_t n, char *out, size_t cap, size_t *out_n) {
#define DBP_IS(word) (n >= sizeof(word) - 1 && !memcmp(l, word, sizeof(word) - 1) && (n == sizeof(word) - 1 || l[sizeof(word) - 1] == ' '))
    const char *arg = (const char *)memchr(l, ' ', n);
    const size_t argn = arg ? n - (size_t)(arg + 1 - l) : 0;
    if (arg) arg++;
    if (a->state == DBP_AUTH_OK) {
        if (n == 5 && !memcmp(l, "BEGIN", 5)) { a->state = DBP_AUTH_BEGUN; return; }
        if (DBP_IS("NEGOTIATE_UNIX_FD")) { dbp_auth_say(out, cap, out_n, "ERROR no file descriptors through this bus", NULL); return; }
        if (DBP_IS("CANCEL") || DBP_IS("ERROR")) { a->state = DBP_AUTH_LINES_; dbp_auth_say(out, cap, out_n, "REJECTED EXTERNAL", NULL); return; }
        dbp_auth_say(out, cap, out_n, "ERROR", NULL);
        return;
    }
    if (n == 5 && !memcmp(l, "BEGIN", 5)) { a->state = DBP_AUTH_FAILED; return; }   /* (BEGIN before OK) */
    if (a->state == DBP_AUTH_DATA) {
        if (DBP_IS("DATA")) {
            if (dbp_auth_identity_ok(arg ? arg : "", argn, a->uid)) { a->state = DBP_AUTH_OK; dbp_auth_say(out, cap, out_n, "OK ", a->guid); }
            else { a->state = DBP_AUTH_LINES_; dbp_auth_say(out, cap, out_n, "REJECTED EXTERNAL", NULL); }
            return;
        }
        a->state = DBP_AUTH_LINES_;
        dbp_auth_say(out, cap, out_n, DBP_IS("CANCEL") || DBP_IS("ERROR") ? "REJECTED EXTERNAL" : "ERROR", NULL);
        return;
    }
    if (DBP_IS("AUTH")) {
        if (!arg || argn < 8 || memcmp(arg, "EXTERNAL", 8) || (argn > 8 && arg[8] != ' ')) {
            dbp_auth_say(out, cap, out_n, "REJECTED EXTERNAL", NULL);
        } else if (argn == 8) {
            a->state = DBP_AUTH_DATA;
            dbp_auth_say(out, cap, out_n, "DATA", NULL);
        } else if (dbp_auth_identity_ok(arg + 9, argn - 9, a->uid)) {
            a->state = DBP_AUTH_OK;
            dbp_auth_say(out, cap, out_n, "OK ", a->guid);
        } else {
            dbp_auth_say(out, cap, out_n, "REJECTED EXTERNAL", NULL);
        }
        return;
    }
    if (DBP_IS("CANCEL") || DBP_IS("ERROR")) { dbp_auth_say(out, cap, out_n, "REJECTED EXTERNAL", NULL); return; }
    dbp_auth_say(out, cap, out_n, "ERROR", NULL);
#undef DBP_IS
}
/* Bytes from the game while it authenticates: what it consumed (the bytes after BEGIN are left), the answers appended to
   out (*out_n). a->state ends DBP_AUTH_BEGUN (messages follow) or DBP_AUTH_FAILED (the connection ends) */
static inline size_t dbp_auth_feed(DbpAuth *a, const uint8_t *in, size_t n, char *out, size_t cap, size_t *out_n) {
    size_t used = 0;
    while (used < n && a->state != DBP_AUTH_BEGUN && a->state != DBP_AUTH_FAILED) {
        const uint8_t c = in[used++];
        if (a->state == DBP_AUTH_NUL) {
            a->state = c == 0 ? DBP_AUTH_LINES_ : DBP_AUTH_FAILED;
            continue;
        }
        if (c == '\n') {
            if (!a->len || a->line[a->len - 1] != '\r' || ++a->lines > DBP_AUTH_LINES) { a->state = DBP_AUTH_FAILED; break; }
            dbp_auth_line(a, a->line, a->len - 1, out, cap, out_n);
            a->len = 0;
            continue;
        }
        if ((c < 0x20 && c != '\r') || c > 0x7e || a->len >= sizeof a->line) { a->state = DBP_AUTH_FAILED; break; }
        a->line[a->len++] = (char)c;
    }
    return used;
}
/* The bus's answer to the filter's own AUTH EXTERNAL: 1 with the guid when it is "OK <32 hex digits>" */
static inline int dbp_auth_ok_line(const char *l, size_t n, char guid[33]) {
    if (n != 3 + 32 || memcmp(l, "OK ", 3)) return 0;
    for (size_t i = 3; i < n; i++)
        if (dbp_hex_digit((unsigned char)l[i]) < 0) return 0;
    memcpy(guid, l + 3, 32);
    guid[32] = 0;
    return 1;
}

/* ---- the session bus's address ----
   DBUS_SESSION_BUS_ADDRESS: entries joined by ';', each "unix:key=value,...", values with %XX escapes. The first unix entry
   with path= or abstract= is the one: *abstract 1 for an abstract socket (its name without the leading NUL). 1 found */
static inline int dbp_bus_address(const char *addr, char *path, size_t cap, int *abstract) {
    if (!addr) return 0;
    while (*addr) {
        const size_t len = strcspn(addr, ";");
        if (len > 5 && !memcmp(addr, "unix:", 5)) {
            const char *p = addr + 5, *end = addr + len;
            while (p < end) {
                const size_t kv = (size_t)(memchr(p, ',', (size_t)(end - p)) ? (const char *)memchr(p, ',', (size_t)(end - p)) - p : end - p);
                const int is_path = kv > 5 && !memcmp(p, "path=", 5), is_abs = kv > 9 && !memcmp(p, "abstract=", 9);
                if (is_path || is_abs) {
                    const char *v = p + (is_path ? 5 : 9), *ve = p + kv;
                    size_t k = 0;
                    int ok = 1;
                    for (; v < ve && ok; v++) {
                        char c = *v;
                        if (c == '%') {
                            const int hi = ve - v > 2 ? dbp_hex_digit((unsigned char)v[1]) : -1, lo = hi >= 0 ? dbp_hex_digit((unsigned char)v[2]) : -1;
                            if (hi < 0 || lo < 0) { ok = 0; break; }
                            c = (char)(hi << 4 | lo);
                            v += 2;
                        }
                        if (!c || k + 1 >= cap) { ok = 0; break; }
                        path[k++] = c;
                    }
                    path[k] = 0;
                    if (ok && k && (!is_path || path[0] == '/')) return *abstract = is_abs, 1;
                }
                p += kv + (p + kv < end);
            }
        }
        addr += len + (addr[len] == ';');
    }
    return 0;
}
/* A path as a D-Bus address's value: "unix:path=" and the path, each byte but [-0-9A-Za-z_/.\\*] as %XX. 1 when it fits */
static inline int dbp_address_of(const char *path, char *out, size_t cap) {
    int k = snprintf(out, cap, "unix:path=");
    if (k < 0 || (size_t)k >= cap) return 0;
    for (const unsigned char *s = (const unsigned char *)path; *s; s++) {
        const int plain = dbp_alpha_(*s) || dbp_digit(*s) || strchr("-/.\\*", *s);
        const int w = plain ? snprintf(out + k, cap - (size_t)k, "%c", *s) : snprintf(out + k, cap - (size_t)k, "%%%02x", *s);
        if (w < 0 || (size_t)w >= cap - (size_t)k) return 0;
        k += w;
    }
    return 1;
}
