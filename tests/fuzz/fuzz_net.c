// The fake operating system of the co-op fuzz harnesses: host/coop_net.h's functions without sockets, threads or a clock that
// moves by itself, so that a run depends on its input alone (and a crash reproduces). One thread only: the locks do nothing.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <arpa/inet.h>
#include <string.h>

#include "../../host/coop_net.h"
#include "../../host/coop_proto.h"
#include "fuzz_common.h"

uint64_t fz_now_ns = 1000ull * 1000000u;
static uint64_t rng = 0x9E3779B97F4A7C15ull;

void fz_random_seed(uint64_t seed) { rng = seed ? seed : 0x9E3779B97F4A7C15ull; }

struct CoopUdp {
    uint16_t port;
    struct { uint8_t bytes[COOP_MAX_DGRAM + 64]; size_t n; CoopAddr from; } queue[32];   // what fz_udp_push put in and coop_udp_recv has not given out
    unsigned head, tail;
};
static FzUdpHook hook;
static void *hook_user;
void fz_udp_hook(FzUdpHook fn, void *user) { hook = fn, hook_user = user; }

void coop_lock_init(CoopLock *l) { (void)l; }
void coop_lock(CoopLock *l) { (void)l; }
void coop_unlock(CoopLock *l) { (void)l; }

void coop_event_init(CoopEvent *e, int manual, int initially_set) { e->manual = manual, e->set = initially_set; }
void coop_event_set(CoopEvent *e) { e->set = 1; }
void coop_event_reset(CoopEvent *e) { e->set = 0; }
int coop_event_wait_ns(CoopEvent *e, uint64_t ns) {
    (void)ns;
    int was = e->set;
    if (!e->manual) e->set = 0;
    return was;
}

void coop_once(CoopOnce *o, void (*fn)(void *arg), void *arg) {
    pthread_once_t *p = &o->o;
    if (*p == PTHREAD_ONCE_INIT) fn(arg), *p = !PTHREAD_ONCE_INIT;
}

uint64_t coop_now_ns(void) { return fz_now_ns; }
void coop_sleep_ms(uint32_t ms) { fz_advance_ms(ms); }
int coop_random(void *out, size_t n) {
    uint8_t *p = out;
    for (size_t i = 0; i < n; i++) {
        rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
        p[i] = (uint8_t)((rng * 0x2545F4914F6CDD1Dull) >> 56);
    }
    return 1;
}
int coop_thread_start(CoopThread *t, void (*fn)(void *arg), void *arg) { (void)t, (void)fn, (void)arg; return 0; }
int coop_thread_join(CoopThread *t, uint32_t ms) { (void)t, (void)ms; return 1; }

int coop_net_resolve(const char *host, uint16_t port, CoopAddr *out) {
    memset(out, 0, sizeof *out);
    struct in_addr a4;
    struct in6_addr a6;
    if (!strcmp(host, "localhost")) host = "127.0.0.1";
    if (inet_pton(AF_INET, host, &a4) == 1) {
        static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255};
        memcpy(out->ip, mapped, 12), memcpy(out->ip + 12, &a4, 4);
    } else if (inet_pton(AF_INET6, host, &a6) == 1) {
        memcpy(out->ip, &a6, 16);
    } else {
        return 0;
    }
    out->port = port;
    return 1;
}
// (the real one asks from a thread of its own; the fuzz net has no threads and no resolver: a numeric address is found at once, anything else never is)
int coop_net_resolve_later(const char *host, uint16_t port, CoopAddr *out) { return coop_net_resolve(host, port, out) ? 1 : -1; }
int coop_addr_eq(const CoopAddr *a, const CoopAddr *b) {
    return !memcmp(a->ip, b->ip, 16) && a->port == b->port && a->scope == b->scope;
}
void coop_addr_host(const CoopAddr *a, char *out, size_t cap) {
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255};
    if (!cap) return;
    if (!memcmp(a->ip, mapped, 12)) inet_ntop(AF_INET, a->ip + 12, out, (socklen_t)cap);
    else inet_ntop(AF_INET6, a->ip, out, (socklen_t)cap);
}
void coop_addr_str(const CoopAddr *a, char *out, size_t cap) {
    char host[64];
    coop_addr_host(a, host, sizeof host);
    static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255};
    if (!memcmp(a->ip, mapped, 12)) snprintf(out, cap, "%s:%u", host, a->port);
    else snprintf(out, cap, "[%s]:%u", host, a->port);
}
unsigned coop_net_local_addresses(CoopAddr *out, unsigned cap, uint16_t port) { (void)out, (void)cap, (void)port; return 0; }
int coop_net_gateway(CoopAddr *out) { (void)out; return 0; }
int coop_udp_connect(CoopUdp *u, const CoopAddr *gateway, CoopAddr *local) { (void)u, (void)gateway, (void)local; return 0; }

CoopUdp *coop_udp_open(uint16_t port) {
    CoopUdp *u = calloc(1, sizeof *u);
    if (u) u->port = port ? port : 40000;
    return u;
}
uint16_t coop_udp_port(const CoopUdp *u) { return u->port; }
void coop_udp_close(CoopUdp *u) { free(u); }
int coop_udp_send(CoopUdp *u, const CoopAddr *to, const void *p, size_t n) {
    if (n > COOP_MAX_DGRAM) return 0;   // (the real socket's rule: a datagram too large is dropped)
    if (hook) hook(hook_user, u, to->ip, to->port, p, n);
    return 1;
}
int coop_udp_recv(CoopUdp *u, void *buf, size_t cap, CoopAddr *from, uint32_t ms) {
    (void)ms;
    while (u->head != u->tail) {
        unsigned at = u->head++ % 32;
        if (u->queue[at].n > cap) continue;   // (a datagram larger than cap is dropped and counts as none)
        memcpy(buf, u->queue[at].bytes, u->queue[at].n);
        *from = u->queue[at].from;
        return (int)u->queue[at].n;
    }
    return 0;
}
int fz_udp_push(CoopUdp *u, const uint8_t from_ip[16], uint16_t from_port, const uint8_t *bytes, size_t n) {
    if (!u || u->tail - u->head >= 32 || n > sizeof u->queue[0].bytes) return 0;   // (a session that closed its socket takes nothing)
    unsigned at = u->tail++ % 32;
    memcpy(u->queue[at].bytes, bytes, n);
    u->queue[at].n = n;
    memset(&u->queue[at].from, 0, sizeof u->queue[at].from);
    memcpy(u->queue[at].from.ip, from_ip, 16), u->queue[at].from.port = from_port;
    return 1;
}
