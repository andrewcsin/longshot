/* (longshot) Mods' network engine and the game's link to it: what host/broker_net.h promises, docs/broker-net.md explains.

   One engine serves one channel: the game's link. It reads the game's messages (host/broker_net_frame.h) on one thread,
   keeps each mod's grant, and runs every connection on a thread of its own, which does the connection's I/O with the
   system's TLS (libcurl on Linux, loaded at run time; WinHTTP on Windows) and sends its events back. The rules (origins,
   addresses, redirects, limits) are checked here, on the engine's side, whatever the game asked. */
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#else
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#endif

#include "broker_net.h"
#include "broker_net_frame.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RX 0   /* rate directions: what the engine receives for a mod, what it sends for it */
#define TX 1
#define SEND_SLACK 2u           /* the engine closes a connection past BNET_RATE * this in its window (the game refuses first) */
#define OUT_QUEUE_MAX (4u * BNET_MESSAGE_MAX)   /* a WebSocket's messages waiting to go out */
#define TO_GAME_MAX ((size_t)64 << 20)          /* (in-process) bytes of frames waiting for the game before the engine waits */
#define CLOSE_WAIT_MS 2000u     /* how long a close we started waits for the server's */
#define WS_BUF (64u << 10)

/* ---- results ---- */

const char *bnet_result_name(int result) {
    static const char *const names[BNET_E_RESULT_COUNT] = {"ok", "refused", "address", "redirect", "failed", "timeout",
                                                            "limit", "unavailable"};
    return result >= 0 && result < BNET_E_RESULT_COUNT ? names[result] : "failed";
}

/* ---- the rules ---- */

static int lower_ascii(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

int bnet_origin_of(const char *url, char *origin, size_t cap, const char **rest) {
    if (!url) return 0;
    const size_t len = strlen(url);
    if (!len || len > BNET_URL_MAX) return 0;
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7f || c == '\\') return 0;   /* (an IDN host is written in punycode) */
    }
    const char *p;
    const char *scheme;
    if (len > 6 && !strncmp(url, "wss://", 6)) p = url + 6, scheme = "wss://";
    else if (len > 8 && !strncmp(url, "https://", 8)) p = url + 8, scheme = "https://";
    else {
        char low[9];
        size_t k = 0;
        for (; k < 8 && url[k]; k++) low[k] = (char)lower_ascii((unsigned char)url[k]);
        low[k] = 0;
        if (!strncmp(low, "wss://", 6)) p = url + 6, scheme = "wss://";
        else if (!strncmp(low, "https://", 8)) p = url + 8, scheme = "https://";
        else return 0;
    }
    const char *end = p + strcspn(p, "/?#");
    char host[260];
    size_t hn = 0;
    const char *q = p;
    if (memchr(p, '@', (size_t)(end - p))) return 0;   /* (no userinfo) */
    if (*q == '[') {   /* an IPv6 literal */
        const char *close = memchr(q, ']', (size_t)(end - q));
        if (!close || close - q < 3 || close - q > 46) return 0;
        for (const char *c = q + 1; c < close; c++)
            if (!isxdigit((unsigned char)*c) && *c != ':' && *c != '.') return 0;
        for (const char *c = q; c <= close; c++) host[hn++] = (char)lower_ascii((unsigned char)*c);
        q = close + 1;
    } else {
        while (q < end && *q != ':') {
            const int c = lower_ascii((unsigned char)*q);
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return 0;
            if (hn >= 253) return 0;
            host[hn++] = (char)c;
            q++;
        }
        if (!hn || host[0] == '.' || host[0] == '-' || host[hn - 1] == '.' || host[hn - 1] == '-') return 0;
        for (size_t i = 0; i + 1 < hn; i++)
            if (host[i] == '.' && host[i + 1] == '.') return 0;
    }
    host[hn] = 0;
    unsigned long port = 443;
    if (q < end) {
        if (*q != ':' || q + 1 == end) return 0;
        port = 0;
        for (q++; q < end; q++) {
            if (*q < '0' || *q > '9' || port > 65535) return 0;
            port = port * 10 + (unsigned long)(*q - '0');
        }
        if (!port || port > 65535) return 0;
    }
    int n = port == 443 ? snprintf(origin, cap, "%s%s", scheme, host) : snprintf(origin, cap, "%s%s:%lu", scheme, host, port);
    if (n < 0 || (size_t)n >= cap) return 0;
    if (rest) *rest = end;
    return 1;
}

int bnet_origin_granted(const char *url, int any, const char *const *origins, int n) {
    char want[300], have[300];
    const char *rest;
    if (!bnet_origin_of(url, want, sizeof want, &rest)) return 0;
    if (any) return 1;
    for (int i = 0; i < n; i++) {
        const char *r2;
        if (origins[i] && bnet_origin_of(origins[i], have, sizeof have, &r2) && !*r2 && !strcmp(want, have)) return 1;
    }
    return 0;
}

static int v4_local(const uint8_t *a) {
    if (a[0] == 0 || a[0] == 10 || a[0] == 127) return 1;                 /* this network, private, loopback */
    if (a[0] == 100 && (a[1] & 0xC0) == 64) return 1;                      /* 100.64/10, shared address space */
    if (a[0] == 169 && a[1] == 254) return 1;                              /* link-local */
    if (a[0] == 172 && (a[1] & 0xF0) == 16) return 1;                      /* 172.16/12 */
    if (a[0] == 192 && a[1] == 168) return 1;                              /* 192.168/16 */
    if (a[0] >= 224) return 1;                                             /* multicast, reserved, broadcast */
    return 0;
}

int bnet_address_local(int family, const uint8_t *a) {
    if (family == 4) return v4_local(a);
    if (family != 6) return 1;
    static const uint8_t zero[16];
    if (!memcmp(a, zero, 15) && (a[15] == 0 || a[15] == 1)) return 1;     /* :: and ::1 */
    if ((a[0] & 0xFE) == 0xFC) return 1;                                   /* fc00::/7, unique local */
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) return 1;                   /* fe80::/10, link-local */
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0xC0) return 1;                   /* fec0::/10, the old site-local */
    if (a[0] == 0xFF) return 1;                                            /* multicast */
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    static const uint8_t nat64[12] = {0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0};
    if (!memcmp(a, mapped, 12) || !memcmp(a, nat64, 12) || !memcmp(a, zero, 12)) return v4_local(a + 12);
    return 0;
}

/* The URL a redirect's Location names, from the URL it answered: absolute, scheme-relative, path-absolute or relative.
   1, or 0 when it does not fit */
int bnet_url_join(const char *base, const char *loc, char *out, size_t cap) {
    const char *p = loc;
    while (isalpha((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.') p++;
    if (p > loc && *p == ':') return snprintf(out, cap, "%s", loc) < (int)cap;
    if (loc[0] == '/' && loc[1] == '/') {
        const char *colon = strchr(base, ':');
        if (!colon) return 0;
        return snprintf(out, cap, "%.*s:%s", (int)(colon - base), base, loc) < (int)cap;
    }
    const char *auth = strstr(base, "://");
    if (!auth) return 0;
    auth += 3;
    const char *path = auth + strcspn(auth, "/?#");
    if (loc[0] == '/') return snprintf(out, cap, "%.*s%s", (int)(path - base), base, loc) < (int)cap;
    const char *pend = path + strcspn(path, "?#");
    if (loc[0] == '?' || loc[0] == '#' || !loc[0])
        return snprintf(out, cap, "%.*s%s", (int)((loc[0] == '#' ? pend + strcspn(pend, "#") : pend) - base), base, loc) < (int)cap;
    const char *slash = pend;
    while (slash > path && slash[-1] != '/') slash--;
    if (slash == path) return snprintf(out, cap, "%.*s/%s", (int)(path - base), base, loc) < (int)cap;
    return snprintf(out, cap, "%.*s%s", (int)(slash - base), base, loc) < (int)cap;
}

/* A request's headers ("name: value\n" lines) a mod may set: token names, values of visible text, none that would change
   what the engine decides (the host, the body's framing, the connection, the upgrade, a proxy's, the WebSocket's own). 1,
   or 0 with why */
int bnet_headers_ok(const char *h, char *why, size_t cap) {
    static const char *const refused[] = {"host", "content-length", "transfer-encoding", "connection", "upgrade", "te",
                                          "trailer", "expect", "keep-alive", "proxy-authorization", "proxy-connection"};
    if (!h) return 1;
    if (strlen(h) > BNET_HEADERS_MAX) return snprintf(why, cap, "the headers are longer than %u bytes", BNET_HEADERS_MAX), 0;
    for (const char *line = h; *line;) {
        const char *nl = strchr(line, '\n');
        const size_t n = nl ? (size_t)(nl - line) : strlen(line);
        if (n) {
            const char *colon = memchr(line, ':', n);
            if (!colon || colon == line) return snprintf(why, cap, "a header line is not \"name: value\""), 0;
            char name[64];
            const size_t k = (size_t)(colon - line);
            if (k >= sizeof name) return snprintf(why, cap, "a header's name is too long"), 0;
            for (size_t i = 0; i < k; i++) {
                const unsigned char c = (unsigned char)line[i];
                if (!(isalnum(c) || strchr("!#$%&'*+-.^_`|~", c))) return snprintf(why, cap, "a header's name is not a token"), 0;
                name[i] = (char)lower_ascii(c);
            }
            name[k] = 0;
            for (size_t i = k + 1; i < n; i++) {
                const unsigned char c = (unsigned char)line[i];
                if ((c < 0x20 && c != '\t') || c == 0x7f) return snprintf(why, cap, "the header %s has a control character", name), 0;
            }
            for (size_t i = 0; i < sizeof refused / sizeof refused[0]; i++)
                if (!strcmp(name, refused[i])) return snprintf(why, cap, "the header %s is the network's own", name), 0;
            if (!strncmp(name, "sec-websocket-", 14) || !strncmp(name, "proxy-", 6))
                return snprintf(why, cap, "the header %s is the network's own", name), 0;
        }
        line += n + (nl ? 1 : 0);
    }
    return 1;
}

/* A fetch's method, and whether it may carry a body (GET and HEAD may not). An empty method is GET */
int bnet_method_ok(const char *method, size_t n, int has_body) {
    static const char *const methods[] = {"GET", "HEAD", "POST", "PUT", "PATCH", "DELETE"};
    if (!n) return !has_body;
    for (int i = 0; i < 6; i++)
        if (strlen(methods[i]) == n && !memcmp(method, methods[i], n)) return !(has_body && i < 2);
    return 0;
}

/* ---- threads, locks, time ---- */

#ifdef _WIN32
typedef SRWLOCK Lock;
typedef CONDITION_VARIABLE Cond;
static void lock_init(Lock *l) { InitializeSRWLock(l); }
static void lock_free(Lock *l) { (void)l; }
static void lock(Lock *l) { AcquireSRWLockExclusive(l); }
static void unlock(Lock *l) { ReleaseSRWLockExclusive(l); }
static void cond_init(Cond *c) { InitializeConditionVariable(c); }
static void cond_free(Cond *c) { (void)c; }
static void cond_wait(Cond *c, Lock *l, unsigned ms) { SleepConditionVariableSRW(c, l, ms, 0); }
static void cond_wake(Cond *c) { WakeAllConditionVariable(c); }
static uint64_t now_ms(void) { return GetTickCount64(); }
static void sleep_ms(unsigned ms) { Sleep(ms); }
typedef struct { void (*fn)(void *); void *arg; } Tramp;
static DWORD WINAPI tramp(LPVOID p) {
    Tramp t = *(Tramp *)p;
    free(p);
    t.fn(t.arg);
    return 0;
}
static int thread_start(void (*fn)(void *), void *arg) {
    Tramp *t = (Tramp *)malloc(sizeof *t);
    if (!t) return 0;
    t->fn = fn, t->arg = arg;
    HANDLE h = CreateThread(NULL, 512u << 10, tramp, t, 0, NULL);
    if (!h) {
        free(t);
        return 0;
    }
    CloseHandle(h);
    return 1;
}
#else
typedef pthread_mutex_t Lock;
typedef pthread_cond_t Cond;
static void lock_init(Lock *l) { pthread_mutex_init(l, NULL); }
static void lock_free(Lock *l) { pthread_mutex_destroy(l); }
static void lock(Lock *l) { pthread_mutex_lock(l); }
static void unlock(Lock *l) { pthread_mutex_unlock(l); }
static void cond_init(Cond *c) { pthread_cond_init(c, NULL); }
static void cond_free(Cond *c) { pthread_cond_destroy(c); }
static void cond_wait(Cond *c, Lock *l, unsigned ms) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000, t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) t.tv_sec++, t.tv_nsec -= 1000000000L;
    pthread_cond_timedwait(c, l, &t);
}
static void cond_wake(Cond *c) { pthread_cond_broadcast(c); }
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static void sleep_ms(unsigned ms) {
    struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) && errno == EINTR) {}
}
typedef struct { void (*fn)(void *); void *arg; } Tramp;
static void *tramp(void *p) {
    Tramp t = *(Tramp *)p;
    free(p);
    t.fn(t.arg);
    return NULL;
}
static int thread_start(void (*fn)(void *), void *arg) {
    Tramp *t = (Tramp *)malloc(sizeof *t);
    if (!t) return 0;
    t->fn = fn, t->arg = arg;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 512u << 10);
    pthread_t th;
    const int r = pthread_create(&th, &a, tramp, t);
    pthread_attr_destroy(&a);
    if (r) {
        free(t);
        return 0;
    }
    return 1;
}
#endif

static int flag_get(const int *f) { return __atomic_load_n(f, __ATOMIC_ACQUIRE); }
static void flag_set(int *f, int v) { __atomic_store_n(f, v, __ATOMIC_RELEASE); }

static char *dupn(const void *s, size_t n) {
    char *d = (char *)malloc(n + 1);
    if (d) {
        if (n) memcpy(d, s, n);
        d[n] = 0;
    }
    return d;
}

/* ---- the channel: a pair of in-process queues, or a SOCK_SEQPACKET fd ---- */

typedef struct QFrame {
    struct QFrame *next;
    size_t n;
    uint8_t b[];
} QFrame;
typedef struct {
    QFrame *head, *tail;
    size_t bytes;
} Queue;

typedef struct {
    Lock lk;
    Cond cv;
    int fd;          /* -1: in-process */
    int gone;        /* the link is done: either side closed it or broke the rules */
    Queue q[2];      /* (in-process) [0] to the engine, [1] to the game */
} Pipe;

static Pipe *pipe_new(int fd) {
    Pipe *p = (Pipe *)calloc(1, sizeof *p);
    if (!p) return NULL;
    lock_init(&p->lk);
    cond_init(&p->cv);
    p->fd = fd;
    return p;
}

static void pipe_free(Pipe *p) {
    if (!p) return;
    for (int i = 0; i < 2; i++)
        for (QFrame *f = p->q[i].head; f;) {
            QFrame *next = f->next;
            free(f);
            f = next;
        }
#ifndef _WIN32
    if (p->fd >= 0) close(p->fd);
#endif
    cond_free(&p->cv);
    lock_free(&p->lk);
    free(p);
}

static void pipe_close(Pipe *p) {
    lock(&p->lk);
    p->gone = 1;
    cond_wake(&p->cv);
    unlock(&p->lk);
#ifndef _WIN32
    if (p->fd >= 0) shutdown(p->fd, SHUT_RDWR);
#endif
}

/* One frame toward the engine (to_engine) or the game: 1 sent */
static int pipe_put(Pipe *p, int to_engine, const uint8_t *frame, size_t n) {
#ifndef _WIN32
    if (p->fd >= 0) {
        lock(&p->lk);
        ssize_t w;
        do w = send(p->fd, frame, n, MSG_NOSIGNAL);
        while (w < 0 && errno == EINTR);
        unlock(&p->lk);
        return w == (ssize_t)n;
    }
#endif
    QFrame *f = (QFrame *)malloc(sizeof *f + n);
    if (!f) return 0;
    f->next = NULL, f->n = n;
    memcpy(f->b, frame, n);
    Queue *q = &p->q[to_engine ? 0 : 1];
    lock(&p->lk);
    while (!to_engine && !p->gone && q->bytes > TO_GAME_MAX) cond_wait(&p->cv, &p->lk, 100);   /* (the game is behind) */
    if (p->gone) {
        unlock(&p->lk);
        free(f);
        return 0;
    }
    if (q->tail) q->tail->next = f;
    else q->head = f;
    q->tail = f;
    q->bytes += n;
    cond_wake(&p->cv);
    unlock(&p->lk);
    return 1;
}

/* The next frame for the engine (for_engine) or the game into buf (cap > BNET_FRAME_MAX), waiting up to wait_ms: its size,
   0 none, -1 the link is gone */
static int pipe_take(Pipe *p, int for_engine, uint8_t *buf, size_t cap, unsigned wait_ms) {
#ifndef _WIN32
    if (p->fd >= 0) {
        if (flag_get(&p->gone)) return -1;
        struct pollfd pf = {p->fd, POLLIN, 0};
        const int r = poll(&pf, 1, (int)wait_ms);
        if (r <= 0) return r < 0 && errno != EINTR ? -1 : 0;
        const ssize_t n = recv(p->fd, buf, cap, MSG_DONTWAIT);
        if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? 0 : -1;
        if (n == 0) return -1;
        return (int)n;
    }
#endif
    Queue *q = &p->q[for_engine ? 0 : 1];
    lock(&p->lk);
    if (!q->head && !p->gone && wait_ms) cond_wait(&p->cv, &p->lk, wait_ms);
    QFrame *f = q->head;
    if (!f) {
        const int gone = p->gone;
        unlock(&p->lk);
        return gone ? -1 : 0;
    }
    q->head = f->next;
    if (!q->head) q->tail = NULL;
    q->bytes -= f->n;
    cond_wake(&p->cv);
    unlock(&p->lk);
    int n = -1;
    if (f->n <= cap) {
        memcpy(buf, f->b, f->n);
        n = (int)f->n;
    }
    free(f);
    return n;
}

typedef struct { Pipe *p; int to_engine; } PutCtx;
static int put_frame(void *ctx, const uint8_t *frame, size_t size) {
    PutCtx *c = (PutCtx *)ctx;
    return pipe_put(c->p, c->to_engine, frame, size);
}
static int send_message(Pipe *p, int to_engine, uint16_t type, uint32_t conn, BNetWriter *w) {
    if (w->bad) {
        free(w->p);
        return 0;
    }
    PutCtx ctx = {p, to_engine};
    const int ok = bnet_message_frames(type, conn, w->p, w->n, put_frame, &ctx);
    free(w->p);
    w->p = NULL;
    return ok;
}

/* The assemblers of one side, one per connection with a message in progress */
typedef struct {
    BNetAsm *a;
    int n, cap;
} Asms;
static BNetAsm *asm_of(Asms *s, uint32_t conn) {
    for (int i = 0; i < s->n; i++)
        if (s->a[i].conn == conn) return &s->a[i];
    if (s->n == s->cap) {
        const int cap = s->cap ? s->cap * 2 : 16;
        BNetAsm *g = (BNetAsm *)realloc(s->a, sizeof *g * (size_t)cap);
        if (!g) return NULL;
        s->a = g, s->cap = cap;
    }
    BNetAsm *a = &s->a[s->n++];
    memset(a, 0, sizeof *a);
    a->conn = conn;
    return a;
}
static void asm_drop(Asms *s, BNetAsm *a) {
    bnet_asm_free(a);
    *a = s->a[--s->n];
}
static void asms_free(Asms *s) {
    for (int i = 0; i < s->n; i++) bnet_asm_free(&s->a[i]);
    free(s->a);
    memset(s, 0, sizeof *s);
}

/* A whole message read from the pipe: 1 (*type, *conn, the bytes in *msg: free them), 0 none now, -1 the link is done
   (gone, or a frame that broke the rules) */
static int read_message(Pipe *p, Asms *s, uint8_t *buf, int from_engine, unsigned wait_ms, uint16_t *type, uint32_t *conn,
                        uint8_t **msg, size_t *len) {
    for (;;) {
        const int n = pipe_take(p, !from_engine, buf, BNET_FRAME_MAX + 1, wait_ms);
        if (n <= 0) return n;
        BNetFrame f;
        if (bnet_frame_parse(buf, (size_t)n, from_engine, &f) != BNET_PARSE_OK) return -1;
        BNetAsm *a = asm_of(s, f.conn);
        if (!a) return -1;
        const int r = bnet_asm_feed(a, &f);
        if (r < 0) return -1;
        if (!r) {
            wait_ms = 0;
            continue;
        }
        *type = f.type, *conn = f.conn;
        *msg = bnet_asm_take(a, len);
        asm_drop(s, a);
        return 1;
    }
}

/* ---- the engine ---- */

typedef struct Grant {
    struct Grant *next;
    uint32_t mod;
    int any, lan, n;
    char **origins;
    uint64_t window;        /* the rate's second, its start */
    uint64_t used[2];       /* bytes in it, RX and TX */
} Grant;

typedef struct OutMsg {
    struct OutMsg *next;
    int binary;
    size_t n;
    uint8_t d[];
} OutMsg;

typedef struct Engine Engine;
typedef struct Conn {
    struct Conn *next;
    Engine *e;
    uint32_t id, mod;
    int kind;
    char *url, *method, *protocols, *headers;
    uint8_t *body;
    size_t body_len;
    uint32_t timeout_ms;
    int closing;            /* (atomic) the game closed it, the mod lost its grant, or the engine stops */
    int close_code;
    int close_result;       /* why it is closing when not the game's close: BNET_E_* (0: the game's) */
    char close_reason[BNET_CLOSE_REASON_MAX + 1];
    OutMsg *out, *out_tail;
    size_t out_bytes;
} Conn;

struct Engine {
    Pipe *pipe;
    Lock lk;
    Cond cv;
    Grant *grants;
    Conn *conns;
    int threads;            /* connection threads running */
    int served;             /* (in-process) the serve loop has returned */
    Asms asms;
};

static Grant *grant_of(Engine *e, uint32_t mod) {
    for (Grant *g = e->grants; g; g = g->next)
        if (g->mod == mod) return g;
    return NULL;
}
static void grant_free(Grant *g) {
    for (int i = 0; i < g->n; i++) free(g->origins[i]);
    free(g->origins);
    free(g);
}

/* How long to wait before a mod may receive more (RX) or send more: 0 now */
static unsigned rate_wait(Engine *e, uint32_t mod, int dir) {
    unsigned wait = 0;
    const uint64_t now = now_ms();
    lock(&e->lk);
    Grant *g = grant_of(e, mod);
    if (g) {
        if (now - g->window >= 1000) g->window = now, g->used[RX] = g->used[TX] = 0;
        if (g->used[dir] >= BNET_RATE) wait = (unsigned)(1000 - (now - g->window)) + 1;
    }
    unlock(&e->lk);
    return wait;
}
/* n bytes counted against the mod's second: the bytes used in it now */
static uint64_t rate_add(Engine *e, uint32_t mod, int dir, size_t n) {
    uint64_t used = 0;
    const uint64_t now = now_ms();
    lock(&e->lk);
    Grant *g = grant_of(e, mod);
    if (g) {
        if (now - g->window >= 1000) g->window = now, g->used[RX] = g->used[TX] = 0;
        used = g->used[dir] += n;
    }
    unlock(&e->lk);
    return used;
}

static int conn_closing(Conn *c) { return flag_get(&c->closing); }

/* Closes a connection for the engine's own reason (the link ends, the grant went, a limit) */
static void conn_stop(Conn *c, int result, const char *why) {
    if (conn_closing(c)) return;
    c->close_result = result;
    c->close_code = result == BNET_E_LIMIT ? 1009 : 1001;
    snprintf(c->close_reason, sizeof c->close_reason, "%s", why ? why : "");
    flag_set(&c->closing, 1);
}

static void send_opened(Engine *e, uint32_t conn, int result, int status, const char *url, const char *protocol,
                        const char *headers) {
    BNetWriter w = {0};
    bnet_wr32(&w, (uint32_t)result);
    bnet_wr16(&w, (uint16_t)status);
    bnet_wrcstr(&w, url && strlen(url) <= BNET_URL_MAX ? url : "");
    bnet_wrcstr(&w, protocol && strlen(protocol) <= BNET_PROTOCOLS_MAX ? protocol : "");
    bnet_wrcstr(&w, headers && strlen(headers) <= BNET_HEADERS_MAX ? headers : "");
    send_message(e->pipe, 0, BNET_M_OPENED, conn, &w);
}
static void send_data(Engine *e, uint32_t conn, int binary, const uint8_t *d, size_t n) {
    BNetWriter w = {0};
    bnet_wr8(&w, (uint8_t)!!binary);
    bnet_wrstr(&w, d, n);
    send_message(e->pipe, 0, BNET_M_DATA, conn, &w);
}
static void send_closed(Engine *e, uint32_t conn, int result, int code, const char *reason) {
    char r[BNET_REASON_MAX + 1];
    size_t k = 0;
    for (const char *s = reason ? reason : ""; *s && k < BNET_REASON_MAX; s++) {   /* (text only: CR, LF and controls out) */
        const unsigned char c = (unsigned char)*s;
        r[k++] = c < 0x20 || c == 0x7f ? ' ' : (char)c;
    }
    r[k] = 0;
    BNetWriter w = {0};
    bnet_wr32(&w, (uint32_t)result);
    bnet_wr16(&w, (uint16_t)code);
    bnet_wrcstr(&w, r);
    send_message(e->pipe, 0, BNET_M_CLOSED, conn, &w);
}

static void conn_free(Conn *c) {
    for (OutMsg *m = c->out; m;) {
        OutMsg *next = m->next;
        free(m);
        m = next;
    }
    free(c->url), free(c->method), free(c->protocols), free(c->headers), free(c->body);
    free(c);
}

/* The connection's end: CLOSED sent, the connection out of the list, its thread counted out */
static void conn_finish(Conn *c, int result, int code, const char *reason) {
    Engine *e = c->e;
    send_closed(e, c->id, result, code, reason);
    lock(&e->lk);
    for (Conn **pp = &e->conns; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    e->threads--;
    cond_wake(&e->cv);
    unlock(&e->lk);
    conn_free(c);
}

/* The next message the game queued for a WebSocket (NULL none) */
static OutMsg *conn_pop(Conn *c) {
    lock(&c->e->lk);
    OutMsg *m = c->out;
    if (m) {
        c->out = m->next;
        if (!c->out) c->out_tail = NULL;
        c->out_bytes -= m->n;
    }
    unlock(&c->e->lk);
    return m;
}

/* A URL checked against the mod's grant and the address rule: BNET_OK with the host (as getaddrinfo takes it), the port
   and the address it resolved to (text), else the result and why. The address is the one the connection uses (pinned on
   Linux) */
static int check_url(Conn *c, const char *url, char *host, size_t hcap, int *port, char *addr, size_t acap, char *why,
                     size_t wcap) {
    Engine *e = c->e;
    char origin[300];
    const char *rest;
    if (!bnet_origin_of(url, origin, sizeof origin, &rest)) return snprintf(why, wcap, "not a wss: or https: URL"), BNET_E_REFUSED;
    const char *want = c->kind == BNET_WEBSOCKET ? "wss://" : "https://";
    if (strncmp(origin, want, strlen(want)))
        return snprintf(why, wcap, "a %s goes to a %s URL", c->kind == BNET_WEBSOCKET ? "WebSocket" : "fetch", want), BNET_E_REFUSED;
    int granted = 0, lan = 0;
    lock(&e->lk);
    Grant *g = grant_of(e, c->mod);
    if (g) granted = bnet_origin_granted(url, g->any, (const char *const *)g->origins, g->n), lan = g->lan;
    unlock(&e->lk);
    if (!granted) return snprintf(why, wcap, "%s is not an origin the mod was granted", origin), BNET_E_REFUSED;
    const char *h = origin + strlen(want);
    const char *colon = h[0] == '[' ? strchr(h, ']') : h;
    colon = colon ? strchr(colon, ':') : NULL;
    *port = colon ? atoi(colon + 1) : 443;
    size_t hn = colon ? (size_t)(colon - h) : strlen(h);
    if (h[0] == '[') h++, hn -= 2;
    if (hn >= hcap) return snprintf(why, wcap, "the host is too long"), BNET_E_REFUSED;
    memcpy(host, h, hn);
    host[hn] = 0;
    char ports[8];
    snprintf(ports, sizeof ports, "%d", *port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, ports, &hints, &res) || !res) return snprintf(why, wcap, "%s could not be resolved", host), BNET_E_FAILED;
    int local = 0, first = 1;
    addr[0] = 0;
    for (struct addrinfo *a = res; a; a = a->ai_next) {
        uint8_t b[16];
        int fam = 0;
        if (a->ai_family == AF_INET) fam = 4, memcpy(b, &((struct sockaddr_in *)a->ai_addr)->sin_addr, 4);
        else if (a->ai_family == AF_INET6) fam = 6, memcpy(b, &((struct sockaddr_in6 *)a->ai_addr)->sin6_addr, 16);
        else continue;
        if (bnet_address_local(fam, b)) local = 1;
        if (first) {
            first = 0;
            inet_ntop(fam == 4 ? AF_INET : AF_INET6, b, addr, (socklen_t)acap);
        }
    }
    freeaddrinfo(res);
    if (!addr[0]) return snprintf(why, wcap, "%s has no address", host), BNET_E_FAILED;
    if (local && !lan)
        return snprintf(why, wcap, "%s is on this PC or your own network (the mod would need net.lan)", host), BNET_E_ADDRESS;
    return BNET_OK;
}

/* Response headers kept as "name: value\n" lines, names in lower case, at most BNET_HEADERS_MAX */
typedef struct {
    char buf[BNET_HEADERS_MAX + 1];
    size_t n;
    char location[BNET_URL_MAX + 1];
    char protocol[BNET_PROTOCOLS_MAX + 1];
} Heads;
static void heads_reset(Heads *h) { h->n = 0, h->buf[0] = 0, h->location[0] = 0, h->protocol[0] = 0; }
static void heads_line(Heads *h, const char *line, size_t n) {
    while (n && (line[n - 1] == '\r' || line[n - 1] == '\n')) n--;
    const char *colon = memchr(line, ':', n);
    if (!colon || colon == line) return;
    char name[128];
    size_t k = (size_t)(colon - line);
    if (k >= sizeof name) return;
    for (size_t i = 0; i < k; i++) name[i] = (char)lower_ascii((unsigned char)line[i]);
    name[k] = 0;
    const char *v = colon + 1;
    size_t vn = n - k - 1;
    while (vn && (*v == ' ' || *v == '\t')) v++, vn--;
    while (vn && (v[vn - 1] == ' ' || v[vn - 1] == '\t')) vn--;
    for (size_t i = 0; i < vn; i++)
        if ((unsigned char)v[i] < 0x20 && v[i] != '\t') return;
    if (!strcmp(name, "location") && vn <= BNET_URL_MAX) memcpy(h->location, v, vn), h->location[vn] = 0;
    if (!strcmp(name, "sec-websocket-protocol") && vn <= BNET_PROTOCOLS_MAX) memcpy(h->protocol, v, vn), h->protocol[vn] = 0;
    if (h->n + k + 2 + vn + 1 > BNET_HEADERS_MAX) return;   /* (past the limit: left out) */
    h->n += (size_t)snprintf(h->buf + h->n, sizeof h->buf - h->n, "%s: %.*s\n", name, (int)vn, v);
}

typedef struct {
    uint8_t *p;
    size_t n, cap;
    int over;
} Body;
static int body_add(Body *b, const void *d, size_t n) {
    if (n > BNET_MESSAGE_MAX - b->n) return b->over = 1, 0;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + n) cap *= 2;
        if (cap > BNET_MESSAGE_MAX) cap = BNET_MESSAGE_MAX;
        uint8_t *g = (uint8_t *)realloc(b->p, cap);
        if (!g) return 0;
        b->p = g, b->cap = cap;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
    return 1;
}

/* Waits while the mod's receive budget for this second is spent: 0 when the connection is closing meanwhile */
static int pace_rx(Conn *c) {
    for (unsigned w; (w = rate_wait(c->e, c->mod, RX));) {
        if (conn_closing(c)) return 0;
        sleep_ms(w > 50 ? 50 : w);
    }
    return !conn_closing(c);
}

/* What a redirect does to the request: 303 (and 301, 302 for anything but GET and HEAD) become a GET with no body */
static int redirect_status(int status) { return status == 301 || status == 302 || status == 303 || status == 307 || status == 308; }

/* ---- Linux: libcurl, loaded at run time ---- */

#ifndef _WIN32
typedef void CURL;
typedef int CURLcode;
typedef long long curl_off_t;
struct curl_slist {
    char *data;
    struct curl_slist *next;
};
struct curl_ws_frame {
    int age;
    int flags;
    curl_off_t offset;
    curl_off_t bytesleft;
    size_t len;
};
typedef struct {   /* (curl_version_info_data's first fields, which every age has) */
    int age;
    const char *version;
    unsigned int version_num;
    const char *host;
    int features;
    const char *ssl_version;
    long ssl_version_num;
    const char *libz_version;
    const char *const *protocols;
} CurlVersion;

/* (the numbers of /usr/include/curl/curl.h: option = its type's base + its number) */
enum {
    O_WRITEDATA = 10001, O_URL = 10002, O_PROXY = 10004, O_ERRORBUFFER = 10010, O_WRITEFUNCTION = 20011,
    O_HTTPHEADER = 10023, O_HEADERDATA = 10029, O_CUSTOMREQUEST = 10036, O_NOPROGRESS = 43, O_NOBODY = 44,
    O_FOLLOWLOCATION = 52, O_XFERINFODATA = 10057, O_HEADERFUNCTION = 20079, O_HTTPGET = 80, O_NOSIGNAL = 99,
    O_POSTFIELDSIZE_LARGE = 30120, O_CONNECT_ONLY = 141, O_TIMEOUT_MS = 155, O_CONNECTTIMEOUT_MS = 156,
    O_COPYPOSTFIELDS = 10165, O_RESOLVE = 10203, O_XFERINFOFUNCTION = 20219, O_PROTOCOLS_STR = 10318,
    O_REDIR_PROTOCOLS_STR = 10319,
};
enum { I_EFFECTIVE_URL = 0x100001, I_RESPONSE_CODE = 0x200002, I_ACTIVESOCKET = 0x500000 + 44 };
enum { E_OK = 0, E_WRITE_ERROR = 23, E_TIMEDOUT = 28, E_ABORTED = 42, E_AGAIN = 81 };
enum { WS_TEXT = 1, WS_BINARY = 2, WS_CONT = 4, WS_CLOSE = 8, WS_PING = 16 };
#define CURL_GLOBAL_ALL 3L

static struct {
    CURLcode (*global_init)(long);
    CURL *(*easy_init)(void);
    CURLcode (*easy_setopt)(CURL *, int, ...);
    CURLcode (*easy_perform)(CURL *);
    CURLcode (*easy_getinfo)(CURL *, int, ...);
    void (*easy_cleanup)(CURL *);
    const char *(*easy_strerror)(CURLcode);
    struct curl_slist *(*slist_append)(struct curl_slist *, const char *);
    void (*slist_free_all)(struct curl_slist *);
    CurlVersion *(*version_info)(int);
    CURLcode (*ws_recv)(CURL *, void *, size_t, size_t *, const struct curl_ws_frame **);
    CURLcode (*ws_send)(CURL *, const void *, size_t, size_t *, curl_off_t, unsigned int);
} C;

static int engine_init(void) {
    static pthread_mutex_t once = PTHREAD_MUTEX_INITIALIZER;
    static int done, ok;
    pthread_mutex_lock(&once);
    if (!done) {
        done = 1;
        void *lib = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
        if (!lib) lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW | RTLD_LOCAL);
#define SYM(field, name) (*(void **)&C.field = dlsym(lib, name)) != NULL
        ok = lib && SYM(global_init, "curl_global_init") && SYM(easy_init, "curl_easy_init") &&
             SYM(easy_setopt, "curl_easy_setopt") && SYM(easy_perform, "curl_easy_perform") &&
             SYM(easy_getinfo, "curl_easy_getinfo") && SYM(easy_cleanup, "curl_easy_cleanup") &&
             SYM(easy_strerror, "curl_easy_strerror") && SYM(slist_append, "curl_slist_append") &&
             SYM(slist_free_all, "curl_slist_free_all") && SYM(version_info, "curl_version_info") &&
             SYM(ws_recv, "curl_ws_recv") && SYM(ws_send, "curl_ws_send");
#undef SYM
        if (ok) {   /* (WebSockets over TLS, and HTTPS, among what this libcurl speaks) */
            const CurlVersion *v = C.version_info(0);
            int wss = 0, https = 0;
            for (const char *const *p = v ? v->protocols : NULL; p && *p; p++) wss |= !strcmp(*p, "wss"), https |= !strcmp(*p, "https");
            ok = wss && https && C.global_init(CURL_GLOBAL_ALL) == E_OK;
        }
    }
    pthread_mutex_unlock(&once);
    return ok;
}

/* The options every connection has: no proxy (it would resolve the host itself, past the address rule), the address
   pinned, no signals, the one protocol */
static void curl_common(CURL *h, const char *url, const char *host, int port, const char *addr, struct curl_slist **resolve,
                        const char *protocol, char *err) {
    C.easy_setopt(h, O_URL, url);
    C.easy_setopt(h, O_PROXY, "");
    C.easy_setopt(h, O_NOSIGNAL, 1L);
    C.easy_setopt(h, O_FOLLOWLOCATION, 0L);
    C.easy_setopt(h, O_PROTOCOLS_STR, protocol);
    C.easy_setopt(h, O_REDIR_PROTOCOLS_STR, protocol);
    C.easy_setopt(h, O_ERRORBUFFER, err);
    unsigned char probe[16];
    if (inet_pton(AF_INET, host, probe) != 1 && inet_pton(AF_INET6, host, probe) != 1) {
        char entry[400];
        snprintf(entry, sizeof entry, strchr(addr, ':') ? "%s:%d:[%s]" : "%s:%d:%s", host, port, addr);
        *resolve = C.slist_append(NULL, entry);
        C.easy_setopt(h, O_RESOLVE, *resolve);
    }
}

typedef struct {
    Conn *c;
    Heads h;
    Body b;
} Xfer;

static size_t on_header(char *buf, size_t size, size_t n, void *ud) {
    Xfer *x = (Xfer *)ud;
    const size_t len = size * n;
    if (len >= 5 && !memcmp(buf, "HTTP/", 5)) heads_reset(&x->h);   /* (each response's own: 100 Continue, then the answer) */
    else heads_line(&x->h, buf, len);
    return len;
}
static size_t on_body(char *buf, size_t size, size_t n, void *ud) {
    Xfer *x = (Xfer *)ud;
    const size_t len = size * n;
    if (!pace_rx(x->c)) return 0;
    rate_add(x->c->e, x->c->mod, RX, len);
    return body_add(&x->b, buf, len) ? len : 0;
}
static int on_progress(void *ud, curl_off_t a, curl_off_t b, curl_off_t c2, curl_off_t d) {
    (void)a, (void)b, (void)c2, (void)d;
    return conn_closing((Conn *)ud);
}

static void fetch_main(void *arg) {
    Conn *c = (Conn *)arg;
    Engine *e = c->e;
    char url[BNET_URL_MAX + 1], why[300] = "", err[256] = "", host[260], addr[64];
    snprintf(url, sizeof url, "%s", c->url);
    char method[BNET_METHOD_MAX + 1];
    snprintf(method, sizeof method, "%s", c->method && *c->method ? c->method : "GET");
    int send_body = c->body_len > 0, result = BNET_OK, status = 0, port = 443;
    const uint64_t deadline = now_ms() + (c->timeout_ms ? c->timeout_ms : 30000);
    Xfer *x = (Xfer *)calloc(1, sizeof *x);
    if (!x) {
        send_opened(e, c->id, BNET_E_FAILED, 0, url, NULL, NULL);
        conn_finish(c, BNET_E_FAILED, 0, "out of memory");
        return;
    }
    x->c = c;
    struct curl_slist *headers = NULL;
    for (const char *line = c->headers ? c->headers : ""; *line;) {
        const size_t n = strcspn(line, "\n");
        if (n) {
            char *one = dupn(line, n);
            if (one) headers = C.slist_append(headers, one);
            free(one);
        }
        line += n + (line[n] == '\n');
    }
    for (int hop = 0;; hop++) {
        result = check_url(c, url, host, sizeof host, &port, addr, sizeof addr, why, sizeof why);
        if (result != BNET_OK) {
            if (hop && result == BNET_E_REFUSED) result = BNET_E_REDIRECT;
            break;
        }
        const uint64_t now = now_ms();
        if (now >= deadline) {
            result = BNET_E_TIMEOUT, snprintf(why, sizeof why, "it took longer than its timeout");
            break;
        }
        CURL *h = C.easy_init();
        if (!h) {
            result = BNET_E_FAILED, snprintf(why, sizeof why, "out of memory");
            break;
        }
        struct curl_slist *resolve = NULL;
        err[0] = 0;
        heads_reset(&x->h);
        x->b.n = 0, x->b.over = 0;
        curl_common(h, url, host, port, addr, &resolve, "https", err);
        C.easy_setopt(h, O_TIMEOUT_MS, (long)(deadline - now));
        C.easy_setopt(h, O_HEADERFUNCTION, on_header);
        C.easy_setopt(h, O_HEADERDATA, x);
        C.easy_setopt(h, O_WRITEFUNCTION, on_body);
        C.easy_setopt(h, O_WRITEDATA, x);
        C.easy_setopt(h, O_NOPROGRESS, 0L);
        C.easy_setopt(h, O_XFERINFOFUNCTION, on_progress);
        C.easy_setopt(h, O_XFERINFODATA, c);
        if (headers) C.easy_setopt(h, O_HTTPHEADER, headers);
        if (!strcmp(method, "HEAD")) C.easy_setopt(h, O_NOBODY, 1L);
        else if (!strcmp(method, "GET")) C.easy_setopt(h, O_HTTPGET, 1L);
        else C.easy_setopt(h, O_CUSTOMREQUEST, method);
        if (send_body) {
            C.easy_setopt(h, O_POSTFIELDSIZE_LARGE, (curl_off_t)c->body_len);
            C.easy_setopt(h, O_COPYPOSTFIELDS, (const char *)c->body);
        }
        const CURLcode rc = C.easy_perform(h);
        long code = 0;
        C.easy_getinfo(h, I_RESPONSE_CODE, &code);
        status = (int)code;
        C.easy_cleanup(h);
        C.slist_free_all(resolve);
        if (rc != E_OK) {
            if (conn_closing(c)) result = c->close_result ? c->close_result : BNET_E_FAILED, snprintf(why, sizeof why, "closed");
            else if (x->b.over) result = BNET_E_LIMIT, snprintf(why, sizeof why, "the body is larger than %u bytes", BNET_MESSAGE_MAX);
            else if (rc == E_TIMEDOUT) result = BNET_E_TIMEOUT, snprintf(why, sizeof why, "it took longer than its timeout");
            else result = BNET_E_FAILED, snprintf(why, sizeof why, "%s", err[0] ? err : C.easy_strerror(rc));
            break;
        }
        if (!redirect_status(status) || !x->h.location[0]) break;
        if (hop + 1 > BNET_REDIRECTS) {
            result = BNET_E_REDIRECT, snprintf(why, sizeof why, "more than %d redirects", BNET_REDIRECTS);
            break;
        }
        char next[BNET_URL_MAX + 1];
        if (!bnet_url_join(url, x->h.location, next, sizeof next)) {
            result = BNET_E_REDIRECT, snprintf(why, sizeof why, "a redirect to a URL too long");
            break;
        }
        snprintf(url, sizeof url, "%s", next);
        if (status == 303 || ((status == 301 || status == 302) && strcmp(method, "HEAD"))) snprintf(method, sizeof method, "GET"), send_body = 0;
    }
    C.slist_free_all(headers);
    send_opened(e, c->id, result, result == BNET_OK ? status : 0, url, NULL, result == BNET_OK ? x->h.buf : NULL);
    if (result == BNET_OK) send_data(e, c->id, 1, x->b.p, x->b.n);
    free(x->b.p);
    free(x);
    conn_finish(c, result, 0, why);
}

/* A whole WebSocket message sent: 1, 0 failed. (On CURLE_AGAIN the same arguments are given again, as libcurl asks) */
static int ws_send_all(CURL *h, int sock, const uint8_t *d, size_t n, unsigned flags, Conn *c) {
    size_t at = 0;
    const uint64_t give_up = now_ms() + 30000;
    do {
        size_t sent = 0;
        const CURLcode rc = C.ws_send(h, d + at, n - at, &sent, 0, flags);
        if (rc == E_AGAIN) {
            if (now_ms() > give_up || (c && conn_closing(c) && !(flags & WS_CLOSE))) return 0;
            struct pollfd pf = {sock, POLLOUT, 0};
            poll(&pf, 1, 50);
            continue;
        }
        if (rc != E_OK) return 0;
        at += sent;
    } while (at < n);
    return 1;
}

static void ws_main(void *arg) {
    Conn *c = (Conn *)arg;
    Engine *e = c->e;
    char why[300] = "", err[256] = "", host[260], addr[64];
    int port = 443, result, code = 1006;
    result = check_url(c, c->url, host, sizeof host, &port, addr, sizeof addr, why, sizeof why);
    if (result != BNET_OK) {
        send_opened(e, c->id, result, 0, c->url, NULL, NULL);
        conn_finish(c, result, 0, why);
        return;
    }
    CURL *h = C.easy_init();
    Xfer *x = (Xfer *)calloc(1, sizeof *x);
    uint8_t *buf = (uint8_t *)malloc(WS_BUF);
    if (!h || !x || !buf) {
        if (h) C.easy_cleanup(h);
        free(x), free(buf);
        send_opened(e, c->id, BNET_E_FAILED, 0, c->url, NULL, NULL);
        conn_finish(c, BNET_E_FAILED, 0, "out of memory");
        return;
    }
    x->c = c;
    struct curl_slist *resolve = NULL, *headers = NULL;
    curl_common(h, c->url, host, port, addr, &resolve, "wss", err);
    const long timeout = (long)(c->timeout_ms ? c->timeout_ms : 30000);
    C.easy_setopt(h, O_CONNECT_ONLY, 2L);
    C.easy_setopt(h, O_CONNECTTIMEOUT_MS, timeout);
    C.easy_setopt(h, O_TIMEOUT_MS, timeout);   /* (the handshake: CONNECT_ONLY's transfer ends with it) */
    C.easy_setopt(h, O_HEADERFUNCTION, on_header);
    C.easy_setopt(h, O_HEADERDATA, x);
    if (c->protocols && *c->protocols) {
        char line[BNET_PROTOCOLS_MAX + 40];
        snprintf(line, sizeof line, "Sec-WebSocket-Protocol: %s", c->protocols);
        headers = C.slist_append(NULL, line);
        C.easy_setopt(h, O_HTTPHEADER, headers);
    }
    const CURLcode rc = C.easy_perform(h);
    long status = 0, sockl = -1;
    C.easy_getinfo(h, I_RESPONSE_CODE, &status);
    if (rc != E_OK) {
        result = rc == E_TIMEDOUT ? BNET_E_TIMEOUT : BNET_E_FAILED;
        snprintf(why, sizeof why, "%s", err[0] ? err : C.easy_strerror(rc));
        send_opened(e, c->id, result, 0, c->url, NULL, NULL);
        goto done;
    }
    {
        /* (CURLINFO_ACTIVESOCKET gives a curl_socket_t: an int here) */
        int s = -1;
        C.easy_getinfo(h, I_ACTIVESOCKET, &s);
        sockl = s;
    }
    send_opened(e, c->id, BNET_OK, (int)status, c->url, x->h.protocol, NULL);
    Body msg = {0};
    int msg_binary = 0, in_msg = 0, close_sent = 0;
    uint8_t close_payload[125];
    size_t close_len = 0;
    uint64_t close_by = 0;
    result = BNET_E_FAILED, code = 1006, snprintf(why, sizeof why, "the connection was lost");
    for (;;) {
        if (conn_closing(c) && !close_sent) {
            uint8_t p[2 + BNET_CLOSE_REASON_MAX];
            const size_t rn = strlen(c->close_reason);
            p[0] = (uint8_t)(c->close_code >> 8), p[1] = (uint8_t)c->close_code;
            memcpy(p + 2, c->close_reason, rn);
            ws_send_all(h, (int)sockl, p, 2 + rn, WS_CLOSE, NULL);
            close_sent = 1, close_by = now_ms() + CLOSE_WAIT_MS;
        }
        if (close_sent && now_ms() > close_by) {   /* (no answer to our close in time: it is closed anyway) */
            result = c->close_result ? c->close_result : BNET_OK, code = c->close_code;
            snprintf(why, sizeof why, "%s", c->close_result ? c->close_reason : "");
            break;
        }
        for (OutMsg *m; !close_sent && (m = conn_pop(c));) {
            const int ok = ws_send_all(h, (int)sockl, m->d, m->n, m->binary ? WS_BINARY : WS_TEXT, c);
            free(m);
            if (!ok && !conn_closing(c)) {
                snprintf(why, sizeof why, "a message could not be sent");
                goto lost;
            }
        }
        const unsigned w = rate_wait(e, c->mod, RX);
        if (w && !close_sent) {
            sleep_ms(w > 20 ? 20 : w);
            continue;
        }
        struct pollfd pf = {(int)sockl, POLLIN, 0};
        poll(&pf, 1, 20);
        for (;;) {
            size_t got = 0;
            const struct curl_ws_frame *meta = NULL;
            const CURLcode r = C.ws_recv(h, buf, WS_BUF, &got, &meta);
            if (r == E_AGAIN) break;
            if (r != E_OK || !meta) goto lost;
            if (meta->flags & WS_CLOSE) {
                if (close_len + got <= sizeof close_payload) memcpy(close_payload + close_len, buf, got), close_len += got;
                if (meta->bytesleft) continue;
                code = close_len >= 2 ? close_payload[0] << 8 | close_payload[1] : 1005;
                snprintf(why, sizeof why, "%.*s", close_len > 2 ? (int)(close_len - 2) : 0, (const char *)close_payload + 2);
                if (!close_sent) ws_send_all(h, (int)sockl, close_payload, close_len >= 2 ? 2 : 0, WS_CLOSE, NULL);
                result = BNET_OK;
                if (close_sent && c->close_result) result = c->close_result, snprintf(why, sizeof why, "%s", c->close_reason);
                goto out;
            }
            if (!(meta->flags & (WS_TEXT | WS_BINARY | WS_CONT))) continue;   /* (a ping or a pong: libcurl answers pings) */
            if (!in_msg) in_msg = 1, msg_binary = (meta->flags & WS_BINARY) != 0, msg.n = 0, msg.over = 0;
            rate_add(e, c->mod, RX, got);
            if (!body_add(&msg, buf, got)) {
                conn_stop(c, BNET_E_LIMIT, msg.over ? "a message larger than the limit" : "out of memory");
                break;
            }
            if (meta->bytesleft || (meta->flags & WS_CONT)) continue;
            in_msg = 0;
            if (!msg_binary && !bnet_utf8_ok(msg.p, msg.n)) {
                conn_stop(c, BNET_E_FAILED, "a text message that is not UTF-8");
                c->close_code = 1007;
                break;
            }
            send_data(e, c->id, msg_binary, msg.p, msg.n);
            if (rate_wait(e, c->mod, RX)) break;
        }
    }
    goto out;
lost:
    result = conn_closing(c) && c->close_result ? c->close_result : BNET_E_FAILED, code = 1006;
out:
    free(msg.p);
done:
    C.slist_free_all(headers);
    C.slist_free_all(resolve);
    C.easy_cleanup(h);
    free(buf), free(x);
    conn_finish(c, result, code, why);
}
#endif   /* !_WIN32 */

/* ---- Windows: WinHTTP ---- */

#ifdef _WIN32
#ifndef WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET
#define WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET 114
#endif
enum { WSB_BINARY_MESSAGE = 0, WSB_BINARY_FRAGMENT = 1, WSB_UTF8_MESSAGE = 2, WSB_UTF8_FRAGMENT = 3, WSB_CLOSE = 4 };

/* (looked up, not linked: the game still starts where WinHTTP has no WebSockets) */
static struct {
    HINTERNET (WINAPI *complete_upgrade)(HINTERNET, DWORD_PTR);
    DWORD (WINAPI *send)(HINTERNET, int, PVOID, DWORD);
    DWORD (WINAPI *receive)(HINTERNET, PVOID, DWORD, DWORD *, int *);
    DWORD (WINAPI *shutdown)(HINTERNET, USHORT, PVOID, DWORD);
    DWORD (WINAPI *query_close)(HINTERNET, USHORT *, PVOID, DWORD, DWORD *);
} W;

static int engine_init(void) {
    static SRWLOCK once = SRWLOCK_INIT;
    static int done, ok;
    AcquireSRWLockExclusive(&once);
    if (!done) {
        done = 1;
        HMODULE m = GetModuleHandleW(L"winhttp.dll");
        if (!m) m = LoadLibraryExW(L"winhttp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
#define SYM(field, name) (*(FARPROC *)&W.field = GetProcAddress(m, name)) != NULL
        ok = m && SYM(complete_upgrade, "WinHttpWebSocketCompleteUpgrade") && SYM(send, "WinHttpWebSocketSend") &&
             SYM(receive, "WinHttpWebSocketReceive") && SYM(shutdown, "WinHttpWebSocketShutdown") &&
             SYM(query_close, "WinHttpWebSocketQueryCloseStatus");
#undef SYM
        WSADATA wsa;
        ok = ok && WSAStartup(MAKEWORD(2, 2), &wsa) == 0;   /* (getaddrinfo, for the address rule) */
    }
    ReleaseSRWLockExclusive(&once);
    return ok;
}

static wchar_t *wide(const char *s, size_t n) {
    const int k = n ? MultiByteToWideChar(CP_UTF8, 0, s, (int)n, NULL, 0) : 0;
    wchar_t *w = (wchar_t *)malloc(sizeof *w * (size_t)(k + 1));
    if (!w) return NULL;
    if (k) MultiByteToWideChar(CP_UTF8, 0, s, (int)n, w, k);
    w[k] = 0;
    return w;
}
static char *narrow(const wchar_t *w) {
    const int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = k > 0 ? (char *)malloc((size_t)k) : NULL;
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, k, NULL, NULL);
    return s;
}

/* The request's path and query of a URL (no fragment), "/" when it has none */
static wchar_t *path_of(const char *url) {
    const char *rest = "";
    char origin[300];
    if (!bnet_origin_of(url, origin, sizeof origin, &rest)) return NULL;
    const size_t n = strcspn(rest, "#");
    if (!n || rest[0] != '/') {
        char *p = (char *)malloc(n + 2);
        if (!p) return NULL;
        p[0] = '/';
        memcpy(p + 1, rest, n);
        p[n + 1] = 0;
        wchar_t *w = wide(p, n + 1);
        free(p);
        return w;
    }
    return wide(rest, n);
}

/* The headers of the response, as Heads keeps them */
static void win_heads(HINTERNET req, Heads *h) {
    heads_reset(h);
    DWORD size = 0;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &size, WINHTTP_NO_HEADER_INDEX);
    if (!size || size > 256u << 10) return;
    wchar_t *w = (wchar_t *)malloc(size + sizeof(wchar_t));
    if (!w) return;
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, w, &size, WINHTTP_NO_HEADER_INDEX)) {
        w[size / sizeof(wchar_t)] = 0;
        char *s = narrow(w);
        int first = 1;
        for (char *line = s; line && *line;) {
            const size_t n = strcspn(line, "\n");
            if (!first) heads_line(h, line, n);
            first = 0;
            line += n + (line[n] == '\n');
        }
        free(s);
    }
    free(w);
}

/* A request made and its response's head read: the request handle (status in *status), or NULL with result and why */
static HINTERNET win_request(HINTERNET session, const char *url, const char *host, int port, const char *method,
                             const char *headers, const uint8_t *body, size_t body_len, int websocket, int *status,
                             HINTERNET *connect_out, int *result, char *why, size_t wcap) {
    *connect_out = NULL;
    wchar_t *whost = wide(host, strlen(host)), *wpath = path_of(url), *wmethod = wide(method, strlen(method));
    wchar_t *wheaders = NULL;
    if (headers && *headers) {   /* ("\n" lines to "\r\n") */
        size_t n = strlen(headers), k = 0;
        char *crlf = (char *)malloc(2 * n + 1);
        if (crlf) {
            for (size_t i = 0; i < n; i++) {
                if (headers[i] == '\n') crlf[k++] = '\r';
                crlf[k++] = headers[i];
            }
            wheaders = wide(crlf, k);
            free(crlf);
        }
    }
    HINTERNET conn = whost ? WinHttpConnect(session, whost, (INTERNET_PORT)port, 0) : NULL;
    HINTERNET req = conn && wpath && wmethod ? WinHttpOpenRequest(conn, wmethod, wpath, NULL, WINHTTP_NO_REFERER,
                                                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : NULL;
    int ok = req != NULL;
    if (ok) {
        DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
        if (websocket) ok = WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0);
    }
    ok = ok && WinHttpSendRequest(req, wheaders ? wheaders : WINHTTP_NO_ADDITIONAL_HEADERS, wheaders ? (DWORD)-1L : 0,
                                  (LPVOID)body, (DWORD)body_len, (DWORD)body_len, 0) &&
         WinHttpReceiveResponse(req, NULL);
    if (ok) {
        DWORD st = 0, sz = sizeof st;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &st,
                            &sz, WINHTTP_NO_HEADER_INDEX);
        *status = (int)st;
    } else {
        const DWORD err = GetLastError();
        *result = err == ERROR_WINHTTP_TIMEOUT ? BNET_E_TIMEOUT : BNET_E_FAILED;
        snprintf(why, wcap, "WinHTTP error %lu", (unsigned long)err);
        if (req) WinHttpCloseHandle(req);
        req = NULL;
    }
    free(whost), free(wpath), free(wmethod), free(wheaders);
    if (!req && conn) WinHttpCloseHandle(conn), conn = NULL;
    *connect_out = conn;
    return req;
}

static HINTERNET win_session(uint32_t timeout_ms) {
    HINTERNET s = WinHttpOpen(L"Longshot", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (s) {
        const int t = (int)(timeout_ms ? timeout_ms : 30000);
        WinHttpSetTimeouts(s, t, t, t, t);
    }
    return s;
}

static void fetch_main(void *arg) {
    Conn *c = (Conn *)arg;
    Engine *e = c->e;
    char url[BNET_URL_MAX + 1], why[300] = "", host[260], addr[64];
    snprintf(url, sizeof url, "%s", c->url);
    char method[BNET_METHOD_MAX + 1];
    snprintf(method, sizeof method, "%s", c->method && *c->method ? c->method : "GET");
    int send_body = c->body_len > 0, result = BNET_OK, status = 0, port = 443;
    Heads *h = (Heads *)calloc(1, sizeof *h);
    Body b = {0};
    HINTERNET session = h ? win_session(c->timeout_ms) : NULL;
    if (!session) {
        free(h);
        send_opened(e, c->id, BNET_E_FAILED, 0, url, NULL, NULL);
        conn_finish(c, BNET_E_FAILED, 0, "WinHTTP could not start");
        return;
    }
    const uint64_t deadline = now_ms() + (c->timeout_ms ? c->timeout_ms : 30000);
    for (int hop = 0;; hop++) {
        result = check_url(c, url, host, sizeof host, &port, addr, sizeof addr, why, sizeof why);
        if (result != BNET_OK) {
            if (hop && result == BNET_E_REFUSED) result = BNET_E_REDIRECT;
            break;
        }
        HINTERNET conn = NULL;
        HINTERNET req = win_request(session, url, host, port, method, c->headers, send_body ? c->body : NULL,
                                    send_body ? c->body_len : 0, 0, &status, &conn, &result, why, sizeof why);
        if (!req) break;
        win_heads(req, h);
        if (redirect_status(status) && h->location[0]) {
            WinHttpCloseHandle(req), WinHttpCloseHandle(conn);
            if (hop + 1 > BNET_REDIRECTS) {
                result = BNET_E_REDIRECT, snprintf(why, sizeof why, "more than %d redirects", BNET_REDIRECTS);
                break;
            }
            char next[BNET_URL_MAX + 1];
            if (!bnet_url_join(url, h->location, next, sizeof next)) {
                result = BNET_E_REDIRECT, snprintf(why, sizeof why, "a redirect to a URL too long");
                break;
            }
            snprintf(url, sizeof url, "%s", next);
            if (status == 303 || ((status == 301 || status == 302) && strcmp(method, "HEAD"))) snprintf(method, sizeof method, "GET"), send_body = 0;
            continue;
        }
        uint8_t chunk[16384];
        for (;;) {
            if (conn_closing(c)) {
                result = c->close_result ? c->close_result : BNET_E_FAILED, snprintf(why, sizeof why, "closed");
                break;
            }
            if (now_ms() > deadline) {
                result = BNET_E_TIMEOUT, snprintf(why, sizeof why, "it took longer than its timeout");
                break;
            }
            if (!pace_rx(c)) continue;
            DWORD got = 0;
            if (!WinHttpReadData(req, chunk, sizeof chunk, &got)) {
                result = GetLastError() == ERROR_WINHTTP_TIMEOUT ? BNET_E_TIMEOUT : BNET_E_FAILED;
                snprintf(why, sizeof why, "the body could not be read");
                break;
            }
            if (!got) break;
            rate_add(e, c->mod, RX, got);
            if (!body_add(&b, chunk, got)) {
                result = BNET_E_LIMIT, snprintf(why, sizeof why, "the body is larger than %u bytes", BNET_MESSAGE_MAX);
                break;
            }
        }
        WinHttpCloseHandle(req), WinHttpCloseHandle(conn);
        break;
    }
    WinHttpCloseHandle(session);
    send_opened(e, c->id, result, result == BNET_OK ? status : 0, url, NULL, result == BNET_OK ? h->buf : NULL);
    if (result == BNET_OK) send_data(e, c->id, 1, b.p, b.n);
    free(b.p), free(h);
    conn_finish(c, result, 0, why);
}

/* The receiving half of a WebSocket, on a thread of its own (WinHTTP's receive blocks) */
typedef struct {
    Conn *c;
    HINTERNET ws;
    int done;          /* (atomic) the thread has finished */
    int result, code;
    char why[BNET_REASON_MAX + 1];
} WsRx;

static void ws_rx_main(void *arg) {
    WsRx *x = (WsRx *)arg;
    Conn *c = x->c;
    Engine *e = c->e;
    uint8_t *buf = (uint8_t *)malloc(WS_BUF);
    Body msg = {0};
    x->result = BNET_E_FAILED, x->code = 1006, snprintf(x->why, sizeof x->why, "the connection was lost");
    while (buf) {
        if (!pace_rx(c) && !conn_closing(c)) continue;
        DWORD got = 0;
        int type = 0;
        const DWORD r = W.receive(x->ws, buf, WS_BUF, &got, &type);
        if (r != NO_ERROR) break;
        if (type == WSB_CLOSE) {
            USHORT code = 1005;
            char reason[BNET_CLOSE_REASON_MAX + 1] = "";
            DWORD rn = 0;
            W.query_close(x->ws, &code, reason, BNET_CLOSE_REASON_MAX, &rn);
            reason[rn < BNET_CLOSE_REASON_MAX ? rn : BNET_CLOSE_REASON_MAX] = 0;
            x->result = BNET_OK, x->code = code;
            snprintf(x->why, sizeof x->why, "%s", reason);
            break;
        }
        rate_add(e, c->mod, RX, got);
        if (!body_add(&msg, buf, got)) {
            conn_stop(c, BNET_E_LIMIT, "a message larger than the limit");
            break;
        }
        if (type == WSB_BINARY_FRAGMENT || type == WSB_UTF8_FRAGMENT) continue;
        const int binary = type == WSB_BINARY_MESSAGE;
        if (!binary && !bnet_utf8_ok(msg.p, msg.n)) {
            conn_stop(c, BNET_E_FAILED, "a text message that is not UTF-8");
            c->close_code = 1007;
            break;
        }
        send_data(e, c->id, binary, msg.p, msg.n);
        msg.n = 0;
    }
    free(msg.p), free(buf);
    lock(&e->lk);
    x->done = 1;
    cond_wake(&e->cv);
    unlock(&e->lk);
}

static void ws_main(void *arg) {
    Conn *c = (Conn *)arg;
    Engine *e = c->e;
    char why[300] = "", host[260], addr[64];
    int port = 443, status = 0, result;
    result = check_url(c, c->url, host, sizeof host, &port, addr, sizeof addr, why, sizeof why);
    HINTERNET session = result == BNET_OK ? win_session(c->timeout_ms) : NULL, conn = NULL, req = NULL, ws = NULL;
    if (result == BNET_OK && !session) result = BNET_E_FAILED, snprintf(why, sizeof why, "WinHTTP could not start");
    char *headers = NULL;
    if (result == BNET_OK && c->protocols && *c->protocols) {
        headers = (char *)malloc(strlen(c->protocols) + 40);
        if (headers) sprintf(headers, "Sec-WebSocket-Protocol: %s\n", c->protocols);
    }
    Heads *h = (Heads *)calloc(1, sizeof *h);
    if (result == BNET_OK && h) {
        req = win_request(session, c->url, host, port, "GET", headers, NULL, 0, 1, &status, &conn, &result, why, sizeof why);
        if (req && status != 101) result = BNET_E_FAILED, snprintf(why, sizeof why, "the server answered %d, not 101", status);
        if (req && result == BNET_OK) {
            win_heads(req, h);
            ws = W.complete_upgrade(req, 0);
            if (!ws) result = BNET_E_FAILED, snprintf(why, sizeof why, "the WebSocket upgrade failed");
        }
        if (req) WinHttpCloseHandle(req);
    }
    free(headers);
    if (result != BNET_OK || !h) {
        send_opened(e, c->id, h ? result : BNET_E_FAILED, 0, c->url, NULL, NULL);
        if (conn) WinHttpCloseHandle(conn);
        if (session) WinHttpCloseHandle(session);
        free(h);
        conn_finish(c, h ? result : BNET_E_FAILED, 0, h ? why : "out of memory");
        return;
    }
    send_opened(e, c->id, BNET_OK, status, c->url, h->protocol, NULL);
    free(h);
    WsRx *x = (WsRx *)calloc(1, sizeof *x);
    if (x) x->c = c, x->ws = ws;
    if (!x || !thread_start(ws_rx_main, x)) {
        free(x);
        WinHttpCloseHandle(ws), WinHttpCloseHandle(conn), WinHttpCloseHandle(session);
        conn_finish(c, BNET_E_FAILED, 1006, "out of threads");
        return;
    }
    int close_sent = 0, code = 1006;
    uint64_t close_by = 0;
    result = BNET_E_FAILED;
    snprintf(why, sizeof why, "the connection was lost");
    for (;;) {
        lock(&e->lk);
        const int rx_done = x->done;
        if (!rx_done && !c->out && !(conn_closing(c) && !close_sent)) cond_wait(&e->cv, &e->lk, 50);
        unlock(&e->lk);
        if (rx_done) {
            result = x->result, code = x->code;
            snprintf(why, sizeof why, "%s", x->why);
            if (close_sent && c->close_result) result = c->close_result, snprintf(why, sizeof why, "%s", c->close_reason);
            break;
        }
        if (conn_closing(c) && !close_sent) {
            W.shutdown(ws, (USHORT)c->close_code, c->close_reason, (DWORD)strlen(c->close_reason));
            close_sent = 1, close_by = now_ms() + CLOSE_WAIT_MS;
        }
        if (close_sent && now_ms() > close_by) {
            result = c->close_result ? c->close_result : BNET_OK, code = c->close_code;
            snprintf(why, sizeof why, "%s", c->close_result ? c->close_reason : "");
            break;
        }
        for (OutMsg *m; !close_sent && (m = conn_pop(c));) {
            const DWORD r = W.send(ws, m->binary ? WSB_BINARY_MESSAGE : WSB_UTF8_MESSAGE, m->d, (DWORD)m->n);
            free(m);
            if (r != NO_ERROR) conn_stop(c, BNET_E_FAILED, "a message could not be sent");
        }
    }
    WinHttpCloseHandle(ws);   /* (ends a receive still waiting) */
    lock(&e->lk);
    while (!x->done) cond_wait(&e->cv, &e->lk, 50);
    unlock(&e->lk);
    free(x);
    WinHttpCloseHandle(conn), WinHttpCloseHandle(session);
    conn_finish(c, result, code, why);
}
#endif   /* _WIN32 */

int bnet_available(void) { return engine_init(); }

/* ---- the engine's messages ---- */

static void refuse_open(Engine *e, uint32_t conn, const char *url, int result, const char *why) {
    send_opened(e, conn, result, 0, url, NULL, NULL);
    send_closed(e, conn, result, 0, why);
}

/* One whole message from the game: 0 when it breaks the rules (the link ends) */
static int handle(Engine *e, uint32_t conn, const BNetMsg *m) {
    switch (m->type) {
    case BNET_M_HELLO: {
        BNetWriter w = {0};
        bnet_wr32(&w, BNET_VERSION);
        bnet_wr8(&w, (uint8_t)engine_init());
        return send_message(e->pipe, 0, BNET_M_HELLO_R, 0, &w) || 1;
    }
    case BNET_M_GRANT: {
        Grant *g = (Grant *)calloc(1, sizeof *g);
        if (!g || !(g->origins = (char **)calloc((size_t)m->norigins + 1, sizeof *g->origins))) {
            free(g);
            return 0;
        }
        g->mod = m->mod, g->any = m->any, g->lan = m->lan;
        for (int i = 0; i < m->norigins; i++) {   /* (an origin that is not one is left out: it grants nothing) */
            char *o = dupn(m->origins[i].p, m->origins[i].n);
            const char *rest;
            char norm[300];
            if (o && bnet_origin_of(o, norm, sizeof norm, &rest) && !*rest) g->origins[g->n++] = o;
            else free(o);
        }
        lock(&e->lk);
        for (Grant **pp = &e->grants; *pp; pp = &(*pp)->next)
            if ((*pp)->mod == m->mod) {
                Grant *old = *pp;
                *pp = old->next;
                g->window = old->window, g->used[RX] = old->used[RX], g->used[TX] = old->used[TX];
                grant_free(old);
                break;
            }
        if (g->any || g->n) g->next = e->grants, e->grants = g;
        for (Conn *c = e->conns; c; c = c->next)   /* (what it may no longer reach is closed) */
            if (c->mod == m->mod && (!(g->any || g->n) || !bnet_origin_granted(c->url, g->any, (const char *const *)g->origins, g->n)))
                conn_stop(c, BNET_E_REFUSED, "the mod's grant was taken back");
        cond_wake(&e->cv);
        unlock(&e->lk);
        if (!(g->any || g->n)) grant_free(g);
        return 1;
    }
    case BNET_M_OPEN: {
        char why[256] = "";
        char *url = dupn(m->url.p, m->url.n);
        if (!url) return 0;
        lock(&e->lk);
        int exists = 0, count = 0;
        for (Conn *c = e->conns; c; c = c->next) {
            exists |= c->id == conn;
            count += c->mod == m->mod;
        }
        const int granted = grant_of(e, m->mod) != NULL;
        unlock(&e->lk);
        if (exists) {   /* (a number still in use: the game's bookkeeping is broken) */
            free(url);
            return 0;
        }
        int result = BNET_OK;
        char *headers = dupn(m->headers.p, m->headers.n);
        if (!engine_init()) result = BNET_E_UNAVAILABLE, snprintf(why, sizeof why, "no network engine on this system");
        else if (!granted) result = BNET_E_REFUSED, snprintf(why, sizeof why, "the mod holds no network permission");
        else if (count >= BNET_CONNECTIONS) result = BNET_E_LIMIT, snprintf(why, sizeof why, "a mod has at most %d connections", BNET_CONNECTIONS);
        else if (!headers || !bnet_headers_ok(headers, why, sizeof why)) result = BNET_E_REFUSED;
        else if (m->kind == BNET_FETCH && !bnet_method_ok((const char *)m->method.p, m->method.n, m->body.n > 0))
            result = BNET_E_REFUSED, snprintf(why, sizeof why, "the method is not GET, HEAD, POST, PUT, PATCH or DELETE, "
                                              "or a GET or HEAD has a body");
        if (result != BNET_OK) {
            refuse_open(e, conn, url, result, why);
            free(url), free(headers);
            return 1;
        }
        Conn *c = (Conn *)calloc(1, sizeof *c);
        if (!c) {
            refuse_open(e, conn, url, BNET_E_FAILED, "out of memory");
            free(url), free(headers);
            return 1;
        }
        c->e = e, c->id = conn, c->mod = m->mod, c->kind = m->kind, c->url = url, c->headers = headers;
        c->method = dupn(m->method.p, m->method.n);
        c->protocols = dupn(m->protocols.p, m->protocols.n);
        c->body = m->body.n ? (uint8_t *)dupn(m->body.p, m->body.n) : NULL;
        c->body_len = c->body ? m->body.n : 0;
        c->timeout_ms = m->timeout_ms;
        lock(&e->lk);
        c->next = e->conns, e->conns = c;
        e->threads++;
        unlock(&e->lk);
        if (!thread_start(c->kind == BNET_WEBSOCKET ? ws_main : fetch_main, c)) {
            send_opened(e, conn, BNET_E_FAILED, 0, url, NULL, NULL);
            conn_finish(c, BNET_E_FAILED, 0, "out of threads");
        }
        return 1;
    }
    case BNET_M_SEND: {
        OutMsg *o = (OutMsg *)malloc(sizeof *o + m->data.n);
        if (!o) return 0;
        o->next = NULL, o->binary = m->binary, o->n = m->data.n;
        if (m->data.n) memcpy(o->d, m->data.p, m->data.n);
        lock(&e->lk);
        Conn *c = e->conns;
        while (c && c->id != conn) c = c->next;
        int queued = 0;
        if (c && c->kind == BNET_WEBSOCKET && !conn_closing(c)) {
            Grant *g = grant_of(e, c->mod);
            const uint64_t now = now_ms();
            if (g && now - g->window >= 1000) g->window = now, g->used[RX] = g->used[TX] = 0;
            const uint64_t used = g ? (g->used[TX] += o->n) : 0;
            if (used > (uint64_t)BNET_RATE * SEND_SLACK) conn_stop(c, BNET_E_LIMIT, "it sent more than the mod's bytes a second");
            else if (c->out_bytes + o->n > OUT_QUEUE_MAX) conn_stop(c, BNET_E_LIMIT, "too many messages waiting to be sent");
            else {
                if (c->out_tail) c->out_tail->next = o;
                else c->out = o;
                c->out_tail = o, c->out_bytes += o->n, queued = 1;
            }
            cond_wake(&e->cv);
        }
        unlock(&e->lk);
        if (!queued) free(o);   /* (a connection that has just ended: the game hears CLOSED) */
        return 1;
    }
    case BNET_M_CLOSE: {
        lock(&e->lk);
        for (Conn *c = e->conns; c; c = c->next)
            if (c->id == conn && !conn_closing(c)) {
                c->close_result = 0;
                c->close_code = m->code == 1000 || (m->code >= 3000 && m->code <= 4999) ? m->code : 1000;
                snprintf(c->close_reason, sizeof c->close_reason, "%.*s", (int)m->reason.n, (const char *)m->reason.p);
                flag_set(&c->closing, 1);
            }
        cond_wake(&e->cv);
        unlock(&e->lk);
        return 1;
    }
    }
    return 0;
}

/* The engine's loop on one channel, until it ends; then every connection is closed and its thread waited for */
static void engine_serve(Engine *e) {
    uint8_t *buf = (uint8_t *)malloc(BNET_FRAME_MAX + 1);
    while (buf) {
        uint16_t type;
        uint32_t conn;
        uint8_t *msg = NULL;
        size_t len = 0;
        const int r = read_message(e->pipe, &e->asms, buf, 0, 200, &type, &conn, &msg, &len);
        if (r < 0) break;
        if (!r) continue;
        BNetMsg *m = (BNetMsg *)malloc(sizeof *m);
        const int ok = m && bnet_msg_parse(type, msg, len, m) && handle(e, conn, m);
        free(m);
        free(msg);
        if (!ok) break;
    }
    free(buf);
    pipe_close(e->pipe);
    lock(&e->lk);
    for (Conn *c = e->conns; c; c = c->next) conn_stop(c, BNET_E_FAILED, "the link to the game ended");
    cond_wake(&e->cv);
    while (e->threads) cond_wait(&e->cv, &e->lk, 100);
    unlock(&e->lk);
    for (Grant *g = e->grants; g;) {
        Grant *next = g->next;
        grant_free(g);
        g = next;
    }
    e->grants = NULL;
    asms_free(&e->asms);
}

static Engine *engine_new(Pipe *p) {
    Engine *e = (Engine *)calloc(1, sizeof *e);
    if (!e) return NULL;
    e->pipe = p;
    lock_init(&e->lk);
    cond_init(&e->cv);
    return e;
}
static void engine_free(Engine *e) {
    cond_free(&e->cv);
    lock_free(&e->lk);
    free(e);
}

static void engine_thread(void *arg) {
    Engine *e = (Engine *)arg;
    engine_serve(e);
    lock(&e->lk);
    e->served = 1;
    cond_wake(&e->cv);
    unlock(&e->lk);
}

#ifdef __linux__
int broker_net_serve(int fd) {
    Pipe *p = pipe_new(fd);
    Engine *e = p ? engine_new(p) : NULL;
    if (!e) {
        pipe_free(p);
        return 0;
    }
    engine_serve(e);
    engine_free(e);
    pipe_free(p);   /* (closes fd) */
    return 1;
}
#else
int broker_net_serve(int fd) {
    (void)fd;
    return 0;
}
#endif

/* ---- the game's side ---- */

struct BNetLink {
    Pipe *pipe;
    Engine *engine;   /* the in-process engine, or NULL (a broker's channel) */
    Asms asms;
    uint8_t *buf;
    int dead;
};

static BNetLink *link_new(Pipe *p) {
    BNetLink *l = (BNetLink *)calloc(1, sizeof *l);
    if (!l || !(l->buf = (uint8_t *)malloc(BNET_FRAME_MAX + 1))) {
        free(l);
        return NULL;
    }
    l->pipe = p;
    BNetWriter w = {0};
    bnet_wr32(&w, BNET_VERSION);
    send_message(p, 1, BNET_M_HELLO, 0, &w);
    return l;
}

BNetLink *bnet_link_open(void) {
    /* (after the join with mods/sandbox: when hos_broker_running(), the broker's net channel instead,
       bnet_link_from_fd(<the channel>); a confined game with no broker gets NULL, never the in-process engine) */
    if (!engine_init()) return NULL;
    Pipe *p = pipe_new(-1);
    Engine *e = p ? engine_new(p) : NULL;
    BNetLink *l = e ? link_new(p) : NULL;
    if (!l || !thread_start(engine_thread, e)) {
        if (l) free(l->buf), free(l);
        if (e) engine_free(e);
        pipe_free(p);
        return NULL;
    }
    l->engine = e;
    return l;
}

#ifdef __linux__
BNetLink *bnet_link_from_fd(int fd) {
    Pipe *p = pipe_new(fd);
    BNetLink *l = p ? link_new(p) : NULL;
    if (!l) pipe_free(p);
    return l;
}
#endif

void bnet_link_close(BNetLink *l) {
    if (!l) return;
    pipe_close(l->pipe);
    if (l->engine) {
        Engine *e = l->engine;
        lock(&e->lk);
        while (!e->served) cond_wait(&e->cv, &e->lk, 100);
        unlock(&e->lk);
        engine_free(e);
    }
    pipe_free(l->pipe);
    asms_free(&l->asms);
    free(l->buf);
    free(l);
}

int bnet_grant(BNetLink *l, uint32_t mod, int any, int lan, const char *const *origins, int n) {
    if (!l || l->dead || n < 0 || n > BNET_ORIGINS_MAX) return 0;
    BNetWriter w = {0};
    bnet_wr32(&w, mod);
    bnet_wr8(&w, (uint8_t)!!any);
    bnet_wr8(&w, (uint8_t)!!lan);
    bnet_wr16(&w, (uint16_t)n);
    for (int i = 0; i < n; i++) {
        if (!origins[i] || strlen(origins[i]) > BNET_ORIGIN_MAX) {
            free(w.p);
            return 0;
        }
        bnet_wrcstr(&w, origins[i]);
    }
    return send_message(l->pipe, 1, BNET_M_GRANT, 0, &w);
}

int bnet_open(BNetLink *l, uint32_t mod, uint32_t conn, int kind, const char *url, const char *method, const char *headers,
              const char *protocols, const uint8_t *body, size_t body_len, uint32_t timeout_ms) {
    if (!l || l->dead || !conn || !url || strlen(url) > BNET_URL_MAX || (method && strlen(method) > BNET_METHOD_MAX) ||
        (headers && strlen(headers) > BNET_HEADERS_MAX) || (protocols && strlen(protocols) > BNET_PROTOCOLS_MAX) ||
        body_len > BNET_MESSAGE_MAX || timeout_ms > BNET_TIMEOUT_MAX_MS || (kind != BNET_FETCH && kind != BNET_WEBSOCKET))
        return 0;
    BNetWriter w = {0};
    bnet_wr32(&w, mod);
    bnet_wr8(&w, (uint8_t)kind);
    bnet_wr32(&w, timeout_ms);
    bnet_wrcstr(&w, url);
    bnet_wrcstr(&w, kind == BNET_FETCH ? method : NULL);
    bnet_wrcstr(&w, protocols);
    bnet_wrcstr(&w, headers);
    bnet_wrstr(&w, body, kind == BNET_FETCH && body ? body_len : 0);
    return send_message(l->pipe, 1, BNET_M_OPEN, conn, &w);
}

int bnet_send(BNetLink *l, uint32_t conn, int binary, const uint8_t *data, size_t n) {
    if (!l || l->dead || !conn || n > BNET_MESSAGE_MAX || (!binary && !bnet_utf8_ok(data, n))) return 0;
    BNetWriter w = {0};
    bnet_wr8(&w, (uint8_t)!!binary);
    bnet_wrstr(&w, data, n);
    return send_message(l->pipe, 1, BNET_M_SEND, conn, &w);
}

int bnet_close(BNetLink *l, uint32_t conn, int code, const char *reason) {
    if (!l || l->dead || !conn) return 0;
    char r[BNET_CLOSE_REASON_MAX + 1];
    size_t k = reason ? strlen(reason) : 0;
    if (k > BNET_CLOSE_REASON_MAX) k = BNET_CLOSE_REASON_MAX;
    while (k && ((unsigned char)reason[k] & 0xC0) == 0x80) k--;   /* (cut at a character's start) */
    for (size_t i = 0; i < k; i++) r[i] = (unsigned char)reason[i] < 0x20 ? ' ' : reason[i];
    r[k] = 0;
    BNetWriter w = {0};
    bnet_wr16(&w, (uint16_t)code);
    bnet_wrcstr(&w, r);
    return send_message(l->pipe, 1, BNET_M_CLOSE, conn, &w);
}

static char *str_of(BNetStr s) { return s.n ? dupn(s.p, s.n) : NULL; }

int bnet_poll(BNetLink *l, BNetEvent *ev) {
    memset(ev, 0, sizeof *ev);
    if (!l || l->dead) return -1;
    for (;;) {
        uint16_t type;
        uint32_t conn;
        uint8_t *msg = NULL;
        size_t len = 0;
        const int r = read_message(l->pipe, &l->asms, l->buf, 1, 0, &type, &conn, &msg, &len);
        if (!r) return 0;
        BNetMsg *m = r > 0 ? (BNetMsg *)malloc(sizeof *m) : NULL;
        if (r < 0 || !m || !bnet_msg_parse(type, msg, len, m)) {
            free(m), free(msg);
            l->dead = 1;
            return -1;
        }
        if (type == BNET_M_HELLO_R) {   /* (the engine's version: one this game speaks, or the link is of no use) */
            const int same = m->version == BNET_VERSION;
            free(m), free(msg);
            if (!same) {
                l->dead = 1;
                return -1;
            }
            continue;
        }
        ev->conn = conn;
        int ok = 1;
        switch (type) {
        case BNET_M_OPENED:
            ev->type = BNET_EV_OPENED, ev->result = m->result, ev->status = m->status;
            ev->url = str_of(m->url), ev->protocol = str_of(m->protocol), ev->headers = str_of(m->headers);
            break;
        case BNET_M_DATA:
            ev->type = BNET_EV_DATA, ev->binary = m->binary, ev->len = m->data.n;
            ev->data = (uint8_t *)malloc(m->data.n ? m->data.n : 1);
            ok = ev->data != NULL;
            if (ok && m->data.n) memcpy(ev->data, m->data.p, m->data.n);
            break;
        case BNET_M_CLOSED:
            ev->type = BNET_EV_CLOSED, ev->result = m->result, ev->code = m->code, ev->reason = str_of(m->reason);
            break;
        default: ok = 0;
        }
        free(m), free(msg);
        if (!ok) {
            bnet_event_free(ev);
            l->dead = 1;
            return -1;
        }
        return 1;
    }
}

void bnet_event_free(BNetEvent *ev) {
    if (!ev) return;
    free(ev->url), free(ev->headers), free(ev->protocol), free(ev->reason), free(ev->data);
    memset(ev, 0, sizeof *ev);
}
