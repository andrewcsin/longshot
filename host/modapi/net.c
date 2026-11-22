/* longshot/net (Modding API spec 9.4): the game's side of mods' WebSockets and HTTPS. The network itself is the engine's
   (host/broker_net.h: the broker's, or a thread of the game's until the sandbox branch joins); this file holds what a mod
   may do and what it is owed: its granted origins (sent to the engine, which enforces them again), the limits that are
   an exception in the script (connections, message size, the send rate), and its promises and events, settled and
   delivered at the together step of the acquire phase (modnet_frame).

   longshot/ipc (spec 9.4.1, assets/modding/docs/ipc.md) is here too, over the same link and engine: a mod's local endpoints (a
   Unix socket, a Windows named pipe) that its manifest's "ipc" declares, kind BNET_IPC (the section "longshot/ipc" below).

   The link to the engine is opened at the first connect or fetch of any mod (spec 12.7: with no mod using the network,
   nothing starts), and a mod's grant is sent before its first connection. The guide is assets/modding/docs/net.md. */
#include "together.h"
#include "broker_net.h"
#include "ipc_endpoint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>   /* (GetCurrentProcessId: ipc.pid) */
#else
#include <unistd.h>
#endif

#define NET_EVENTS_A_FRAME 512   /* engine events handled in one frame; the rest wait for the next */

typedef struct Conn {
    struct Conn *next;
    uint32_t conn;
    ModRt *m;
    int kind;            /* BNET_FETCH, BNET_WEBSOCKET, BNET_IPC */
    int dead;            /* (an ipc connection the engine never got: its "ipc-closed" is delivered at the next frame) */
    uint32_t promise;    /* until opened (a WebSocket) or done (a fetch); 0 after */
    int opened;
    char *url;
    /* a fetch's answer, gathered */
    int status;
    char *final_url, *headers;
    uint8_t *body;
    size_t body_len;
} Conn;

typedef struct NetMod {
    struct NetMod *next;
    ModRt *m;
    uint32_t no;         /* its number for the engine */
    int granted;         /* its grant was sent */
    int64_t window;      /* the second its sends are counted in */
    size_t sent;
    int64_t ipc_window;  /* (longshot/ipc) the second its ipc sends are counted in, and their bytes */
    size_t ipc_sent;
    int64_t tries[BNET_IPC_CONNECTS];   /* (longshot/ipc) when its last connect attempts were made (ms), a ring */
    int ntries;
} NetMod;

static BNetLink *link_;
static int64_t retry_at;   /* (hos_now_ns) when the link may be opened again after it failed or the engine went */
#define NET_RETRY_NS 10000000000LL
static int ever_opened;    /* a link was opened this run: modnet_shutdown has engine threads to wait for */
static Conn *conns;
static NetMod *nmods;
static uint32_t next_conn, next_mod;

int modnet_available(void) { return bnet_available(); }
int modnet_ipc_available(void) { return bnet_ipc_available(); }

static NetMod *netmod_of(ModRt *m, int make) {
    for (NetMod *n = nmods; n; n = n->next)
        if (n->m == m) return n;
    if (!make) return NULL;
    NetMod *n = (NetMod *)calloc(1, sizeof *n);
    if (!n) return NULL;
    n->m = m;
    do n->no = ++next_mod;
    while (!n->no);
    n->next = nmods;
    nmods = n;
    return n;
}

static int conns_of(const ModRt *m) {
    int k = 0;
    for (Conn *c = conns; c; c = c->next) k += c->m == m && c->kind != BNET_IPC;   /* (ipc's are counted apart) */
    return k;
}

static Conn *conn_of(ModRt *m, uint32_t id) {
    for (Conn *c = conns; c; c = c->next)
        if (c->conn == id && (!m || c->m == m)) return c;
    return NULL;
}

static void conn_drop(Conn *c) {
    for (Conn **pp = &conns; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    free(c->url), free(c->final_url), free(c->headers), free(c->body);
    free(c);
}

/* The link, opened at the first use; the mod's grant sent before its first connection. 0 when there is no engine */
static int ready(ModRt *m, NetMod *n) {
    if (!link_ && hos_now_ns() >= retry_at) {
        link_ = bnet_link_open();
        if (link_) ever_opened = 1;
        if (!link_) {
            retry_at = hos_now_ns() + NET_RETRY_NS;   /* (asked again at a use 10 s on, not every frame) */
            hos_log_at(MODRT_LOG_WARN, "mods' network: no engine (%s): longshot/net refuses every connection",
                       bnet_available() ? "it could not start" : "no TLS library with WebSockets here");
        } else {
            hos_log_at(MODRT_LOG_INFO, "mods' network: the engine started");
        }
    }
    if (!link_) return 0;
    if (!n->granted) {
        const ModRt *g = m->parent ? m->parent : m;
        /* (its local endpoints too, longshot/ipc: its manifest's "ipc", while it holds the permission) */
        const int ipc = (g->granted >> LSAPI_PERM_IPC & 1u) && g->man && g->man->nipc;
        n->granted = bnet_grant(link_, n->no, g->id, (g->granted >> LSAPI_PERM_NET_ANY & 1u) != 0,
                                (g->granted >> LSAPI_PERM_NET_LAN & 1u) != 0, (const char *const *)g->origins,
                                g->norigins, ipc ? (const char *const *)g->man->ipc : NULL, ipc ? g->man->nipc : 0);
    }
    return n->granted;
}

void modnet_regrant(ModRt *m) {
    for (NetMod *n = nmods; n; n = n->next) {
        if ((n->m != m && n->m->parent != m) || !n->granted) continue;
        n->granted = 0;
        if (link_) ready(n->m, n);   /* (the link open: the new grant now; else at the next connection, as the first) */
    }
}

/* A rejected promise with the exception pending (PermissionError, LimitError, ArgumentError the checks threw) */
static JSValue rejected_pending(ModRt *m) {
    JSValue err = JS_GetException(m->cx);
    JSValue fns[2];
    JSValue promise = JS_NewPromiseCapability(m->cx, fns);
    if (!JS_IsException(promise)) {
        JSValue r = JS_Call(m->cx, fns[1], JS_UNDEFINED, 1, (JSValueConst *)&err);
        JS_FreeValue(m->cx, r);
        JS_FreeValue(m->cx, fns[0]);
        JS_FreeValue(m->cx, fns[1]);
    }
    JS_FreeValue(m->cx, err);
    return promise;
}

/* Whether m may reach url (its origin granted, or net:*): 1, or 0 with PermissionError (or ArgumentError) pending */
static int may_reach(ModRt *m, const char *url, const char *scheme, const char *what) {
    char origin[300];
    const char *rest = NULL;
    if (strncmp(url, scheme, strlen(scheme)) || !bnet_origin_of(url, origin, sizeof origin, &rest)) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net %s: \"%.200s\" is not a %s URL (only wss: and https: "
                    "are reached, spec 9.4)", what, url, scheme);
        return 0;
    }
    if (strlen(url) > BNET_URL_MAX) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net %s: the URL is longer than %u bytes", what, BNET_URL_MAX);
        return 0;
    }
    if (m->granted >> LSAPI_PERM_NET_ANY & 1u) return 1;
    for (int i = 0; i < m->norigins; i++)
        if (!strcmp(m->origins[i], origin)) return 1;
    char perm[320];
    snprintf(perm, sizeof perm, "net:%s", origin);
    modrt_throw(m, LSAPI_E_PERMISSION, perm, NULL, "longshot/net %s: %s is not granted %s (its manifest's \"net\" declares "
                "the origins; the player grants each)", what, m->id, perm);
    return 0;
}

/* The send rate: n more bytes this second, or 0 with LimitError pending */
static int rate_ok(ModRt *m, NetMod *n, size_t bytes, const char *what) {
    const int64_t now = hos_now_ns() / 1000000000LL;
    if (n->window != now) n->window = now, n->sent = 0;
    if (n->sent + bytes > BNET_RATE) {
        modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/net %s: more than %u bytes a second sent (wait for the next "
                    "frames)", what, BNET_RATE);
        return 0;
    }
    n->sent += bytes;
    return 1;
}

/* A string or a Uint8Array's bytes (copied, malloc'd), or NULL with the exception pending. *binary 1 for bytes */
static uint8_t *bytes_of(ModRt *m, JSValueConst v, size_t *len, int *binary, const char *what) {
    *len = 0, *binary = 0;
    if (JS_IsString(v)) {
        size_t n = 0;
        const char *s = JS_ToCStringLen(m->cx, &n, v);
        if (!s) return NULL;
        if (!modrt_utf8(s, n)) {
            JS_FreeCString(m->cx, s);
            modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net %s: a string with a lone surrogate (it has no UTF-8 "
                        "form)", what);
            return NULL;
        }
        uint8_t *b = (uint8_t *)malloc(n ? n : 1);
        if (b && n) memcpy(b, s, n);
        JS_FreeCString(m->cx, s);
        if (!b) JS_ThrowOutOfMemory(m->cx);
        *len = n;
        return b;
    }
    if (JS_GetTypedArrayType(v) == JS_TYPED_ARRAY_UINT8) {
        size_t n = 0;
        uint8_t *p = JS_GetUint8Array(m->cx, &n, v);
        if (!p && JS_HasException(m->cx)) return NULL;
        uint8_t *b = (uint8_t *)malloc(n ? n : 1);
        if (!b) {
            JS_ThrowOutOfMemory(m->cx);
            return NULL;
        }
        if (n) memcpy(b, p, n);
        *len = n, *binary = 1;
        return b;
    }
    modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net %s: a string or a Uint8Array", what);
    return NULL;
}

static ModRt *mod_of(JSContext *cx) { return (ModRt *)JS_GetContextOpaque(cx); }

static JSValue in_mod_only(ModRt *m, const char *what) {
    return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/net %s: a worker has no network; its mod has", what);
}

/* A new connection of m's, its promise made: the Conn, or NULL with the exception pending */
static Conn *conn_new(ModRt *m, int kind, const char *url, JSValue *promise) {
    if (conns_of(m) >= BNET_CONNECTIONS) {
        modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/net: a mod has %d sockets and requests at once",
                    BNET_CONNECTIONS);
        return NULL;
    }
    Conn *c = (Conn *)calloc(1, sizeof *c);
    if (!c || !(c->url = (char *)malloc(strlen(url) + 1))) {
        free(c);
        JS_ThrowOutOfMemory(m->cx);
        return NULL;
    }
    strcpy(c->url, url);
    *promise = modtogether_promise(m, &c->promise);
    if (JS_IsException(*promise)) {
        free(c->url);
        free(c);
        return NULL;
    }
    c->m = m, c->kind = kind;
    do c->conn = ++next_conn;
    while (!c->conn);
    c->next = conns;
    conns = c;
    return c;
}

static JSValue n_connect(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return in_mod_only(m, "connect()");
    if (argc < 1 || !JS_IsString(argv[0]))
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net connect(): the URL is a string");
    const char *url = JS_ToCString(cx, argv[0]);
    if (!url) return JS_EXCEPTION;
    JSValue r = JS_UNDEFINED;
    char protocols[1024] = "";
    size_t pl = 0;
    int64_t np = 0;
    if (argc > 1 && JS_IsArray(argv[1]) && JS_GetLength(cx, argv[1], &np) == 0) {
        for (int64_t i = 0; i < np && i < 16; i++) {
            JSValue p = JS_GetPropertyUint32(cx, argv[1], (uint32_t)i);
            const char *s = JS_IsString(p) ? JS_ToCString(cx, p) : NULL;
            int ok = s && *s && strlen(s) < 64;
            for (const char *q = s; ok && *q; q++) ok = *q > 0x20 && *q < 0x7f && !strchr("()<>@,;:\\\"/[]?={}", *q);
            if (ok) pl += (size_t)snprintf(protocols + pl, sizeof protocols - pl, "%s%s", pl ? ", " : "", s);
            JS_FreeCString(cx, s);
            JS_FreeValue(cx, p);
            if (!ok) {
                JS_FreeCString(cx, url);
                modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net connect(): a protocol is a token of at most 63 "
                            "characters");
                return rejected_pending(m);
            }
        }
    }
    NetMod *n = netmod_of(m, 1);
    Conn *c = NULL;
    if (!n) {
        r = JS_ThrowOutOfMemory(cx);
    } else if (!may_reach(m, url, "wss://", "connect()") || !(c = conn_new(m, BNET_WEBSOCKET, url, &r))) {
        r = rejected_pending(m);
    } else if (!ready(m, n) || !bnet_open(link_, n->no, c->conn, BNET_WEBSOCKET, url, NULL, NULL, protocols, NULL, 0,
                                          30000)) {
        JSValue err = modrt_make_error(m, LSAPI_E_NET, url, bnet_result_name(BNET_E_UNAVAILABLE), "longshot/net connect(%s): "
                                       "the network is not available here", url);
        if (!JS_IsException(err)) modtogether_reject_now(m, c->promise, err);   /* (its reactions: this callback's jobs) */
        c->promise = 0;
        conn_drop(c);
    }
    JS_FreeCString(cx, url);
    return r;
}

static JSValue n_fetch(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return in_mod_only(m, "fetch()");
    if (argc < 5 || !JS_IsString(argv[0]) || !JS_IsString(argv[1]) || !JS_IsObject(argv[2]))
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net fetch(): (url, method, headers, body, timeout)");
    const char *url = JS_ToCString(cx, argv[0]), *method = JS_ToCString(cx, argv[1]);
    char *headers = NULL;
    uint8_t *body = NULL;
    size_t body_len = 0, hl = 0, hcap = 0;
    double timeout = 30;
    JSValue r = JS_UNDEFINED;
    NetMod *n = netmod_of(m, 1);
    Conn *c = NULL;
    int ok = url && method && n;
    if (!ok) {
        r = JS_ThrowOutOfMemory(cx);
        goto out;
    }
    /* the headers: "name: value\n" lines, checked by the engine's rule (bnet_headers_ok) here first */
    JSPropertyEnum *tab = NULL;
    uint32_t count = 0;
    if (JS_GetOwnPropertyNames(cx, &tab, &count, argv[2], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        r = JS_EXCEPTION;
        goto out;
    }
    for (uint32_t i = 0; ok && i < count; i++) {
        const char *k = JS_AtomToCString(cx, tab[i].atom);
        JSValue v = JS_GetProperty(cx, argv[2], tab[i].atom);
        const char *vs = JS_IsString(v) ? JS_ToCString(cx, v) : NULL;
        ok = k && vs && *k && !strpbrk(k, "\r\n:") && !strpbrk(vs, "\r\n");   /* (one line each: nothing smuggled in) */
        if (ok) {
            const size_t need = hl + strlen(k) + strlen(vs) + 4;
            if (need > BNET_HEADERS_MAX) ok = 0;
            else if (need > hcap) {
                char *g = (char *)realloc(headers, need * 2);
                if (!g) ok = 0;
                else headers = g, hcap = need * 2;
            }
            if (ok) hl += (size_t)snprintf(headers + hl, hcap - hl, "%s: %s\n", k, vs);
        }
        JS_FreeCString(cx, k);
        JS_FreeCString(cx, vs);
        JS_FreeValue(cx, v);
    }
    JS_FreePropertyEnum(cx, tab, count);
    char why[200] = "";
    if (!ok || (headers && !bnet_headers_ok(headers, why, sizeof why))) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net fetch(): its headers: %s",
                    why[0] ? why : "more than 16 KB, not strings, or a name or value with a line break");
        r = rejected_pending(m);
        goto out;
    }
    if (!JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) {
        int binary = 0;
        if (!(body = bytes_of(m, argv[3], &body_len, &binary, "fetch()'s body"))) {
            r = rejected_pending(m);
            goto out;
        }
    }
    JS_ToFloat64(cx, &timeout, argv[4]);
    if (!(timeout > 0 && timeout <= BNET_TIMEOUT_MAX_MS / 1000)) timeout = 30;
    if (!bnet_method_ok(method, strlen(method), body != NULL)) {
        modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/net fetch(): method %s (GET and HEAD send no body)", method);
        r = rejected_pending(m);
        goto out;
    }
    if (body_len > BNET_MESSAGE_MAX) {
        modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/net fetch(): a body is at most %u bytes", BNET_MESSAGE_MAX);
        r = rejected_pending(m);
        goto out;
    }
    if (!may_reach(m, url, "https://", "fetch()") || !rate_ok(m, n, body_len, "fetch()") ||
        !(c = conn_new(m, BNET_FETCH, url, &r))) {
        r = rejected_pending(m);
        goto out;
    }
    if (!ready(m, n) || !bnet_open(link_, n->no, c->conn, BNET_FETCH, url, method, headers, NULL, body, body_len,
                                   (uint32_t)(timeout * 1000))) {
        JSValue err = modrt_make_error(m, LSAPI_E_NET, url, bnet_result_name(BNET_E_UNAVAILABLE), "longshot/net fetch(%s): "
                                       "the network is not available here", url);
        if (!JS_IsException(err)) modtogether_reject_now(m, c->promise, err);
        c->promise = 0;
        conn_drop(c);
    }
out:
    JS_FreeCString(cx, url);
    JS_FreeCString(cx, method);
    free(headers);
    free(body);
    return r;
}

static JSValue n_send(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return in_mod_only(m, "send()");
    uint32_t id = 0;
    if (argc < 2 || JS_ToUint32(cx, &id, argv[0])) return JS_EXCEPTION;
    Conn *c = conn_of(m, id);
    if (!c || c->kind != BNET_WEBSOCKET || !c->opened)
        return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "socket send(): the socket is closed");
    size_t len = 0;
    int binary = 0;
    uint8_t *b = bytes_of(m, argv[1], &len, &binary, "send()");
    if (!b) return JS_EXCEPTION;
    NetMod *n = netmod_of(m, 0);
    JSValue r = JS_UNDEFINED;
    if (len > BNET_MESSAGE_MAX)
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "socket send(): a message is at most %u bytes", BNET_MESSAGE_MAX);
    else if (!n || !rate_ok(m, n, len, "send()"))
        r = JS_EXCEPTION;
    else if (!link_ || !bnet_send(link_, c->conn, binary, b, len))
        r = modrt_throw(m, LSAPI_E_NET, c->url, bnet_result_name(BNET_E_UNAVAILABLE), "socket send(): the network has gone");
    free(b);
    return r;
}

static JSValue n_close(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return in_mod_only(m, "close()");
    uint32_t id = 0;
    int32_t code = 1000;
    if (argc < 1 || JS_ToUint32(cx, &id, argv[0])) return JS_EXCEPTION;
    if (argc > 1) JS_ToInt32(cx, &code, argv[1]);
    const char *reason = argc > 2 && JS_IsString(argv[2]) ? JS_ToCString(cx, argv[2]) : NULL;
    Conn *c = conn_of(m, id);
    if (c && link_) bnet_close(link_, c->conn, code, reason && strlen(reason) <= 123 ? reason : "");
    JS_FreeCString(cx, reason);
    return JS_UNDEFINED;
}

static JSValue n_limits(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(cx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(cx, o, "connections", JS_NewInt32(cx, BNET_CONNECTIONS), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "messageBytes", JS_NewInt64(cx, BNET_MESSAGE_MAX), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "bytesPerSecond", JS_NewInt64(cx, BNET_RATE), JS_PROP_ENUMERABLE);
    return o;
}

/* ---- longshot/ipc (spec 9.4.1, assets/modding/docs/ipc.md): a local endpoint, kind BNET_IPC ----
   A Connection is had at once (ipcConnect gives its number, no promise): the engine's OPENED makes it connected
   ("ipc-open"), its bytes come as "ipc-data", and its one CLOSED as "ipc-closed" (reason, error: null when the other end
   ended it). The mod's own close() is its release: nothing is delivered after it. modapi/together/runtime.js holds the
   handle's rules (StaleHandleError after close()); here are the checks that matter (the permission, the declared
   endpoints, the limits), which the engine makes again. */

static JSValue ipc_in_mod_only(ModRt *m, const char *what) {
    return modrt_throw(m, LSAPI_E_CONTEXT, NULL, NULL, "longshot/ipc %s: a worker has no IPC; its mod has", what);
}

static int ipc_conns_of(const ModRt *m) {
    int k = 0;
    for (Conn *c = conns; c; c = c->next) k += c->m == m && c->kind == BNET_IPC;
    return k;
}

static int64_t ms_now(void) { return hos_now_ns() / 1000000LL; }

/* The attempt rate: one more connect now, or 0 (BNET_IPC_CONNECTS in BNET_IPC_CONNECTS_WINDOW_MS) */
static int ipc_try_ok(NetMod *n) {
    const int64_t now = ms_now();
    if (n->ntries == BNET_IPC_CONNECTS) {   /* (the ring full: its oldest must be out of the window) */
        int oldest = 0;
        for (int i = 1; i < n->ntries; i++)
            if (n->tries[i] < n->tries[oldest]) oldest = i;
        if (now - n->tries[oldest] < (int64_t)BNET_IPC_CONNECTS_WINDOW_MS) return 0;
        n->tries[oldest] = now;
        return 1;
    }
    n->tries[n->ntries++] = now;
    return 1;
}

static JSValue n_ipc_connect(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return ipc_in_mod_only(m, "connect()");
    if (argc < 1 || !JS_IsString(argv[0]))
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/ipc connect(): the endpoint is a string");
    if (!(m->granted >> LSAPI_PERM_IPC & 1u) || !m->man || !m->man->nipc)
        return modrt_throw(m, LSAPI_E_PERMISSION, "ipc", NULL, "longshot/ipc connect() needs the permission \"ipc\" and the "
                           "endpoints in mod.json's \"ipc\" (Longshot's own built-in mods only, for now)");
    const char *e = JS_ToCString(cx, argv[0]);
    if (!e) return JS_EXCEPTION;
    JSValue r = JS_UNDEFINED;
    NetMod *n = netmod_of(m, 1);
    Conn *c = NULL;
    if (!n) {
        r = JS_ThrowOutOfMemory(cx);
    } else if (strlen(e) > IPC_ENDPOINT_MAX || !ipc_endpoint_ok(e)) {
        r = modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "longshot/ipc connect(): \"%.200s\" is not an endpoint "
                        "(\"unix:<path>\" or \"pipe:<name>\", a number in place of each range)", e);
    } else if (!ipc_endpoint_in((const char *const *)m->man->ipc, m->man->nipc, e)) {
        r = modrt_throw(m, LSAPI_E_PERMISSION, "ipc", NULL, "longshot/ipc connect(): %s does not declare \"%.200s\" (its "
                        "mod.json's \"ipc\" names the endpoints it may reach)", m->id, e);
    } else if (ipc_conns_of(m) >= BNET_IPC_CONNECTIONS) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/ipc connect(): a mod has %d connections at once",
                        BNET_IPC_CONNECTIONS);
    } else if (!ipc_try_ok(n)) {
        r = modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "longshot/ipc connect(): more than %d attempts in %u s",
                        BNET_IPC_CONNECTS, BNET_IPC_CONNECTS_WINDOW_MS / 1000);
    } else if (!(c = (Conn *)calloc(1, sizeof *c)) || !(c->url = (char *)malloc(strlen(e) + 1))) {
        free(c);
        c = NULL;
        r = JS_ThrowOutOfMemory(cx);
    } else {
        strcpy(c->url, e);
        c->m = m, c->kind = BNET_IPC;
        do c->conn = ++next_conn;
        while (!c->conn);
        c->next = conns;
        conns = c;
        /* (no engine, or the link refused the open: closed at the next frame, as "unavailable", never thrown) */
        if (!ready(m, n) || !bnet_open(link_, n->no, c->conn, BNET_IPC, e, NULL, NULL, NULL, NULL, 0, BNET_IPC_TIMEOUT_MS))
            c->dead = 1;
        r = JS_NewUint32(cx, c->conn);
    }
    JS_FreeCString(cx, e);
    return r;
}

static JSValue n_ipc_send(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return ipc_in_mod_only(m, "send()");
    uint32_t id = 0;
    if (argc < 2 || JS_ToUint32(cx, &id, argv[0])) return JS_EXCEPTION;
    if (JS_GetTypedArrayType(argv[1]) != JS_TYPED_ARRAY_UINT8)
        return modrt_throw(m, LSAPI_E_ARGUMENT, NULL, NULL, "connection send(): sends a Uint8Array");
    Conn *c = conn_of(m, id);
    if (!c || c->kind != BNET_IPC || c->dead) return JS_FALSE;   /* (it has closed: its "ipc-closed" says why) */
    size_t len = 0;
    uint8_t *p = JS_GetUint8Array(cx, &len, argv[1]);
    if (!p && JS_HasException(cx)) return JS_EXCEPTION;
    if (len > BNET_IPC_MESSAGE_MAX)
        return modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "connection send(): at most %u bytes a send", BNET_IPC_MESSAGE_MAX);
    NetMod *n = netmod_of(m, 0);
    if (!n) return JS_FALSE;
    const int64_t sec = hos_now_ns() / 1000000000LL;
    if (n->ipc_window != sec) n->ipc_window = sec, n->ipc_sent = 0;
    if (n->ipc_sent + len > BNET_IPC_RATE)
        return modrt_throw(m, LSAPI_E_LIMIT, NULL, NULL, "connection send(): more than %u bytes a second sent (wait for the "
                           "next frames)", BNET_IPC_RATE);
    n->ipc_sent += len;
    if (!link_ || !bnet_send(link_, c->conn, 1, p ? p : (const uint8_t *)"", len)) {
        c->dead = 1;   /* (the link has gone: closed at the next frame) */
        return JS_FALSE;
    }
    return JS_TRUE;
}

static JSValue n_ipc_close(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    if (m->parent) return ipc_in_mod_only(m, "close()");
    uint32_t id = 0;
    if (argc < 1 || JS_ToUint32(cx, &id, argv[0])) return JS_EXCEPTION;
    Conn *c = conn_of(m, id);
    if (c && c->kind == BNET_IPC) {
        if (link_ && !c->dead) bnet_close(link_, c->conn, 1000, "");
        conn_drop(c);   /* (released: what the engine still says of it is dropped, on_event finds no Conn) */
    }
    return JS_UNDEFINED;
}

static JSValue n_ipc_connected(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    ModRt *m = mod_of(cx);
    uint32_t id = 0;
    if (argc < 1 || JS_ToUint32(cx, &id, argv[0])) return JS_EXCEPTION;
    Conn *c = conn_of(m, id);
    return JS_NewBool(cx, c && c->kind == BNET_IPC && c->opened && !c->dead);
}

static JSValue n_ipc_limits(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
    JSValue o = JS_NewObject(cx);
    if (JS_IsException(o)) return o;
    JS_DefinePropertyValueStr(cx, o, "connections", JS_NewInt32(cx, BNET_IPC_CONNECTIONS), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "messageBytes", JS_NewInt64(cx, BNET_IPC_MESSAGE_MAX), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "bytesPerSecond", JS_NewInt64(cx, BNET_IPC_RATE), JS_PROP_ENUMERABLE);
    JS_DefinePropertyValueStr(cx, o, "connectsPer10s", JS_NewInt32(cx, BNET_IPC_CONNECTS), JS_PROP_ENUMERABLE);
    return o;
}

static JSValue n_ipc_pid(JSContext *cx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val, (void)argc, (void)argv;
#ifdef _WIN32
    return JS_NewInt64(cx, (int64_t)GetCurrentProcessId());
#else
    return JS_NewInt64(cx, (int64_t)getpid());
#endif
}

/* (an ipc connection's end, to the mod: its one "ipc-closed". The Conn is dropped first: what the mod's listener does
   (connect again, at once) sees it gone, and counts it out of the mod's connections) */
static void ipc_closed(Conn *c, const char *reason, const char *error) {
    ModRt *m = c->m;
    JSValue args[3] = {JS_NewUint32(m->cx, c->conn), JS_NewString(m->cx, reason ? reason : ""),
                       error ? JS_NewString(m->cx, error) : JS_NULL};
    conn_drop(c);
    modtogether_deliver(m, "ipc-closed", 3, args);
}

static void ipc_event(Conn *c, BNetEvent *ev) {
    ModRt *m = c->m;
    switch (ev->type) {
    case BNET_EV_OPENED:
        if (ev->result == BNET_OK && !c->opened) {
            c->opened = 1;
            JSValue a = JS_NewUint32(m->cx, c->conn);
            modtogether_deliver(m, "ipc-open", 1, &a);
        }
        break;   /* (a refused open: its CLOSED follows and says why) */
    case BNET_EV_DATA: {
        JSValue args[2] = {JS_NewUint32(m->cx, c->conn),
                           JS_NewUint8ArrayCopy(m->cx, ev->data ? ev->data : (const uint8_t *)"", ev->len)};
        modtogether_deliver(m, "ipc-data", 2, args);
        break;
    }
    case BNET_EV_CLOSED:
        ipc_closed(c, ev->reason, ev->result == BNET_OK ? NULL : bnet_result_name(ev->result));   /* (drops it) */
        break;
    }
}

int modnet_define(ModRt *m, JSValueConst native) {
    JSContext *cx = m->cx;
    static const struct {
        const char *name;
        JSCFunction *fn;
        int length;
    } fns[] = {{"netConnect", n_connect, 2}, {"netFetch", n_fetch, 5}, {"netSend", n_send, 2}, {"netClose", n_close, 3},
               {"netLimits", n_limits, 0},
               {"ipcConnect", n_ipc_connect, 1}, {"ipcSend", n_ipc_send, 2}, {"ipcClose", n_ipc_close, 1},
               {"ipcConnected", n_ipc_connected, 1}, {"ipcLimits", n_ipc_limits, 0}, {"ipcPid", n_ipc_pid, 0}};
    int ok = 1;
    for (size_t i = 0; ok && i < sizeof fns / sizeof *fns; i++)
        ok = JS_DefinePropertyValueStr(cx, native, fns[i].name, JS_NewCFunction(cx, fns[i].fn, fns[i].name, fns[i].length),
                                       JS_PROP_ENUMERABLE) >= 0;
    return ok;
}

/* ---- what the engine says ---- */

/* "name: value\n" lines as an object (names already lower case) */
static JSValue headers_obj(ModRt *m, const char *h) {
    JSValue o = JS_NewObject(m->cx);
    for (const char *p = h; p && *p && !JS_IsException(o);) {
        const char *nl = strchr(p, '\n');
        const size_t n = nl ? (size_t)(nl - p) : strlen(p);
        const char *colon = memchr(p, ':', n);
        if (colon) {
            char name[128];
            const size_t kl = (size_t)(colon - p) < sizeof name - 1 ? (size_t)(colon - p) : sizeof name - 1;
            memcpy(name, p, kl);
            name[kl] = 0;
            const char *v = colon + 1;
            while (v < p + n && *v == ' ') v++;
            JSValue old = JS_GetPropertyStr(m->cx, o, name);
            JSValue val = JS_NewStringLen(m->cx, v, (size_t)(p + n - v));
            if (JS_IsString(old)) {   /* (a header twice: joined with ", ", as fetch() does) */
                const char *a = JS_ToCString(m->cx, old), *b = JS_ToCString(m->cx, val);
                char *j = a && b ? (char *)malloc(strlen(a) + strlen(b) + 3) : NULL;
                if (j) {
                    sprintf(j, "%s, %s", a, b);
                    JS_FreeValue(m->cx, val);
                    val = JS_NewString(m->cx, j);
                    free(j);
                }
                JS_FreeCString(m->cx, a), JS_FreeCString(m->cx, b);
            }
            JS_FreeValue(m->cx, old);
            if (modrt_utf8(v, (size_t)(p + n - v))) JS_SetPropertyStr(m->cx, o, name, val);
            else JS_FreeValue(m->cx, val);
        }
        p = nl ? nl + 1 : p + n;
    }
    return o;
}

static void fail(Conn *c, int result, const char *reason) {
    ModRt *m = c->m;
    if (c->promise) {
        JSValue err = modrt_make_error(m, LSAPI_E_NET, c->url, bnet_result_name(result), "longshot/net %s %s: %s%s%s",
                                       c->kind == BNET_FETCH ? "fetch" : "connect", c->url, bnet_result_name(result),
                                       reason && *reason ? ": " : "", reason ? reason : "");
        if (!JS_IsException(err)) modtogether_settle(m, c->promise, 0, err);
        else JS_FreeValue(m->cx, JS_GetException(m->cx));
        c->promise = 0;
    }
}

static void on_event(BNetEvent *ev) {
    Conn *c = conn_of(NULL, ev->conn);
    if (!c) return;   /* (closed and forgotten already) */
    ModRt *m = c->m;
    JS_UpdateStackTop(m->rt);
    if (c->kind == BNET_IPC) {
        ipc_event(c, ev);
        return;
    }
    switch (ev->type) {
    case BNET_EV_OPENED:
        if (ev->result != BNET_OK) {
            fail(c, ev->result, ev->reason);
            if (c->kind == BNET_FETCH) conn_drop(c);   /* (a WebSocket's CLOSED follows and drops it) */
            break;
        }
        if (c->kind == BNET_WEBSOCKET) {
            c->opened = 1;
            JSValue a = JS_NewArray(m->cx);
            JS_SetPropertyUint32(m->cx, a, 0, JS_NewUint32(m->cx, c->conn));
            JS_SetPropertyUint32(m->cx, a, 1, JS_NewString(m->cx, ev->protocol ? ev->protocol : ""));
            JS_SetPropertyUint32(m->cx, a, 2, JS_NewString(m->cx, ev->url ? ev->url : c->url));
            const uint32_t p = c->promise;
            c->promise = 0;
            modtogether_settle(m, p, 1, a);
        } else {
            c->status = ev->status;
            free(c->final_url), free(c->headers);
            c->final_url = ev->url, ev->url = NULL;
            c->headers = ev->headers, ev->headers = NULL;
        }
        break;
    case BNET_EV_DATA:
        if (c->kind == BNET_FETCH) {
            free(c->body);
            c->body = ev->data, c->body_len = ev->len;
            ev->data = NULL;
            break;
        }
        if (c->opened) {
            JSValue args[3] = {JS_NewUint32(m->cx, c->conn), JS_NULL, JS_NULL};
            if (ev->binary) args[2] = JS_NewUint8ArrayCopy(m->cx, ev->data ? ev->data : (const uint8_t *)"", ev->len);
            else if (modrt_utf8((const char *)(ev->data ? ev->data : (uint8_t *)""), ev->len))
                args[1] = JS_NewStringLen(m->cx, (const char *)(ev->data ? ev->data : (uint8_t *)""), ev->len);
            else   /* (the engine passes text it read as text; one that is not UTF-8 arrives as bytes) */
                args[2] = JS_NewUint8ArrayCopy(m->cx, ev->data ? ev->data : (const uint8_t *)"", ev->len);
            modtogether_deliver(m, "net-message", 3, args);
        }
        break;
    case BNET_EV_CLOSED:
        if (c->kind == BNET_FETCH) {
            if (ev->result != BNET_OK) {
                fail(c, ev->result, ev->reason);
            } else if (c->promise) {
                JSValue o = JS_NewObject(m->cx);
                const uint8_t *b = c->body ? c->body : (const uint8_t *)"";
                JS_DefinePropertyValueStr(m->cx, o, "status", JS_NewInt32(m->cx, c->status), JS_PROP_ENUMERABLE);
                JS_DefinePropertyValueStr(m->cx, o, "url", JS_NewString(m->cx, c->final_url ? c->final_url : c->url),
                                          JS_PROP_ENUMERABLE);
                JS_DefinePropertyValueStr(m->cx, o, "headers", headers_obj(m, c->headers), JS_PROP_ENUMERABLE);
                JS_DefinePropertyValueStr(m->cx, o, "body", JS_NewUint8ArrayCopy(m->cx, b, c->body_len), JS_PROP_ENUMERABLE);
                JS_DefinePropertyValueStr(m->cx, o, "text",
                                          modrt_utf8((const char *)b, c->body_len)
                                              ? JS_NewStringLen(m->cx, (const char *)b, c->body_len) : JS_NULL,
                                          JS_PROP_ENUMERABLE);
                const uint32_t p = c->promise;
                c->promise = 0;
                modtogether_settle(m, p, 1, o);
            }
        } else if (!c->opened) {
            fail(c, ev->result != BNET_OK ? ev->result : BNET_E_FAILED, ev->reason);
        } else {
            JSValue args[4] = {JS_NewUint32(m->cx, c->conn), JS_NewInt32(m->cx, ev->code ? ev->code : 1006),
                               JS_NewString(m->cx, ev->result == BNET_OK && ev->reason ? ev->reason : ""),
                               ev->result == BNET_OK ? JS_NULL
                                                     : JS_NewString(m->cx, ev->reason && *ev->reason
                                                                               ? ev->reason : bnet_result_name(ev->result))};
            modtogether_deliver(m, "net-close", 4, args);
        }
        conn_drop(c);
        break;
    }
}

void modnet_frame(void) {
    for (Conn *c = conns, *next; c; c = next) {   /* (ipc connections the engine never got: closed now, to their mod) */
        next = c->next;
        if (c->kind == BNET_IPC && c->dead) {
            JS_UpdateStackTop(c->m->rt);
            ipc_closed(c, "the network engine is not available here", bnet_result_name(BNET_E_UNAVAILABLE));   /* (drops it) */
        }
    }
    if (!link_) return;
    for (int i = 0; i < NET_EVENTS_A_FRAME; i++) {
        BNetEvent ev;
        memset(&ev, 0, sizeof ev);
        const int r = bnet_poll(link_, &ev);
        if (r == 0) break;
        if (r < 0) {   /* (the engine has gone: every connection with it) */
            hos_log_at(MODRT_LOG_WARN, "mods' network: the engine has gone: every socket and request ends");
            for (NetMod *n = nmods; n; n = n->next) n->granted = 0;   /* (sent again on the next link) */
            bnet_link_close(link_);   /* (never waits: the engine's threads end on their own, host/broker_net.h) */
            link_ = NULL;
            retry_at = hos_now_ns() + NET_RETRY_NS;   /* (the next connect or fetch, 10 s on, opens a new one) */
            /* (the link gone first: a listener that connects again at once gets a connection closed at the next frame) */
            Conn *gone = conns;
            conns = NULL;
            while (gone) {
                Conn *c = gone;
                gone = c->next;
                c->next = conns, conns = c;   /* (back in the list: conn_drop takes it out) */
                if (c->kind == BNET_IPC) {
                    ipc_closed(c, "the network engine has gone", bnet_result_name(BNET_E_UNAVAILABLE));   /* (drops it) */
                    continue;
                }
                if (c->kind == BNET_WEBSOCKET && c->opened) {
                    JSValue args[4] = {JS_NewUint32(c->m->cx, c->conn), JS_NewInt32(c->m->cx, 1006), JS_NewString(c->m->cx, ""),
                                       JS_NewString(c->m->cx, "the network engine has gone")};
                    modtogether_deliver(c->m, "net-close", 4, args);
                } else {
                    fail(c, BNET_E_UNAVAILABLE, "the network engine has gone");
                }
                conn_drop(c);
            }
            return;
        }
        on_event(&ev);
        bnet_event_free(&ev);
    }
}

void modnet_shutdown(void) {
    if (!ever_opened) return;   /* (no mod used the network: nothing started, nothing to stop) */
    if (link_) bnet_link_close(link_);
    link_ = NULL;
    retry_at = (int64_t)1 << 62;   /* (no link opens after this) */
    if (!bnet_shutdown()) hos_log_at(MODRT_LOG_WARN, "mods' network: the engine's threads did not end within 2 s");
}

void modnet_gone(ModRt *m) {
    for (Conn *c = conns, *next; c; c = next) {
        next = c->next;
        if (c->m != m) continue;
        if (link_) bnet_close(link_, c->conn, 1001, "the mod stopped");
        c->promise = 0;   /* (its promises go with its context) */
        conn_drop(c);
    }
    for (NetMod **pp = &nmods; *pp; pp = &(*pp)->next)
        if ((*pp)->m == m) {
            NetMod *n = *pp;
            if (link_ && n->granted) bnet_grant(link_, n->no, NULL, 0, 0, NULL, 0, NULL, 0);
            *pp = n->next;
            free(n);
            break;
        }
}
