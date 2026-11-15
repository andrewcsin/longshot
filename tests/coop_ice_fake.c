// The fake ICE backend of tests/coop_ice_fake.h.
#include "coop_ice_fake.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"

enum { MAX_AGENTS = 32, MAX_RULES = 64, MAX_REMOTE = 16, PACKET = COOP_MAX_DGRAM + 8, CHECK_MS = 20 };

typedef struct {
    int in_use, claimed, stop, gathering, gathered, started_checks, up, have_peer, controlling;   // in_use, port and owner: under reg_lock
    CoopLock lock;   // everything below that the agent's thread and the session's thread both touch
    CoopUdp *sock;
    uint16_t port;
    unsigned owner, peer_owner, label;
    uint32_t tag;
    CoopIceSink sink;
    CoopThread thread;
    char ufrag[8], pwd[32], peer_ufrag[8], peer_pwd[32];
    int stun;
    CoopCand remote[MAX_REMOTE];
    int nremote;
    CoopAddr selected;
} Agent;

static Agent agents[MAX_AGENTS];
static CoopLock reg_lock, rule_lock, stats_lock;
static CoopOnce once = COOP_ONCE_INIT;
static struct { unsigned from, to; int mode; unsigned pct; } rules[MAX_RULES];
static int nrules;
static unsigned refusing[8];   // owners whose sends are refused (rule_lock)
static FakeStats stats;
static struct { unsigned from; uint8_t bytes[COOP_MAX_DGRAM]; size_t n; } last_frame[8];   // by owner, under stats_lock
static uint32_t rng = 0x2545F491u, serial_no;

static void init_locks(void *arg) {
    (void)arg;
    coop_lock_init(&reg_lock), coop_lock_init(&rule_lock), coop_lock_init(&stats_lock);
}

static uint32_t rnd32_locked(void) {
    rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5;
    return rng;
}

void fake_reset(void) {
    coop_once(&once, init_locks, NULL);
    coop_lock(&rule_lock);
    nrules = 0;
    memset(refusing, 0, sizeof refusing);
    coop_unlock(&rule_lock);
    coop_lock(&stats_lock);
    memset(&stats, 0, sizeof stats);
    memset(last_frame, 0, sizeof last_frame);
    coop_unlock(&stats_lock);
}

void fake_wire(unsigned from, unsigned to, int mode, unsigned pct) {
    coop_once(&once, init_locks, NULL);
    coop_lock(&rule_lock);
    int i = 0;
    while (i < nrules && !(rules[i].from == from && rules[i].to == to)) i++;
    if (i == nrules && nrules < MAX_RULES) nrules++;
    if (i < MAX_RULES) rules[i].from = from, rules[i].to = to, rules[i].mode = mode, rules[i].pct = pct;
    coop_unlock(&rule_lock);
}
void fake_wire_both(unsigned a, unsigned b, int mode, unsigned pct) {
    fake_wire(a, b, mode, pct);
    fake_wire(b, a, mode, pct);
}

void fake_refuse_sends(unsigned owner, int refuse) {
    coop_once(&once, init_locks, NULL);
    coop_lock(&rule_lock);
    for (int i = 0; i < 8; i++)
        if (refusing[i] == owner) refusing[i] = 0;
    for (int i = 0; refuse && i < 8; i++)
        if (!refusing[i]) {
            refusing[i] = owner;
            break;
        }
    coop_unlock(&rule_lock);
}

static int refused(unsigned owner) {
    int yes = 0;
    coop_lock(&rule_lock);
    for (int i = 0; i < 8; i++) yes |= refusing[i] == owner;
    coop_unlock(&rule_lock);
    return yes;
}

static int wire_pass(unsigned from, unsigned to) {
    int pass = 1;
    coop_lock(&rule_lock);
    for (int i = 0; i < nrules; i++)
        if (rules[i].from == from && rules[i].to == to) {
            pass = rules[i].mode == FAKE_WIRE_OPEN || (rules[i].mode == FAKE_WIRE_LOSS && rnd32_locked() % 100 >= rules[i].pct);
            break;
        }
    coop_unlock(&rule_lock);
    return pass;
}

FakeStats fake_stats(void) {
    coop_once(&once, init_locks, NULL);
    coop_lock(&stats_lock);
    FakeStats s = stats;
    s.live = s.opened - s.closed;
    coop_unlock(&stats_lock);
    return s;
}

static CoopAddr addr_of(const CoopCand *c) {
    CoopAddr a;
    memset(&a, 0, sizeof a);
    if (c->family == 4) {
        a.ip[10] = a.ip[11] = 0xff;
        memcpy(a.ip + 12, c->ip, 4);
    } else {
        memcpy(a.ip, c->ip, 16);
    }
    a.port = c->port;
    return a;
}

// the label of the player whose agent has this port (0: none)
static unsigned owner_of_port(uint16_t port) {
    unsigned owner = 0;
    coop_lock(&reg_lock);
    for (int i = 0; i < MAX_AGENTS; i++)
        if (agents[i].in_use && !__atomic_load_n(&agents[i].stop, __ATOMIC_ACQUIRE) && agents[i].port == port) owner = agents[i].owner;
    coop_unlock(&reg_lock);
    return owner;
}

// IPv4 127.x or ::1: the only addresses the fake's sockets ever send to
static int is_loopback(const CoopAddr *a) {
    int zero = 1, mapped = a->ip[10] == 0xff && a->ip[11] == 0xff;
    for (int i = 0; i < 10; i++) mapped &= a->ip[i] == 0, zero &= a->ip[i] == 0;
    for (int i = 10; i < 15; i++) zero &= a->ip[i] == 0;
    return (mapped && a->ip[12] == 127) || (zero && a->ip[15] == 1);
}

static void send_to(Agent *a, const CoopAddr *to, unsigned to_owner, const uint8_t *bytes, size_t n, int counted) {
    if (counted) {
        coop_lock(&stats_lock);
        stats.data_sent++;
        coop_unlock(&stats_lock);
    }
    if (!is_loopback(to)) {   // (a candidate that a router mapping offered, or any other address of a test: counted, never sent)
        coop_lock(&stats_lock);
        stats.external_refused++;
        coop_unlock(&stats_lock);
        return;
    }
    if (!wire_pass(a->owner, to_owner)) {
        if (counted) {
            coop_lock(&stats_lock);
            stats.data_lost++;
            coop_unlock(&stats_lock);
        }
        return;
    }
    coop_udp_send(a->sock, to, bytes, n);
}

static void emit_candidates(Agent *a) {
    CoopCand c = {.type = COOP_CAND_HOST, .family = 4, .ip = {127, 0, 0, 1}, .port = a->port, .priority = 2000};
    a->sink.candidate(a->sink.user, a->tag, &c);
    if (a->stun) {
        c.type = COOP_CAND_SRFLX, c.priority = 1000;
        a->sink.candidate(a->sink.user, a->tag, &c);
    }
    a->sink.gathering_done(a->sink.user, a->tag);
}

static void handle(Agent *a, const CoopAddr *from, const uint8_t *p, size_t n) {
    if (n < 5 || memcmp(p, "FICE", 4)) return;
    const unsigned from_owner = owner_of_port(from->port);
    if (p[4] == 'C' || p[4] == 'A') {
        if (n != 13) return;
        coop_lock(&a->lock);
        const int mine = a->have_peer && !memcmp(p + 5, a->ufrag, 4) && !memcmp(p + 9, a->peer_ufrag, 4);
        const int already_up = a->up;
        if (mine && p[4] == 'A' && !a->up) a->up = 1, a->selected = *from;
        coop_unlock(&a->lock);
        if (!mine) return;
        if (p[4] == 'C') {
            uint8_t reply[13];
            memcpy(reply, "FICEA", 5), memcpy(reply + 5, p + 9, 4), memcpy(reply + 9, p + 5, 4);
            send_to(a, from, from_owner, reply, sizeof reply, 0);
        } else if (!already_up) {
            a->sink.state(a->sink.user, a->tag, COOP_ICE_UP);
        }
    } else if (p[4] == 'D') {
        coop_lock(&a->lock);
        const int ok = a->up && coop_addr_eq(&a->selected, from);
        coop_unlock(&a->lock);
        if (ok) a->sink.data(a->sink.user, a->tag, p + 5, n - 5);
    }
}

static void agent_main(void *arg) {
    Agent *a = arg;
    uint8_t buf[PACKET];
    uint64_t next_check = 0;
    while (!__atomic_load_n(&a->stop, __ATOMIC_ACQUIRE)) {
        CoopAddr from;
        const int n = coop_udp_recv(a->sock, buf, sizeof buf, &from, 5);
        if (n > 0) handle(a, &from, buf, (size_t)n);
        if (__atomic_load_n(&a->gathering, __ATOMIC_ACQUIRE) && !a->gathered) {
            a->gathered = 1;
            emit_candidates(a);
        }
        const uint64_t now = coop_now_ms();
        if (now < next_check) continue;
        coop_lock(&a->lock);
        const int go = a->have_peer && a->nremote && !a->up;
        CoopCand remote[MAX_REMOTE];
        int nr = a->nremote;
        char to_ufrag[4], from_ufrag[4];
        if (go) {
            memcpy(remote, a->remote, sizeof remote);
            memcpy(to_ufrag, a->peer_ufrag, 4), memcpy(from_ufrag, a->ufrag, 4);
        }
        coop_unlock(&a->lock);
        if (!go) continue;
        next_check = now + CHECK_MS;
        if (!a->started_checks) {
            a->started_checks = 1;
            a->sink.state(a->sink.user, a->tag, COOP_ICE_CHECKING);
        }
        for (int i = 0; i < nr; i++) {
            uint8_t chk[13];
            memcpy(chk, "FICEC", 5), memcpy(chk + 5, to_ufrag, 4), memcpy(chk + 9, from_ufrag, 4);
            const CoopAddr to = addr_of(&remote[i]);
            send_to(a, &to, owner_of_port(remote[i].port), chk, sizeof chk, 0);
        }
    }
}

static void release(Agent *a) {
    coop_lock(&reg_lock);
    a->in_use = 0, a->claimed = 0;
    coop_unlock(&reg_lock);
}

static CoopIce *f_open(const CoopIceCfg *cfg, const CoopIceSink *sink, uint32_t tag, int controlling, const char *ru, const char *rp,
                       char ufrag[8], char pwd[32]) {
    coop_once(&once, init_locks, NULL);
    Agent *a = NULL;
    coop_lock(&reg_lock);
    for (int i = 0; i < MAX_AGENTS && !a; i++)
        if (!agents[i].claimed) a = &agents[i], memset(a, 0, sizeof *a), a->claimed = 1;
    coop_unlock(&reg_lock);
    if (!a) return NULL;
    coop_lock_init(&a->lock);
    a->sock = coop_udp_open(0);
    if (!a->sock) {
        release(a);
        return NULL;
    }
    a->tag = tag, a->sink = *sink, a->controlling = controlling, a->stun = cfg->stun_host[0] != 0;
    coop_lock(&stats_lock);
    snprintf(a->ufrag, sizeof a->ufrag, "F%03x", (unsigned)(++serial_no & 0xfff));
    snprintf(a->pwd, sizeof a->pwd, "fakefakefakefakefake%02x", serial_no & 0xff);
    stats.opened++;
    stats.last_cfg = *cfg;
    stats.last_controlling = (unsigned)controlling;
    coop_unlock(&stats_lock);
    if (ru && rp) {
        snprintf(a->peer_ufrag, sizeof a->peer_ufrag, "%s", ru), snprintf(a->peer_pwd, sizeof a->peer_pwd, "%s", rp);
        a->have_peer = 1;
    }
    memcpy(ufrag, a->ufrag, 8), memcpy(pwd, a->pwd, 32);
    coop_lock(&reg_lock);
    a->port = coop_udp_port(a->sock), a->owner = cfg->port_first, a->in_use = 1;
    coop_unlock(&reg_lock);
    if (!coop_thread_start(&a->thread, agent_main, a)) {
        coop_udp_close(a->sock);
        release(a);
        return NULL;
    }
    return (CoopIce *)a;
}

static int f_gather(CoopIce *i) {
    __atomic_store_n(&((Agent *)i)->gathering, 1, __ATOMIC_RELEASE);
    return 1;
}
static int f_set_remote(CoopIce *i, const char *u, const char *p) {
    Agent *a = (Agent *)i;
    coop_lock(&a->lock);
    snprintf(a->peer_ufrag, sizeof a->peer_ufrag, "%s", u), snprintf(a->peer_pwd, sizeof a->peer_pwd, "%s", p);
    a->have_peer = 1;
    coop_unlock(&a->lock);
    return 1;
}
static int f_add_remote(CoopIce *i, const CoopCand *c) {
    Agent *a = (Agent *)i;
    const unsigned owner = owner_of_port(c->port);
    coop_lock(&a->lock);
    if (a->nremote < MAX_REMOTE) a->remote[a->nremote++] = *c;
    if (owner) a->peer_owner = owner;
    coop_unlock(&a->lock);
    return 1;
}
static int f_send(CoopIce *i, const void *bytes, size_t n) {
    Agent *a = (Agent *)i;
    if (n > COOP_MAX_DGRAM || refused(a->owner)) return 0;
    coop_lock(&a->lock);
    const int up = a->up;
    const CoopAddr to = a->selected;
    const unsigned peer = a->peer_owner;
    coop_unlock(&a->lock);
    if (!up) return 0;
    coop_lock(&stats_lock);
    int slot = 0;
    while (slot < 7 && last_frame[slot].from && last_frame[slot].from != a->owner) slot++;
    last_frame[slot].from = a->owner, last_frame[slot].n = n;
    memcpy(last_frame[slot].bytes, bytes, n);
    coop_unlock(&stats_lock);
    uint8_t buf[PACKET];
    memcpy(buf, "FICED", 5), memcpy(buf + 5, bytes, n);
    send_to(a, &to, peer, buf, n + 5, 1);
    return 1;
}
static int f_selected(CoopIce *i, char *out, size_t cap) {
    Agent *a = (Agent *)i;
    coop_lock(&a->lock);
    const int up = a->up;
    coop_unlock(&a->lock);
    if (up) snprintf(out, cap, "host/host");
    return up;
}
static void f_close(CoopIce *i) {
    Agent *a = (Agent *)i;
    __atomic_store_n(&a->stop, 1, __ATOMIC_RELEASE);
    coop_thread_join(&a->thread, 5000);
    coop_udp_close(a->sock);
    coop_lock(&stats_lock);
    stats.closed++;
    coop_unlock(&stats_lock);
    release(a);
}

size_t fake_last_frame(unsigned from, uint8_t *out, size_t cap) {
    size_t n = 0;
    coop_lock(&stats_lock);
    for (int i = 0; i < 8; i++)
        if (last_frame[i].from == from) {
            n = last_frame[i].n < cap ? last_frame[i].n : cap;
            memcpy(out, last_frame[i].bytes, n);
        }
    coop_unlock(&stats_lock);
    return n;
}

uint16_t fake_port(unsigned owner) {
    uint16_t port = 0;
    uint32_t tag = 0;
    coop_lock(&reg_lock);
    for (int i = 0; i < MAX_AGENTS; i++)   // (the agent opened first of those still open: its tag counts up)
        if (agents[i].in_use && !__atomic_load_n(&agents[i].stop, __ATOMIC_ACQUIRE) && agents[i].owner == owner && (!port || agents[i].tag < tag))
            port = agents[i].port, tag = agents[i].tag;
    coop_unlock(&reg_lock);
    return port;
}

int fake_has_remote(unsigned owner, int type, const uint8_t ip[4], uint16_t port) {
    int found = 0;
    coop_lock(&reg_lock);
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!agents[i].in_use || __atomic_load_n(&agents[i].stop, __ATOMIC_ACQUIRE) || agents[i].owner != owner) continue;
        coop_lock(&agents[i].lock);
        for (int k = 0; k < agents[i].nremote; k++) {
            const CoopCand *c = &agents[i].remote[k];
            found |= c->type == type && c->family == 4 && c->port == port && !memcmp(c->ip, ip, 4);
        }
        coop_unlock(&agents[i].lock);
    }
    coop_unlock(&reg_lock);
    return found;
}

int fake_inject(unsigned owner, unsigned peer, const uint8_t *bytes, size_t n) {
    Agent *a = NULL;
    coop_lock(&reg_lock);
    for (int i = 0; i < MAX_AGENTS; i++) {
        if (!agents[i].in_use || __atomic_load_n(&agents[i].stop, __ATOMIC_ACQUIRE) || agents[i].owner != owner) continue;
        coop_lock(&agents[i].lock);
        if (agents[i].peer_owner == peer) a = &agents[i];
        coop_unlock(&agents[i].lock);
    }
    coop_unlock(&reg_lock);
    if (!a) return 0;
    a->sink.data(a->sink.user, a->tag, bytes, n);
    return 1;
}

const CoopIceOps coop_ice_fake = {"fake", f_open, f_gather, f_set_remote, f_add_remote, f_send, f_selected, f_close};
