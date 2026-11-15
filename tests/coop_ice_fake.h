// A stand-in for an ICE library for tests of co-op's direct paths (host/coop_ice.h): each agent has a real UDP socket on
// loopback and a thread of its own, like libjuice's, and finds a pair with the other agent by exchanging real datagrams, but
// every datagram passes a wire that a test controls: open, blocked, or losing a share, in each direction between two players.
// A wire that lets nothing through is a router that lets nothing through: the checks never get an answer and no pair comes up,
// with no packet dropped inside the code under test. Which player an agent belongs to is its cfg.port_first, a label the test
// gives each session (the fake binds an ephemeral port of its own).
//
// The agents' candidates are 127.0.0.1 and the agent's port, one host candidate and, when the config names a STUN server, one
// server-reflexive candidate of the same address (the sessions run with CoopPathParams.loopback). A check carries the
// receiver's credentials and the sender's, so an agent that was given other credentials than its peer's own does not answer.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "coop_ice.h"

extern const CoopIceOps coop_ice_fake;

enum { FAKE_WIRE_OPEN = 0, FAKE_WIRE_BLOCK, FAKE_WIRE_LOSS };

void fake_reset(void);   // every counter and rule back to the start (no agent may be open)
// The wire from the player labelled from to the player labelled to (one direction). pct: the share lost with FAKE_WIRE_LOSS.
void fake_wire(unsigned from, unsigned to, int mode, unsigned pct);
void fake_wire_both(unsigned a, unsigned b, int mode, unsigned pct);

// The agents of the player labelled owner take no datagram to send from now on (their send returns 0), as a library whose socket
// failed would; 0 puts them back.
void fake_refuse_sends(unsigned owner, int refuse);

typedef struct {
    unsigned opened, closed;        // agents made, agents closed
    unsigned live;                  // opened - closed
    unsigned data_sent;             // datagrams of the pair (what the layers above send) handed to the wire
    unsigned data_lost;             // of those, thrown away by the wire
    CoopIceCfg last_cfg;            // what the last agent was opened with
    unsigned last_controlling;
    unsigned external_refused;      // datagrams an agent would have sent to an address that is not loopback: none is ever sent
} FakeStats;
FakeStats fake_stats(void);

// A datagram of the pair arrives at the agent of the player labelled owner that talks to the player labelled peer, as if the
// wire had delivered it: for hostile datagrams a socket on the path could not make (the agent only takes the addresses of its
// peer's candidates). 1 when such an agent exists.
int fake_inject(unsigned owner, unsigned peer, const uint8_t *bytes, size_t n);

// The last datagram the agent of the player labelled from handed to its pair (what the session sent: a whole datagram of
// coop_proto.h). Its size, 0 when none; copies at most cap bytes.
size_t fake_last_frame(unsigned from, uint8_t *out, size_t cap);

// What the router mapping tests ask of the agents, which stand in for libjuice's one socket and the candidates it reports.
// The local port of the first agent of the player labelled owner that is still open: the port its host candidate says (0 none).
uint16_t fake_port(unsigned owner);
// 1 when an agent of the player labelled owner that is still open was given this remote candidate (type COOP_CAND_*, an IPv4 address,
// its port): what the other player offered. The fake never sends a datagram to an address that is not loopback (the offered address of a
// router mapping is a candidate to be checked, in a test, never a packet's destination): external_refused counts the attempts.
int fake_has_remote(unsigned owner, int type, const uint8_t ip[4], uint16_t port);
