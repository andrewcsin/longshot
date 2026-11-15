// What co-op's path layer (coop_path.h) asks of an ICE implementation: one agent for each pair of players, which gathers the
// addresses this game can be reached at, checks the other player's, and then carries datagrams over the pair it found.
// libjuice implements it (coop_ice_juice.c); the tests implement it with fakes whose wire can be made to lose, block or
// delay datagrams (tests/coop_ice_fake.c), which is how a router that lets nothing through is simulated.
//
// Threads. The path layer calls every function below from the session's thread only. The sink's functions are called by
// the implementation, from any thread (libjuice's own), and must only queue what they are given and return: they never call
// back into the implementation. close returns only when no more calls of the agent's sink can be made, but the path layer
// also drops the calls of an agent it closed (tag), since a call may already be queued.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "coop_proto.h"   // CoopCand

enum { COOP_ICE_CHECKING = 1, COOP_ICE_UP, COOP_ICE_FAILED };   // what an agent reports: a pair works, or none will

typedef struct CoopIce CoopIce;

typedef struct CoopIceSink {
    void *user;
    void (*candidate)(void *user, uint32_t tag, const CoopCand *c);   // a candidate of this game was gathered
    void (*gathering_done)(void *user, uint32_t tag);                 // and no more will be
    void (*state)(void *user, uint32_t tag, int state);               // COOP_ICE_*
    void (*data)(void *user, uint32_t tag, const uint8_t *bytes, size_t n);   // a datagram arrived on the pair
} CoopIceSink;

typedef struct {
    char stun_host[64];     // a numeric address: the STUN server that tells the agent what its router made of its port ("" none)
    uint16_t stun_port;
    uint16_t port_first, port_count;   // the local UDP ports the agents may bind, shared by all of them (0: any)
} CoopIceCfg;

typedef struct CoopIceOps {
    const char *name;
    // A new agent of the pair tagged tag. controlling: it asks for its own description first (the lower member of the pair);
    // the other side passes the credentials of the controlling side it has just been told (remote_*), the controlling one NULL.
    // Writes its own credentials (4 and 22 characters of A-Za-z0-9+/, NUL ended) into ufrag and pwd. NULL when it cannot start.
    CoopIce *(*open)(const CoopIceCfg *cfg, const CoopIceSink *sink, uint32_t tag, int controlling, const char *remote_ufrag,
                     const char *remote_pwd, char ufrag[8], char pwd[32]);
    int (*gather)(CoopIce *ice);                                                     // start gathering and checking
    int (*set_remote)(CoopIce *ice, const char *ufrag, const char *pwd);             // the controlling side, once it knows them
    int (*add_remote)(CoopIce *ice, const CoopCand *c);                              // a candidate of the other player
    int (*send)(CoopIce *ice, const void *bytes, size_t n);                          // 1 when handed on
    int (*selected)(CoopIce *ice, char *out, size_t cap);                            // "host/host" and the like; 0 before a pair is chosen
    void (*close)(CoopIce *ice);
} CoopIceOps;

// The backend the game links is registered with coop_set_direct (coop.h) before co-op starts; a test passes its own.
extern const CoopIceOps coop_ice_juice;   // coop_ice_juice.c
