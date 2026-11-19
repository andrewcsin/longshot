/* (longshot) The shared world's layer, game-free: ties the owner election (coop_owner.h) and the ledgers (coop_ledger.h) to the session's
   messages and to the room's consent, and hands the game side what it has to do. No socket, no thread, no lock, no clock of its own, no guest
   memory (docs/coop.md, "The shared world: owners and ledgers" and "What is shared, and what is not").

   Who calls what:
     - the session's thread (a message of kind 11 or an event of kind 12 arrives): coop_world_push copies the bytes into a bounded ring. It
       decides nothing and touches no engine. The game side holds one lock around every call of this layer, so push and the rest never overlap.
     - the game's own thread (Link's update, once a frame): coop_world_room says what the room allows and where this game is; coop_world_frame
       takes what was pushed through the checks below into the engines, runs their timers and sends what they say.
     - the same thread asks what to do: coop_world_break (this game broke something) and coop_world_room_broke (the room broke it); for enemies
       (round 2) the walk lists each one it has (coop_world_enemy_list, every walk), tells the layer each hit and each death (coop_world_enemy_hit, _kill),
       reads what is left of an enemy's life and whether the room killed it (_view, coop_world_room_killed) and says how near its Link is (_hint).

   What is checked, in this order, before anything a peer said changes anything here:
     1. the room's signed rule says this kind of thing is shared (`bits`), this game has not opted out, the room is accepted on a normal save
        (the caller sends bits 0 otherwise: no engine runs, nothing is kept) and the sender is an accepted session of the roster;
     2. the message is exact for the engine it belongs to (every parser takes exactly its length);
     3. a break or a damage total counts only from a member this game has heard name its own area in a PRESENT: until then it waits (at most
        COOP_WORLD_WAIT_MS) and is then dropped, which the ledgers' periodic comparison repairs;
     4. at most COOP_WORLD_DELTA_BURST entries of break or kill at once and COOP_WORLD_DELTA_PER_S a second from one session (the rest is repaired
        by the comparison, never lost for good);
     5. a kill is taken only for an enemy this game lists, of the life it has or an earlier one, from the member it knows as the owner or when the
        totals reach the life (kills_unproven counts the rest).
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
    COOP_WORLD_ENEMIES = 2,      /* enemies (the family the game side lists; round 2: the Deku Baba): one life, one owner, one kill for everyone in the area */
    COOP_WORLD_DROPS = 4,
    COOP_WORLD_SHOTS = 8,
    COOP_WORLD_MADE = 16,
    COOP_WORLD_BOSSES = 32,      /* bosses (round 3: Queen Gohma): the same, listed with COOP_OBJ_BOSS; a bit of its own so that enemies can be shared before a boss is, and a bosses-only room shares no enemy */
    COOP_WORLD_BITS = 63,
    COOP_WORLD_SUPPORTED = COOP_WORLD_BREAKABLES | COOP_WORLD_ENEMIES | COOP_WORLD_BOSSES   /* the bits this build acts on: a room that signs more changes nothing for the rest */
};
enum {
    COOP_WORLD_SLOTS = 32,               /* pushed and not yet taken (a SET, up to 15,374 bytes, has a slot of its own) */
    COOP_WORLD_SLOT_BYTES = 1024,        /* PRESENT is at most 832, OWNERS 971, BATCH 1019, STATE 224 */
    COOP_WORLD_PER_FRAME = 24,           /* inputs taken per frame */
    COOP_WORLD_WAIT = 12,                /* inputs that wait for a sender's PRESENT */
    COOP_WORLD_WAIT_BYTES = 352,         /* a DELTA is at most 12 + 20 * 16 = 332 bytes, a DAMAGE 31 + 12 * 16 = 223 */
    COOP_WORLD_OWN = 1024,               /* breaks this game made itself, in the areas it keeps */
    COOP_WORLD_DELTA_BURST = 32,
    COOP_WORLD_DELTA_PER_S = 8
};
/* enemies: the layer's life unit is a hundredth of a game life point, so a scaled hit (a hit of 2 on an enemy with 140% of its life counts 142, not 1 or 2)
   is never rounded away */
enum {
    COOP_WORLD_ENEMIES_MAX = 64,           /* enemies tracked in this game's area (the ledger keeps totals for 64) */
    COOP_WORLD_LIFE_UNIT = 100,
    COOP_WORLD_LIFE_PER_PLAYER_PCT = 40,   /* difficulty (rule 51 = 1): the enemy's life is +40% for each extra player in the area ... */
    COOP_WORLD_LIFE_PCT_MAX = 400,         /* ... at most +300% */
    COOP_WORLD_BOSS_PCT_PER_PLAYER = 100,  /* ... and a boss's life is +100% for each extra member that lists it ... */
    COOP_WORLD_BOSS_PCT_MAX = 800,         /* ... at most +700% (eight members) */
    COOP_WORLD_BASE_LIFE_MAX = 4096,       /* game life points of one enemy */
    COOP_WORLD_ASKS = 8                    /* hand-over questions waiting to be answered */
};
enum { COOP_DIFFICULTY_OFF = 0, COOP_DIFFICULTY_AUTO = 1 };
/* milliseconds */
enum { COOP_WORLD_WAIT_MS = 3000, COOP_WORLD_BATCH_MS = 250,   /* (twenty batches in a row lost, 5 s of them, to make a live owner silent for COOP_OWNER_SILENT_MS: at one in five lost, one chance in about 10^14) */
       COOP_WORLD_ABANDON_MS = 20000,   /* a boss this game lists unready, with a life that has totals, that no ready member lists for this long: its fight is over without a death */
       COOP_WORLD_STATUS_MS = 1000 };   /* a game that waits says a changed status (coop_world_status) once a second at most */
/* A member that goes silent (a stalled game, lists that did not come) still COUNTS in a life's or a fight's percentage this long after its last list, unless it left, changed area or says it is
   loading, paused, dead or downed (coop_world_players, coop_owner_counted). Who may OWN an enemy is still a question of the 6 s of COOP_OWNER_LIST_TTL_MS: the grace is for counting only. */
enum { COOP_WORLD_COUNT_GRACE_MS = 15000 };

/* The owner's batch (a datagram of kind 11, type 8 beside the engines' 1..7 and 16..20): every enemy the sender owns, named at least every
   COOP_WORLD_BATCH_MS, with its epoch and what the sender says of it. The owner engine takes an owner that is not heard for COOP_OWNER_SILENT_MS (5 s)
   for gone, so without it ownership would pass back and forth between two games that are both there; a batch is also where the state of an enemy that
   moves will ride (a later round: this one shares the life and the death of enemies that stand still). u8 version (COOP_WORLD_VERSION), u8 type
   COOP_WORLD_BATCH, u64 area, u8 n (1..COOP_WORLD_BATCH_MAX), n x (id, u32 epoch, u8 flags COOP_OBJ_*). Every parser takes exactly its length. */
enum { COOP_WORLD_VERSION = 1, COOP_WORLD_BATCH = 8, COOP_WORLD_BATCH_MAX = 48, COOP_WORLD_BATCH_HEAD = 11, COOP_WORLD_BATCH_ENTRY = 21 };
typedef struct {
    uint64_t area;
    uint8_t n;
    struct { CoopObjectId id; uint32_t epoch; uint8_t flags; } e[COOP_WORLD_BATCH_MAX];
} CoopWorldBatch;
size_t coop_world_batch_pack(uint8_t *out, size_t cap, const CoopWorldBatch *b);   /* 0 when it does not fit or is not valid */
int coop_world_batch_parse(const uint8_t *bytes, size_t n, CoopWorldBatch *out);   /* 1 when exact and valid */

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
    unsigned difficulty;                         /* rule 51 coop_difficulty: COOP_DIFFICULTY_OFF (also absent) or COOP_DIFFICULTY_AUTO */
} CoopWorldRoom;

typedef struct {
    uint32_t pushed, lost, taken, refused, waited, expired, limited, breaks_sent, breaks_known, breaks_applied, own_full;
    uint32_t enemy_hits, kills_sent, kills_refused, kills_unproven, handovers_given, handovers_taken, asks_declined, asks_lost;
    uint32_t seeds_sent, seeds_taken, seeds_unproven;   /* the owner's totals and percentage told to a member that lists the enemy: sent, taken, refused (not from the owner) */
    uint32_t resets_sent, resets_unproven;   /* a boss's life this game ended without a death (an orphaned fight, see COOP_WORLD_ABANDON_MS): told; a RESET from another game this game could not believe */
    uint32_t hits_provisional, pct_replaced;   /* this game's own hits counted with a provisional percentage (it did not own the enemy and the owner's had not reached it); provisional percentages that the owner's replaced with another one (the two games counted other members) */
} CoopWorldStats;

typedef struct { uint8_t event, from; uint16_t n; uint64_t session, at_ms; uint8_t bytes[COOP_WORLD_SLOT_BYTES]; } CoopWorldSlot;
typedef struct { uint8_t used, from; uint16_t n; uint64_t session, at_ms; uint8_t bytes[COOP_WORLD_WAIT_BYTES]; } CoopWorldHeld;
typedef struct { uint64_t session, at_ms; uint32_t tokens; } CoopWorldBucket;
/* a break (kill 0) or a kill (kill 1, gen: the life that ended) this game made itself: the room never applies it back to this game */
typedef struct { uint64_t area; CoopObjectId id; uint32_t gen; uint8_t kill; } CoopWorldOwn;
/* an enemy this game lists: the capacity it was listed with (game life points times COOP_WORLD_LIFE_UNIT), the life (generation) it is of, the life
   percentage that life started with, and the facts a life keeps while this game's listing does not: gone (the walk unlisted it: a started or dead life is
   remembered, any other is freed), forgot (the owner engine was told the life is over). boss: its class is the first listing's (COOP_OBJ_BOSS); ready: a boss's
   latched readiness; flags: what the last walk said; carry: a boss's remainder of the scaled damage of this game's own hits (see coop_world_scaled_damage_carry);
   seeded: bit m when this game, as owner, has told member m the life's totals and percentage (coop_ledger_seed_pack) since m listed it; orphan_ms: since when a boss
   has had no ready member listing it while this game lists it unready (0 for not now), see COOP_WORLD_ABANDON_MS; provisional: the life started here while another
   member owns the enemy (rule 51 on) and no seed or hand-over has told this game the owner's percentage: pct is this game's own count's until it is told (a seed, a hand-over's state; a
   different one is counted in pct_replaced) or this game becomes the owner (the percentage is then the life's) */
typedef struct { CoopObjectId id; uint32_t base, pct, gen; uint16_t carry, seeded; uint8_t used, started, gone, forgot, boss, ready, flags, provisional; uint64_t orphan_ms; } CoopWorldEnemy;
typedef struct { CoopObjectId id; int member; } CoopWorldAsk;
/* the owner engine's list counter (PRESENT) and the member id and session it belongs to, as they were when a running engine was dropped (a wait, a stop): the engine made again
   for the same member in the same session goes on from `last`, so the peers take its lists at once (coop_owner_resume) */
typedef struct { int self; uint64_t session; uint32_t last; } CoopWorldPresentSeq;
/* what the owner engine knew of one member (its session, the area it was in, when this game last took its list) when a running engine was dropped by a wait: given back to the engine made again
   (coop_owner_recall), once, so that its claims and its owner's batches reach the member at once and not after the member's next list */
typedef struct { uint64_t session, area, seq_at; } CoopWorldRecall;

typedef struct {
    CoopWorldSink sink;
    CoopWorldRoom room;
    int running;                                 /* the engines were made for room.self and bits != 0 */
    int kept;                                    /* waiting (room.holding): the ledger and `own` below are kept for kept_self / kept_session */
    int kept_self;
    uint64_t kept_session, kept_area, status_ms;   /* kept_area: the area of the engine a wait dropped; status_ms: when a status was last said while waiting (0 for never) */
    uint32_t kept_to;                            /* the members a wait may tell (accepted, with a session, not this game) */
    unsigned status_said;                        /* the status of that PRESENT (0: none said since the wait began) */
    CoopWorldPresentSeq present_seq;             /* survives a wait and a stop, as the sink and the statistics do */
    CoopWorldRecall recall[COOP_OWNER_MEMBERS + 1];   /* what a wait took from the engine, for the start that follows it (a stop forgets it) */
    int recalls;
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
    CoopWorldEnemy enemy[COOP_WORLD_ENEMIES_MAX];
    CoopWorldAsk ask[COOP_WORLD_ASKS];           /* the owner engine's ASKED events, answered once the engine call that raised them is over */
    unsigned asks;
    uint64_t batch_ms;                           /* when this game last named what it owns (COOP_WORLD_BATCH_MS) */
    uint32_t in_seen;                            /* the members in this game's area at the last frame: a member that was not is told this game's damage totals again */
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
   to the engines. Whatever stopped the engines (a wait or a stop), the list counter of the engine that ran (PRESENT) goes on when the same member id runs again
   in the same session: the peers take a list only above the last they took, so an engine that started at 1 again would be ignored by them for 6 s. A wait (not a stop) also gives the engine
   made again where each member was and when its list was taken (coop_owner_recall), so that its first claim and its owner's batch reach the members at once, not after each one's next list:
   an owner that waits a few seconds is then silent to its peers for the wait and the election's settle only, and COOP_OWNER_SILENT_MS (5 s) is longer than that. */
void coop_world_room(CoopWorld *w, const CoopWorldRoom *room, uint64_t now);
/* A game that WAITS (bits 0 with holding: a closed gate) has no engine to say what it is doing, and its peers would take it for fit until its next list that never comes. The game side says its status
   (COOP_OWNER_ST_*: paused, dead) with this call, each frame that it holds, and the layer sends one PRESENT with it (no listings, the area the engine had, the counter of its lists going on) to the
   members the engine could tell; a status it said already, a status within COOP_WORLD_STATUS_MS of the last one said, bits that are not a status, no status and a game that is not waiting say nothing.
   The engine made again says it is fit with its first list. 1 when one was sent. */
int coop_world_status(CoopWorld *w, unsigned status, uint64_t now);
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

/* ---- enemies and bosses (this game's own area; the room must share COOP_WORLD_ENEMIES for an ordinary enemy, COOP_WORLD_BOSSES for a boss: either bit runs the machinery below for its own class) */
/* The percentage of an enemy's life a hit counts against: 100 with the difficulty off or one player, else 100 + COOP_WORLD_LIFE_PER_PLAYER_PCT for each
   player beyond the first (the count is coop_world_players, which holds a member for COOP_WORLD_COUNT_GRACE_MS after its last list), at most COOP_WORLD_LIFE_PCT_MAX.
   A life has ONE percentage, its OWNER's: fixed when the owner's life starts and told to every game that lists the enemy (the SEED). A game that is not the owner
   starts the life at this count of its own (marked provisional, counted) until the owner's percentage reaches it. */
unsigned coop_world_life_pct(unsigned difficulty, unsigned players);
/* A hit of `damage` game life points counted against an enemy whose life is pct percent of its own: damage * 100 * 100 / pct layer units, at least 1
   (0 for no damage; a pct of 0 is taken as 100; saturates at 2^32 - 1). */
uint32_t coop_world_scaled_damage(uint32_t damage, unsigned pct);
/* The percentage of a boss's life a hit counts against: 100 with the difficulty off or one member, else 100 + COOP_WORLD_BOSS_PCT_PER_PLAYER for each member
   beyond the first, at most COOP_WORLD_BOSS_PCT_MAX (eight members; a ninth cannot be in a room, and any count above 8 is the same 800). `listers` is the number of
   members that LIST the boss when its life starts as the OWNER counts them (coop_owner_counted: the fit ones, this game included, ready or not, and a member that went
   silent for up to COOP_WORLD_COUNT_GRACE_MS), not the players in the area: the arena is not a map of its own, so every player in the dungeon is in the boss's area.
   0 and 1 are 100. */
unsigned coop_world_boss_pct(unsigned difficulty, unsigned listers);
/* A hit of `damage` game life points counted against a life whose percentage is pct, with a carry: (damage * 10,000 + carry) / pct layer units, and the remainder
   goes to *carry_out (below pct; the caller keeps it per player and life and gives it back with the next hit). Over a fight the units a player's hits count are then
   exactly floor(points * 10,000 / pct), where coop_world_scaled_damage rounds each hit down (up to 4.8% of a boss's life at six to eight members, for 1-point hits).
   0 for no damage (carry unchanged); a pct of 0 is taken as 100; a carry that is not below pct is taken as 0; saturates at 2^32 - 1 (carry_out 0). carry_out may be NULL. */
uint32_t coop_world_scaled_damage_carry(uint32_t damage, unsigned pct, uint32_t carry, uint32_t *carry_out);
/* The rule's value of rule 51 (coop_difficulty) in a signed room: COOP_DIFFICULTY_AUTO only for the value 1; absent, 0, negative or any other value is
   COOP_DIFFICULTY_OFF. The caller puts it in CoopWorldRoom.difficulty. */
unsigned coop_world_difficulty(const CoopRules *rules);
/* ---- the damage the local Link takes (rule 52 coop_damage; the game side applies it at its own damage hook, see host/oot_coop_world.c) */
enum { COOP_WORLD_DAMAGE_PER_PLAYER_PCT = 20, COOP_WORLD_DAMAGE_PCT_MAX = 200, COOP_WORLD_BOSS_DAMAGE_PCT_MAX = 240 };
/* The percentage of a hit the local Link takes: 100 with the rule off or one member, else 100 + COOP_WORLD_DAMAGE_PER_PLAYER_PCT for each member beyond the first, at most
   COOP_WORLD_DAMAGE_PCT_MAX (a boss's: COOP_WORLD_BOSS_DAMAGE_PCT_MAX). `members` is the count of the fight: for a boss the members her life was fixed for (the owner's count, the same n as its
   life's percentage: coop_world_boss_pct), else the players in the area (coop_world_players). 0 and 1 are 100. */
unsigned coop_world_damage_pct(unsigned rule_on, unsigned members, int boss);
/* A hit of `damage` points (Link's life is in quarter hearts) taken at pct percent, with a carry: (damage * pct + carry) / 100, the remainder (below 100) to *carry_out, which the caller keeps
   and gives back with the next hit: over a fight the points taken are exactly floor(points * pct / 100), so a 1-point hit at 120% costs 1, 1, 1, 1 and then 2. 0 for no damage (carry unchanged);
   a pct of 0 is taken as 100; a carry that is not below 100 is taken as 0; saturates at 2^32 - 1 (carry_out 0). carry_out may be NULL. Never less than damage for a pct of 100 or more. */
uint32_t coop_world_damage_scaled(uint32_t damage, unsigned pct, uint32_t carry, uint32_t *carry_out);
/* The rule's value of rule 52 (coop_damage) in a signed room: 1 only for the value 1; absent, 0, negative or any other value is 0 (as coop_world_difficulty reads rule 51). */
unsigned coop_world_damage_rule(const CoopRules *rules);

/* One enemy as this game's walk lists it, every walk (a listing not repeated is dropped by the owner engine): id (a placed one: session 0 and the
   placement hash), the game life points it has when it is whole (1..COOP_WORLD_BASE_LIFE_MAX; the first listing's number stands), flags COOP_OBJ_*.
   Its class is the first listing's: a listing with COOP_OBJ_BOSS is a boss (needs COOP_WORLD_BOSSES, and not COOP_WORLD_ENEMIES), any other an ordinary
   enemy (needs COOP_WORLD_ENEMIES, and not COOP_WORLD_BOSSES); a later listing cannot change it, and the owner engine is told the class whatever the flags say.
   A boss is listed UNREADY until coop_world_enemy_ready says otherwise (below).
   1 when listed, 0 when the room does not share its class, the id, the life or the flags are not valid or
   the table is full. A first listing makes the enemy known to the owner election (whoever lists it can come to own it) and caps any one player's total at
   twice the life. A listing of a life that is over (the room killed it) is 1 and is not offered to the election. An enemy that was unlisted (below) after
   its life ended and is listed again is the next life: new totals, a percentage not yet fixed. */
int coop_world_enemy_list(CoopWorld *w, CoopObjectId id, uint32_t base_life, unsigned flags, uint64_t now);
/* This game no longer has it (the area unloaded it, the actor is gone): an owner says so and the next lister takes it. The totals stay, and a life that
   started or ended is remembered (its percentage; that a listing again is a respawn): call it when the actor leaves, not before. */
void coop_world_enemy_unlist(CoopWorld *w, CoopObjectId id, uint64_t now);
/* A boss's readiness, one way: the game side says each walk whether ITS OWN copy of the boss is in the fight (the observation of the adapter: it was seen in
   the pre-battle state this visit and is out of it). Until it says `ready` the layer lists the boss to the election with COOP_OBJ_UNREADY, whatever flags the
   walk passed: an unready game is never elected owner, never asked for the object and its copy is held at 1 like any other. Saying ready latches it for the
   visit and tells the election at once; a later `ready` of 0, a walk's own UNREADY bit and any word of another game (its list, its owner's batch: they describe
   that game) change nothing. The latch ends with the actor (coop_world_enemy_unlist: a boss that comes back is a new actor), the area, the room's bit or the world;
   a wait (a member arrives or leaves) does not end it. 1 when the boss is ready now, 0 when it is not, or is not a listed, living boss (an ordinary enemy has no
   readiness). */
int coop_world_enemy_ready(CoopWorld *w, CoopObjectId id, int ready, uint64_t now);
typedef struct {
    int owner;           /* the member that owns it, 0 for none yet (or for a dead one) */
    int mine;            /* this game owns it */
    int boss;            /* it is a boss (listed with COOP_OBJ_BOSS) */
    int ready;           /* a boss: this game's game side said it is ready (coop_world_enemy_ready; latched for the visit); 0 for an ordinary enemy */
    int started;         /* its life has started (a first total above 0): pct is fixed from then on (a provisional one is replaced by the owner's) */
    uint32_t gen;        /* the generation of the life this game has: one more than every life that ended (by a death or without one, see coop_ledger_abandon) */
    int killed;          /* a kill of its life is recorded (by anyone, this game included): the life is over */
    unsigned pct;        /* the percentage a hit counts against: the life's own once started, else the one a hit now would start it with */
    unsigned listers;    /* the fit members (this game included) that list it now (the listing's own lifetime: the election's question; the count of a percentage holds a silent member longer) */
    int provisional;     /* pct is this game's own count's, not yet the owner's (this game does not own the enemy, rule 51 is on and no seed or hand-over has told it the owner's); the hits counted meanwhile are in hits_provisional */
    uint32_t carry;      /* a boss: this game's remainder of the scaled damage so far (below pct): the next hit counts it, see coop_world_scaled_damage_carry */
    uint32_t total;      /* every player's total of this life, layer units (0 once it is killed: the ledger forgets it) */
    uint32_t remaining;  /* capacity minus the total, never below 0, layer units; 0 when killed. The game lowers its copy's life to ceil(remaining / COOP_WORLD_LIFE_UNIT), never raises it */
    uint32_t base;       /* capacity, layer units */
} CoopWorldEnemyView;
/* 1 and the facts when the enemy is listed (listed and not unlisted since) and the world shares enemies, else 0. */
int coop_world_enemy_view(const CoopWorld *w, CoopObjectId id, CoopWorldEnemyView *out);
/* This game's own hit: `damage` game life points, counted as the life's percentage says (a boss's hit with the carry of coop_world_scaled_damage_carry: this game's
   own remainder for the life, so that over a fight the hits count exactly what the percentage says). The first hit (or a first remote total) of a life fixes pct
   (pct_now: what the caller used, kept within 100 and COOP_WORLD_LIFE_PCT_MAX, a boss's within 100 and COOP_WORLD_BOSS_PCT_MAX; 0: the one for the players in the area now,
   a boss's the one for the members that count for it); a life that started ignores pct_now. In a game that does not own the enemy that percentage is provisional until the owner's
   arrives, which replaces it (and restarts the carry): the hits counted meanwhile keep their units. Returns what is left of the enemy's life, layer units, after it (0 is dead), or
   0 when nothing was counted: the enemy is not listed, the world is off for enemies, there was no damage or the life is over. The enemy keeps its owner for
   COOP_OWNER_FIGHT_MS (a boss: COOP_OWNER_BOSS_FIGHT_MS). */
uint32_t coop_world_enemy_hit(CoopWorld *w, CoopObjectId id, uint32_t damage, unsigned pct_now, uint64_t now);
/* This game's own death flow ran for the enemy. Recorded and sent when this game owns it, or the totals already reach its life; a copy with less is
   refused (kills_refused): it never ends a life that the owner has not. 1 when new and sent, 0 otherwise, also when the room has killed it already (the
   game's own death after the owner's word is no new kill and no refusal). The election forgets the enemy at once. */
int coop_world_enemy_kill(CoopWorld *w, CoopObjectId id, uint64_t now);
/* 1 when the room killed the enemy's life and this game did not: the game side makes its copy die (its own death flow, never a write of a flag). */
int coop_world_room_killed(const CoopWorld *w, CoopObjectId id);
/* How far this game's Link and the owner's Link are from the enemy, metres (negative: not known): a nearer player is given the enemy after a while,
   out of a fight. 1 when an ask for it was sent. The owner's answer (the totals in the state) and the new owner's claim need nothing more from the game.
   A boss is never asked for by distance (a game's boss has no pose to move: the owner changes only on loss): 0 and no ask. */
int coop_world_enemy_hint(CoopWorld *w, CoopObjectId id, float mine_m, float owner_m, uint64_t now);

/* ---- questions for the game side and for logs */
int coop_world_on(const CoopWorld *w, unsigned bit);            /* 1 when the room shares this kind of thing now (engines run, game in an area) */
uint32_t coop_world_in_area(const CoopWorld *w);                /* bit per accepted member (not this game) known to be in this game's area */
unsigned coop_world_players(const CoopWorld *w);                /* accepted members in this game's area with no status (not loading, paused, dead or downed), this game included, each counted until COOP_WORLD_COUNT_GRACE_MS after its last list: the difficulty's count */
#endif
