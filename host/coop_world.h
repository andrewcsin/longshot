/* (longshot) The shared world's layer, game-free: ties the owner election (coop_owner.h) and the ledgers (coop_ledger.h) to the session's
   messages and to the room's consent, and hands the game side what it has to do. No socket, no thread, no lock, no clock of its own, no guest
   memory (docs/coop.md, "The shared world: owners and ledgers" and "What is shared, and what is not").

   Who calls what:
     - the session's thread (a message of kind 11 or an event of kind 12 arrives): coop_world_push copies the bytes into a bounded ring. It
       decides nothing and touches no engine. The game side holds one lock around every call of this layer, so push and the rest never overlap.
     - the game's own thread (Link's update, once a frame): coop_world_room says what the room allows and where this game is; coop_world_frame
       takes what was pushed through the checks below into the engines, runs their timers and sends what they say.
     - the same thread asks what to do: coop_world_break (this game broke something) and coop_world_room_broke (the room broke it).

   What is checked, in this order, before anything a peer said changes anything here:
     1. the room's signed rule says this kind of thing is shared (`bits`), this game has not opted out, the room is accepted on a normal save
        (the caller sends bits 0 otherwise: no engine runs, nothing is kept) and the sender is an accepted session of the roster;
     2. the message is exact for the engine it belongs to (every parser takes exactly its length);
     3. a break or a damage total counts only from a member this game has heard name its own area in a PRESENT: until then it waits (at most
        COOP_WORLD_WAIT_MS) and is then dropped, which the ledgers' periodic comparison repairs;
     4. at most COOP_WORLD_DELTA_BURST entries of break or kill at once and COOP_WORLD_DELTA_PER_S a second from one session (the rest is repaired
        by the comparison, never lost for good).
   What the game side must then still check is its own: that the thing exists in its own listing now and that the effect goes in through the
   game's own routine. This layer never writes anything but its own memory.

   Times are the caller's monotonic milliseconds. Every function is safe to call with a room that says nothing is shared. */
#ifndef COOP_WORLD_H
#define COOP_WORLD_H
#include <stddef.h>
#include <stdint.h>

#include "coop_ledger.h"
#include "coop_owner.h"
#include "coop_proto.h"
#include "coop_state.h"

/* the room's signed rule coop_world (COOP_RULE_WORLD, coop_state.h): bits, 0 (the default and an absent rule) is off */
enum {
    COOP_WORLD_BREAKABLES = 1,   /* a pot, a crate: one break is true for everyone in the area */
    COOP_WORLD_ENEMIES = 2,      /* enemies, townspeople and animals (a later change) */
    COOP_WORLD_DROPS = 4,
    COOP_WORLD_SHOTS = 8,
    COOP_WORLD_MADE = 16,
    COOP_WORLD_BOSSES = 32,
    COOP_WORLD_BITS = 63,
    COOP_WORLD_SUPPORTED = COOP_WORLD_BREAKABLES   /* the bits this build acts on: a room that signs more changes nothing for the rest */
};
enum {
    COOP_WORLD_SLOTS = 32,               /* pushed and not yet taken (a SET, up to 15,374 bytes, has a slot of its own) */
    COOP_WORLD_SLOT_BYTES = 1024,        /* PRESENT is at most 832, OWNERS 971, STATE 224 */
    COOP_WORLD_PER_FRAME = 24,           /* inputs taken per frame */
    COOP_WORLD_WAIT = 12,                /* inputs that wait for a sender's PRESENT */
    COOP_WORLD_WAIT_BYTES = 352,         /* a DELTA is at most 12 + 20 * 16 = 332 bytes, a DAMAGE 31 + 12 * 16 = 223 */
    COOP_WORLD_OWN = 1024,               /* breaks this game made itself, in the areas it keeps */
    COOP_WORLD_DELTA_BURST = 32,
    COOP_WORLD_DELTA_PER_S = 8
};
/* milliseconds */
enum { COOP_WORLD_WAIT_MS = 3000 };

/* A datagram (kind 11) or a reliable event (kind 12) to one member; 1 when queued, 0 when it was not (no room, not in a room). */
typedef struct {
    int (*datagram)(void *user, int member, const uint8_t *bytes, size_t n);
    int (*event)(void *user, int member, const uint8_t *bytes, size_t n);
    /* The owner engine says an object changed hands (round 2); NULL for nothing. Runs inside coop_world_frame. */
    void (*owned)(void *user, const CoopOwnerEvent *e);
    void *user;
} CoopWorldSink;

/* What the room and this game say now. bits is the rule's value masked by COOP_WORLD_SUPPORTED, or 0: the caller sends 0 whenever co-op is
   off, the rule is absent or off, this game opted out, the save is a temporary copy or the room is not accepted and backed up.
   holding: with bits 0, 1 says the only thing missing is the room's acceptance (a member arrived or left, so the whole room must be accepted
   again): this game is in the same room with the rule on, a normal save and no opt-out. The engines wait (nothing is run, sent, taken or
   recorded) and the breaks this game knows stay, as long as its own session (session[self]) is the same, so a member that arrives later is
   given them. 0 with bits 0 (the rule off, an opt-out, a temporary copy, not played, left the room) forgets everything. */
typedef struct {
    unsigned bits;
    int self;                                    /* this game's member id, 1..8 */
    uint64_t session[COOP_OWNER_MEMBERS + 1];    /* the roster's session of each member, 0 for none (this game's own included) */
    uint32_t accepted;                           /* bit per accepted member (full acceptance), this game's own bit ignored */
    uint64_t area;                               /* coop_owner_area_token of this game's map; 0: not in a world (title, loading) */
    unsigned status;                             /* COOP_OWNER_ST_*: this game is loading, paused, dead or downed */
    unsigned holding;                            /* see above: only with bits 0 */
} CoopWorldRoom;

typedef struct {
    uint32_t pushed, lost, taken, refused, waited, expired, limited, breaks_sent, breaks_known, breaks_applied, own_full;
} CoopWorldStats;

typedef struct { uint8_t event, from; uint16_t n; uint64_t session, at_ms; uint8_t bytes[COOP_WORLD_SLOT_BYTES]; } CoopWorldSlot;
typedef struct { uint8_t used, from; uint16_t n; uint64_t session, at_ms; uint8_t bytes[COOP_WORLD_WAIT_BYTES]; } CoopWorldHeld;
typedef struct { uint64_t session, at_ms; uint32_t tokens; } CoopWorldBucket;
typedef struct { uint64_t area; CoopObjectId id; } CoopWorldOwn;

typedef struct {
    CoopWorldSink sink;
    CoopWorldRoom room;
    int running;                                 /* the engines were made for room.self and bits != 0 */
    int kept;                                    /* waiting (room.holding): the ledger and `own` below are kept for kept_self / kept_session */
    int kept_self;
    uint64_t kept_session;
    CoopOwner owner;
    CoopLedger ledger;
    /* what the session's thread pushed and the game's thread has not taken yet, oldest first from `head` */
    CoopWorldSlot slot[COOP_WORLD_SLOTS];
    uint32_t head, count;
    CoopWorldSlot big;                           /* the newest SET, taken once a frame (its bytes are in big_bytes) */
    uint8_t big_bytes[COOP_LEDGER_SET_BYTES];
    int big_used;
    CoopWorldHeld held[COOP_WORLD_WAIT];
    CoopWorldBucket bucket[COOP_OWNER_MEMBERS + 1];
    CoopWorldOwn own[COOP_WORLD_OWN];
    uint32_t own_n, own_next;
    CoopWorldStats stats;
} CoopWorld;

/* A world with no room: nothing is shared, nothing is kept. sink may be NULL (nothing is sent). */
void coop_world_init(CoopWorld *w, const CoopWorldSink *sink);
/* The rule's value (COOP_RULE_WORLD) of a signed room as this build acts on it: 0 when the rule is absent (a registry default is not consent),
   off, or has no bit this build supports. */
unsigned coop_world_rule_bits(const CoopRules *rules);
/* The room as consent, the roster and the game say it, on the game's thread; call whenever any of it changes (once a frame is fine). bits 0
   without holding, another member id, no members or room NULL stops the engines and forgets everything the layer kept; bits 0 with holding
   (the room waits for its acceptance) stops them and keeps the breaks, for the same member id and own session; a new roster, area or status goes
   to the engines. */
void coop_world_room(CoopWorld *w, const CoopWorldRoom *room, uint64_t now);
/* From the session's thread: a message of kind 11 (event 0) or a reliable event of kind 12 (event 1) from member `from` whose session is
   `session` (the session's own). 1 when kept, 0 when the world is off, the bytes are not an engine message or the ring is full. */
int coop_world_push(CoopWorld *w, int event, int from, uint64_t session, const uint8_t *bytes, size_t n, uint64_t now);
/* Once a frame, on the game's thread: the pushed inputs go through the checks above into the engines (up to COOP_WORLD_PER_FRAME), the
   inputs that wait are tried again, and the engines' timers run and send. */
void coop_world_frame(CoopWorld *w, uint64_t now);

/* ---- breaks (this game's own area) */
/* This game saw `id` break. 1 when the room did not know it (recorded and sent to the members in the area), 0 when it was known, the world is
   off for breakables or the game is in no area. A break the room already had is never this game's own: it is not remembered as one. */
int coop_world_break(CoopWorld *w, CoopObjectId id, uint64_t now);
/* 1 when the room broke `id` in this game's area and this game did not: the game side applies it to its own copy of the thing, if it lists
   it. 0 otherwise, including when this game broke it itself (the game keeps what it did itself). */
int coop_world_room_broke(const CoopWorld *w, CoopObjectId id);
/* The game side applied the room's break to its copy (counted). */
void coop_world_applied(CoopWorld *w);

/* ---- questions for the game side and for logs */
int coop_world_on(const CoopWorld *w, unsigned bit);            /* 1 when the room shares this kind of thing now (engines run, game in an area) */
uint32_t coop_world_in_area(const CoopWorld *w);                /* bit per accepted member (not this game) known to be in this game's area */
unsigned coop_world_players(const CoopWorld *w);                /* accepted members in this game's area, fit, this game included: the difficulty's count */
#endif
