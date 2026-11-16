// Co-op's path layer (coop_path.h): one pair per other member, the exchange that finds a direct UDP path with it, and the
// timers. Everything runs on the session's thread but the sink the ICE backend calls: that only queues (fixed rings behind
// one lock that is never held while calling the backend or the session), and the next step takes it.
#include "coop_path.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"

enum { MEMBERS = COOP_MAX_MEMBERS, EV_SLOTS = 64, DATA_SLOTS = 64, MAX_FAILURES = 5, MAX_ATTEMPT = 250, RECENT_TOKENS = 8, MEMBER_BITS = 4 };
enum { D_HELLO = 1000, D_CAND = 2000, D_GIVE_UP = 20000, D_SUSPECT = 1500, D_SILENCE = 4000, D_PROBE = 500, D_WAIT = 10000, D_STUN = 4000 };
enum { EV_CAND = 1, EV_DONE, EV_STATE };
enum { HELLO_STEADY = 30 };   // after the seventh HELLO, one every 30 hello_ms
// A pair can go suspect and direct again as often as the member's datagrams stop and come back, which is the one change of state
// that repeats without a wait: at most FLAP_LOG_MAX lines of it for a pair in FLAP_LOG_MS, then one that says the rest are not logged.
enum { FLAP_LOG_MAX = 6, FLAP_LOG_MS = 60000 };

// The budgets of a member's datagrams and messages, the relay's own per-member limits (docs/coop.md): 480 copies and 256 KiB
// a second, a burst of twice that; PATH messages are few: 16 a second, a burst of 32
#define PKT_RATE 480.0
#define BYTE_RATE 262144.0
#define PATH_RATE 16.0

typedef struct {
    double tokens;
    uint64_t at;
    int started;
} Bucket;

typedef struct {
    uint32_t tag;
    uint8_t kind;
    int state;
    CoopCand cand;
} Ev;
typedef struct {
    uint32_t tag;
    uint16_t n;
    uint8_t bytes[COOP_MAX_DGRAM];
} DataSlot;

typedef struct {
    int state;
    int skip;                         // the member's relay runs on its PC
    uint8_t attempt;
    uint64_t peer_session, last_session;   // the member's session this pair is for; the last one it had (consent came back)
    unsigned failures;
    // the handshake of this attempt
    int hello_in, hello_reply;
    unsigned hello_sent;
    uint64_t hello_at, began_at, wait_until;
    // the agent
    CoopIce *ice;
    uint32_t tag;
    int controlling, have_peer, ice_state;
    char ufrag[8], pwd[32], peer_ufrag[8], peer_pwd[32];
    CoopCand local[COOP_PATH_MAX_CANDS], remote[COOP_PATH_MAX_CANDS];
    int n_local, n_remote, local_done, dirty;
    uint64_t cand_at;
    // the probe
    uint32_t token;
    uint64_t probe_at, last_rx, last_echo, direct_at, flap_from;   // last_rx: anything from the member; last_echo: its ECHO of a PROBE of ours (our way to it works)
    unsigned flap_n, path_dups;
    uint32_t direct_ms;
    char sel[16];
    unsigned tx_path, rx_path, tx_direct, rx_direct, dropped, limited;
    Bucket pk, by, path;
} Pair;
enum { D_HEALTHY = 60000 };   // a pair that stays direct (not suspect) this long has its failed attempts forgotten (healthy_ms): see fail() and step_pair()

// The public STUN fallback (coop_path.h): one asking for each socket, the state kept per socket (the last agent closing sets it back to idle)
enum { FB_IDLE = 0, FB_ASK, FB_HAVE, FB_FAILED };
typedef struct {
    int state;                   // FB_*
    unsigned server;             // the server whose turn it is: its name is looked up, then it is asked (an index of CoopPathParams.public_stun)
    uint64_t turn_at, asked_at;  // when that turn began, and when the question was put
    CoopIce *ice;                // the extra agent while one is asking; its tag has no member in it (the member bits are 0)
    uint32_t tag;
    int got, over;               // that agent has heard a public IPv4 address (cand), or has ended its gathering
    CoopCand cand;               // the answer once FB_HAVE: one more candidate for every pair on for_port
    uint16_t for_port;
} Fallback;

struct CoopPaths {
    CoopPathParams p;
    CoopPathHost h;
    CoopIceSink sink;
    int self, hosts_relay;
    int agents;                       // agents open now: the game's ICE socket (one for all of them) exists while there is one
    uint16_t port;                    // that socket's local port: the first host candidate of the first agent since there were none (0: none yet)
    CoopCand mapped;                  // the router's mapping of mapped_for (coop_paths_offer): one more candidate for the pairs on that port
    uint16_t mapped_for;
    int mapped_ok;
    Fallback fb;
    uint64_t self_session;
    uint32_t serial;
    uint64_t rng;
    Pair pair[MEMBERS + 1];
    CoopLock ring_lock;
    Ev ev[EV_SLOTS];
    unsigned ev_head, ev_tail, d_head, d_tail;
    DataSlot *data;
    DataSlot taken;   // the one being handled, copied out of the ring
    unsigned ring_lost[MEMBERS + 1];   // datagrams the ring had no room for, by member (ring_lock)
    CoopLock info_lock;
    CoopPathInfo pub[MEMBERS + 1];
};

static uint32_t ms_or(uint32_t v, uint32_t otherwise) { return v ? v : otherwise; }

// Milliseconds from then to now; 0 when then is the later. A time stored for a pair is not always older than the now of the step that reads
// it: the session reads its own clock again for each datagram of a pair that it takes (host/coop.c path_deliver), and takes them while the
// layer drains its queue, inside a step whose now was read before, so an ECHO taken in that step has a time a millisecond or more after the
// step's. The unsigned difference of the two is then a silence of 584 million years: the pair that has just been answered goes suspect (and
// logs "has not answered ... for 1.5 s", the limit and not what was measured) until the member's next datagram brings it back.
static uint64_t since(uint64_t now, uint64_t then) { return now > then ? now - then : 0; }

static uint32_t rnd32(CoopPaths *P) {
    P->rng ^= P->rng >> 12, P->rng ^= P->rng << 25, P->rng ^= P->rng >> 27;
    return (uint32_t)((P->rng * 0x2545F4914F6CDD1Dull) >> 32);
}

static int take(Bucket *b, double n, double rate, uint64_t now) {
    const double burst = rate * 2;
    if (!b->started) b->started = 1, b->tokens = burst, b->at = now;
    if (now > b->at) {
        b->tokens += (double)(now - b->at) / 1000.0 * rate;
        if (b->tokens > burst) b->tokens = burst;
        b->at = now;
    }
    if (b->tokens < n) return 0;
    b->tokens -= n;
    return 1;
}

static void say(CoopPaths *P, const char *fmt, ...) {
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (P->h.log) P->h.log(P->h.user, line);
}

// The lines for a pair that goes suspect and comes back (see FLAP_LOG_MAX); text: what the line says after "path to member N: "
static void flap_say(CoopPaths *P, int m, Pair *pr, uint64_t now, const char *text) {
    if (since(now, pr->flap_from) >= FLAP_LOG_MS) pr->flap_from = now, pr->flap_n = 0;
    if (pr->flap_n > FLAP_LOG_MAX) return;
    if (++pr->flap_n > FLAP_LOG_MAX) say(P, "path to member %d: it keeps going quiet and coming back; that is not logged again for a minute", m);
    else say(P, "path to member %d: %s", m, text);
}

// ---- the sink: the ICE backend's threads

static void ev_push(CoopPaths *P, const Ev *e) {
    coop_lock(&P->ring_lock);
    const unsigned next = (P->ev_head + 1) % EV_SLOTS;
    if (next != P->ev_tail) P->ev[P->ev_head] = *e, P->ev_head = next;
    coop_unlock(&P->ring_lock);
}
static void sink_candidate(void *user, uint32_t tag, const CoopCand *c) {
    Ev e = {.tag = tag, .kind = EV_CAND, .cand = *c};
    ev_push(user, &e);
}
static void sink_done(void *user, uint32_t tag) {
    Ev e = {.tag = tag, .kind = EV_DONE};
    ev_push(user, &e);
}
static void sink_state(void *user, uint32_t tag, int state) {
    Ev e = {.tag = tag, .kind = EV_STATE, .state = state};
    ev_push(user, &e);
}
static void sink_data(void *user, uint32_t tag, const uint8_t *bytes, size_t n) {
    CoopPaths *P = user;
    if (n > COOP_MAX_DGRAM) return;
    coop_lock(&P->ring_lock);
    const unsigned next = (P->d_head + 1) % DATA_SLOTS;
    if (next != P->d_tail) {
        DataSlot *s = &P->data[P->d_head];
        s->tag = tag, s->n = (uint16_t)n;
        memcpy(s->bytes, bytes, n);
        P->d_head = next;
    } else if ((tag & ((1u << MEMBER_BITS) - 1)) <= MEMBERS) {
        P->ring_lost[tag & ((1u << MEMBER_BITS) - 1)]++;
    }
    coop_unlock(&P->ring_lock);
}

// ---- addresses

// An address no player should send another: nothing a router can route to this game, or a different meaning on every PC.
static int addr_ok(const CoopCand *c, int loopback) {
    if (c->family == 4) {
        if (c->ip[0] == 0 || c->ip[0] >= 224) return 0;   // this network, multicast, reserved, broadcast
        if (c->ip[0] == 127) return loopback;
        return !(c->ip[0] == 169 && c->ip[1] == 254);     // link-local
    }
    int zero = 1, mapped = c->ip[10] == 0xff && c->ip[11] == 0xff;
    for (int i = 0; i < 10; i++) mapped &= c->ip[i] == 0;
    for (int i = 0; i < 15; i++) zero &= c->ip[i] == 0;
    if (zero && c->ip[15] == 0) return 0;      // ::
    if (zero && c->ip[15] == 1) return loopback;   // ::1
    if (mapped) return 0;                      // an IPv4 address must say so
    if (c->ip[0] == 0xff) return 0;            // multicast
    return !(c->ip[0] == 0xfe && (c->ip[1] & 0xc0) == 0x80);   // link-local
}

static int cand_eq(const CoopCand *a, const CoopCand *b) {
    return a->type == b->type && a->family == b->family && a->port == b->port && !memcmp(a->ip, b->ip, 16);
}

// The game's ICE socket exists while an agent is open (a pair's, or the fallback's extra one): the last agent closing ends it, the next may
// be bound to another port, and the fallback's answer was for the socket that is gone
static void agent_down(CoopPaths *P) {
    if (P->agents && !--P->agents) P->port = 0, P->fb.state = FB_IDLE, P->fb.server = 0, P->fb.got = P->fb.over = 0;
}

// ---- sending

static int send_msg(CoopPaths *P, int member, Pair *pr, CoopPathMsg *m, int direct) {
    uint8_t b[COOP_MAX_MESSAGE];
    m->sender = P->self_session, m->receiver = pr->peer_session;
    const size_t n = coop_path_pack(b, sizeof b, m);
    if (!n || !P->h.send(P->h.user, member, direct, b, n)) return 0;
    if (!direct) pr->tx_path++;
    return 1;
}

static void send_hello(CoopPaths *P, int m, Pair *pr, uint64_t now) {
    CoopPathMsg h = {.op = COOP_PATH_HELLO, .flags = (uint8_t)(COOP_PATH_F_DIRECT | (P->hosts_relay ? COOP_PATH_F_HOSTS_RELAY : 0)), .attempt = pr->attempt};
    send_msg(P, m, pr, &h, 0);
    pr->hello_sent++;
    pr->hello_at = now;
}

static void send_candidates(CoopPaths *P, int m, Pair *pr, uint64_t now) {
    CoopPathMsg c = {.op = COOP_PATH_CANDIDATES, .attempt = pr->attempt, .done = (uint8_t)pr->local_done, .n = (uint8_t)pr->n_local};
    memcpy(c.ufrag, pr->ufrag, sizeof c.ufrag), memcpy(c.pwd, pr->pwd, sizeof c.pwd);
    c.ufrag[COOP_PATH_UFRAG] = 0, c.pwd[COOP_PATH_PWD] = 0;
    memcpy(c.cand, pr->local, sizeof(CoopCand) * (size_t)pr->n_local);
    send_msg(P, m, pr, &c, 0);
    pr->dirty = 0;
    pr->cand_at = now;
}

static void send_probe(CoopPaths *P, int m, Pair *pr, uint32_t token, int echo) {
    CoopPathMsg p = {.op = echo ? COOP_PATH_ECHO : COOP_PATH_PROBE, .attempt = pr->attempt, .token = token};
    send_msg(P, m, pr, &p, 1);
}

// ---- a pair's life

// A datagram of the member came over the pair: the silence starts again. A pair that was suspect is direct again when it works both
// ways: the member was heard and has answered a PROBE of ours, each within suspect_ms.
static void heard(CoopPaths *P, int m, Pair *pr, uint64_t now) {
    pr->last_rx = now;
    if (pr->state != COOP_PATH_SUSPECT) return;
    const uint64_t limit = ms_or(P->p.suspect_ms, D_SUSPECT);
    if (since(now, pr->last_rx) > limit || since(now, pr->last_echo) > limit) return;
    pr->state = COOP_PATH_DIRECT, pr->direct_at = now;   // (direct_at: since when it has been direct and not suspect)
    flap_say(P, m, pr, now, "direct again");
}

static void teardown(CoopPaths *P, Pair *pr) {
    if (pr->ice) {
        P->p.ice->close(pr->ice);
        agent_down(P);
    }
    pr->ice = NULL, pr->tag = 0, pr->controlling = pr->have_peer = pr->ice_state = 0;
    pr->n_local = pr->n_remote = pr->local_done = pr->dirty = 0;
    pr->cand_at = pr->probe_at = pr->last_rx = pr->last_echo = pr->direct_at = 0;
    pr->direct_ms = 0;
    pr->sel[0] = 0;
}

// A new attempt, or none: the handshake forgotten
static void clear_handshake(Pair *pr) {
    pr->hello_in = pr->hello_reply = 0;
    pr->hello_sent = 0;
    pr->hello_at = pr->began_at = 0;
}

static unsigned wait_for(CoopPaths *P, unsigned failures) {
    static const unsigned mult[MAX_FAILURES] = {1, 3, 6, 12, 12};
    return ms_or(P->p.wait_ms, D_WAIT) * mult[failures - 1];
}

// The attempt failed: the agent is closed, the member told (unless it told us), and the pair waits for the next attempt
static void fail(CoopPaths *P, int m, Pair *pr, uint64_t now, const char *why, int tell) {
    teardown(P, pr);
    if (tell) {
        CoopPathMsg c = {.op = COOP_PATH_CLOSE, .attempt = pr->attempt};
        send_msg(P, m, pr, &c, 0);
    }
    pr->failures++;
    pr->state = COOP_PATH_WAIT;
    pr->wait_until = pr->failures >= MAX_FAILURES || pr->attempt >= MAX_ATTEMPT ? UINT64_MAX : now + wait_for(P, pr->failures);
    say(P, "path to member %d: no direct path (%s); the relay carries it", m, why);
}

static void restart(CoopPaths *P, int m, Pair *pr) {
    pr->attempt++;
    clear_handshake(pr);
    pr->state = COOP_PATH_RELAY;
    say(P, "path to member %d: trying again (attempt %u)", m, (unsigned)pr->attempt);
}

// The member's attempt is newer than ours: take it
static void adopt(CoopPaths *P, int m, Pair *pr, uint8_t attempt) {
    if (pr->state != COOP_PATH_RELAY || pr->ice) say(P, "path to member %d: the other player began attempt %u; the relay carries it until that one works", m, (unsigned)attempt);
    teardown(P, pr);
    clear_handshake(pr);
    pr->attempt = attempt;
    pr->state = COOP_PATH_RELAY;
}

static void reset_pair(CoopPaths *P, Pair *pr) {
    teardown(P, pr);
    memset(pr, 0, sizeof *pr);
    pr->attempt = 1;
}

static int open_agent(CoopPaths *P, int m, Pair *pr, uint64_t now, int controlling, const char *ru, const char *rp) {
    P->serial = (P->serial + 1) & 0x0FFFFFFFu;
    pr->tag = P->serial << MEMBER_BITS | (uint32_t)m;
    pr->ice = P->p.ice->open(&P->p.cfg, &P->sink, pr->tag, controlling, ru, rp, pr->ufrag, pr->pwd);
    if (!pr->ice) {
        pr->tag = 0;
        fail(P, m, pr, now, "cannot start ICE", 1);
        return 0;
    }
    P->agents++;
    pr->controlling = controlling, pr->dirty = 1, pr->cand_at = 0;
    pr->token = rnd32(P);
    P->p.ice->gather(pr->ice);
    return 1;
}

// A pair found with no consent, or no more of it: the agent closed at once; attempt + 1 when it comes back
static void withdraw(CoopPaths *P, int m, Pair *pr) {
    if (pr->state != COOP_PATH_RELAY || pr->ice) say(P, "path to member %d: closed, the member is no longer accepted or is not there; the relay carries it", m);
    teardown(P, pr);
    clear_handshake(pr);
    if (pr->attempt < MAX_ATTEMPT) pr->attempt++;
    pr->state = COOP_PATH_RELAY;
    pr->peer_session = 0;
}

// The pair of a member this player accepted, in step with the member's session; NULL without consent
static Pair *sync_pair(CoopPaths *P, int m) {
    Pair *pr = &P->pair[m];
    uint64_t session = 0;
    if (!P->h.consent(P->h.user, m, &session) || !session) {
        if (pr->peer_session) withdraw(P, m, pr);
        return NULL;
    }
    if (pr->peer_session && pr->peer_session != session) {
        if (pr->state != COOP_PATH_RELAY || pr->ice) say(P, "path to member %d: closed, the member joined again; the relay carries it", m);
        reset_pair(P, pr);
    }
    if (!pr->peer_session) {
        if (pr->last_session != session) {   // another session of the member than the last: a new beginning
            const unsigned dropped = pr->dropped;
            reset_pair(P, pr);
            pr->dropped = dropped;
        }
        pr->peer_session = pr->last_session = session;
        if (!pr->attempt) pr->attempt = 1;
    }
    return pr;
}

static void local_add(CoopPaths *P, Pair *pr, const CoopCand *c) {
    if (!addr_ok(c, P->p.loopback) || (c->type == COOP_CAND_HOST && P->p.no_lan) || pr->n_local >= COOP_PATH_MAX_CANDS) return;
    for (int i = 0; i < pr->n_local; i++)
        if (cand_eq(&pr->local[i], c)) return;
    pr->local[pr->n_local++] = *c;
    pr->dirty = 1;
}

// A candidate of this game that no pair's agent reported, as one more server-reflexive candidate: the router's mapping of this game's ICE
// port (coop_paths_offer), or the address a public STUN server heard it at (the fallback): what a member can send a check to without this PC
// having sent it anything first. A full list gives up its last host candidate for it.
static void offer_extra(CoopPaths *P, Pair *pr, const CoopCand *c) {
    (void)P;
    for (int i = 0; i < pr->n_local; i++)
        if (cand_eq(&pr->local[i], c)) return;
    if (pr->n_local >= COOP_PATH_MAX_CANDS) {
        int k = pr->n_local - 1;
        while (k >= 0 && pr->local[k].type != COOP_CAND_HOST) k--;
        if (k < 0) return;
        memmove(&pr->local[k], &pr->local[k + 1], sizeof(CoopCand) * (size_t)(pr->n_local - 1 - k));
        pr->n_local--;
    }
    pr->local[pr->n_local++] = *c;
    pr->dirty = 1;
}

// ---- the public STUN fallback

// An IPv4 address no player outside this network can send a check to: this network, private (RFC 1918), shared (RFC 6598: a carrier's NAT),
// loopback, link-local, multicast and reserved
static int private4(const uint8_t *a) {
    return a[0] == 0 || a[0] == 10 || a[0] == 127 || a[0] >= 224 || (a[0] == 100 && (a[1] & 0xc0) == 64) || (a[0] == 169 && a[1] == 254) ||
           (a[0] == 172 && (a[1] & 0xf0) == 16) || (a[0] == 192 && a[1] == 168);
}

static void fallback_close(CoopPaths *P) {
    if (!P->fb.ice) return;
    P->p.ice->close(P->fb.ice);
    P->fb.ice = NULL, P->fb.tag = 0, P->fb.got = P->fb.over = 0;
    agent_down(P);
}

// A pair's agent heard a private address from the STUN server it was given: a public server is asked, once for this socket
static void fallback_start(CoopPaths *P, uint64_t now) {
    P->fb.state = FB_ASK, P->fb.server = 0, P->fb.turn_at = now;
    say(P, "direct paths: the STUN server saw a private address of this PC; asking a public STUN server for the one the internet sees");
}

// What the extra agent says: its first public IPv4 server-reflexive address is the answer; nothing else it gathers is used, and the end of
// its gathering with no such address is no answer
static void fallback_event(CoopPaths *P, const Ev *e) {
    if (!P->fb.ice || P->fb.tag != e->tag) return;   // an agent that is closed, or never was
    if (e->kind == EV_CAND) {
        if (!P->fb.got && e->cand.type == COOP_CAND_SRFLX && e->cand.family == 4 && !private4(e->cand.ip) && addr_ok(&e->cand, P->p.loopback))
            P->fb.cand = e->cand, P->fb.got = 1;
    } else if (e->kind == EV_DONE) {
        P->fb.over = 1;
    }
}

// This server gave nothing: the next one's turn, or the end of the asking
static void fallback_next(CoopPaths *P, uint64_t now) {
    fallback_close(P);
    if (++P->fb.server >= P->p.n_public_stun) {
        P->fb.state = FB_FAILED;
        say(P, "direct paths: no public STUN server answered; only the addresses already offered are");
        return;
    }
    P->fb.turn_at = now;
}

// The fallback's name lookup when the parameters name none: coop_net's, which never makes this thread wait. The servers are asked over IPv4, so a
// name that has only an IPv6 address is not found.
static int resolve_default(const char *host, uint16_t port, uint8_t ip[4]) {
    CoopAddr a;
    const int r = coop_net_resolve_later(host, port, &a);
    if (r <= 0) return r;
    int v4 = a.ip[10] == 0xff && a.ip[11] == 0xff;
    for (int i = 0; i < 10; i++) v4 &= a.ip[i] == 0;
    if (!v4) return -1;
    memcpy(ip, a.ip + 12, 4);
    return 1;
}

static void fallback_step(CoopPaths *P, uint64_t now) {
    if (P->fb.state != FB_ASK) return;
    const uint32_t limit = ms_or(P->p.stun_ms, D_STUN);
    if (P->fb.ice) {
        if (P->fb.got) {
            const CoopCand cand = P->fb.cand;
            char label[sizeof P->p.public_stun[0].label];
            snprintf(label, sizeof label, "%s", P->p.public_stun[P->fb.server].label);
            fallback_close(P);
            if (P->agents) {   // (with the last agent closed there is no socket, and an answer for it is of no use)
                P->fb.state = FB_HAVE, P->fb.cand = cand, P->fb.for_port = P->port;
                say(P, "direct paths: public STUN server %s answered; its answer is offered to the members this player accepted", label);
            }
        } else if (P->fb.over || since(now, P->fb.asked_at) >= limit) {
            fallback_next(P, now);
        }
        return;
    }
    const CoopPathStun *s = &P->p.public_stun[P->fb.server];
    uint8_t ip[4] = {0};
    const int r = (P->p.resolve ? P->p.resolve : resolve_default)(s->host, s->port ? s->port : 3478, ip);
    if (r > 0) {
        CoopIceCfg cfg = P->p.cfg;
        snprintf(cfg.stun_host, sizeof cfg.stun_host, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
        cfg.stun_port = s->port ? s->port : 3478;
        P->serial = (P->serial + 1) & 0x0FFFFFFFu;
        const uint32_t tag = P->serial << MEMBER_BITS;
        char ufrag[8], pwd[32];
        P->fb.ice = P->p.ice->open(&cfg, &P->sink, tag, 1, NULL, NULL, ufrag, pwd);
        if (P->fb.ice) {
            P->fb.tag = tag, P->fb.got = P->fb.over = 0, P->fb.asked_at = now;
            P->agents++;
            P->p.ice->gather(P->fb.ice);
            return;
        }
    }
    if (r == 0 && since(now, P->fb.turn_at) < limit) return;   // (the name is still being looked up)
    fallback_next(P, now);   // (not found, not IPv4, would not start, or too slow)
}

static void drain(CoopPaths *P, uint64_t now) {
    coop_lock(&P->ring_lock);
    for (int m = 1; m <= MEMBERS; m++) P->pair[m].limited += P->ring_lost[m], P->ring_lost[m] = 0;
    coop_unlock(&P->ring_lock);
    for (;;) {
        Ev e = {0};
        coop_lock(&P->ring_lock);
        const int any = P->ev_head != P->ev_tail;
        if (any) e = P->ev[P->ev_tail], P->ev_tail = (P->ev_tail + 1) % EV_SLOTS;
        coop_unlock(&P->ring_lock);
        if (!any) break;
        const int m = (int)(e.tag & ((1u << MEMBER_BITS) - 1));
        if (m == 0) {   // the fallback's extra agent
            fallback_event(P, &e);
            continue;
        }
        if (m < 1 || m > MEMBERS) continue;
        Pair *pr = &P->pair[m];
        if (!pr->ice || pr->tag != e.tag) continue;   // an agent that is closed, or never was
        if (e.kind == EV_CAND) {
            if (e.cand.type == COOP_CAND_HOST && !P->port && e.cand.port) P->port = e.cand.port;   // (before any filter: it is the socket's port, whoever is offered it)
            if (e.cand.type == COOP_CAND_SRFLX && e.cand.family == 4 && P->p.n_public_stun && P->fb.state == FB_IDLE && private4(e.cand.ip)) fallback_start(P, now);   // (before the filter: a loopback or link-local answer is never offered, and still says the server is on this PC's side)
            local_add(P, pr, &e.cand);
        } else if (e.kind == EV_DONE) {
            pr->local_done = 1, pr->dirty = 1;
        } else if (e.kind == EV_STATE) {
            pr->ice_state = e.state;
            if (e.state == COOP_ICE_UP) pr->probe_at = 0;
            if (e.state == COOP_ICE_FAILED) fail(P, m, pr, now, "ICE failed", 1);
        }
    }
    for (;;) {
        coop_lock(&P->ring_lock);
        const int any = P->d_head != P->d_tail;
        if (any) {
            const DataSlot *s = &P->data[P->d_tail];
            P->taken.tag = s->tag, P->taken.n = s->n;
            memcpy(P->taken.bytes, s->bytes, s->n);
            P->d_tail = (P->d_tail + 1) % DATA_SLOTS;
        }
        coop_unlock(&P->ring_lock);
        if (!any) break;
        const int m = (int)(P->taken.tag & ((1u << MEMBER_BITS) - 1));
        if (m < 1 || m > MEMBERS) continue;
        Pair *pr = &P->pair[m];
        if (!pr->ice || pr->tag != P->taken.tag) continue;
        if ((P->p.drop_pct && rnd32(P) % 100 < P->p.drop_pct) || !take(&pr->pk, 1, PKT_RATE, now) || !take(&pr->by, (double)P->taken.n, BYTE_RATE, now)) {
            pr->limited++;
            continue;
        }
        if (P->h.deliver(P->h.user, m, P->taken.bytes, P->taken.n)) pr->rx_direct++, heard(P, m, pr, now);
    }
}

static void publish(CoopPaths *P, int m) {
    const Pair *pr = &P->pair[m];
    CoopPathInfo i = {.state = pr->state, .skip = pr->skip, .attempt = pr->attempt, .direct_ms = pr->direct_ms, .failures = pr->failures,
                      .tx_path = pr->tx_path, .rx_path = pr->rx_path, .tx_direct = pr->tx_direct, .rx_direct = pr->rx_direct,
                      .dropped = pr->dropped, .limited = pr->limited, .path_dups = pr->path_dups};
    memcpy(i.pair, pr->sel, sizeof i.pair);
    coop_lock(&P->info_lock);
    P->pub[m] = i;
    coop_unlock(&P->info_lock);
}

// HELLO by the schedule, until the member's has been heard
static void hello_due(CoopPaths *P, int m, Pair *pr, uint64_t now) {
    static const unsigned gaps[] = {1, 1, 1, 2, 2, 4, 8};
    if (!pr->hello_sent) {
        send_hello(P, m, pr, now);
    } else if (!pr->hello_in) {
        const unsigned k = pr->hello_sent;   // sent so far
        const uint64_t gap = (uint64_t)ms_or(P->p.hello_ms, D_HELLO) * (k <= 7 ? gaps[k - 1] : HELLO_STEADY);
        if (now - pr->hello_at >= gap) send_hello(P, m, pr, now);
    }
}

// A member that says HELLO again did not hear ours: it is answered, at most twice per hello_ms
static void hello_answer(CoopPaths *P, int m, Pair *pr, uint64_t now) {
    if (pr->hello_reply && pr->hello_sent && now - pr->hello_at >= ms_or(P->p.hello_ms, D_HELLO) / 2) send_hello(P, m, pr, now);
    pr->hello_reply = 0;
}

static void step_pair(CoopPaths *P, int m, uint64_t now) {
    Pair *pr = sync_pair(P, m);
    if (!pr) return;
    if (pr->state == COOP_PATH_WAIT && now >= pr->wait_until) restart(P, m, pr);
    if (pr->state == COOP_PATH_WAIT) return;
    if (pr->skip) return;   // its relay runs on its PC: there is nothing to find
    hello_answer(P, m, pr, now);
    if (pr->state == COOP_PATH_RELAY) {
        hello_due(P, m, pr, now);
        if (!P->hosts_relay && pr->hello_in && pr->hello_sent) {
            pr->state = COOP_PATH_GATHER, pr->began_at = now;
            say(P, "path to member %d: looking for a direct path", m);
            if (m > P->self && !open_agent(P, m, pr, now, 1, NULL, NULL)) return;   // the lower member's agent is the controlling one
        }
    }
    if (pr->state == COOP_PATH_GATHER || pr->state == COOP_PATH_CHECK) {
        if (now - pr->began_at > ms_or(P->p.give_up_ms, D_GIVE_UP)) {
            char why[48];
            snprintf(why, sizeof why, "nothing found in %u s", (unsigned)(ms_or(P->p.give_up_ms, D_GIVE_UP) / 1000));
            fail(P, m, pr, now, why, 1);
            return;
        }
        if (pr->ice && P->mapped_ok && P->mapped_for == P->port) offer_extra(P, pr, &P->mapped);
        if (pr->ice && P->fb.state == FB_HAVE && P->fb.for_port == P->port) offer_extra(P, pr, &P->fb.cand);
        if (pr->ice && (pr->dirty || now >= pr->cand_at + ms_or(P->p.cand_ms, D_CAND))) send_candidates(P, m, pr, now);
        if (pr->ice && pr->ice_state == COOP_ICE_UP && now >= pr->probe_at) {
            send_probe(P, m, pr, ++pr->token, 0);
            pr->probe_at = now + ms_or(P->p.probe_ms, D_PROBE) / 8 + 1;
        }
    } else if (pr->state == COOP_PATH_DIRECT || pr->state == COOP_PATH_SUSPECT) {
        const uint64_t silent = since(now, pr->last_rx), unanswered = since(now, pr->last_echo), suspect = ms_or(P->p.suspect_ms, D_SUSPECT);
        if (silent > ms_or(P->p.silence_ms, D_SILENCE)) {   // (what is heard from the member says the pair lives: not down for being unanswered; the member, hearing nothing, closes it)
            fail(P, m, pr, now, "the direct path went silent", 1);
            return;
        }
        if (pr->state == COOP_PATH_DIRECT && (silent > suspect || unanswered > suspect)) {
            // nothing heard, or heard but never answering a PROBE: the way from this player may be the one that is broken (the member
            // sees nothing of it and says nothing of that), so either way both routes are used
            char text[140];
            snprintf(text, sizeof text, silent > suspect ? (P->p.mode == COOP_DIRECT_ON ? "nothing over the direct path for %.1f s; messages go both ways" : "nothing over the direct path for %.1f s")
                                                         : (P->p.mode == COOP_DIRECT_ON ? "the member has not answered over the direct path for %.1f s; messages go both ways" : "the member has not answered over the direct path for %.1f s"),
                     (double)suspect / 1000.0);
            pr->state = COOP_PATH_SUSPECT;
            flap_say(P, m, pr, now, text);
        }
        // The limit of MAX_FAILURES failed attempts is for a pair that does not work, not for a session that lasts: a pair that has been direct and
        // not suspect for healthy_ms (a minute) forgets its failures, so that five separate blips of the network over a long session do not end the
        // direct path for good, and five failures in a row (each attempt failing before it has been healthy) still do until the roster changes.
        if (pr->failures && pr->state == COOP_PATH_DIRECT && since(now, pr->direct_at) >= ms_or(P->p.healthy_ms, D_HEALTHY)) {
            say(P, "path to member %d: direct for %u s: the failed attempts before are forgotten", m, (unsigned)(ms_or(P->p.healthy_ms, D_HEALTHY) / 1000));
            pr->failures = 0;
        }
        if (now >= pr->probe_at) {
            send_probe(P, m, pr, ++pr->token, 0);
            pr->probe_at = now + ms_or(P->p.probe_ms, D_PROBE);
        }
    }
}

// ---- what the member says

static int taken(Pair *pr) {
    pr->rx_path++;
    return 1;
}

int coop_paths_message(CoopPaths *P, int from, int via_direct, const uint8_t *msg, size_t n, uint64_t now) {
    if (from < 1 || from > MEMBERS || from == P->self) return 0;
    Pair *pr = sync_pair(P, from);
    if (!pr) {
        P->pair[from].dropped++;
        publish(P, from);
        return 0;
    }
    CoopPathMsg m;
    int ok = (via_direct || take(&pr->path, 1, PATH_RATE, now)) && coop_path_parse(msg, n, &m) && m.sender == pr->peer_session && m.receiver == P->self_session;
    int result = 0;
    if (ok && m.attempt > pr->attempt && (m.op == COOP_PATH_HELLO || m.op == COOP_PATH_CANDIDATES) && !via_direct) {
        adopt(P, from, pr, m.attempt);
    }
    if (ok && m.attempt != pr->attempt) ok = 0;
    if (!ok) {
        pr->dropped++;
    } else if (m.op == COOP_PATH_HELLO && !via_direct) {
        if (!(m.flags & COOP_PATH_F_DIRECT)) {
            pr->dropped++;
        } else {
            if (pr->hello_in) pr->hello_reply = 1;
            pr->hello_in = 1;
            if ((m.flags & COOP_PATH_F_HOSTS_RELAY) && !pr->skip) {
                pr->skip = 1;
                teardown(P, pr);
                pr->state = COOP_PATH_RELAY;
                say(P, "path to member %d: its relay runs on its PC; no direct path is needed", from);
            }
            result = taken(pr);
        }
    } else if (m.op == COOP_PATH_CANDIDATES && !via_direct) {
        const int we_control = P->self < from;   // the lower member's agent is the controlling one
        int fit = !pr->skip && !P->hosts_relay && pr->state != COOP_PATH_WAIT && pr->state != COOP_PATH_DIRECT && pr->state != COOP_PATH_SUSPECT;
        for (int i = 0; fit && i < m.n; i++) fit = addr_ok(&m.cand[i], P->p.loopback);
        if (fit && pr->ice && pr->have_peer && (strcmp(pr->peer_ufrag, m.ufrag) || strcmp(pr->peer_pwd, m.pwd))) fit = 0;   // other credentials within an attempt
        if (fit && we_control && !pr->ice) fit = 0;   // credentials of a player that cannot have ours yet
        if (!fit) {
            pr->dropped++;
        } else {
            pr->hello_in = 1;   // credentials before a HELLO say the member can do direct
            if (pr->state == COOP_PATH_RELAY) pr->state = COOP_PATH_GATHER, pr->began_at = now, say(P, "path to member %d: looking for a direct path", from);
            if (!pr->ice && !we_control) {   // the higher member's agent opens with the controlling side's credentials
                if (open_agent(P, from, pr, now, 0, m.ufrag, m.pwd)) {
                    pr->have_peer = 1, pr->state = COOP_PATH_CHECK;
                    memcpy(pr->peer_ufrag, m.ufrag, sizeof m.ufrag), memcpy(pr->peer_pwd, m.pwd, sizeof m.pwd);
                    say(P, "path to member %d: checking addresses", from);
                }
            } else if (pr->ice && !pr->have_peer) {
                pr->have_peer = 1, pr->state = COOP_PATH_CHECK;
                memcpy(pr->peer_ufrag, m.ufrag, sizeof m.ufrag), memcpy(pr->peer_pwd, m.pwd, sizeof m.pwd);
                P->p.ice->set_remote(pr->ice, m.ufrag, m.pwd);
                say(P, "path to member %d: checking addresses", from);
            }
            if (pr->ice && pr->have_peer) {
                for (int i = 0; i < m.n; i++) {
                    int known = 0;
                    for (int k = 0; k < pr->n_remote; k++) known |= cand_eq(&pr->remote[k], &m.cand[i]);
                    if (known || pr->n_remote >= COOP_PATH_MAX_CANDS) continue;
                    pr->remote[pr->n_remote++] = m.cand[i];
                    P->p.ice->add_remote(pr->ice, &m.cand[i]);
                }
                result = taken(pr);
            }
        }
    } else if (m.op == COOP_PATH_PROBE && via_direct) {
        if (pr->ice && (pr->state == COOP_PATH_GATHER || pr->state == COOP_PATH_CHECK || pr->state == COOP_PATH_DIRECT || pr->state == COOP_PATH_SUSPECT)) {
            send_probe(P, from, pr, m.token, 1);
            heard(P, from, pr, now);
            result = 1;
        } else {
            pr->dropped++;
        }
    } else if (m.op == COOP_PATH_ECHO && via_direct) {
        if (pr->ice && (pr->state == COOP_PATH_CHECK || pr->state == COOP_PATH_DIRECT || pr->state == COOP_PATH_SUSPECT) && (uint32_t)(pr->token - m.token) < RECENT_TOKENS) {
            pr->last_echo = now;
            heard(P, from, pr, now);
            if (pr->state == COOP_PATH_CHECK) {
                pr->state = COOP_PATH_DIRECT;
                pr->direct_at = now, pr->direct_ms = (uint32_t)(now - pr->began_at), pr->probe_at = now + ms_or(P->p.probe_ms, D_PROBE);
                if (!P->p.ice->selected(pr->ice, pr->sel, sizeof pr->sel)) snprintf(pr->sel, sizeof pr->sel, "?");
                say(P, "path to member %d: direct (%s) in %.1f s", from, pr->sel, (double)pr->direct_ms / 1000.0);
            }
            result = 1;
        } else {
            pr->dropped++;
        }
    } else if (m.op == COOP_PATH_CLOSE && !via_direct) {
        if (pr->ice || pr->state == COOP_PATH_GATHER || pr->state == COOP_PATH_CHECK || pr->state == COOP_PATH_DIRECT)
            fail(P, from, pr, now, "the other player gave up", 0);
        result = taken(pr);
    } else {
        pr->dropped++;   // an operation by the wrong route
    }
    publish(P, from);
    return result;
}

int coop_paths_send_direct(CoopPaths *P, int member, const void *datagram, size_t n) {
    if (member < 1 || member > MEMBERS) return 0;
    Pair *pr = &P->pair[member];
    if (!pr->ice || !P->p.ice->send(pr->ice, datagram, n)) return 0;
    pr->tx_direct++;
    return 1;
}

// ---- the object

CoopPaths *coop_paths_new(const CoopPathParams *p, const CoopPathHost *host) {
    if ((p->mode != COOP_DIRECT_PROBE && p->mode != COOP_DIRECT_ON) || !p->ice || !host->consent || !host->send || !host->deliver) return NULL;
    CoopPaths *P = calloc(1, sizeof *P);
    if (!P) return NULL;
    P->data = calloc(DATA_SLOTS, sizeof *P->data);
    if (!P->data) {
        free(P);
        return NULL;
    }
    P->p = *p, P->h = *host;
    if (P->p.n_public_stun > COOP_PATH_PUBLIC_STUN_MAX) P->p.n_public_stun = COOP_PATH_PUBLIC_STUN_MAX;
    P->sink = (CoopIceSink){P, sink_candidate, sink_done, sink_state, sink_data};
    coop_lock_init(&P->ring_lock);
    coop_lock_init(&P->info_lock);
    uint64_t seed = 0;
    if (!coop_random(&seed, sizeof seed) || !seed) seed = 0x9E3779B97F4A7C15ull;
    P->rng = seed;
    return P;
}

void coop_paths_free(CoopPaths *P) {
    if (!P) return;
    for (int m = 1; m <= MEMBERS; m++) teardown(P, &P->pair[m]);
    fallback_close(P);
    free(P->data);
    free(P);
}

void coop_paths_start(CoopPaths *P, int self, uint64_t self_session, int hosts_relay) {
    for (int m = 1; m <= MEMBERS; m++) {
        reset_pair(P, &P->pair[m]);
        publish(P, m);
    }
    fallback_close(P);
    memset(&P->fb, 0, sizeof P->fb);
    coop_lock(&P->ring_lock);
    P->ev_head = P->ev_tail = P->d_head = P->d_tail = 0;
    coop_unlock(&P->ring_lock);
    P->self = self, P->self_session = self_session, P->hosts_relay = hosts_relay;
}

void coop_paths_step(CoopPaths *P, uint64_t now) {
    drain(P, now);
    fallback_step(P, now);
    for (int m = 1; m <= MEMBERS; m++) {
        if (m != P->self) step_pair(P, m, now);
        publish(P, m);
    }
}

// Mode on and a pair that a sealed PROBE proved: over the pair; suspect: the pair and the relay, whichever of them gets it first.
// Whether the member is still accepted is the session's to ask at the send: it holds the lock that acceptance changes under.
int coop_paths_route(const CoopPaths *P, int member) {
    if (P->p.mode != COOP_DIRECT_ON || member < 1 || member > MEMBERS) return COOP_ROUTE_RELAY;
    const int state = P->pair[member].state;
    return state == COOP_PATH_DIRECT ? COOP_ROUTE_DIRECT : state == COOP_PATH_SUSPECT ? COOP_ROUTE_BOTH : COOP_ROUTE_RELAY;
}

int coop_paths_duplicate(CoopPaths *P, int member) {
    if (member < 1 || member > MEMBERS) return 0;
    Pair *pr = &P->pair[member];
    if (pr->state != COOP_PATH_DIRECT && pr->state != COOP_PATH_SUSPECT) return 0;
    pr->path_dups++;
    return 1;
}

uint16_t coop_paths_local_port(CoopPaths *P) { return P->port; }

void coop_paths_offer(CoopPaths *P, uint16_t local_port, const uint8_t ip[4], uint16_t port) {
    if (P->mapped_ok) {   // what was offered is taken back from the pairs that have it (a message already sent is not)
        for (int m = 1; m <= MEMBERS; m++) {
            Pair *pr = &P->pair[m];
            for (int i = 0; i < pr->n_local; i++)
                if (cand_eq(&pr->local[i], &P->mapped)) {
                    memmove(&pr->local[i], &pr->local[i + 1], sizeof(CoopCand) * (size_t)(pr->n_local - 1 - i));
                    pr->n_local--;
                    pr->dirty = 1;
                    break;
                }
        }
        P->mapped_ok = 0;
    }
    if (!ip || !port || !local_port) return;
    CoopCand c = {.type = COOP_CAND_SRFLX, .family = 4, .port = port, .priority = (100u << 24) + (4095u << 8) + 255u};   // (libjuice's for a server-reflexive IPv4)
    memcpy(c.ip, ip, 4);
    if (!addr_ok(&c, P->p.loopback)) return;
    P->mapped = c, P->mapped_for = local_port, P->mapped_ok = 1;
}

int coop_paths_info(CoopPaths *P, int member, CoopPathInfo *out) {
    if (member < 1 || member > MEMBERS) return 0;
    coop_lock(&P->info_lock);
    *out = P->pub[member];
    coop_unlock(&P->info_lock);
    return 1;
}

const CoopPathOps coop_path_ops = {coop_paths_new, coop_paths_free, coop_paths_start, coop_paths_step, coop_paths_message,
                                   coop_paths_send_direct, coop_paths_route, coop_paths_duplicate, coop_paths_info, coop_paths_local_port, coop_paths_offer};
