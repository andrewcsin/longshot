/* (longshot) The shared world's ledgers, game-free: what every peer keeps so that a hit counts once, a broken pot stays broken, a kill is
   not forgotten and a made object is told from a missed one. No socket, no thread, no clock of its own, no guest memory
   (docs/coop.md, "The shared world: owners and ledgers"). Every figure is merged by an operation that gives the same answer in any
   order, any number of times, so a lost, repeated or reordered message cannot change a result, only delay it:

     - damage: each player's running total per enemy, merged by the highest value, then summed. Two players that strike at once, each
       sending a total of 2, make 4; a total sent twice or late changes nothing. A new owner's life is capped at max_life - sum, which
       is what makes a hand-over unable to heal. A player's total reaches us only from that player's own session, or in the state a
       current owner hands over (the layer checks the sender is the owner).
     - breaks and kills: monotone sets per area, merged by union (a kill's value is a generation, merged by the highest). They only
       grow while an area is occupied; a newcomer asks and the lowest session in the area answers, then everyone after one second.
       The generation of an object is one more than the highest generation recorded dead, so a respawn is a new life with new totals.
     - made objects: a made object is named (maker's session, counter). The counters of a maker run 1, 2, 3...; the receiver keeps
       the highest seen and a window of 64 below it, so a counter that skips is a gap to ask the maker about and one that arrives
       later fills it.

   Times are the receiver's own monotonic milliseconds. Every message is bounded, versioned and exact. The room key is shared, so none
   of this is protection against a trusted member lying; it bounds what a lie can do (a table that only grows to its cap, totals that
   cannot pass the object's plausibility cap, a generation that cannot jump past a recorded kill) and refuses what is made up in
   another member's name. Caller serializes every call; callbacks must not call the ledger again. */
#ifndef COOP_LEDGER_H
#define COOP_LEDGER_H
#include <stddef.h>
#include <stdint.h>

#include "coop_owner.h"

enum {
    COOP_LEDGER_VERSION = 1,
    COOP_LEDGER_MEMBERS = 8,
    COOP_LEDGER_AREAS = 4,         /* areas whose sets are kept: this game's and the last three it left */
    COOP_LEDGER_BREAKS = 512,      /* per area, never evicted; a full set refuses new entries */
    COOP_LEDGER_KILLS = 256,
    COOP_LEDGER_OBJECTS = 64,      /* enemies with damage totals */
    COOP_LEDGER_PLAYERS = 16,      /* sessions that have hit one enemy */
    COOP_LEDGER_MAKERS = 16,       /* maker sessions whose counters are watched */
    COOP_LEDGER_AHEAD = 16,        /* totals held for a life whose kill has not reached this game yet */
    COOP_LEDGER_DAMAGE_MAX = 16,   /* entries of one DAMAGE or DELTA */
    COOP_LEDGER_ASK_MAX = 16,      /* counters of one MADE_ASK */
    COOP_LEDGER_SET_BYTES = 14 + 20 * (COOP_LEDGER_BREAKS + COOP_LEDGER_KILLS)   /* a SET: 15,374 bytes, inside one reliable event (16 KiB) */
};
enum {
    COOP_LEDGER_TOTAL_MAX = 1 << 24,   /* one player's total, in the layer's own life units; saturates here */
    COOP_LEDGER_GEN_MAX = 1 << 20
};
#define COOP_MADE_MAX 0xFFFFFFF0u      /* the counter never wraps: a maker out of counters makes no more */
/* milliseconds */
enum {
    COOP_LEDGER_FLUSH_MS = 100,        /* a changed total is sent at most this often per enemy */
    COOP_LEDGER_WAIT_MS = 3000,        /* a newcomer waits this long for another member to show in its area before it stops asking */
    COOP_LEDGER_RETRY_MS = 1000,       /* an ask not answered is asked again of everyone */
    COOP_LEDGER_ANSWER_MS = 1000,      /* a member is answered at most this often */
    COOP_LEDGER_ASK_TRIES = 4,         /* attempt 0 goes to the lead alone, 1..3 to everyone in the area */
    COOP_LEDGER_SYNC_MS = 5000         /* once settled, one member at a time (in turn) is asked whether its sets are the same: a reliable event
                                          that missed a member (it was between areas) is found by comparing digests, not by trusting it arrived */
};
enum { COOP_LEDGER_BREAK = 1, COOP_LEDGER_KILL = 2, COOP_LEDGER_RESET = 4 };   /* the two sets; a mask of both is 3 (SET_ASK). RESET is a DELTA kind only: a generation that ended without a death, which the kill set keeps flagged */

/* message types (the owner engine's are 1..7; the version byte and the type byte come first in every message) */
enum { COOP_LEDGER_DAMAGE = 16, COOP_LEDGER_DELTA = 17, COOP_LEDGER_SET_ASK = 18, COOP_LEDGER_SET = 19, COOP_LEDGER_MADE_ASK = 20, COOP_LEDGER_SEED = 21 };
enum { COOP_LEDGER_DAMAGE_HEAD = 31, COOP_LEDGER_DELTA_HEAD = 12, COOP_LEDGER_SET_ASK_BYTES = 24, COOP_LEDGER_SET_HEAD = 14,
       COOP_LEDGER_MADE_ASK_HEAD = 11, COOP_LEDGER_SEED_HEAD = 33 };
enum { COOP_LEDGER_PCT_MIN = 100, COOP_LEDGER_PCT_MAX = 800 };   /* a life's percentage on the wire: 100% is its own life, an enemy's is at most 400% and a boss's 800% (coop_world.h) */

/* u8 version, u8 type, u64 area, id, u32 generation (1..COOP_LEDGER_GEN_MAX), u8 n (1..16), n x (u64 session, u32 total). No session twice. */
typedef struct {
    uint64_t area;
    CoopObjectId id;
    uint32_t gen;
    uint8_t n;
    struct { uint64_t session; uint32_t total; } e[COOP_LEDGER_DAMAGE_MAX];
} CoopLedgerDamageMsg;
size_t coop_ledger_damage_pack(uint8_t *out, size_t cap, const CoopLedgerDamageMsg *m);   /* 0 when it does not fit or is not valid */
int coop_ledger_damage_parse(const uint8_t *bytes, size_t n, CoopLedgerDamageMsg *out);

/* u8 version, u8 type, u64 area, id, u32 generation (1..COOP_LEDGER_GEN_MAX), u16 pct (COOP_LEDGER_PCT_MIN..COOP_LEDGER_PCT_MAX), u8 n (1..16), n x (u64 session, u32 total).
   No session twice. What the owner of an enemy tells a game that lists it and may not have it (a newcomer to the enemy; a hand-over's state is the same bytes):
   every player's total of the life, which a DAMAGE message does not carry (it takes a player's total from that player alone), and the life's percentage. */
typedef struct {
    uint64_t area;
    CoopObjectId id;
    uint32_t gen;
    uint16_t pct;
    uint8_t n;
    struct { uint64_t session; uint32_t total; } e[COOP_LEDGER_DAMAGE_MAX];
} CoopLedgerSeedMsg;
size_t coop_ledger_seed_msg_pack(uint8_t *out, size_t cap, const CoopLedgerSeedMsg *m);   /* 0 when it does not fit or is not valid */
int coop_ledger_seed_msg_parse(const uint8_t *bytes, size_t n, CoopLedgerSeedMsg *out);

/* u8 version, u8 type, u64 area, u8 kind (COOP_LEDGER_BREAK, _KILL or _RESET), u8 n (1..16), n x (id, u32 value). A break's value is 1, a kill's the
   generation that died, a RESET's the generation that ended without a death (never a flag: the kill set keeps it flagged, which only a SET carries). */
typedef struct {
    uint64_t area;
    uint8_t kind, n;
    struct { CoopObjectId id; uint32_t value; } e[COOP_LEDGER_DAMAGE_MAX];
} CoopLedgerDeltaMsg;
size_t coop_ledger_delta_pack(uint8_t *out, size_t cap, const CoopLedgerDeltaMsg *m);
int coop_ledger_delta_parse(const uint8_t *bytes, size_t n, CoopLedgerDeltaMsg *out);

/* u8 version, u8 type, u64 area, u8 kinds (1..3), u8 attempt (0..3), u16 breaks held, u16 kills held, u64 digest of what is held. */
typedef struct { uint64_t area, digest; uint8_t kinds, attempt; uint16_t breaks, kills; } CoopLedgerSetAsk;
size_t coop_ledger_set_ask_pack(uint8_t *out, size_t cap, const CoopLedgerSetAsk *m);
int coop_ledger_set_ask_parse(const uint8_t *bytes, size_t n, CoopLedgerSetAsk *out);

/* u8 version, u8 type, u64 area, u16 nb, u16 nk, nb x (id, u32 1), nk x (id, u32 generation). Read in place: it is too big for a struct. */
typedef struct { uint64_t area; uint16_t breaks, kills; } CoopLedgerSetHead;
int coop_ledger_set_head(const uint8_t *bytes, size_t n, CoopLedgerSetHead *out);   /* 1 when the whole message is exact and every entry valid */

/* u8 version, u8 type, u64 maker session, u8 n (1..16), n x u32 counter (1..COOP_MADE_MAX): the receiver missed these made objects. */
typedef struct { uint64_t maker; uint8_t n; uint32_t counter[COOP_LEDGER_ASK_MAX]; } CoopMadeAsk;
size_t coop_made_ask_pack(uint8_t *out, size_t cap, const CoopMadeAsk *m);
int coop_made_ask_parse(const uint8_t *bytes, size_t n, CoopMadeAsk *out);

int coop_ledger_type(const uint8_t *bytes, size_t n);   /* the type of a ledger message with this version, else 0 */

/* ---- made objects */
typedef struct { uint64_t session; uint32_t last; } CoopMadeMaker;
/* The next made-object id of this game's session (counter 1, 2, 3...). 0 when session is 0 or the counters ran out; an id is never made twice. */
int coop_made_next(CoopMadeMaker *m, CoopObjectId *id);
enum { COOP_MADE_NEW = 1, COOP_MADE_GAP, COOP_MADE_LATE, COOP_MADE_DUP, COOP_MADE_OLD, COOP_MADE_BAD };
/* from..to: the counters that were skipped, set for COOP_MADE_GAP. The first counter seen from a maker is its base: earlier ones were made
   before this game could hear them and are not gaps. */
typedef struct { uint32_t from, to; } CoopMadeGap;

/* ---- the ledger */
typedef struct {
    /* Every send says the area it is about: member 0 means every accepted member in it (the layer knows who: coop_owner_area_members).
       reliable: an event the session must deliver. Returns 1 when queued, 0 when the session had no room: the ledger tries again. */
    int (*send)(void *user, int member, uint64_t area, int reliable, const uint8_t *bytes, size_t n);
    /* A break or a kill that the room added and this game did not have (not this game's own): queue the work for the game thread. */
    void (*set)(void *user, uint64_t area, int kind, CoopObjectId id, uint32_t value);
    /* A player's total for an enemy rose through a message: the owner applies the difference. */
    void (*damage)(void *user, uint64_t area, CoopObjectId id, uint32_t gen, uint64_t session, uint32_t total);
    void *user;
} CoopLedgerSink;

typedef struct {
    uint32_t delta_in, delta_new, set_in, set_new, asks_in, answers, asked, ask_failed, refused, ignored, ahead, obsolete, full,
             damage_in, damage_raised, synced, made_new, made_gap, made_late, made_dup, made_old, made_lost;
} CoopLedgerStats;

typedef struct { CoopObjectId id; uint32_t value; uint8_t pending; } CoopLedgerEntry;   /* pending: this game's own, not yet sent */
typedef struct {
    uint64_t area, seen_ms;
    uint16_t nb, nk;
    uint8_t used;
    CoopLedgerEntry b[COOP_LEDGER_BREAKS], k[COOP_LEDGER_KILLS];
} CoopLedgerArea;
typedef struct {
    uint64_t area, sent_ms, session[COOP_LEDGER_PLAYERS];
    CoopObjectId id;
    uint32_t gen, cap, total[COOP_LEDGER_PLAYERS], sent_total;
    uint8_t used, n;
} CoopLedgerDamage;
typedef struct { uint64_t session, bits, seen_ms; uint32_t first, high; uint8_t used; } CoopLedgerMaker;
/* a total of a life that the kill which would make it the next one has not yet reached this game: held, then merged when it does */
typedef struct { uint64_t area, session; CoopObjectId id; uint32_t gen, total; uint8_t used; } CoopLedgerAhead;

typedef struct {
    int self;
    CoopLedgerSink sink;
    uint64_t session[COOP_LEDGER_MEMBERS + 1];
    uint32_t accepted;
    uint64_t area, now, answered_ms[COOP_LEDGER_MEMBERS + 1];
    /* the newcomer's ask for the area's sets */
    uint8_t ask_state, ask_tries, ask_sync;
    uint32_t ask_to;                   /* members asked: only their SET is taken */
    uint64_t ask_ms, ask_since, sync_ms;
    int sync_last;
    CoopLedgerStats stats;
    CoopLedgerArea a[COOP_LEDGER_AREAS];
    CoopLedgerDamage d[COOP_LEDGER_OBJECTS];
    CoopLedgerMaker made[COOP_LEDGER_MAKERS];
    CoopLedgerAhead ahead[COOP_LEDGER_AHEAD];
    unsigned ahead_next;
    uint8_t scratch[COOP_LEDGER_SET_BYTES];   /* a SET is built here: nothing is allocated and the stack stays small */
} CoopLedger;

void coop_ledger_init(CoopLedger *l, int self, const CoopLedgerSink *sink);
/* The room as consent and the roster say it, as for the owner engine. A member whose session changed or who is not accepted any more is
   forgotten as a sender at once. */
void coop_ledger_roster(CoopLedger *l, const uint64_t sessions[COOP_LEDGER_MEMBERS + 1], uint32_t accepted_mask, uint64_t now);
/* This game's own area (coop_owner_area_token, 0: not in a world). Entering one starts the newcomer's ask; its sets are kept (up to
   COOP_LEDGER_AREAS areas, the longest-left one dropped first). */
void coop_ledger_area(CoopLedger *l, uint64_t area, uint64_t now);

/* ---- the sets (this game's own area) */
int coop_ledger_break(CoopLedger *l, CoopObjectId id, uint64_t now);                  /* 1 when new: recorded and sent; 0 when known or refused */
int coop_ledger_kill(CoopLedger *l, CoopObjectId id, uint32_t gen, uint64_t now);     /* gen: the generation that died (coop_ledger_gen before it) */
/* The life of the enemy that is alive ends without a death (a boss whose fight nobody that is ready is in any more): the next generation starts, its totals are
   gone and a stale total of the old one moves nothing. Recorded in the kill set beside the kills (a newcomer's SET and the comparison carry it) and sent once as a
   RESET. 1 when new and recorded, 0 when the generation cannot go higher or the area is not set. */
int coop_ledger_abandon(CoopLedger *l, CoopObjectId id, uint64_t now);
int coop_ledger_broken(const CoopLedger *l, CoopObjectId id);
uint32_t coop_ledger_killed(const CoopLedger *l, CoopObjectId id);                    /* the highest generation recorded dead, 0 for none */
uint32_t coop_ledger_abandoned(const CoopLedger *l, CoopObjectId id);                 /* the highest generation recorded abandoned (ended without a death), 0 for none */
uint32_t coop_ledger_gen(const CoopLedger *l, CoopObjectId id);                       /* the generation alive: one more than the highest dead or abandoned */
unsigned coop_ledger_count(const CoopLedger *l, int kind);

/* ---- damage totals (this game's own area) */
/* The plausibility cap of any one player's total for this enemy (its life times a margin, in the layer's units); a total above it is refused.
   Default COOP_LEDGER_TOTAL_MAX. */
void coop_ledger_cap(CoopLedger *l, CoopObjectId id, uint32_t cap, uint64_t now);
/* This game's hit: its own total for the enemy's current generation rises by amount (saturating at the cap). Returns that total, 0 when the
   enemy is dead, the table is full or the area is not set. The change is sent at most every COOP_LEDGER_FLUSH_MS (see coop_ledger_tick). */
uint32_t coop_ledger_hit(CoopLedger *l, CoopObjectId id, uint32_t amount, uint64_t now);
uint32_t coop_ledger_total(const CoopLedger *l, CoopObjectId id);                     /* every player's total, summed (saturating) */
uint32_t coop_ledger_player_total(const CoopLedger *l, CoopObjectId id, uint64_t session);
uint32_t coop_ledger_life_cap(const CoopLedger *l, CoopObjectId id, uint32_t max_life);   /* max_life minus the sum, not below 0: the most life it may have */
/* What a hand-over and a newcomer's seed carry: every player's total for the enemy's current life and the life's percentage (`pct`, COOP_LEDGER_PCT_MIN..MAX), as a
   SEED message (up to 16 players). 0 when there is none: no totals, or a percentage out of range. */
size_t coop_ledger_seed_pack(const CoopLedger *l, CoopObjectId id, unsigned pct, uint8_t *out, size_t cap);
/* The same taken from a current owner (the layer has checked the sender owns the enemy): entries of any session, each only merged by the highest. Returns how many
   totals rose, -1 when the message is not exact. *pct_out (may be NULL) gets the percentage the owner says when the message is exact (0 when it is not). The ledger
   does not keep the percentage: the layer fixes the life's with it. */
int coop_ledger_seed_take(CoopLedger *l, const uint8_t *bytes, size_t n, unsigned *pct_out, uint64_t now);

/* ---- messages and time */
enum { COOP_LEDGER_APPLIED = 1, COOP_LEDGER_IGNORED = 0, COOP_LEDGER_REFUSED = -1 };
/* A DAMAGE, DELTA, SET_ASK or SET from member `from` (the session's sender after its checks). MADE_ASK is read by coop_made_ask_parse in the layer, not here: the
   ledger has no made objects to resend; a SEED is read by the layer too (only a current owner's is taken, coop_ledger_seed_take) and is refused here. */
int coop_ledger_receive(CoopLedger *l, int from, const uint8_t *bytes, size_t n, uint64_t now);
/* Timers: changed totals are sent, a newcomer's ask goes out and is repeated. area_members: bit per accepted member in this game's area
   (coop_owner_area_members); lead: the member that leads it (coop_owner_area_lead excluding this game), 0 for none. */
void coop_ledger_tick(CoopLedger *l, uint64_t now, uint32_t area_members, int lead);

/* ---- made objects seen */
/* A made-object announcement from member `from`: its id must name that member's own session. Says whether it is the next counter, skipped
   some (gap), filled an earlier gap, repeated or too old to say. */
int coop_ledger_made(CoopLedger *l, CoopObjectId id, int from, uint64_t now, CoopMadeGap *gap);
/* The counters of a maker's session still missing inside its window (those below it are lost for good). How many were written. */
unsigned coop_ledger_made_missing(const CoopLedger *l, uint64_t session, uint32_t *counters, unsigned cap);
#endif
