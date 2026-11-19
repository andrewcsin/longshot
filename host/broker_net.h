/* (longshot) Mods' network (Modding API spec 9.4, 12.7): WebSockets and HTTPS made for script mods by the network broker,
   and the link the game talks to it over. host/broker_net.c is the engine (TLS through the system's own library: libcurl,
   loaded at run time, on Linux; WinHTTP on Windows) and its messages; host/modapi/net.c is the game's side (longshot/net:
   the mods' grants, limits and promises). docs/broker-net.md describes the messages and the rules for contributors;
   docs/modding/net.md is the authors' guide.

   The engine holds each mod's granted origins and enforces them itself: the game's side only names a mod by its number
   and a URL, and the engine refuses an origin the mod was not granted, an address on the player's own network without
   net.lan, a redirect to an origin not granted, and anything past the limits. What it checks it checks again, whoever
   asks: a game whose script runtime was taken over can ask, and is refused the same way.

   Where the engine runs:
     - in the broker process (host/broker.c, on the mods/sandbox branch) once that branch and this one are joined: the game,
       confined, has no network of its own; it asks the broker for a channel of its own (a new message type there) and
       the broker serves this engine's messages on it (broker_net_serve);
     - until then, and whenever no broker runs (a game the sandbox does not confine, Windows until it has a broker), on a
       thread of the game process (bnet_link_open's in-process engine), over the same messages.
   JOIN NOTE (mods/sandbox): see docs/broker-net.md#joining-the-sandbox-branch.

   Plain C; every function is safe to call from the game's main thread at any time and never blocks on the network. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- limits (spec 9.4), per mod ---- */
#define BNET_CONNECTIONS 8                  /* open sockets and requests in flight, together */
#define BNET_MESSAGE_MAX (1u << 20)         /* bytes of one WebSocket message, a request's body or a response's body */
#define BNET_RATE (1u << 20)                /* bytes a second, each way */
#define BNET_REDIRECTS 5                    /* a fetch follows at most this many, each checked against the grant again */
#define BNET_URL_MAX 2048u
#define BNET_HEADERS_MAX (16u << 10)        /* a request's or a response's headers, as "name: value\n" lines */
#define BNET_ORIGINS_MAX 64                 /* origins one mod may be granted */
#define BNET_TIMEOUT_MAX_MS 120000u

enum { BNET_FETCH = 0, BNET_WEBSOCKET = 1 };

/* Results (a BNetEvent's result; NetError's reason in the script) */
enum {
    BNET_OK = 0,
    BNET_E_REFUSED = 1,      /* the origin is not one the mod was granted (or not wss:/https:) */
    BNET_E_ADDRESS = 2,      /* the host resolves to a loopback, private or link-local address, and the mod has no net.lan */
    BNET_E_REDIRECT = 3,     /* a redirect to an origin not granted, or too many */
    BNET_E_FAILED = 4,       /* tried, and it failed: DNS, TCP, TLS, the handshake, the server closed */
    BNET_E_TIMEOUT = 5,
    BNET_E_LIMIT = 6,        /* a limit: too many connections, a message or body too big */
    BNET_E_UNAVAILABLE = 7,  /* no engine: no libcurl with WebSocket support on this system, or no broker */
    BNET_E_RESULT_COUNT
};
/* "refused", "address", ... (NetError's reason), "ok" for BNET_OK */
const char *bnet_result_name(int result);

/* ---- the game's link to the engine ---- */

typedef struct BNetLink BNetLink;

/* Whether an engine can run here (libcurl with ws/wss found; WinHTTP's WebSocket on Windows 8 and later). Cheap after the
   first call */
int bnet_available(void);

/* The link: the broker's net channel when a broker runs (after the join), else the in-process engine on a thread of its
   own (started here). NULL when neither can be had (bnet_available() is 0) */
BNetLink *bnet_link_open(void);
/* Every connection closed, the engine's thread joined (in-process) or the channel closed */
void bnet_link_close(BNetLink *l);

/* What one mod may reach: its granted origins ("wss://host[:port]", "https://host[:port]", lower case, as the manifest
   writes them), whether it holds net:* (any origin) and net.lan. n == 0 with any == 0: the mod has none (its connections
   are closed). Replaces what the mod had. 1 sent */
int bnet_grant(BNetLink *l, uint32_t mod, int any, int lan, const char *const *origins, int n);

/* A connection for a mod: conn is the game's number for it (unique while it lives, never 0). kind BNET_FETCH: method
   ("GET"...), headers ("name: value\n" lines, may be NULL), body (may be NULL), timeout_ms (whole request). BNET_WEBSOCKET:
   protocols ("a, b", may be NULL), timeout_ms (the handshake). 1 sent; the answer is a BNET_EV_OPENED event */
int bnet_open(BNetLink *l, uint32_t mod, uint32_t conn, int kind, const char *url, const char *method, const char *headers,
              const char *protocols, const uint8_t *body, size_t body_len, uint32_t timeout_ms);
/* A WebSocket message (binary or text: text is UTF-8 the game checked): 1 sent (queued by the engine, in order) */
int bnet_send(BNetLink *l, uint32_t conn, int binary, const uint8_t *data, size_t n);
/* Closes a connection (a WebSocket with code and reason; a fetch is abandoned). A BNET_EV_CLOSED follows */
int bnet_close(BNetLink *l, uint32_t conn, int code, const char *reason);

enum {
    BNET_EV_OPENED = 1,   /* result; a fetch: status, url (after redirects), headers; a WebSocket: protocol, url */
    BNET_EV_DATA = 2,     /* a WebSocket message (binary or not), or a fetch's whole body (once, before CLOSED) */
    BNET_EV_CLOSED = 3,   /* the end: result (BNET_OK for a clean end), code and reason (a WebSocket's close) */
};
typedef struct {
    int type;              /* BNET_EV_* */
    uint32_t conn;
    int result;            /* BNET_OK or BNET_E_* */
    int status;            /* (OPENED, fetch) the HTTP status */
    int code;              /* (CLOSED, WebSocket) the close code; 1006 when it was not closed cleanly */
    int binary;            /* (DATA) a binary message */
    char *url;             /* (OPENED) malloc'd, or NULL */
    char *headers;         /* (OPENED, fetch) "name: value\n" lines, names in lower case; malloc'd, or NULL */
    char *protocol;        /* (OPENED, WebSocket) the protocol the server chose; malloc'd, or NULL */
    char *reason;          /* (CLOSED) the close reason, or what failed, for the log and NetError's message; malloc'd, or NULL */
    uint8_t *data;         /* (DATA) malloc'd */
    size_t len;
} BNetEvent;
/* The next event from the engine, without waiting: 1 (free it with bnet_event_free), 0 none now, -1 the engine has gone */
int bnet_poll(BNetLink *l, BNetEvent *ev);
void bnet_event_free(BNetEvent *ev);

/* ---- the rules, plain functions (the engine's and the tests') ---- */

/* An origin of a URL: "wss://host[:port]" or "https://host[:port]" (the scheme and host lower-cased, the default port
   dropped), the rest of the URL after it in *rest. 1, or 0 when the URL is not wss:/https: or not well formed (no
   userinfo, no spaces or control characters, a host of letters, digits, '-' and '.', or a bracketed IPv6 literal) */
int bnet_origin_of(const char *url, char *origin, size_t cap, const char **rest);
/* Whether a URL's origin is one of origins (or any): 1, 0 */
int bnet_origin_granted(const char *url, int any, const char *const *origins, int n);
/* Whether an address (AF_INET's 4 bytes or AF_INET6's 16) is one only net.lan reaches: loopback, private (10/8,
   172.16/12, 192.168/16, 100.64/10, fc00::/7), link-local (169.254/16, fe80::/10), unspecified, multicast, broadcast,
   and IPv4 inside IPv6 (::ffff:a.b.c.d, 64:ff9b::/96) by the IPv4 rule. 1 such an address */
int bnet_address_local(int family, const uint8_t *addr);

/* The URL a redirect's Location names (absolute, "//host/...", "/path", or relative to base): 1, or 0 when it does not fit */
int bnet_url_join(const char *base, const char *loc, char *out, size_t cap);
/* A request's headers ("name: value\n" lines) a mod may set: token names, values without control characters, and none of
   the network's own (host, content-length, transfer-encoding, connection, upgrade, te, trailer, expect, keep-alive,
   proxy-*, sec-websocket-*). 1, or 0 with why */
int bnet_headers_ok(const char *headers, char *why, size_t cap);
/* A fetch's method (GET, HEAD, POST, PUT, PATCH, DELETE; n == 0 is GET), and that GET and HEAD carry no body: 1 */
int bnet_method_ok(const char *method, size_t n, int has_body);

/* ---- the engine's side, for the broker (after the join) ---- */

/* Serves the engine's messages on a channel (a SOCK_SEQPACKET socket the broker made for the game) until it closes.
   Linux only; returns when the peer has gone */
int broker_net_serve(int fd);
#ifdef __linux__
/* (the game, after the join) a link over the broker's net channel fd (taken: closed with the link) */
BNetLink *bnet_link_from_fd(int fd);
#endif

#ifdef __cplusplus
}
#endif
