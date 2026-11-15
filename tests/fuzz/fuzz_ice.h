// A fake ICE backend for the fuzz harnesses (host/coop_ice.h): no sockets, no threads. An agent only records what the path layer
// asks of it; the harness plays the library's side by calling the sink itself (a candidate gathered, a state, a datagram that
// arrived on the pair), so that a fuzzer decides what the library says and when. Included by a harness (static functions).
#pragma once
#include <stdint.h>
#include <string.h>

#include "../../host/coop_ice.h"
#include "fuzz_common.h"

enum { FZ_AGENTS = 64 };
struct CoopIce {
    int used;
    CoopIceSink sink;
    uint32_t tag;
    int controlling, gathers, remotes_set, candidates_added;
    int cand_sent, up_sent;                   // what a harness that plays the library has told the layer already (fuzz_sess.h's ice_pump)
    char ufrag[8], pwd[32];
};
static struct CoopIce fz_agents[FZ_AGENTS];
static unsigned fz_ice_opened, fz_ice_closed;
static int fz_ice_fail_open;                  // the next open fails (the library could not start)
static int fz_ice_refuse_send;                // send returns 0
static void (*fz_ice_send_hook)(void *user, struct CoopIce *ice, const uint8_t *bytes, size_t n);
static CoopIceSink fz_ice_last_sink;           // the sink of the latest agent opened: a library's late call goes to it
static void *fz_ice_send_user;

static unsigned fz_ice_live(void) {
    unsigned n = 0;
    for (int i = 0; i < FZ_AGENTS; i++) n += fz_agents[i].used;
    return n;
}

static void fz_ice_reset(void) {
    memset(fz_agents, 0, sizeof fz_agents);
    fz_ice_opened = fz_ice_closed = 0;
    fz_ice_fail_open = fz_ice_refuse_send = 0;
    memset(&fz_ice_last_sink, 0, sizeof fz_ice_last_sink);
    fz_ice_send_hook = NULL, fz_ice_send_user = NULL;
}

static CoopIce *fz_ice_open(const CoopIceCfg *cfg, const CoopIceSink *sink, uint32_t tag, int controlling, const char *remote_ufrag,
                            const char *remote_pwd, char ufrag[8], char pwd[32]) {
    (void)cfg;
    if (fz_ice_fail_open) {
        fz_ice_fail_open = 0;
        return NULL;
    }
    // (the layer's rule: no member has two agents, so a pool of FZ_AGENTS cannot run out; refuse rather than reuse when it does)
    for (int i = 0; i < FZ_AGENTS; i++) {
        struct CoopIce *a = &fz_agents[i];
        if (a->used) continue;
        memset(a, 0, sizeof *a);
        a->used = 1, a->sink = *sink, a->tag = tag, a->controlling = controlling;
        if (!controlling) FZ_REQUIRE(remote_ufrag && remote_pwd && strlen(remote_ufrag) == 4 && strlen(remote_pwd) == 22, "the controlled side is opened with the credentials it was given");
        else FZ_REQUIRE(!remote_ufrag && !remote_pwd, "the controlling side asks for its own first");
        static const char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/";
        for (int k = 0; k < 4; k++) a->ufrag[k] = alphabet[(tag + (unsigned)k * 7) % 64];
        for (int k = 0; k < 22; k++) a->pwd[k] = alphabet[(tag * 5 + (unsigned)k * 3) % 64];
        memcpy(ufrag, a->ufrag, 8), memcpy(pwd, a->pwd, 32);
        fz_ice_opened++;
        fz_ice_last_sink = *sink;
        return a;
    }
    return NULL;
}
static int fz_ice_gather(CoopIce *ice) { ice->gathers++; return 1; }
static int fz_ice_set_remote(CoopIce *ice, const char *ufrag, const char *pwd) {
    FZ_REQUIRE(strlen(ufrag) == 4 && strlen(pwd) == 22, "set_remote gets credentials of 4 and 22 characters");
    ice->remotes_set++;
    return 1;
}
static int fz_ice_add_remote(CoopIce *ice, const CoopCand *c) {
    FZ_REQUIRE((c->family == 4 || c->family == 6) && c->port && (c->type == COOP_CAND_HOST || c->type == COOP_CAND_SRFLX),
               "add_remote gets a candidate that cand_ok accepted");
    ice->candidates_added++;
    return 1;
}
static int fz_ice_send(CoopIce *ice, const void *bytes, size_t n) {
    if (fz_ice_refuse_send) return 0;
    if (fz_ice_send_hook) fz_ice_send_hook(fz_ice_send_user, ice, bytes, n);
    return 1;
}
static int fz_ice_selected(CoopIce *ice, char *out, size_t cap) {
    (void)ice;
    snprintf(out, cap, "host/host");
    return 1;
}
static void fz_ice_close(CoopIce *ice) {
    FZ_REQUIRE(ice >= fz_agents && ice < fz_agents + FZ_AGENTS && ice->used, "an agent is closed once");
    ice->used = 0;
    fz_ice_closed++;
}

static const CoopIceOps fz_ice_ops = {"fuzz", fz_ice_open, fz_ice_gather, fz_ice_set_remote, fz_ice_add_remote, fz_ice_send, fz_ice_selected, fz_ice_close};

// The live agent whose tag names member (the layer's tags end in the member id, MEMBER_BITS = 4), or NULL.
__attribute__((unused)) static struct CoopIce *fz_ice_of(int member) {
    for (int i = 0; i < FZ_AGENTS; i++)
        if (fz_agents[i].used && (int)(fz_agents[i].tag & 15) == member) return &fz_agents[i];
    return NULL;
}
