// Co-op's path layer: for each other player in the room, whether a direct UDP path between the two games can be found, and
// the exchange that finds it. The session (coop.c) owns one while coop_direct is not off and it is in a room; nothing else
// does. docs/coop.md ("Direct connections") is the description; coop_proto.h has the PATH message.
//
// What it does, per member this player accepted (the session says which, bound to the member's current session): says HELLO
// through the relay and hears the member's; opens an ICE agent for the pair (coop_ice.h: the lower member's is the controlling
// one); sends the agent's credentials and candidates in PATH messages through the relay and gives the agent the member's;
// when the agent says a pair works, sends a PROBE over it and waits for the ECHO; then the pair is DIRECT. In probe mode that
// is all: the result is logged and counted and every game message still goes through the relay. In mode on the session asks
// coop_paths_route where a message to a member goes: over the pair while it is DIRECT, over the pair and through the relay
// while it is SUSPECT (nothing from the member for suspect_ms: either route may be the one that works, and the receiver takes
// the first copy), through the relay otherwise. A DIRECT pair that hears nothing for silence_ms, a pair that finds nothing in
// give_up_ms, or that ICE fails, is closed and tried again after 10, 30, 60, 120 and 120 s, then not until the roster changes; a pair that
// then stays DIRECT (not suspect) for healthy_ms forgets the attempts that failed before, so the count is of failures in a row.
// Consent withdrawn, a member gone, a new session of it or of this player closes the agent at once. Candidates are offered to
// and taken from accepted members only, loopback, link-local, unspecified and multicast addresses are never taken (nor sent),
// and nothing here logs an address. With coop_portmap on the session (coop.c) asks the router to map the one port the agents' socket
// is bound to (coop_paths_local_port) and hands the answer back as one more candidate for the pairs (coop_paths_offer).
//
// The public STUN fallback (public_stun): the STUN server the agents are given (the relay's own address by default) tells each its
// server-reflexive address, and a game whose relay is on its own network, or on the other side of a VPN, hears a private one (10/8,
// 172.16/12, 192.168/16, 100.64/10, link-local, loopback), which no player outside that network can send a check to. When an agent
// reports one and public_stun lists servers, the layer opens one more agent, bound to the same socket (so its answer is what the
// internet sees of that port), with the first listed server as its STUN server, and offers the server-reflexive address that
// agent learns as one more candidate to every pair on that socket, as the router's mapping is. A server that does not answer
// within stun_ms (a name lookup included) is followed by the next; the last gone, nothing more is asked for that socket. The
// private address stays among the candidates (a player on the same network still needs it), nothing but the server's answer is
// taken from the extra agent, only an IPv4 answer that is public is offered, and the log says that a public server was asked and
// which one answered (never an address). The names are looked up off the session's thread (coop_net_resolve_later).
//
// Threads: everything but the sink the ICE backend calls and coop_paths_info runs on the session's thread.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "coop_ice.h"
#include "coop_proto.h"

enum { COOP_DIRECT_OFF = 0, COOP_DIRECT_PROBE = 1, COOP_DIRECT_ON = 2 };   // the coop_direct setting
enum { COOP_PATH_RELAY = 0, COOP_PATH_GATHER, COOP_PATH_CHECK, COOP_PATH_DIRECT, COOP_PATH_WAIT, COOP_PATH_SUSPECT };   // a pair's state
enum { COOP_ROUTE_RELAY = 0, COOP_ROUTE_DIRECT = 1, COOP_ROUTE_BOTH = 2 };   // where a message to a member goes (coop_paths_route)
enum { COOP_PATH_PUBLIC_STUN_MAX = 4 };

typedef struct {
    char host[64];             // a name or a numeric IPv4 address
    uint16_t port;             // 0: 3478
    char label[40];            // what the log calls it when it answered: a name, or its place in the list; never an address
} CoopPathStun;

typedef struct {
    int mode;                  // COOP_DIRECT_*; off makes no paths object at all
    const CoopIceOps *ice;
    CoopIceCfg cfg;            // given to every agent
    int no_lan;                // 1: this game's host candidates (LAN, VPN) are not offered
    int loopback;              // tests: loopback addresses are taken and offered
    unsigned drop_pct;         // tests: this share of the datagrams that arrive on a pair is thrown away
    CoopPathStun public_stun[COOP_PATH_PUBLIC_STUN_MAX];   // the fallback's servers, asked in this order; n_public_stun 0: no fallback
    unsigned n_public_stun;
    int (*resolve)(const char *host, uint16_t port, uint8_t ip[4]);   // the fallback's name lookup, IPv4 only: 1 and the address, -1 not found (or not IPv4), 0 still asking (NULL: coop_net_resolve_later); tests
    // milliseconds, 0 for the default (the first four are made shorter by tests)
    uint32_t hello_ms;         // HELLO again: 1, 1, 1, 2, 2, 4, 8 times this, then 30 times (1000)
    uint32_t cand_ms;          // candidates again while the pair is not direct (2000)
    uint32_t give_up_ms;       // no pair in this long since both HELLOs were through (20000)
    uint32_t suspect_ms;       // a direct pair with no datagram from the member this long is suspect (1500)
    uint32_t silence_ms;       // a direct pair with no datagram from the member this long is lost (4000)
    uint32_t probe_ms;         // a PROBE this often on a direct pair (500); this often / 8 while waiting for the first ECHO
    uint32_t wait_ms;          // the first wait after a failed attempt; the next ones 3, 6, 12 and 12 times it (10000)
    uint32_t healthy_ms;       // a pair direct and not suspect this long forgets its failed attempts (60000)
    uint32_t stun_ms;          // a public STUN server has this long, its name lookup included, to answer before the next is asked (4000)
} CoopPathParams;

typedef struct {
    int state;                 // COOP_PATH_*
    int skip;                  // the member's relay runs on its PC: that hop is already one hop, no pair is made
    uint8_t attempt;
    char pair[16];             // "host/host", "host/prflx" ... once the agent chose a pair
    uint32_t direct_ms;        // from both HELLOs being through to the first ECHO; 0 until direct
    unsigned failures;         // attempts that failed since the roster last changed
    unsigned tx_path, rx_path;       // PATH messages sent and taken
    unsigned tx_direct, rx_direct;   // datagrams sent over, and taken from, the pair
    unsigned dropped;          // PATH messages refused: no consent, another session or attempt, a refused candidate, the wrong route
    unsigned path_dups;        // game datagrams that came by both routes (the relay's and the pair's): the second is counted here, not as lost
    unsigned limited;          // datagrams of the pair thrown away: over the member's budget, or the test's drop
} CoopPathInfo;

typedef struct CoopPaths CoopPaths;

typedef struct {
    void *user;
    // 1 and the member's session in the roster when this player accepted the member (or its presence), the member is in the
    // roster and not away; 0 otherwise. Asked again at every send.
    int (*consent)(void *user, int member, uint64_t *session);
    // A PATH message (the bytes after the kind) to member, sealed and sent by the session: through the relay (direct 0), or over
    // the pair (direct 1, as a datagram the session hands to coop_paths_send_direct). 1 when sent.
    int (*send)(void *user, int member, int direct, const uint8_t *msg, size_t n);
    // A datagram that arrived over member's pair, for the session to check and open. 1 when it was a message of that member.
    int (*deliver)(void *user, int member, const uint8_t *datagram, size_t n);
    void (*log)(void *user, const char *line);   // a line for the log, never with an address in it
} CoopPathHost;

// NULL when p->mode is off, p->ice is NULL or memory ran out.
CoopPaths *coop_paths_new(const CoopPathParams *p, const CoopPathHost *host);
void coop_paths_free(CoopPaths *paths);   // closes every agent
// A join: this player's member id and session, and whether its relay runs on its PC. Every pair is forgotten and its agent closed.
void coop_paths_start(CoopPaths *paths, int self, uint64_t self_session, int hosts_relay);
// Timers, what the ICE backend queued, the exchange. Cheap when nothing is going on.
void coop_paths_step(CoopPaths *paths, uint64_t now_ms);
// A PATH message from member that opened, over the relay (via_direct 0) or a pair (1). 1 when it was taken.
int coop_paths_message(CoopPaths *paths, int from, int via_direct, const uint8_t *msg, size_t n, uint64_t now_ms);
int coop_paths_send_direct(CoopPaths *paths, int member, const void *datagram, size_t n);   // 1 when the pair took it
int coop_paths_route(const CoopPaths *paths, int member);   // COOP_ROUTE_*: where a game datagram to member goes (on mode only, else the relay)
int coop_paths_duplicate(CoopPaths *paths, int member);   // a datagram of member came by both routes: counted for the pair; 0 when it is relay-only
int coop_paths_info(CoopPaths *paths, int member, CoopPathInfo *out);   // any thread; 0 for a member that is not 1..8
// The local UDP port of the one socket this game's agents are bound to (libjuice's MUX mode: every agent of a game shares it), from the
// first host candidate of the first agent opened since there were none: 0 with no agent, and until that candidate has come. The next
// agents after the last one closed may be bound to another port of the range. Session thread; for the router mapping (coop_portmap.h).
uint16_t coop_paths_local_port(CoopPaths *paths);
// The router's mapping of local_port (coop.c asks the gateway when coop_portmap is on): the public IPv4 address and port the router
// maps it to, offered in the candidates of every pair on that port as one more server-reflexive candidate, and taken back from the pairs
// that have it when called again (ip NULL: the mapping is gone, or another address replaces it). The STUN server's answer is the same
// candidate when the router maps outgoing datagrams as it mapped the port, and then there is still only one. Session thread.
void coop_paths_offer(CoopPaths *paths, uint16_t local_port, const uint8_t ip[4], uint16_t port);

// What the session (coop.c) calls of the path layer, as a table: the many fixtures that compile coop.c alone link without this
// layer, and a game or a test that does not register one has no direct paths. host/hos_main.c registers coop_path_ops with
// coop_set_direct (coop.h).
typedef struct CoopPathOps {
    CoopPaths *(*create)(const CoopPathParams *p, const CoopPathHost *host);
    void (*destroy)(CoopPaths *paths);
    void (*start)(CoopPaths *paths, int self, uint64_t self_session, int hosts_relay);
    void (*step)(CoopPaths *paths, uint64_t now_ms);
    int (*message)(CoopPaths *paths, int from, int via_direct, const uint8_t *msg, size_t n, uint64_t now_ms);
    int (*send_direct)(CoopPaths *paths, int member, const void *datagram, size_t n);
    int (*route)(const CoopPaths *paths, int member);
    int (*duplicate)(CoopPaths *paths, int member);
    int (*info)(CoopPaths *paths, int member, CoopPathInfo *out);
    uint16_t (*local_port)(CoopPaths *paths);
    void (*offer)(CoopPaths *paths, uint16_t local_port, const uint8_t ip[4], uint16_t port);
} CoopPathOps;
extern const CoopPathOps coop_path_ops;   // coop_path.c
