/* (longshot) Co-op's shared world, the game side, for the supported build e0f3ccfa (host/coop_world.h is the layer, docs/coop.md "The shared world").

   What this file does today: a pot or a crate that one game breaks is broken in the other games of the same area too, also in a game that enters
   later; a Deku Baba (Enemy_Dekubaba, the ordinary and the withered one) has one life, one owner and one kill for everyone in the area, its life
   scaled by the players there; and Queen Gohma (Enemy_DungeonBoss_Gohma, in the Deku Tree's map only) has one life, one owner and one kill for everyone who lists her,
   her life scaled by the members that list her, her death the game's own routine's (see "Queen Gohma, shared" below). Nothing else of the world is shared yet (other enemies,
   drops and the other bosses are later changes) and nothing changes with
   co-op off, the rule absent, this game opted out (coop_world_share=0 or HOS_COOP_WORLD_SHARE=0) or on a temporary copy: Link's update then reads
   one value and returns. A room that signs only bit 1 of coop_world shares the pots and crates and runs no Life policy at all; one that signs bit 2
   shares the Babas; one that signs bit 32 shares her (the policy runs once she is tracked).

   Where it runs. Everything that reads or calls the game runs in Link's own update (host/hos_main.c hos_oot_lift_player), on the guest thread that
   updates him, once a frame at most and the walk at most every WALK_MS: never on the session's, the network's or the render thread. The session's
   thread only pushes what arrives into the layer's ring (under W.lock); the game's thread takes it from there. The one exception is the Life policy
   below: the lift calls it from the Life step of every Life component, on guest worker threads, so it only reads a 64-entry table of atomics and puts a
   number in a ring of atomics, with no guest call, no allocation, no log and no lock; the walk, on the game thread, publishes the table and drains the ring.

   When the game is not played. The present ticks the adapter (hos_oot_coop_world_tick) with the gate's answer. A closed gate (the menu, a pause, a cutscene, a loading
   screen, an area change: a real player does all of these all the time) does not make the world forget: the layer WAITS, as it does while the room is accepted
   again (nothing runs, is sent, taken or written; the breaks it knows and the list of those this game broke itself stay for the same member id and session; what
   this game listed is dropped), until the gate has been closed for CLOSED_FORGET_MS at a stretch; then it stops and forgets. The first closed tick starts that
   timer and an open tick cancels it, so Link's next update brings the room back at once. A hard stop (no save is loaded, a temporary copy) calls
   hos_oot_coop_world_end and forgets at once. The breaks themselves are the layer's (the ledger and its list of own breaks): this file keeps no copy of them.

   What it reads. The live actors, from the actor system's name-indexed tree (the same registry the game's own lookups walk), each pointer checked
   against the guest window, at most WALK_MAX entries. An actor counts when it is in the map (state 4), is a placed one (its instance record holds a
   placement hash, not all ones: the same in every game, unlike its number and address) and belongs to a family named below: a breakable (its actor file
   name starts with Obj_Pot_ or Obj_BrokenBox_, not a respawning or a dream one) or a Deku Baba (it starts with Enemy_Dekubaba and has neither DekuStickDrop,
   the stalk it leaves behind, nor Dictionary, the museum's display actors, in it). It must have a life component that points back to it and a death
   component.

   What it counts. Each walk counts the entries it visited. With HOS_COOP_TRACE, the first walk in each area and then one walk every CENSUS_MS is a
   census of the whole registry, whatever it lists: entries and tree nodes, actors that cannot be read, the state of every readable one, how many have a
   printable file name, the first 24 distinct names with their count and first state, whether Link's own actor and the other players' bodies are in it,
   the family-named ones by state, the ones whose components have a breakable's shape whatever they are called, and the 12 nearest to Link. A first run
   in the real game that lists nothing says which step of the walk fails. The reads it rests on (the tree's root, an entry's actor and next, an actor's
   state and file name) are the small functions at the start of "reading the game".

   What the trace says of Queen Gohma. With HOS_COOP_TRACE, every walk that meets an actor whose file name is
   exactly Enemy_DungeonBoss_Gohma (her egg, her larva and the museum's display actors only start like it), in any state, reads what it shows: its state, its place and Link's distance
   from it, its placement hash, its Life component (the cell and its maximum, and whether it is the class the walk knows), its death word and its brain verb (the BSA component, parts
   +0x188, holds it at +0x28). One line when she is first met (a new actor of her name, another area or a world that was stopped count as first), then one when her state, life, maximum,
   death word or brain verb reads differently from what the last line said, at most one a second (a change that comes sooner waits for the second and is not lost). This only looks: what is listed,
   told, sent and written of her is below, and only with bit 32.

   Queen Gohma, shared (round 3; bit 32 of the room's rule; fixtures only, no game has run it: every game-side fact below is read or inferred, marked [INFERENCE]). She is listed (as a boss, K_BOSS) when
   her actor's file name is exactly hers, the map is the Deku Tree's (BOSS_AREA; the Dream World's rematch is another map), the walk meets her placed (a placement hash) in the map with a Life component whose maximum
   cell reads 1..4096 and a death component, and the game's own death routine (Death_Request) is in the image. Her readiness (the layer lists her UNREADY until it) is read from her brain verb: the pre-battle
   hang (8) seen this visit and then the hanging battle (c) or the next (f) [from the third observation, h-gohma-3; the number of the next verb and what other verbs mean are not known]; the record
   (W.bobs) belongs to her actor's number and the map, survives a closed gate and a minute's pause, not a hard stop, another map or another actor, and a latch the layer still holds for a copy
   seen waiting again is let go (unlisted and listed again). The Life policy scales a loss on a copy that is in the fight (boss_cell) and holds a lethal one at 1; the walk lowers the cell to what
   the room has left once the copy is in the fight, never up and never to 0. Her death is Death_Request on her Death component with the reason 10 (LifeDepleted) and 0, 0 [INFERENCE: whether the game
   takes it at 1 life outside her stun is the first fact a fight must show], when the room has killed her or all her life is counted, once an event no longer plays in this game, every DEATH_RETRY_MS until
   it has started, given up after DEATH_AGE_MS; she is never deleted and her cell is never written 0.

   What it detects. A breakable has broken when its death component says a death was requested (bit 14 of the death flags: the game's own state for any
   break, a sword, a bomb, a throw that lands, which does not touch the pot's life) or its life reads 0 (the same moment for a sword or a bomb). One that
   leaves the registry within BREAK_NEAR_M of Link (8 m if it was moved) and stays away for BREAK_HOLD_MS has broken too; one that leaves from farther
   away was unloaded and is not a break. Each break is told to the layer once (coop_world_break), which sends it to the members in the area.
   A Baba is hit through the game's own Life step: the policy below sees each loss (its units are the cell's: the Baba's life is 1 or 2) and the walk
   tells the layer (coop_world_enemy_hit), which counts it as the life's percentage says. A Baba whose death was requested that this game did not start
   itself is a kill (coop_world_enemy_kill): the layer sends it if this game owns the Baba or the totals reach its life, and refuses it otherwise (a
   copy never ends a life the owner has not: logged, nothing else happens).

   What it does. A breakable the room has broken and this game has not (coop_world_room_broke) is broken the game's own way: its life value is written 0,
   which the game's own life step takes for a life that ran out (a death request, its drop, its effect, the game's own note that the placement is gone).
   Only a death that is already requested (bit 14 of the death flags) or a life that already reads 0 stops that write: no other bit of the death word is
   read for any decision (see the death component below). Only when the write is not seen to start a death within APPLY_DELETE_MS is the actor removed
   with the game's generic delete (no drop, no effect). A Baba the room has killed, or whose shared life is all counted (view.remaining 0), is written the
   same 0 and dies its own way (the same rule: a Baba whose death is requested or whose life reads 0 is not written; no bit 13 is asked of it either); any
   other Baba whose shared remainder is lower than its life cell has the cell written down to ceil(remaining / 100), never up, never to 0, never when a death
   has started. All writes go through the WORLD writer (durable capability: a normal save, the room accepted and backed up, never a temporary copy), so a
   revoked consent never reaches the game, and only for an actor this game itself lists, never one a packet names.

   What a run says about a break (HOS_COOP_TRACE). The walk is every WALK_MS, and every WALK_FAST_MS while a listed breakable's death word or life changed
   in the last FAST_HOLD_MS or a room break is being carried out, so a short death is seen. Each time a listed breakable's death word or life differs from
   the walk before, one line says both (`placement H: death word 0xA -> 0xB, life X -> Y`; also after the room's write); a listed breakable that leaves
   the registry says its last word, its last life and how long before it was last seen. The summary line carries the last census's counters and `breaks held N`
   (the layer's count of breaks in this game's area: what this game knows). A game that is given the area's set (a SET with something in it, sent to a member)
   is a line too: `member M is given the area's set: B breaks, K kills; breaks held N`. A closed gate says once that the world waits and once that it stops. Every change of the
   world's state or of its reason is one line, never one for each frame: `the shared world runs`, `the shared world waits: <why>`, `the shared world stops: <why>` (why: this
   game opted out, a temporary copy, not in a room, the room's offer is not there, the room's offer is not accepted, the relay is silent, no durable ticket (also `no durable ticket:
   the gameplay lock stayed busy for 3 s`), the room's rule is off; `decide` is the table), and `breaks held N -> M` whenever the layer's count of breaks changes.

   What the room's offer does to the world (the table is `decide`, read by `refresh`). A consent or a place that is not there for good stops the layer and it forgets what it kept
   (not played, this game opted out, a temporary copy, not in a room, an accepted offer whose rule is off or absent). What is only missing for now makes the layer wait and keep the
   breaks it knows, so a game that arrives is given them: the room's offer is not there for a moment, or is not accepted (a member arrived or left: every game accepts again;
   the rules of an offer that is not accepted are not consent and a new one may carry none yet, so they are not read), the relay is silent, or there is no durable ticket.
   A gameplay lock that is busy this moment when the ticket is asked (the ticket call says -1, not 0) is no answer and no revoked capability: the refresh has none, the layer is not told
   again, and nothing changes or is said; only a lock busy for 3 s in a row is a ticket this game does not get (see `refresh`).

   The Life policy (hos_oot_hits_bind, bound once at start; hos_oot_hits_policy_on only while the room shares enemies, or bosses once one is tracked, so a room without them costs
   nothing, and not while the world waits behind a closed gate). before: a request that would take a listed, living Baba's or boss's life to 0 or below, while it has 1
   or more, is HELD at 1 (the hit reaction still plays; the death comes only when the shared life ends, from the walk's write or, for her, the walk's death request). Everything else is returned as
   requested: a hit that is not lethal, a heal, a life that is over, Link's own life component and every other one (the table has no entry for them), except a loss on a boss whose copy is in the fight:
   that is answered with her cell as the room has it (boss_cell). committed: a loss on a listed Baba, or on a boss whose copy is in the fight, goes into the ring as (actor, points, percentage). The hit
   reaction of the other player's non-lethal hit is not replayed on a copy (a limit): the copy's life only falls.

   The game's routines and structures (this build's addresses; the other players' adapter names the first two):
   - the actor system [0x84eb0d90]: its tree at +56 (a node's left at +0, right at +8), an entry is the node minus 8, the entry's actor at +40 and the
     next actor of the same key at +56. The system's lock (f_851047f0, unlock f_851048a0, a recursive mutex) is held around the walk.
   - an actor: its number +0x18, its state +0x2c (4: in the map), its file name's pointer +0x260, its components +0x270 (the death component at +0x1c0,
     the life component at +0x2b8), its instance record +0x3d8 (the placement hash at record +0x88, the record's flags at +0x14: bit 3 says the game keeps the
     placement's state by its hash, which is only logged here), its place +0x31c.
   - a life component: its vtable (0x84b6c460), its actor at +0x18, the pointer to its current value cell at +0x1c10 and [INFERENCE, from the lifted Life
     step's use of the pair] the pointer to its maximum value cell at +0x1c18 (the value, in the cell's own unit, at cell +8). A Baba's base life is the
     maximum cell (1 or 2: the pack's MaxLife); when that pointer is not readable or the value is not 1..4096 the life it has when first listed stands, and
     a line says so.
   - a death component: its flags at +0x20. Bit 14 (0x4000) is a death that was requested: the game's own state for any break, which the adapter reads and
     never writes a life over. No other bit is read for a decision. The h3 hold (two real games) showed an idle placed pot's word as 0x0, so bit 13 is not an
     "armed" flag (that was an inference from reading the code, and the game disproved it); what a sword, a bomb or a throw leaves in the word is what the
     change lines of the next run say. An idle Baba's word is not read in a game yet: nothing here depends on it.
   - the generic delete f_800c6490(actor, mode).
   - Death_Request f_803c8bb0(death component, reason, arg, force) [function map actors.md, read]: starts a death on the Death component ([actor+0x270]+0x1c0). Her Life step calls it with the reason
     10 and force = (the component at +0x1d8 is absent); the AI's death node with 10, 0, 0. This file passes 10, 0, 0 [INFERENCE: which one suits a boss is not known; a fight must show whether the request
     is taken at 1 life, outside her stun, in her animation]. Its answer is logged, never decided on: her death word's bit 14 is the signal.
   - the event manager [[0x84c9e090]]: +104 is the event that plays now, 0 for none (as the chat, the kit and the progress sync read it).
   Switches: HOS_COOP_WORLD_SHARE=0 or coop_world_share=0 in longshot_options.ini is the player's own opt-out (the environment wins). HOS_COOP_TRACE
   logs every listed, broken, applied and removed breakable and every listed, hit, written, owned, killed and removed Baba, and what Queen Gohma's actor shows. On another build of the game
   than e0f3ccfa, or when a routine is not in the image, the shared world is off and one line says so; when another layer holds the Life policy's one
   slot the shared enemies stay off and one line says so. */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hos.h"
#include "coop.h"
#include "coop_gameplay.h"
#include "coop_profile.h"
#include "coop_world.h"
#include "oot_coop.h"
#include "oot_coop_hits.h"
#include "../gpu/vk/compat/longshot_env.h"

int hos_ini_option(const char *key, int otherwise);   /* (nn_applet.c: the options file) */
int hos_oot_current_map(char *out, size_t cap);        /* (hos_main.c) */

#define WORLD_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define ACTOR_SYS 0x84eb0d90ULL        /* [..]: the actor system */
#define SYS_LOCK_FN 0x851047f0ULL      /* (system): its mutex */
#define SYS_UNLOCK_FN 0x851048a0ULL
#define ACTOR_DELETE_FN 0x800c6490ULL  /* (actor, mode): the generic delete */
#define LIFE_VTABLE 0x84b6c460ULL
#define DEATH_REQUEST_FN 0x803c8bb0ULL /* (death component, reason, arg, force): the game's own start of a death, as its Life step and the AI's death node call it */
#define LIFE_STEP_FN 0x804bd8c0ULL     /* (life component): one frame of one Life component: the damage terms into its total, the one damage site (where the Life policy is asked), the cell */
#define EVENT_HOLDER 0x84c9e090ULL     /* [..]: the event manager's holder; [[..] + 104] is the event that plays now, 0 for none */
#define BOSS_AREA "InsideTheDekuTree"  /* the map that holds her: the arena is a room of the dungeon's map, and the Dream World's rematch is another map and another fight */

enum {
    A_ID = 0x18, A_STATE = 0x2c, A_FILE = 0x260, A_PARTS = 0x270, A_RECORD = 0x3d8, A_POS = 0x31c, A_SIZE = 0x400,
    PARTS_DEATH = 0x1c0, PARTS_LIFE = 0x2b8, PARTS_DESTRUCTION = 0xf0, PARTS_DROP = 0x1c8, PARTS_TARGET = 0x418,
    LIFE_OWNER = 0x18, LIFE_CELL = 0x1c10, LIFE_MAX_CELL = 0x1c18, CELL_VALUE = 8, LIFE_HIT_AMOUNT = 0x228,   /* LIFE_HIT_AMOUNT: the hit amount the step adds into its total (a positive amount lowers life) */
    DEATH_FLAGS = 0x20, DEATH_REQUESTED = 0x4000,
    RECORD_FLAGS = 0x14, RECORD_KEYED_BIT = 3,
    RECORD_HASH = 0x88,
    SYS_TREE = 56, ENTRY_ACTOR = 40, ENTRY_NEXT = 56,
    STATE_IN_MAP = 4,
    WALK_MAX = 4096,       /* entries of one walk */
    ITEMS = 192,           /* breakables this game keeps track of */
    ENEMIES = 64,          /* enemies (the layer's own table is 64 too) */
    SEEN_MAX = ITEMS + ENEMIES,
    NAME_MAX_LEN = 63,
    STATE_BINS = 7,        /* the census's states: 0-1, 2, 3, 4, 5, 6, 7 and more */
    NAMES_KEPT = 24,       /* distinct file names the census keeps ... */
    NAME_SHOWN = 31,       /* ... this many characters of each */
    NAMES_PER_LINE = 8,
    SHAPED_KEPT = 8,
    NEAR_KEPT = 12,        /* actors nearest to Link the census keeps ... */
    NEAR_PER_LINE = 6,     /* ... and says this many to a line (a log line stays under 400 characters) */
    APPLY_PER_WALK = 8,    /* the room's breaks, deaths and lowerings carried out in one walk: the guest thread is not flooded */
    RING = 128             /* losses queued by the Life policy between two walks */
};
enum { WALK_MS = 100, WALK_FAST_MS = 33, FAST_HOLD_MS = 500, BREAK_HOLD_MS = 700, APPLY_DELETE_MS = 1500, FORGET_MS = 5000, REFRESH_MS = 100, CENSUS_MS = 10000,
       UNLIST_MS = 500, FIGHT_MS = 3000,
       CLOSED_FORGET_MS = 60000,   /* a gate closed for this long at a stretch (a menu, a pause, a cutscene, a load) stops the world and makes it forget */
       PAUSED_SAY_MS = 6000,       /* a gate closed for this long at a stretch: this game says "paused" to the room (the owner engine's header: the sender's own game counts the paused 6 s), so a member's fight is not left to a game that is not there */
       DEAD_SAY_MS = 10000 };      /* Link's life read 0 for this long at a stretch of a closed gate: this game says "dead" (the same header: the dead 10 s); a save that loads says "loading" at once */
enum { TICKET_BUSY_MS = 3000 };   /* refreshes in a row that found the gameplay lock busy for this long: the lock is taken for a ticket this game does not get (the trace says "3 s") */
#define BREAK_NEAR_M 3.0f
#define BREAK_NEAR_MOVED_M 8.0f
#define MOVED_M 0.5f
static const uint64_t game_fns[] = {ACTOR_DELETE_FN};
/* Her brain verb (the BSA component's, +0x28) as the third observation read it: 8 is the pre-battle hang in her room (she waits for her intro), 0xc the hanging battle (0.3 s after her Appear
   event ends), 0xf the next (when she comes near Link). Her copy is in the fight when it was seen at 8 this visit and now reads c or f; any other verb says nothing. The Death_Request's
   reason 10 is LifeDepleted, the one her Life step and the AI's death node pass; a request that the game does not take is asked again every DEATH_RETRY_MS and given up after DEATH_AGE_MS. */
enum { VERB_PRE = 0x8, VERB_HANG = 0xc, VERB_LAND = 0xf, DEATH_REASON = 10, DEATH_RETRY_MS = 1000, DEATH_AGE_MS = 10000 };

/* The three families this build shares, and what the walk makes of an actor of each: a pot or a crate, a Deku Baba, Queen Gohma (the first boss). */
enum { K_NONE, K_BREAKABLE, K_ENEMY, K_BOSS, K_COUNT };
enum { WANT_B = 1 << K_BREAKABLE, WANT_E = 1 << K_ENEMY, WANT_BOSS = 1 << K_BOSS };

/* The breakable families, by the prefix of the actor file's name (the game's own naming: a pot, a crate). A respawning or a dream one is left out: the
   game puts it back, and the room's set would take it away again at every respawn. */
static const char *const families[] = {"Obj_Pot_", "Obj_BrokenBox_"};

typedef struct {
    uint64_t actor, hash;
    uint32_t number;
    float first[3], pos[3];
    int32_t life;
    uint64_t seen_ms, gone_ms, tried_ms, applied_ms;
    uint32_t flags;   /* the death word as the last walk that listed it read it */
    uint8_t used, listed, reported, applied, removed, dying, refused, death_said, left_said, left_told;
} Item;

/* A Deku Baba or Queen Gohma this game lists. base: the life points it was listed with (the layer keeps the first listing's); life: the cell as the walk read it (and as
   this game wrote it); hit_ms: the last hit counted here; tried_ms: when its death was first wanted (a boss: when it was first asked); wrote_ms: when this game wrote its 0 (a boss: asked
   for her death); written: this game wrote the 0 (asked); by_room: because the room killed it (that death is not told back); told: its kill was asked of the layer (once);
   removed: deleted. A boss (boss): gen: the life (generation) the layer says it is of, asks and asked_ms: the death requests and the last one, wait_said and gave_up: said that it waits for
   an event, given up (nothing is deleted). */
typedef struct {
    uint64_t actor, hash;
    uint32_t number;
    int32_t life, base;
    float first[3], pos[3];
    uint64_t gone_ms, hit_ms, tried_ms, wrote_ms, asked_ms;
    uint32_t gen, asks;
    uint8_t used, listed, unlisted, dying, written, by_room, told, refused, removed, death_said, left_said, boss, wait_said, gave_up, test_i, test_tries;
    uint64_t ready_ms, test_ms;   /* HOS_COOP_TEST_BOSS_HIT: when this game first saw her copy in the fight, when the last test hit was made, and which hit is next and how often it was tried */
} Enemy;

/* What the walk makes of one actor: its kind (K_*), the facts of it. dying: its death component says a death was requested (bit 14: the one bit read for a
   decision, see seen_of). keyed: the record says the game keeps this placement's state by its hash (only logged: a wrong guess at that bit must not take a
   pot out of the world). flags: the death component's word as it is (logged). base (enemies): the life points it is listed with, base_from_life: because no
   maximum cell could be read. */
typedef struct { uint64_t actor, hash; uint32_t number, flags, verb; int32_t life, base; float pos[3]; uint8_t kind, dying, keyed, base_from_life, verb_ok; } Seen;

/* What one walk read of Queen Gohma's actor (boss_entry). found: it met one; hash: its placement hash, all ones for none; life_seen: it holds a pointer to a Life component the walk could read;
   known: that is the class the walk knows (its vtable, and its owner pointing back to the actor); cell_ok, max_ok: the value cell and the maximum cell could be read; death_ok: a death
   component; verb_ok: a BSA component. */
typedef struct {
    uint8_t found, life_seen, known, cell_ok, max_ok, death_ok, verb_ok;
    uint32_t number, state, flags, verb;
    int32_t life, max;
    uint64_t hash, vtable, owner;
    float pos[3];
} BossLook;

/* What one walk saw: the entries it visited, and for each family the actors its name picked out (in the map) and how many of them were listed and why each of
   the others was not. */
typedef struct { unsigned named, listed, no_placement, no_life, no_death; } KindCensus;
typedef struct { unsigned visited; KindCensus kind[K_COUNT]; BossLook boss; } Census;

/* The registry census (a census walk only, see "What it counts"): every entry, whether this build lists it or not. */
typedef struct { char name[NAME_SHOWN + 1]; unsigned count, state; } CensusName;
typedef struct { char name[NAME_SHOWN + 1]; unsigned state; float metres; } CensusNear;
typedef struct {
    unsigned locked, nodes, depth_max, entries, bounded, unreadable;
    unsigned state_bin[STATE_BINS];                 /* the readable actors by state: 0-1, 2, 3, 4, 5, 6, 7 and more */
    unsigned printable, link_seen, link_state, puppets;
    unsigned family, family_bin[4];                 /* family-named in any state, and in states 3 to 6 */
    unsigned shaped, shaped_other;                  /* a breakable's shape (states 3 to 6), and how many of those are not family-named */
    unsigned names, near_n;
    CensusName name[NAMES_KEPT];
    char shaped_name[SHAPED_KEPT][NAME_SHOWN + 1];
    CensusNear nearest[NEAR_KEPT];
} Registry;

typedef struct { uint64_t actor, hash; uint32_t number; int mode; uint32_t value; } WorldWrite;
/* LIFE: a breakable's life store of 0; DELETE: the generic delete (a breakable or a Baba, never a boss); LOWER: an enemy's or a boss's life cell down to value (1 or more, below what it is);
   DIE: an enemy's life cell 0, so that the game's own life step starts its death; DEATH: a boss's Death_Request (her cell is not written: her death is the game's own routine's). */
enum { WRITE_LIFE, WRITE_DELETE, WRITE_LOWER, WRITE_DIE, WRITE_DEATH, WRITE_TEST_HIT, WRITE_TEST_LAST };   /* WRITE_TEST_LAST: HOS_COOP_TEST_BOSS_DEATH=step's hit on her last life (a hit as WRITE_TEST_HIT, with the policy's trace on) */
/* TEST_HIT: HOS_COOP_TEST_BOSS_HIT's hit on a boss: the game's own Life step is called on her Life component with the hit amount (value points) at +0x228 of it, and the amount is put back. */
typedef struct { uint32_t points, at_s; } TestHit;
enum { TEST_HITS = 16, TEST_TRIES = 5, TEST_GAP_MS = 1000, TEST_STEP_POINTS = 21 };   /* TEST_STEP_POINTS: the hit that takes her last life is the largest a hit can be (in a game a hit of 1 on her last cell left it at 1) */
enum { TEST_DEATH_ASK, TEST_DEATH_FORCE, TEST_DEATH_STEP };   /* HOS_COOP_TEST_BOSS_DEATH: the death as the adapter asks it (default), the same with force 1, or her last life taken by the game's own Life step */

/* What the layer is told each refresh. STOPS: nothing (a room that says nothing), and the layer forgets what it kept. WAITS: the room says holding: nothing runs, is sent, taken or
   recorded, and the layer keeps the breaks it knows for this member id and session, so a member that arrives is given them. RUNS: the whole room. DEFERS: no answer this refresh, the
   gameplay lock was busy when a ticket was asked for (the ticket call says -1): the layer is told nothing and keeps what it was told last, and nothing is said. WORLD_UNSAID: the trace
   has said nothing yet (and what the gate made the trace forget). */
typedef enum { WORLD_UNSAID, WORLD_RUNS, WORLD_WAITS, WORLD_STOPS, WORLD_DEFERS } WorldState;

/* What this game has seen of Queen Gohma's copy this visit (one Gohma: the layer lists one boss in the Deku Tree): who it is (her actor's number, the map) and what her brain verb said.
   seen: a copy is recorded; verb, verb_ok: the last verb read; pre_seen: the copy was seen in its pre-battle hang; ready: it is in the fight (told to the layer every walk, which latches it there); said: the line for
   a copy in the fight that was never seen asleep was said. It belongs to the actor and to this game's visit: it survives what the walk drops (a closed gate, a minute's pause) and not a hard stop, another map or
   another actor. */
typedef struct { uint32_t number, verb; char area[COOP_POS_TEXT + 1]; uint8_t seen, verb_ok, pre_seen, ready, said; } BossObs;

static struct {
    int on;                      /* registered with the session: Link's update runs (atomic) */
    int trace, share, known, locks;
    int enemies_ok;              /* the Life policy is bound: the Babas can be shared */
    int boss_ok;                 /* the game's death routine is in the image: Queen Gohma can be shared */
    int policy_state;            /* what hos_oot_hits_policy_on was last told */
    int enemies_live;            /* an enemy is tracked */
    SRWLOCK lock;                /* around the layer (the session's thread pushes, the game's thread does the rest) */
    SRWLOCK game_lock;           /* Link's update: one guest worker at a time */
    CoopWorld world;
    uint64_t refresh_ms, walk_ms, said_ms, area_token, fast_until;   /* fast_until: the walks come every WALK_FAST_MS until then */
    uint64_t closed_ms, dead_ms; /* when the present first saw the gate closed in this stretch, and when it first read Link's life at 0 in it; 0 when it is open or when it was not (the present's thread only: tick and end) */
    int self;                    /* this game's member id and session as the last refresh read them: what a closed gate makes the layer wait with */
    uint64_t session;
    WorldState said_state;       /* the state the trace last said, WORLD_UNSAID when nothing was said yet or the gate made it say again */
    const char *said_why;        /* ... and its reason */
    unsigned held_said;          /* the number of breaks the layer held when the trace last said it */
    char area[COOP_POS_TEXT + 1];
    Item item[ITEMS];
    Enemy enemy[ENEMIES];
    Seen seen[SEEN_MAX];         /* the last walk's */
    unsigned full;               /* breakables not tracked for want of room */
    struct {
        unsigned listed, breaks, vanished, applied, deleted, refused, walks;
        unsigned e_listed, hits, hits_lost, lowered, died, kill_calls, kills, kills_refused, e_deleted, e_refused;
        unsigned b_ready, b_asked, b_gave_up;   /* a boss: told that her copy is in the fight; Death_Request asked; her death given up */
    } n, said;
    Census census;               /* the last walk's */
    Registry reg;                /* the last census walk's: what a first run in the real game reads when nothing is listed */
    uint64_t reg_ms;
    char reg_area[COOP_POS_TEXT + 1];
    CoopGameplayTicket ticket;
    int ticketed;
    uint64_t busy_ms;            /* when the first of the refreshes in a row that found the gameplay lock busy began, 0 when the last refresh did not (see refresh) */
    struct { BossLook said; uint64_t said_ms; } boss;   /* what the last boss line said of Queen Gohma (said.found: one was said) and when: the trace only */
    BossObs bobs;                /* what this game has seen of her copy this visit (the readiness) */
    uint32_t death_answer;       /* what the game's Death_Request answered the last time the writer asked (the trace says it) */
    int damage_rule;             /* rule 52 is on in the room this game runs in (refresh) */
    TestHit test[TEST_HITS];     /* HOS_COOP_TEST_BOSS_HIT: the hits on her (a test switch), each at_s seconds after this game's copy of her is in the fight */
    unsigned test_n, test_death;
    int32_t test_before, test_after;   /* her cell as the writer found it before the game's Life step and left it after */
    TestHit ltest[TEST_HITS];    /* HOS_COOP_TEST_LINK_HIT: the hits on Link (a test switch), each at_s seconds after rule 52's percentage first reads above 100 */
    unsigned ltest_n, ltest_i;
    uint64_t ltest_start_ms;     /* when the percentage first read above 100 (0: it does not now) */
} W = {.lock = SRWLOCK_INIT, .game_lock = SRWLOCK_INIT};

/* The damage the local Link takes at the shared world's difficulty (rule 52): the percentage the walk published (0 and 100: none) and the carry of the scaled hits. Atomics: the damage hook runs on
   guest workers (inside the Life step of Link's own component), with no lock and no guest call. */
static struct { uint32_t pct, carry; } DM;

/* ---- the Life policy: what the guest worker threads touch (atomics only: no lock, no guest call, no allocation, no log) */

/* A slot of the policy's table. actor: the pointer the lift names as the owner of a Life component (0: free); hold: a lethal request is held at 1; kind: what the walk published for it: a Baba
   (POL_BABA), a boss whose copy is not in the fight (POL_BOSS_ASLEEP: held, its losses not counted, its cell left as the game makes it) or one whose copy is (POL_BOSS_READY: its losses are scaled and
   counted); rem and pct, for the boss in the fight: the units of her life left as the last walk counted them and the percentage a hit counts against. */
enum { POL_BABA, POL_BOSS_ASLEEP, POL_BOSS_READY };
typedef struct { uint64_t actor; uint32_t hold, kind, rem, pct; } PolSlot;
typedef struct { uint64_t actor; uint32_t points, pct, ready; } HitSlot;
static struct {
    PolSlot slot[ENEMIES];       /* the listed Babas and bosses, published by the walk */
    HitSlot ring[RING];          /* the losses, many producers (the guest workers) and one consumer (the walk) */
    uint64_t write, read;
    uint32_t asked, held, losses, path1, lost, scaled;   /* path1: the losses that came by the Life step's second (accumulated signed change) path; scaled: a boss's losses the policy answered with her cell as the room has it */
} LP;
static uint32_t step_trace;   /* 1 while the step's hit on her last life runs (HOS_COOP_TEST_BOSS_DEATH=step): the Life policy says what it was asked and answers (a test trace) */

static void pol_publish(uint64_t actor, uint32_t hold, uint32_t kind, uint32_t rem, uint32_t pct) {
    unsigned free_slot = ENEMIES;
    for (unsigned i = 0; i < ENEMIES; i++) {
        PolSlot *s = &LP.slot[i];
        const uint64_t a = __atomic_load_n(&s->actor, __ATOMIC_ACQUIRE);
        if (a == actor) {
            __atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);
            __atomic_store_n(&s->hold, hold, __ATOMIC_RELEASE);
            return;
        }
        if (!a && free_slot == ENEMIES) free_slot = i;
    }
    if (free_slot == ENEMIES) return;
    PolSlot *s = &LP.slot[free_slot];
    __atomic_store_n(&s->kind, kind, __ATOMIC_RELAXED), __atomic_store_n(&s->rem, rem, __ATOMIC_RELAXED), __atomic_store_n(&s->pct, pct, __ATOMIC_RELAXED);
    __atomic_store_n(&s->hold, hold, __ATOMIC_RELAXED);
    __atomic_store_n(&s->actor, actor, __ATOMIC_RELEASE);
}
static void pol_set(uint64_t actor, uint32_t hold) { pol_publish(actor, hold, POL_BABA, 0, 0); }
static void pol_clear(uint64_t actor) {
    if (!actor) return;
    for (unsigned i = 0; i < ENEMIES; i++)
        if (__atomic_load_n(&LP.slot[i].actor, __ATOMIC_ACQUIRE) == actor) {
            __atomic_store_n(&LP.slot[i].actor, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&LP.slot[i].hold, 0, __ATOMIC_RELAXED);
        }
}
static void pol_reset(void) {
    for (unsigned i = 0; i < ENEMIES; i++) {
        __atomic_store_n(&LP.slot[i].actor, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&LP.slot[i].hold, 0, __ATOMIC_RELAXED);
    }
}
/* The slot of an actor, as one consistent read (the slot is read again after its fields: a walk that freed it and gave it to another actor meanwhile is no slot of this one). */
static int pol_get(uint64_t actor, PolSlot *out) {
    if (!actor) return 0;
    for (unsigned i = 0; i < ENEMIES; i++) {
        const PolSlot *s = &LP.slot[i];
        if (__atomic_load_n(&s->actor, __ATOMIC_ACQUIRE) != actor) continue;
        out->actor = actor, out->hold = __atomic_load_n(&s->hold, __ATOMIC_ACQUIRE), out->kind = __atomic_load_n(&s->kind, __ATOMIC_RELAXED);
        out->rem = __atomic_load_n(&s->rem, __ATOMIC_RELAXED), out->pct = __atomic_load_n(&s->pct, __ATOMIC_RELAXED);
        return __atomic_load_n(&s->actor, __ATOMIC_ACQUIRE) == actor;
    }
    return 0;
}
static int pol_known(uint64_t actor) {
    PolSlot s;
    return pol_get(actor, &s);
}
static uint32_t pol_hold(uint64_t actor) {
    PolSlot s;
    return pol_get(actor, &s) ? s.hold : 0;
}

static void ring_put_pct(uint64_t actor, uint32_t points, uint32_t pct) {
    uint64_t w = __atomic_load_n(&LP.write, __ATOMIC_RELAXED);
    for (;;) {
        const uint64_t r = __atomic_load_n(&LP.read, __ATOMIC_ACQUIRE);
        if (w < r) { w = __atomic_load_n(&LP.write, __ATOMIC_RELAXED); continue; }   /* (a stale write index: the consumer has passed it) */
        if (w - r >= RING) { __atomic_fetch_add(&LP.lost, 1, __ATOMIC_RELAXED); return; }
        if (__atomic_compare_exchange_n(&LP.write, &w, w + 1, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
    }
    HitSlot *s = &LP.ring[w % RING];
    s->actor = actor, s->points = points, s->pct = pct;
    __atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
}
static void ring_put(uint64_t actor, uint32_t points) { ring_put_pct(actor, points, 0); }
static int ring_take(HitSlot *out) {
    const uint64_t r = __atomic_load_n(&LP.read, __ATOMIC_RELAXED);
    if (r == __atomic_load_n(&LP.write, __ATOMIC_ACQUIRE)) return 0;
    HitSlot *s = &LP.ring[r % RING];
    if (!__atomic_load_n(&s->ready, __ATOMIC_ACQUIRE)) return 0;   /* (a producer has the slot and is still filling it: the next walk) */
    out->actor = s->actor, out->points = s->points, out->pct = s->pct;
    __atomic_store_n(&s->ready, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&LP.read, r + 1, __ATOMIC_RELEASE);
    return 1;
}
static void ring_drop(void) {
    HitSlot h;
    while (ring_take(&h)) {}
}
static void lp_reset(void) {
    pol_reset();
    ring_drop();
    __atomic_store_n(&LP.asked, 0, __ATOMIC_RELAXED), __atomic_store_n(&LP.held, 0, __ATOMIC_RELAXED), __atomic_store_n(&LP.scaled, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&LP.losses, 0, __ATOMIC_RELAXED), __atomic_store_n(&LP.path1, 0, __ATOMIC_RELAXED), __atomic_store_n(&LP.lost, 0, __ATOMIC_RELAXED);
}

/* A loss on a boss whose copy is in the fight, as the game would make it (its own number): the room counts it by her percentage and her cell is what is left of her life, ceil(remaining / 100) and at
   least 1, so a hit moves it 1/n as far at n times her life and a lethal one leaves it above 0 until the room has her whole life counted. The answer is never more of a loss than the game wanted and never above
   what she has (the hook takes any other value for no change). What the policy cannot know yet (the hits of this walk, not yet counted; the carry) the next walk's lowering makes right: its units are the
   last count less this hit's floor, never more than the layer will count. */
static uint32_t boss_cell(const OotCoopLifeChange *ch, const PolSlot *s) {
    const int32_t before = (int32_t)ch->before, wanted = (int32_t)ch->requested;
    const int64_t lost = (int64_t)before - (int64_t)wanted;
    const uint32_t units = coop_world_scaled_damage_carry(lost > 0xffff ? 0xffff : (uint32_t)lost, s->pct, 0, NULL);
    const uint32_t left = s->rem > units ? s->rem - units : 0;
    int64_t cell = (int64_t)(left + COOP_WORLD_LIFE_UNIT - 1) / COOP_WORLD_LIFE_UNIT;
    if (cell < 1) cell = 1;
    if (cell < wanted) cell = wanted;
    if (cell > before) cell = before;
    __atomic_fetch_add(&LP.scaled, 1, __ATOMIC_RELAXED);
    if (wanted < 1) __atomic_fetch_add(&LP.held, 1, __ATOMIC_RELAXED);
    return (uint32_t)cell;
}

/* The policy, called from the Life step of EVERY Life component (Link's included) on a guest worker: a loss on Link's own life cell is down but not out's guard to answer
   (host/oot_coop_downed.c, asked first); a request that would end a listed, living Baba's or boss's life is held at 1 (the
   hos_oot_hits_before filter lets a value between the request and the life through); a loss on a boss whose copy is in the fight is answered with her cell as the room has it (boss_cell); anything
   else is returned as requested. */
static uint32_t policy_before(const OotCoopLifeChange *ch, void *user) {
    (void)user;
    __atomic_fetch_add(&LP.asked, 1, __ATOMIC_RELAXED);
    PolSlot s;
    uint32_t answer;
    if (__atomic_load_n(&step_trace, __ATOMIC_RELAXED)) {   /* HOS_COOP_TEST_BOSS_DEATH=step: what the policy is asked at the step that takes her last life */
        const int found = pol_get(ch->owner, &s);
        hos_log("coop: test: HOS_COOP_TEST_BOSS_DEATH: the Life policy at her last life: before %d, requested %d, her slot %s (hold %u, kind %u)", (int)ch->before, (int)ch->requested, found ? "found" : "not found", found ? (unsigned)s.hold : 0u, found ? (unsigned)s.kind : 0u);
    }
    if (hos_oot_coop_downed_life(ch, &answer)) return answer;
    if ((int32_t)ch->before < 1 || !pol_get(ch->owner, &s) || !s.hold) return ch->requested;
    if (s.kind == POL_BOSS_READY && (int32_t)ch->requested < (int32_t)ch->before) return boss_cell(ch, &s);
    if ((int32_t)ch->requested > 0) return ch->requested;
    __atomic_fetch_add(&LP.held, 1, __ATOMIC_RELAXED);
    return 1;
}
/* A loss on a listed Baba, or on a boss whose copy is in the fight, is queued: the walk counts it (a boss's with the percentage the policy used). A heal, no change, a loss on a boss whose copy is not in the
   fight and every other component are not. */
static void policy_committed(const OotCoopLifeChange *ch, void *user) {
    (void)user;
    PolSlot s;
    if (ch->delta >= 0 || !pol_get(ch->owner, &s) || s.kind == POL_BOSS_ASLEEP) return;
    __atomic_fetch_add(&LP.losses, 1, __ATOMIC_RELAXED);
    if (ch->path) __atomic_fetch_add(&LP.path1, 1, __ATOMIC_RELAXED);
    const int64_t points = -ch->delta;
    ring_put_pct(ch->owner, points > 0xffff ? 0xffff : (uint32_t)points, s.kind == POL_BOSS_READY ? s.pct : 0);
}
static const OotCoopLifePolicy life_policy = {policy_before, policy_committed, NULL};

/* The policy is on only while the room shares enemies (enemies_clear empties the table and the queue when it stops). */
static void policy_follow(int want) {
    want = want != 0;
    if (want == W.policy_state) return;
    W.policy_state = want;
    hos_oot_hits_policy_on(want);
    if (W.trace) hos_log("coop: world: the Life policy is %s", want ? "on" : "off");
}

/* ---- reading the game (a pointer the game holds is followed only inside the guest window, above its first MB) */

static int rd_ok(uint64_t a, uint64_t n) { return a >= 0x100000 && hos_guest_range(a, n) != NULL; }
static uint64_t rd64(Ctx *c, uint64_t a) { return rd_ok(a, 8) ? recomp_load64(c, a) : 0; }
static uint32_t rd32(Ctx *c, uint64_t a) { return rd_ok(a, 4) ? (uint32_t)recomp_load32(c, a) : 0; }
static float rdf(Ctx *c, uint64_t a) { const uint32_t u = rd32(c, a); float f; memcpy(&f, &u, 4); return f; }

/* The text at a guest address, only when it is printable and ends within cap bytes. */
static const char *text_at(Ctx *c, uint64_t a, char *out, size_t cap) {
    size_t i = 0;
    out[0] = 0;
    for (; i + 1 < cap && rd_ok(a + i, 1); i++) {
        const unsigned ch = (unsigned)recomp_load8(c, a + i);
        if (!ch) break;
        if (ch < 32 || ch > 126) { i = 0; break; }
        out[i] = (char)ch;
    }
    out[i] = 0;
    return out;
}

/* What the registry's reads mean on this build. The walk is made of these and of nothing else that knows an offset of the registry, an actor's state or its
   file name: if a first run shows one of them wrong, that one changes. */
static uint64_t tree_root(Ctx *c, uint64_t system) { return rd64(c, system + SYS_TREE); }
static uint64_t node_left(Ctx *c, uint64_t node) { return rd64(c, node); }
static uint64_t node_right(Ctx *c, uint64_t node) { return rd64(c, node + 8); }
static uint64_t node_entry(uint64_t node) { return node - 8; }   /* an entry is its tree node minus 8 */
static uint64_t entry_actor(Ctx *c, uint64_t entry) { return rd64(c, entry + ENTRY_ACTOR); }
static uint64_t entry_next(Ctx *c, uint64_t entry) { return rd64(c, entry + ENTRY_NEXT); }
static int actor_readable(uint64_t actor) { return rd_ok(actor, A_SIZE); }
static uint32_t actor_state(Ctx *c, uint64_t actor) { return rd32(c, actor + A_STATE); }
static const char *actor_name(Ctx *c, uint64_t actor, char *out, size_t cap) { return text_at(c, rd64(c, actor + A_FILE), out, cap); }

static float dist(const float *a, const float *b) { return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); }

typedef struct { uint64_t x[8]; } Call;
static uint64_t game_call(Ctx *c, uint64_t fn, const Call *k) {
    A64Fn f = a64_lookup(fn);
    if (!f) return 0;
    const Ctx saved = *c;
    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;   /* below what the hook's function holds under its stack pointer */
    for (int i = 0; i < 8; i++) c->x[i] = k->x[i];
    c->x[31] = sp, c->x[30] = 0;
    f(c);
    const uint64_t r = c->x[0];
    *c = saved;
    return r;
}

/* A family of this build's breakables, by name; a respawning or a dream one (the game puts it back by itself: it keeps no state by its placement) is not. */
static int is_breakable_name(const char *name) {
    for (size_t i = 0; i < sizeof families / sizeof *families; i++)
        if (!strncmp(name, families[i], strlen(families[i]))) return strstr(name, "Respawn") == NULL && strstr(name, "Dream") == NULL;
    return 0;
}

/* The enemy family of this build: the Deku Baba, the ordinary and the withered one, by the prefix of its actor file's name. The stalk it leaves behind
   (DekuStickDrop: no life component) and the museum's display actors (Dictionary) are not enemies. */
static int is_enemy_name(const char *name) {
    return !strncmp(name, "Enemy_Dekubaba", 14) && strstr(name, "DekuStickDrop") == NULL && strstr(name, "Dictionary") == NULL;
}

/* A family's name, whatever the state and the kind (the census counts these; is_breakable_name picks the ones this build shares). */
static int has_family_prefix(const char *name) {
    for (size_t i = 0; i < sizeof families / sizeof *families; i++)
        if (!strncmp(name, families[i], strlen(families[i]))) return 1;
    return 0;
}

/* ---- the registry census (a census walk's every entry, step by step; nothing here decides anything) */

static unsigned state_bin(uint32_t state) { return state <= 1 ? 0 : state >= 7 ? STATE_BINS - 1 : state - 1; }
static void name_copy(char *to, const char *from) {
    size_t n = strlen(from);
    if (n > NAME_SHOWN) n = NAME_SHOWN;
    memcpy(to, from, n);
    to[n] = 0;
}
static void census_name(Registry *k, const char *name, uint32_t state) {
    for (unsigned i = 0; i < k->names; i++)
        if (!strncmp(k->name[i].name, name, NAME_SHOWN)) { k->name[i].count++; return; }
    if (k->names == NAMES_KEPT) return;
    name_copy(k->name[k->names].name, name);
    k->name[k->names].count = 1, k->name[k->names].state = state;
    k->names++;
}
static void census_near(Registry *k, const char *name, uint32_t state, float metres) {
    unsigned i = k->near_n;
    if (i == NEAR_KEPT) {
        if (metres >= k->nearest[NEAR_KEPT - 1].metres) return;
        i = NEAR_KEPT - 1;
    } else
        k->near_n++;
    for (; i > 0 && k->nearest[i - 1].metres > metres; i--) k->nearest[i] = k->nearest[i - 1];
    name_copy(k->nearest[i].name, name[0] ? name : "(no text)");
    k->nearest[i].state = state, k->nearest[i].metres = metres;
}
/* A breakable's shape, whatever the actor is called (the packs: a Destruction, a Death, a Drop and a Life component and no Target; 75 of 75 breakables
   that are not enemies, 17 of 17 enemies the other way). */
static int actor_shaped(Ctx *c, uint64_t actor) {
    const uint64_t parts = rd64(c, actor + A_PARTS);
    return rd_ok(parts, PARTS_TARGET + 8) && rd64(c, parts + PARTS_DESTRUCTION) && rd64(c, parts + PARTS_DEATH) && rd64(c, parts + PARTS_DROP) &&
           rd64(c, parts + PARTS_LIFE) && !rd64(c, parts + PARTS_TARGET);
}
/* One entry of the registry: each step counts before the next can drop it. self: the update's own actor (Link); link: his place. */
static void census_entry(Ctx *c, Registry *k, uint64_t actor, uint64_t self, const float link[3]) {
    k->entries++;
    if (!actor_readable(actor)) { k->unreadable++; return; }
    const uint32_t state = actor_state(c, actor);
    k->state_bin[state_bin(state)]++;
    if (actor == self) k->link_seen = 1, k->link_state = state;
    char name[NAME_MAX_LEN + 1];
    actor_name(c, actor, name, sizeof name);
    if (name[0]) {
        k->printable++;
        census_name(k, name, state);
        if (!strncmp(name, "CoopPuppet_", 11)) k->puppets++;
    }
    const int family = has_family_prefix(name);
    if (family) {
        k->family++;
        if (state >= 3 && state <= 6) k->family_bin[state - 3]++;
    }
    if (state >= 3 && state <= 6 && actor_shaped(c, actor) && ++k->shaped && !family) {
        if (k->shaped_other < SHAPED_KEPT) name_copy(k->shaped_name[k->shaped_other], name[0] ? name : "(no text)");
        k->shaped_other++;
    }
    if (state >= 2) {
        float at[3];
        for (int i = 0; i < 3; i++) at[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
        census_near(k, name, state, dist(link, at));
    }
}
/* The census in the log: a counters line, then the names (NAMES_PER_LINE to a line), the shaped ones that are not family-named, the nearest to Link. */
static void census_trace(const Registry *k, const char *area) {
    hos_log("coop: world: census in %s: locked %u, nodes %u (depth %u), entries %u (bounded %u), unreadable %u, states 0-1:%u 2:%u 3:%u 4:%u 5:%u 6:%u 7+:%u, "
            "printable %u, Link seen %u (state %u), puppets %u, family-named by state 3:%u 4:%u 5:%u 6:%u (any state %u), shaped %u (other-named %u)",
            area[0] ? area : "no map", k->locked, k->nodes, k->depth_max, k->entries, k->bounded, k->unreadable, k->state_bin[0], k->state_bin[1], k->state_bin[2],
            k->state_bin[3], k->state_bin[4], k->state_bin[5], k->state_bin[6], k->printable, k->link_seen, k->link_state, k->puppets, k->family_bin[0],
            k->family_bin[1], k->family_bin[2], k->family_bin[3], k->family, k->shaped, k->shaped_other);
    char line[400];
    for (unsigned i = 0; i < k->names; i += NAMES_PER_LINE) {
        size_t at = 0;
        unsigned j = i;
        for (; j < k->names && j < i + NAMES_PER_LINE && at < sizeof line; j++)
            at += (size_t)snprintf(line + at, sizeof line - at, "%s%s x%u s%u", j > i ? ", " : "", k->name[j].name, k->name[j].count, k->name[j].state);
        hos_log("coop: world: census names %u-%u: %s", i + 1, j, line);
    }
    if (k->shaped_other) {
        size_t at = 0;
        for (unsigned j = 0; j < k->shaped_other && j < SHAPED_KEPT && at < sizeof line; j++)
            at += (size_t)snprintf(line + at, sizeof line - at, "%s%s", j ? ", " : "", k->shaped_name[j]);
        hos_log("coop: world: census shaped like a breakable and not family-named (%u): %s", k->shaped_other, line);
    }
    for (unsigned i = 0; i < k->near_n; i += NEAR_PER_LINE) {
        size_t at = 0;
        for (unsigned j = i; j < k->near_n && j < i + NEAR_PER_LINE && at < sizeof line; j++)
            at += (size_t)snprintf(line + at, sizeof line - at, "%s%s s%u %.2f m", j > i ? "; " : "", k->nearest[j].name, k->nearest[j].state, (double)k->nearest[j].metres);
        hos_log("coop: world: nearest to Link: %s", line);
    }
}

/* ---- Queen Gohma, looked at (round 3's observation: nothing here lists her, tells the layer or writes the game; with HOS_COOP_TRACE a line says what her actor shows) */

#define BOSS_NAME "Enemy_DungeonBoss_Gohma"
enum { PARTS_BSA = 0x188, BSA_VERB = 0x28, BOSS_SAY_MS = 1000 };   /* the BSA component's place in the actor's parts and the brain verb in it; one line a second at most */
/* Queen Gohma: her exact file name (her egg, her larva and the museum's display actors only start like it), and only in the Deku Tree's map: the Dream World's rematch is another map and another fight,
   which this build does not share. Needs the game's death routine in the image (W.boss_ok). */
static int is_boss_name(const char *name) { return !strcmp(name, BOSS_NAME) && W.boss_ok && !strcmp(W.area, BOSS_AREA); }

/* One registry entry: when it is her (the exact file name), what her actor shows, in any state and whatever the walk lists. Every read is guarded (rd_ok), so a pointer the game does not
   hold reads as nothing and the line says so. The first actor of her name in a walk stands. */
static void boss_entry(Ctx *c, BossLook *k, uint64_t actor) {
    char name[NAME_MAX_LEN + 1];
    if (k->found || strcmp(actor_name(c, actor, name, sizeof name), BOSS_NAME)) return;
    const uint64_t record = rd64(c, actor + A_RECORD), parts = rd64(c, actor + A_PARTS);
    const uint64_t life = rd64(c, parts + PARTS_LIFE), death = rd64(c, parts + PARTS_DEATH), bsa = rd64(c, parts + PARTS_BSA);
    k->found = 1, k->number = rd32(c, actor + A_ID), k->state = actor_state(c, actor);
    for (int i = 0; i < 3; i++) k->pos[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
    k->hash = rd_ok(record + RECORD_HASH, 8) ? rd64(c, record + RECORD_HASH) : ~0ULL;
    if (rd_ok(life, LIFE_MAX_CELL + 8)) {
        const uint64_t cell = rd64(c, life + LIFE_CELL), top = rd64(c, life + LIFE_MAX_CELL);
        k->life_seen = 1, k->vtable = rd64(c, life), k->owner = rd64(c, life + LIFE_OWNER);
        k->known = k->vtable == LIFE_VTABLE && k->owner == actor;
        if (rd_ok(cell, CELL_VALUE + 4)) k->cell_ok = 1, k->life = (int32_t)rd32(c, cell + CELL_VALUE);
        if (rd_ok(top, CELL_VALUE + 4)) k->max_ok = 1, k->max = (int32_t)rd32(c, top + CELL_VALUE);
    }
    if (rd_ok(death, DEATH_FLAGS + 4)) k->death_ok = 1, k->flags = rd32(c, death + DEATH_FLAGS);
    if (rd_ok(bsa, BSA_VERB + 4)) k->verb_ok = 1, k->verb = rd32(c, bsa + BSA_VERB);
}

/* The readings as the line says them: the Life cell and its maximum ("21 of 21"; "?" for one that cannot be read, "none" for no Life component), a word as hex or "none". */
static void boss_life_text(const BossLook *k, char *out, size_t cap) {
    char now[16] = "?", top[16] = "?";
    if (!k->life_seen) { snprintf(out, cap, "none"); return; }
    if (k->cell_ok) snprintf(now, sizeof now, "%d", (int)k->life);
    if (k->max_ok) snprintf(top, sizeof top, "%d", (int)k->max);
    snprintf(out, cap, "%s of %s", now, top);
}
static void boss_word_text(int ok, uint32_t word, char *out, size_t cap) {
    if (ok) snprintf(out, cap, "0x%x", (unsigned)word);
    else snprintf(out, cap, "none");
}

/* What a walk found of her, said: once at the first sight (nothing said yet since the world started, the area changed or a new actor of her name), then when her state, Life, death word or
   brain verb reads differently from what the last line said, at most once in BOSS_SAY_MS. A change that comes sooner waits (it is compared with the last line, not with the last walk, so it is
   not lost, and one that went back before the second is up says nothing). link: Link's place. */
static void boss_note(const BossLook *k, const float link[3], uint64_t now) {
    if (!k->found) return;
    BossLook *then = &W.boss.said;
    char life[64], death[16], verb[16];
    boss_life_text(k, life, sizeof life), boss_word_text(k->death_ok, k->flags, death, sizeof death), boss_word_text(k->verb_ok, k->verb, verb, sizeof verb);
    if (!then->found || k->number != then->number) {
        char placement[40] = "no placement", note[120] = "";
        if (k->hash != ~0ULL && k->hash) snprintf(placement, sizeof placement, "placement %016llx", (unsigned long long)k->hash);
        if (k->life_seen && !k->known)
            snprintf(note, sizeof note, " (not the Life component the walk knows: vtable 0x%llx, owner 0x%llx)", (unsigned long long)k->vtable, (unsigned long long)k->owner);
        hos_log("coop: world: boss %s: first seen: state %u, at %.2f %.2f %.2f (%.2f m from Link), %s, life %s%s, death flags %s, brain verb %s", BOSS_NAME, (unsigned)k->state,
                k->pos[0], k->pos[1], k->pos[2], dist(k->pos, link), placement, life, note, death, verb);
        *then = *k, W.boss.said_ms = now;
        return;
    }
    char then_life[64], then_death[16], then_verb[16];
    boss_life_text(then, then_life, sizeof then_life), boss_word_text(then->death_ok, then->flags, then_death, sizeof then_death);
    boss_word_text(then->verb_ok, then->verb, then_verb, sizeof then_verb);
    if (now - W.boss.said_ms < BOSS_SAY_MS || (k->state == then->state && !strcmp(life, then_life) && !strcmp(death, then_death) && !strcmp(verb, then_verb))) return;
    hos_log("coop: world: boss %s: state %u -> %u, death flags %s -> %s, life %s -> %s, brain verb %s -> %s, %.2f m from Link", BOSS_NAME, (unsigned)then->state, (unsigned)k->state,
            then_death, death, then_life, life, then_verb, verb, dist(k->pos, link));
    *then = *k, W.boss.said_ms = now;
}

/* One actor of the registry: its kind (K_BREAKABLE, K_ENEMY or K_BOSS, from `want`) when it is a placed one in the map with a life and a death component; its
   facts in out. K_NONE for any other. dying: its death component says a death was requested (bit 14 of its word: the one bit read for a decision; an idle
   placed pot's word reads 0x0 in the real game, so no other bit means "armed"). keyed: the record says the game keeps this placement's state by its hash
   (only logged: a wrong guess at that bit must not take a pot out of the world). flags: the death component's word as it is (logged, and logged again when
   it changes). census (may be NULL): counts why each named actor was or was not listed. */
static unsigned seen_of(Ctx *c, uint64_t actor, unsigned want, Seen *out, Census *census) {
    if (!actor_readable(actor) || actor_state(c, actor) != STATE_IN_MAP) return K_NONE;
    char name[NAME_MAX_LEN + 1];
    actor_name(c, actor, name, sizeof name);
    const unsigned kind = is_breakable_name(name) ? K_BREAKABLE : is_enemy_name(name) ? K_ENEMY : is_boss_name(name) ? K_BOSS : K_NONE;
    if (kind == K_NONE || !(want & (1u << kind))) return K_NONE;
    KindCensus scratch = {0}, *kc = census ? &census->kind[kind] : &scratch;
    kc->named++;
    const uint64_t record = rd64(c, actor + A_RECORD);
    const uint64_t hash = rd_ok(record + RECORD_HASH, 8) ? rd64(c, record + RECORD_HASH) : ~0ULL;
    if (hash == ~0ULL || !hash) { kc->no_placement++; return K_NONE; }   /* an actor the game made (a thrown or a dropped one) has no placement */
    const uint64_t parts = rd64(c, actor + A_PARTS);
    const uint64_t life = rd64(c, parts + PARTS_LIFE), death = rd64(c, parts + PARTS_DEATH);
    if (!rd_ok(life, LIFE_MAX_CELL + 8) || rd64(c, life) != LIFE_VTABLE || rd64(c, life + LIFE_OWNER) != actor) { kc->no_life++; return K_NONE; }
    if (!rd_ok(death, DEATH_FLAGS + 4)) { kc->no_death++; return K_NONE; }
    const uint64_t cell = rd64(c, life + LIFE_CELL);
    if (!rd_ok(cell, CELL_VALUE + 4)) { kc->no_life++; return K_NONE; }
    const int32_t current = (int32_t)rd32(c, cell + CELL_VALUE);
    out->base = 0, out->base_from_life = 0, out->verb = 0, out->verb_ok = 0;
    if (kind == K_ENEMY || kind == K_BOSS) {   /* its base life: the maximum cell, else (an enemy only) the life it has now (a life above 0 and within what the layer takes); a boss's is her maximum or she is not listed:
                                                  the life she has now may be a fight's half */
        const uint64_t top = rd64(c, life + LIFE_MAX_CELL);
        const int32_t max = rd_ok(top, CELL_VALUE + 4) ? (int32_t)rd32(c, top + CELL_VALUE) : 0;
        if (max >= 1 && max <= COOP_WORLD_BASE_LIFE_MAX) out->base = max;
        else if (kind == K_ENEMY && current >= 1 && current <= COOP_WORLD_BASE_LIFE_MAX) out->base = current, out->base_from_life = 1;
        else { kc->no_life++; return K_NONE; }
    }
    if (kind == K_BOSS) {   /* her brain verb: the BSA component's, which her readiness is read from */
        const uint64_t bsa = rd64(c, parts + PARTS_BSA);
        if (rd_ok(bsa, BSA_VERB + 4)) out->verb = rd32(c, bsa + BSA_VERB), out->verb_ok = 1;
    }
    const uint32_t flags = rd32(c, death + DEATH_FLAGS);
    kc->listed++;
    out->kind = (uint8_t)kind, out->actor = actor, out->hash = hash, out->number = rd32(c, actor + A_ID), out->life = current, out->flags = flags;
    out->dying = (flags & DEATH_REQUESTED) != 0;
    out->keyed = (uint8_t)(rd_ok(record + RECORD_FLAGS, 4) && (rd32(c, record + RECORD_FLAGS) >> RECORD_KEYED_BIT & 1));
    for (int i = 0; i < 3; i++) out->pos[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
    return kind;
}

static int walk_room(unsigned want, unsigned nb, unsigned ne) { return ((want & WANT_B) && nb < ITEMS) || ((want & (WANT_E | WANT_BOSS)) && ne < ENEMIES); }

/* The registry walk: every placed actor of the wanted kinds in the map into out (up to ITEMS breakables and ENEMIES enemies); n returned. A census walk
   (reg) goes on to the end of the registry and counts every entry (self: the update's own actor, Link; link: his place). */
static unsigned walk(Ctx *c, Seen *out, unsigned want, Census *census, Registry *reg, uint64_t self, const float link[3]) {
    unsigned n = 0, nb = 0, ne = 0;
    const uint64_t system = rd64(c, ACTOR_SYS);
    if (!rd_ok(system, SYS_TREE + 8)) return 0;
    const int locked = a64_lookup(SYS_LOCK_FN) && a64_lookup(SYS_UNLOCK_FN);
    uint64_t pending[64];
    unsigned depth = 0, visited = 0;
    int stop = 0;
    if (reg) reg->locked = locked != 0;
    if (locked) { const Call k = {.x = {system}}; game_call(c, SYS_LOCK_FN, &k); }
    uint64_t node = tree_root(c, system);
    while ((node || depth) && !stop && visited < WALK_MAX && (reg || walk_room(want, nb, ne))) {   /* (a census walk goes on to the end of the registry) */
        if (!node) { node = pending[--depth]; continue; }
        if (!rd_ok(node, 16) || depth >= 64) break;
        if (reg) reg->nodes++, reg->depth_max = depth > reg->depth_max ? depth : reg->depth_max;
        const uint64_t left = node_left(c, node), right = node_right(c, node);
        if (right) pending[depth++] = right;
        uint64_t entry = node_entry(node);
        for (; entry && visited < WALK_MAX && (reg || walk_room(want, nb, ne)); visited++) {
            if (!rd_ok(entry, ENTRY_NEXT + 8)) { stop = 1; break; }
            const uint64_t actor = entry_actor(c, entry);
            if (reg) census_entry(c, reg, actor, self, link);
            if (W.trace) boss_entry(c, &census->boss, actor);
            const unsigned kind = walk_room(want, nb, ne) ? seen_of(c, actor, want, &out[n], census) : K_NONE;
            if (kind == K_BREAKABLE && nb < ITEMS) nb++, n++;
            else if ((kind == K_ENEMY || kind == K_BOSS) && ne < ENEMIES) ne++, n++;
            entry = entry_next(c, entry);
        }
        node = left;
    }
    if (locked) { const Call k = {.x = {system}}; game_call(c, SYS_UNLOCK_FN, &k); }
    if (reg && visited >= WALK_MAX) reg->bounded = 1;
    census->visited = visited;
    return n;
}

/* ---- the writer: the game thread's only way of changing the game, behind the durable capability */

static int world_write(void *game, const void *payload) {
    Ctx *c = game;
    const WorldWrite *w = payload;
    if (!w->actor || !w->hash || (unsigned)w->mode > WRITE_TEST_LAST) return 0;
    Seen s;
    const unsigned kind = seen_of(c, w->actor, WANT_B | WANT_E | WANT_BOSS, &s, NULL);
    if (!kind || s.hash != w->hash || s.number != w->number) return 0;   /* the actor this game listed, still that one */
    if (w->mode == WRITE_DELETE) {
        if (kind == K_BOSS) return 0;   /* she is never deleted: no death flow, no end set; her end is the game's own death routine's */
        const Call k = {.x = {w->actor, 0}};
        game_call(c, ACTOR_DELETE_FN, &k);
        return 1;
    }
    if (w->mode == WRITE_TEST_HIT || w->mode == WRITE_TEST_LAST) {   /* HOS_COOP_TEST_BOSS_HIT: a hit as the game's own Life step takes it, on her only */
        if (kind != K_BOSS || s.dying || s.life <= 0 || !a64_lookup(LIFE_STEP_FN)) return 0;
        const uint64_t life = rd64(c, rd64(c, w->actor + A_PARTS) + PARTS_LIFE), cell = rd64(c, life + LIFE_CELL);
        const uint32_t was = rd32(c, life + LIFE_HIT_AMOUNT);
        W.test_before = (int32_t)rd32(c, cell + CELL_VALUE);
        recomp_store32(c, life + LIFE_HIT_AMOUNT, w->value);
        const Call k = {.x = {life}};
        if (w->mode == WRITE_TEST_LAST) __atomic_store_n(&step_trace, 1, __ATOMIC_RELAXED);
        game_call(c, LIFE_STEP_FN, &k);
        __atomic_store_n(&step_trace, 0, __ATOMIC_RELAXED);
        recomp_store32(c, life + LIFE_HIT_AMOUNT, was);
        W.test_after = (int32_t)rd32(c, cell + CELL_VALUE);
        return 1;
    }
    if (w->mode == WRITE_DEATH) {   /* the game's own start of her death, as its Life step and the AI's death node ask it: no write of her life */
        const uint64_t death = rd64(c, rd64(c, w->actor + A_PARTS) + PARTS_DEATH);   /* (seen_of has read it: a listed boss has one) */
        if (kind != K_BOSS || s.dying || !a64_lookup(DEATH_REQUEST_FN)) return 0;
        const Call k = {.x = {death, DEATH_REASON, 0, W.test_death == TEST_DEATH_FORCE}};   /* (force: 0 as the AI's death node passes it; 1 only by the test switch) */
        W.death_answer = (uint32_t)game_call(c, DEATH_REQUEST_FN, &k);
        return 1;
    }
    if (w->mode == WRITE_LOWER ? kind != K_ENEMY && kind != K_BOSS : kind != (w->mode == WRITE_LIFE ? K_BREAKABLE : K_ENEMY)) return 0;   /* each store is for its own kind: a pot is no Baba, a boss's cell is lowered and never written 0 */
    const uint64_t cell = rd64(c, rd64(c, rd64(c, w->actor + A_PARTS) + PARTS_LIFE) + LIFE_CELL);
    if (w->mode == WRITE_LOWER) {
        if (s.dying || w->value < 1 || (int32_t)w->value >= s.life) return 0;   /* never to 0 (that is the death's), never up, never to a dying one */
        recomp_store32(c, cell + CELL_VALUE, w->value);
        return 1;
    }
    if (s.life <= 0 || s.dying) return 0;   /* its life ran out already, or a death is already requested: it breaks by itself (no other bit of the word is asked) */
    recomp_store32(c, cell + CELL_VALUE, 0);
    return 1;
}

/* ---- the session's side (the session's thread): what arrives is pushed, never acted on */

static void on_message(int from, const uint8_t *bytes, size_t n, void *user) {
    (void)user;
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !coop_member_accepted(from)) return;
    CoopView v;
    coop_view_get(&v);
    uint64_t session = 0;
    for (int i = 0; i < v.n && i < COOP_MAX_MEMBERS; i++) if (v.member[i].id == from) session = v.member[i].session;
    AcquireSRWLockExclusive(&W.lock);
    coop_world_push(&W.world, 0, from, session, bytes, n, coop_now_ms());
    ReleaseSRWLockExclusive(&W.lock);
}

static void on_event(int from, uint64_t session, uint64_t id, const uint8_t *bytes, size_t n, void *user) {
    (void)user, (void)id;
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    AcquireSRWLockExclusive(&W.lock);
    coop_world_push(&W.world, 1, from, session, bytes, n, coop_now_ms());
    ReleaseSRWLockExclusive(&W.lock);
}

static int sink_datagram(void *user, int member, const uint8_t *bytes, size_t n) {
    (void)user;
    return coop_send_to(member, COOP_K_WORLD, bytes, n);
}

/* A reliable event to a member. A SET with something in it is a newcomer being given the area's breaks and kills (the layer answers its ask, or a periodic
   comparison found a difference): the trace says how many the message carries and how many breaks this game holds (the periodic checks answer an empty SET when the
   two games hold the same, which is not a line). Runs inside coop_world_frame, under W.lock: the ledger is read, not changed. */
static int sink_event(void *user, int member, const uint8_t *bytes, size_t n) {
    (void)user;
    const int queued = coop_send_event(member, COOP_K_WORLD_EVENT, bytes, n) == COOP_EVENT_QUEUED;
    CoopLedgerSetHead set;
    if (queued && W.trace && coop_ledger_set_head(bytes, n, &set) && set.breaks + set.kills > 0)
        hos_log("coop: world: member %d is given the area's set: %u breaks, %u kills; breaks held %u", member, (unsigned)set.breaks, (unsigned)set.kills,
                coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK));
    return queued;
}
/* The owner engine says an enemy changed hands (inside coop_world_frame, under W.lock on the game's thread: it only logs). member: the owner now, 0 for none. */
static void on_owned(void *user, const CoopOwnerEvent *e) {
    (void)user;
    if (!W.trace || e->type == COOP_OWNER_EV_ASKED) return;
    hos_log("coop: world: enemy %016llx: owned by member %d (epoch %u)", (unsigned long long)e->id.key, e->member, e->epoch);
}

/* ---- Link's update */

/* ---- what the room and the game say, for the layer: the decision */

#define VERDICT(state, text) do { *why = (text); return (state); } while (0)

/* The decision table, read in this order. What is not there for good STOPS the layer: the game is not played, this game opted out, a temporary copy, not in a room, and an ACCEPTED offer
   whose rule 48 is off, absent or without a kind this build acts on (the room's consent is withdrawn, or never was). What is only missing for now WAITS: the offer is not there (for a
   moment), the offer is not accepted (a member arrived or left: every game accepts again; the rules of an offer that is not accepted are not consent and a new one may carry none yet,
   so they are not read before the acceptance), the relay is silent, no durable ticket. Everything there RUNS. An accepted offer's rule is read before the relay and the ticket: a
   consent that is off stops whatever else is missing. The ticket is asked with a call that tells a lock that is busy this moment (-1) from a ticket that is not there (0): a busy lock
   is no answer, so the table DEFERS (no state at all; refresh decides what that means). why: the reason in the words of the trace (a static text). offer, v and ticket are filled as
   far as the table got. */
static WorldState decide(int playing, CoopOffer *offer, CoopView *v, CoopGameplayTicket *ticket, const char **why) {
    if (!playing) VERDICT(WORLD_STOPS, "the game is not being played");
    if (!W.share) VERDICT(WORLD_STOPS, "this game opted out");
    if (coop_profile_active()) VERDICT(WORLD_STOPS, "a temporary copy");
    coop_view_get(v);
    if ((v->state != COOP_JOINED && v->state != COOP_RECONNECTING) || v->self < 1 || v->self > COOP_OWNER_MEMBERS) VERDICT(WORLD_STOPS, "not in a room");
    if (!hos_oot_coop_offer(offer)) VERDICT(WORLD_WAITS, "the room's offer is not there");
    if (!offer->accepted) VERDICT(WORLD_WAITS, "the room's offer is not accepted");
    if (!coop_world_rule_bits(&offer->rules)) VERDICT(WORLD_STOPS, "the room's rule is off");
    if (v->state == COOP_RECONNECTING) VERDICT(WORLD_WAITS, "the relay is silent");
    const int ticketed = hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, 0, ticket);
    if (ticketed < 0) VERDICT(WORLD_DEFERS, "");
    if (!ticketed) VERDICT(WORLD_WAITS, "no durable ticket");
    *why = "";
    return WORLD_RUNS;
}

/* The trace says the state once for each change of the state or of its reason (not at every refresh); the state is kept whether or not the trace is on. */
static void say_state(WorldState state, const char *why) {
    if (state == W.said_state && !strcmp(why, W.said_why)) return;
    W.said_state = state, W.said_why = why;
    if (!W.trace) return;
    if (state == WORLD_RUNS) hos_log("coop: world: the shared world runs");
    else hos_log("coop: world: the shared world %s: %s", state == WORLD_WAITS ? "waits" : "stops", why);
}

/* The trace says how many breaks the layer holds (the ledger's count in this game's area: what this game knows) each time that number changes, wherever it changed: a break of this
   game, one the room told, a set this game was given, an area change, a stop that forgot them. game_lock is held. */
static void say_held(void) {
    if (!W.trace) return;
    AcquireSRWLockExclusive(&W.lock);
    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);
    ReleaseSRWLockExclusive(&W.lock);
    if (held != W.held_said) hos_log("coop: world: breaks held %u -> %u", W.held_said, held);
    W.held_said = held;
}

/* What the room and the game say now, for the layer: the decision, then (running) the rule's bits, the roster's sessions, the accepted members and this game's area. Called from Link's
   update; the session's own locks are only tried, so a busy thread means the last answer stands. A stop says nothing at all and the layer forgets; a wait says holding and the layer keeps
   what it knew until the room is accepted again, so the member that arrives is given the breaks. Once the member id is validated it is remembered with the session (W.self, W.session) as
   long as the layer exists (running or waiting): a closed gate makes the layer wait with them (world_waits). A layer that runs was given them by the last refresh (a refresh that stops it
   does so in the same update), so they are never stale where they are used.
   Returns 1 when the refresh has an answer for the layer (room), 0 when it has none: the gameplay lock was busy when a ticket was asked for, the room's own or a member's (the ticket
   call says -1: it is no revoked capability, only a lock the co-op thread held for a moment; the h7 hold took it for one about every 15 s and the world waited and ran again each time, its
   engines dropped and its owner election started over). Then everything stays as the last answer left it: the room the layer was told (the caller does not tell it again), the ticket
   and its flag, the roster, the decision's state and its trace (nothing is said). Refreshes in a row that find the lock busy for TICKET_BUSY_MS (W.busy_ms: the first of them starts the
   count, any answer, and a closed gate, ends it) are a lock that stays busy: that is a ticket this game does not get, and the world waits for it, with the reason said. */
static int refresh(uint64_t now, int playing, CoopWorldRoom *room) {
    memset(room, 0, sizeof *room);
    CoopOffer offer;
    CoopView v;
    CoopGameplayTicket ticket = {0};
    const char *why = "";
    WorldState state = decide(playing, &offer, &v, &ticket, &why);
    for (int m = 1; state == WORLD_RUNS && m <= COOP_OWNER_MEMBERS; m++) {   /* the members' tickets: a busy lock is no answer for them either, and a member is not dropped for it */
        CoopGameplayTicket t;
        if (m == v.self) continue;
        const int given = hos_oot_coop_gameplay_ticket_try(COOP_GAMEPLAY_WORLD, (unsigned)m, &t);
        if (given < 0) state = WORLD_DEFERS;
        else if (given) room->accepted |= 1u << m, room->session[m] = t.session;
    }
    if (state == WORLD_DEFERS) {
        if (!W.busy_ms) W.busy_ms = now;
        if (now - W.busy_ms < TICKET_BUSY_MS) return 0;
        memset(room, 0, sizeof *room);
        state = WORLD_WAITS, why = "no durable ticket: the gameplay lock stayed busy for 3 s";
    } else W.busy_ms = 0;
    say_state(state, why);
    W.ticketed = 0;
    if (state == WORLD_STOPS) return 1;
    W.self = v.self, W.session = v.session;
    room->self = v.self, room->session[v.self] = v.session;
    if (state == WORLD_WAITS) {
        room->holding = 1;
        return 1;
    }
    room->bits = coop_world_rule_bits(&offer.rules);
    room->difficulty = coop_world_difficulty(&offer.rules);
    W.damage_rule = (int)coop_world_damage_rule(&offer.rules);
    char area[COOP_POS_TEXT + 1] = {0};
    if (hos_oot_current_map(area, sizeof area) > 0 && area[0]) room->area = coop_owner_area_token(area);
    if (strcmp(area, W.area)) {
        snprintf(W.area, sizeof W.area, "%s", area);
        memset(&W.boss, 0, sizeof W.boss);   /* (another area is another registry: Queen Gohma, if she is in it, is met again) */
        if (strcmp(W.bobs.area, area)) memset(&W.bobs, 0, sizeof W.bobs);   /* (and what was seen of her copy in the map left is a visit that is over; the same map again after a pause is not) */
        if (W.trace) hos_log("coop: world: this game is in %s", area[0] ? area : "no map");
    }
    W.ticket = ticket, W.ticketed = 1;
    return 1;
}

static Item *item_of(uint64_t hash) {
    for (unsigned i = 0; i < ITEMS; i++) if (W.item[i].used && W.item[i].hash == hash) return &W.item[i];
    return NULL;
}
static Item *item_new(uint64_t hash) {
    for (unsigned i = 0; i < ITEMS; i++)
        if (!W.item[i].used) { memset(&W.item[i], 0, sizeof W.item[i]); W.item[i].used = 1, W.item[i].hash = hash; return &W.item[i]; }
    W.full++;
    return NULL;
}

static int told_break(Item *it, const char *why, uint64_t now) {
    it->reported = 1;
    AcquireSRWLockExclusive(&W.lock);
    const int fresh = coop_world_break(&W.world, (CoopObjectId){0, it->hash}, now);
    ReleaseSRWLockExclusive(&W.lock);
    W.n.breaks += fresh != 0;
    if (W.trace)
        hos_log("coop: world: a breakable (placement %016llx) broke here (%s): %s", (unsigned long long)it->hash, why,
                fresh ? "told to the room" : "the room already had it");
    return fresh;
}

/* The walks come every WALK_FAST_MS until FAST_HOLD_MS from now (a death word or a life changed, or a room break is being carried out). */
static void quicken(uint64_t now) { W.fast_until = now + FAST_HOLD_MS; }

/* A listed breakable left the registry: what the last walk that listed it read, and how long before (what a break does to the word and the life). */
static void say_left(const Item *it, uint64_t now) {
    hos_log("coop: world: placement %016llx: left the map (last seen: death word 0x%x, life %d, %llu ms before)", (unsigned long long)it->hash,
            (unsigned)it->flags, (int)it->life, (unsigned long long)(now - it->seen_ms));
}

/* One walk's breakables against what was listed before: new ones, ones that broke, ones that left, a death word or a life that changed. link: Link's place. */
static void note_items(const Seen *seen, unsigned n, const float link[3], uint64_t now) {
    for (unsigned i = 0; i < ITEMS; i++) W.item[i].listed = 0;
    for (unsigned k = 0; k < n; k++) {
        const Seen *s = &seen[k];
        if (s->kind != K_BREAKABLE) continue;
        Item *it = item_of(s->hash);
        if (it && it->number != s->number) {   /* another actor with the same placement: a new one (the game put it back); the old one left the registry */
            if (W.trace && !it->left_told) say_left(it, now);
            memset(it, 0, sizeof *it);
            it->used = 1, it->hash = s->hash;
        }
        if (!it && !(it = item_new(s->hash))) continue;
        const int known = it->number != 0;
        if (!known) {
            it->number = s->number;
            memcpy(it->first, s->pos, sizeof it->first);
            W.n.listed++;
            if (W.trace) hos_log("coop: world: lists a breakable at %.2f %.2f %.2f (placement %016llx, life %d, %s, death flags 0x%x)", s->pos[0], s->pos[1], s->pos[2],
                                 (unsigned long long)s->hash, (int)s->life, s->keyed ? "kept by its placement" : "not kept by its placement", (unsigned)s->flags);
        }
        const int changed = known && (s->flags != it->flags || s->life != it->life);   /* (against the walk that listed it last) */
        if (changed) quicken(now);
        if (changed && W.trace)
            hos_log("coop: world: placement %016llx: death word 0x%x -> 0x%x, life %d -> %d", (unsigned long long)s->hash, (unsigned)it->flags, (unsigned)s->flags,
                    (int)it->life, (int)s->life);
        it->actor = s->actor, it->life = s->life, it->flags = s->flags, it->dying = s->dying, it->listed = 1, it->seen_ms = now, it->gone_ms = 0, it->left_told = 0;
        memcpy(it->pos, s->pos, sizeof it->pos);
        if (W.trace && it->applied && s->dying && !it->death_said) {
            it->death_said = 1;
            hos_log("coop: world: placement %016llx: the room's break started its death %llu ms after the write", (unsigned long long)it->hash,
                    (unsigned long long)(now - it->applied_ms));
        }
        if (!it->reported && s->dying) told_break(it, "its death was requested", now);
        else if (!it->reported && !it->applied && s->life <= 0) told_break(it, "its life reads 0", now);   /* (not the life this game wrote itself) */
    }
    for (unsigned i = 0; i < ITEMS; i++) {
        Item *it = &W.item[i];
        if (!it->used || it->listed) continue;
        if (!it->gone_ms) it->gone_ms = now;
        if (W.trace && !it->left_told) {
            it->left_told = 1;
            say_left(it, now);
        }
        if (W.trace && it->applied && !it->left_said) {
            it->left_said = 1;
            hos_log("coop: world: placement %016llx: left the map %llu ms after the write", (unsigned long long)it->hash, (unsigned long long)(now - it->applied_ms));
        }
        if (!it->reported && !it->removed && it->life > 0 && now - it->gone_ms >= BREAK_HOLD_MS) {
            const float reach = dist(it->first, it->pos) > MOVED_M ? BREAK_NEAR_MOVED_M : BREAK_NEAR_M;   /* (not `near`: windows.h defines that name, empty) */
            if (dist(it->pos, link) <= reach && W.area[0]) {
                W.n.vanished++;
                told_break(it, "it left the map beside Link", now);
            } else
                it->removed = 1;   /* gone from far away: the area unloaded it, no break */
        }
        if (now - it->gone_ms >= FORGET_MS) memset(it, 0, sizeof *it);
    }
}

/* The room's breaks, carried out on this game's own copies: the life written 0 (the game's own break); if no death has started APPLY_DELETE_MS after the
   first try, the actor is removed. One that is already breaking by itself was reported by the walk and is left alone. */
static void carry_out(Ctx *c, uint64_t now) {
    unsigned done = 0;
    for (unsigned i = 0; i < ITEMS && done < APPLY_PER_WALK; i++) {
        Item *it = &W.item[i];
        if (!it->used || !it->listed || it->reported || it->removed) continue;
        AcquireSRWLockExclusive(&W.lock);
        const int room = coop_world_room_broke(&W.world, (CoopObjectId){0, it->hash});
        ReleaseSRWLockExclusive(&W.lock);
        if (!room) continue;
        quicken(now);   /* (a room break being carried out: the walks come faster until it is done) */
        WorldWrite w = {it->actor, it->hash, it->number, WRITE_LIFE, 0};
        if (!it->tried_ms) it->tried_ms = now;
        if (!it->applied) {
            const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c);
            if (r > 0) {
                it->applied = 1, it->applied_ms = now, done++, W.n.applied++;
                AcquireSRWLockExclusive(&W.lock);
                coop_world_applied(&W.world);
                ReleaseSRWLockExclusive(&W.lock);
                if (W.trace) hos_log("coop: world: the room broke placement %016llx: its life is written 0", (unsigned long long)it->hash);
            } else if (r == 0 && !it->refused) {
                it->refused = 1, W.n.refused++;   /* (the capability or the writer said no: the consent just ended, the actor is not the one listed any more; tried again next walk, counted once) */
            }
        }
        if (now - it->tried_ms >= APPLY_DELETE_MS) {   /* no death started: it does not break by itself */
            w.mode = WRITE_DELETE;
            if (hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c) > 0) {
                it->removed = 1, done++, W.n.deleted++;
                if (W.trace) hos_log("coop: world: placement %016llx did not start to break: removed", (unsigned long long)it->hash);
            }
        }
    }
}

/* ---- the Deku Babas */

static Enemy *enemy_of(uint64_t hash) {
    for (unsigned i = 0; i < ENEMIES; i++) if (W.enemy[i].used && W.enemy[i].hash == hash) return &W.enemy[i];
    return NULL;
}
static Enemy *enemy_by_actor(uint64_t actor) {
    for (unsigned i = 0; i < ENEMIES; i++) if (W.enemy[i].used && W.enemy[i].listed && W.enemy[i].actor == actor) return &W.enemy[i];
    return NULL;
}
static Enemy *enemy_new(uint64_t hash) {
    for (unsigned i = 0; i < ENEMIES; i++)
        if (!W.enemy[i].used) {
            memset(&W.enemy[i], 0, sizeof W.enemy[i]);
            W.enemy[i].used = 1, W.enemy[i].hash = hash, W.enemies_live = 1;
            return &W.enemy[i];
        }
    return NULL;
}
static CoopObjectId eid(const Enemy *e) { return (CoopObjectId){0, e->hash}; }

/* Nothing is shared (any more): nothing is remembered, nothing is held. */
static void enemies_clear(void) {
    memset(W.enemy, 0, sizeof W.enemy);
    W.enemies_live = 0;
    pol_reset();
    ring_drop();
}

static void enemy_unlist(Enemy *e, uint64_t now) {
    if (e->unlisted) return;
    e->unlisted = 1;
    AcquireSRWLockExclusive(&W.lock);
    coop_world_enemy_unlist(&W.world, eid(e), now);
    ReleaseSRWLockExclusive(&W.lock);
}

/* This game's own death flow ran for the Baba (its death component says so, and this game did not make it by a write for the room's kill): the layer
   sends the kill when this game owns it or the totals reach its life, and refuses it otherwise. Asked once. */
static void tell_kill(Enemy *e, uint64_t now) {
    e->told = 1;
    AcquireSRWLockExclusive(&W.lock);
    const uint32_t refused0 = W.world.stats.kills_refused;
    const int sent = coop_world_enemy_kill(&W.world, eid(e), now);
    const int refused = W.world.stats.kills_refused != refused0;
    ReleaseSRWLockExclusive(&W.lock);
    W.n.kill_calls++, W.n.kills += sent != 0, W.n.kills_refused += refused;
    if (W.trace && sent) hos_log("coop: world: enemy %016llx: killed here: told to the room", (unsigned long long)e->hash);
    else if (W.trace && refused) hos_log("coop: world: enemy %016llx: kill refused (not the owner, totals short)", (unsigned long long)e->hash);
}

/* Her copy's readiness from her brain verb (see BossObs and the verbs above), once for each walk that lists her. The copy is in the fight when it was seen in the pre-battle hang (8) this visit and now reads the
   hanging battle (c) or the next (f); a copy first met in the fight (the world was away) or outside her room (the dormant verb) is not, and one seen in the pre-battle hang again is not any more: a new visit. No
   other verb says anything, and no flag is read: progress sync can bring the played events of her intro to a game whose own copy still hangs asleep. */
static void boss_observe(const Seen *s) {
    BossObs *o = &W.bobs;
    if (!o->seen || o->number != s->number) {   /* another actor: a new visit (another map cleared it in refresh) */
        memset(o, 0, sizeof *o);
        o->seen = 1, o->number = s->number;
        snprintf(o->area, sizeof o->area, "%s", W.area);
    }
    if (!s->verb_ok) return;   /* no brain to read: nothing changes */
    const unsigned was = o->verb_ok ? o->verb : s->verb;
    o->verb = s->verb, o->verb_ok = 1;
    if (s->verb == VERB_PRE) {   /* asleep in her room: seen so, and not in the fight (again) */
        if (o->ready && W.trace) hos_log("coop: world: boss %016llx: brain verb 0x%x: asleep again: not ready (a new visit)", (unsigned long long)s->hash, s->verb);
        o->pre_seen = 1, o->ready = 0, o->said = 0;
    } else if (s->verb == VERB_HANG || s->verb == VERB_LAND) {
        if (o->pre_seen && !o->ready) {
            o->ready = 1;
            if (W.trace) hos_log("coop: world: boss %016llx: brain verb 0x%x -> 0x%x: this game's copy is in the fight (ready)", (unsigned long long)s->hash, was, s->verb);
        } else if (!o->pre_seen && !o->said) {
            o->said = 1;
            if (W.trace) hos_log("coop: world: boss %016llx: brain verb 0x%x: in the fight but never seen asleep this visit: not ready", (unsigned long long)s->hash, s->verb);
        }
    }
}

/* What her game says of her copy, told to the layer: ready is told every walk it holds (the layer latches it, and forgets it with the actor, the area, the room's bit and a world that was stopped, which the
   observation outlives: a minute's pause); a latch the layer still holds for a body that is not in the fight (a copy asleep again, a new actor that took her place during a wait) is let go: unlisted and listed
   again, unready. */
static void boss_ready(const Enemy *e, const Seen *s, unsigned flags, uint64_t now) {
    boss_observe(s);
    CoopWorldEnemyView v;
    AcquireSRWLockExclusive(&W.lock);
    int ready = coop_world_enemy_view(&W.world, eid(e), &v) && v.ready;
    if (ready && !W.bobs.ready) {
        coop_world_enemy_unlist(&W.world, eid(e), now);
        coop_world_enemy_list(&W.world, eid(e), (uint32_t)e->base, flags, now);
        ready = 0;
    }
    if (W.bobs.ready && !ready) {
        ready = coop_world_enemy_ready(&W.world, eid(e), 1, now);
        W.n.b_ready += ready != 0;
    }
    ReleaseSRWLockExclusive(&W.lock);
}

/* One walk's Babas and bosses against what was listed before: new ones, ones that died, ones that left. Every listed one is told to the layer every walk. */
static void note_enemies(const Seen *seen, unsigned n, uint64_t now) {
    for (unsigned i = 0; i < ENEMIES; i++) W.enemy[i].listed = 0;
    for (unsigned k = 0; k < n; k++) {
        const Seen *s = &seen[k];
        if (s->kind != K_ENEMY && s->kind != K_BOSS) continue;
        const int boss = s->kind == K_BOSS;
        Enemy *e = enemy_of(s->hash);
        if (e && e->number != s->number) {   /* another actor with the same placement: a new one (the game put it back) */
            enemy_unlist(e, now);
            pol_clear(e->actor);
            memset(e, 0, sizeof *e);
            e->used = 1, e->hash = s->hash;
        }
        if (!e && !(e = enemy_new(s->hash))) continue;
        if (!e->number) {
            e->number = s->number, e->base = s->base, e->boss = (uint8_t)boss;
            memcpy(e->first, s->pos, sizeof e->first);
            W.n.e_listed++;
            if (W.trace && boss) {
                char verb[16] = "none";
                if (s->verb_ok) snprintf(verb, sizeof verb, "0x%x", (unsigned)s->verb);
                hos_log("coop: world: lists a boss at %.2f %.2f %.2f (placement %016llx, life %d of %d, brain verb %s)", s->pos[0], s->pos[1], s->pos[2], (unsigned long long)s->hash,
                        (int)s->life, (int)s->base, verb);
            } else if (W.trace) {
                hos_log("coop: world: lists an enemy at %.2f %.2f %.2f (placement %016llx, life %d of %d, death flags 0x%x, %s)", s->pos[0], s->pos[1], s->pos[2],
                        (unsigned long long)s->hash, (int)s->life, (int)s->base, (unsigned)s->flags, s->keyed ? "kept by its placement" : "not kept by its placement");
                if (s->base_from_life)
                    hos_log("coop: world: enemy %016llx: no maximum life readable: its life of %d is taken as its base", (unsigned long long)s->hash, (int)s->base);
            }
        }
        e->actor = s->actor, e->life = s->life, e->dying = s->dying, e->listed = 1, e->gone_ms = 0, e->unlisted = 0;
        memcpy(e->pos, s->pos, sizeof e->pos);
        const unsigned flags = (e->hit_ms && now - e->hit_ms < FIGHT_MS ? COOP_OBJ_FIGHTING : 0) | (boss ? COOP_OBJ_BOSS : 0);
        AcquireSRWLockExclusive(&W.lock);
        coop_world_enemy_list(&W.world, eid(e), (uint32_t)e->base, flags, now);
        ReleaseSRWLockExclusive(&W.lock);
        if (boss) boss_ready(e, s, flags, now);
        if (s->dying) {
            if (W.trace && e->written && !e->death_said) {
                e->death_said = 1;
                hos_log("coop: world: enemy %016llx: its death started %llu ms after the write", (unsigned long long)e->hash, (unsigned long long)(now - e->wrote_ms));
            }
            if (!e->by_room && !e->told) tell_kill(e, now);
        }
    }
    for (unsigned i = 0; i < ENEMIES; i++) {
        Enemy *e = &W.enemy[i];
        if (!e->used || e->listed) continue;
        pol_clear(e->actor);
        if (!e->gone_ms) e->gone_ms = now;
        if (W.trace && e->written && !e->left_said) {
            e->left_said = 1;
            hos_log("coop: world: enemy %016llx: left the map %llu ms after the write", (unsigned long long)e->hash, (unsigned long long)(now - e->wrote_ms));
        }
        if (now - e->gone_ms >= UNLIST_MS) enemy_unlist(e, now);
        if (now - e->gone_ms >= FORGET_MS) memset(e, 0, sizeof *e);
    }
}

/* The losses the Life policy queued (on the guest workers) go to the layer, on this thread: each is this game's own hit, counted as the life's percentage says (a boss's, with the percentage the policy used for it
   and her carry). */
static void drain_hits(uint64_t now) {
    HitSlot h;
    while (ring_take(&h)) {
        Enemy *e = enemy_by_actor(h.actor);
        if (!e || e->unlisted) { W.n.hits_lost++; continue; }
        CoopWorldEnemyView v0, v;
        AcquireSRWLockExclusive(&W.lock);
        const int had = coop_world_enemy_view(&W.world, eid(e), &v0);
        const uint32_t before = W.world.stats.enemy_hits;
        const uint32_t left = coop_world_enemy_hit(&W.world, eid(e), h.points, e->boss ? h.pct : 0, now);
        const int counted = W.world.stats.enemy_hits != before, have = coop_world_enemy_view(&W.world, eid(e), &v);
        const unsigned players = coop_world_players(&W.world);
        ReleaseSRWLockExclusive(&W.lock);
        if (!counted) { W.n.hits_lost++; continue; }
        e->hit_ms = now;
        W.n.hits++;
        const char *const prov = have && v.provisional ? " (provisional: this game does not own it and the owner's percentage has not reached it)" : "";
        if (W.trace && have && e->boss)
            hos_log("coop: world: boss %016llx: a hit of %u points counts %u units at %u%% (%u listers): %u of %u units left%s", (unsigned long long)e->hash, h.points,
                    had && v0.remaining >= left ? v0.remaining - left : 0, v.pct, v.listers, left, v.base, prov);
        else if (W.trace && have)
            hos_log("coop: world: enemy %016llx: a hit of %u points counts %u units at %u%% (%u players in the area): %u of %u units left%s", (unsigned long long)e->hash,
                    h.points, coop_world_scaled_damage(h.points, v.pct), v.pct, players, left, v.base, prov);
    }
    W.n.hits_lost += __atomic_exchange_n(&LP.lost, 0, __ATOMIC_RELAXED);
}

/* Where the other members' bodies are this walk (the players layer's snapshot, read once a member): a body counts only when its pose is current, it stands
   in this game's map and its game sends at the full rate. */
typedef struct { unsigned tried, have; float pos[COOP_MAX_MEMBERS + 1][3]; } Bodies;
static float body_distance(int member, const float at[3], Bodies *b) {
    if (member < 1 || member > COOP_MAX_MEMBERS) return -1.0f;
    if (!(b->tried & (1u << member))) {
        b->tried |= 1u << member;
        CoopPos pose;
        uint64_t age = 0;
        if (hos_oot_coop_players_snapshot(member, &pose, &age) && age < COOP_PLAYERS_FRESH_MS && (pose.flags & COOP_POS_IN_WORLD) &&
            !(pose.flags & COOP_POS_SLOW) && pose.area[0] && !strcmp(pose.area, W.area)) {
            b->have |= 1u << member;
            memcpy(b->pos[member], pose.pos, sizeof pose.pos);
        }
    }
    return b->have & (1u << member) ? dist(b->pos[member], at) : -1.0f;
}

/* No event plays in this game: [[0x84c9e090] + 104] (the event manager's current event) is 0, as the chat, the kit and the progress sync read it. A manager that cannot be read is not idle. */
static int events_idle(Ctx *c) {
    const uint64_t holder = rd64(c, EVENT_HOLDER), events = rd_ok(holder, 8) ? rd64(c, holder) : 0;
    return rd_ok(events, 112) && !rd64(c, events + 104);
}

/* Her death, asked of the game: the room has killed her (room) or all her life is counted. It is the game's own death routine, Death_Request on her Death component with the reason her Life step passes, never a write
   of her life (the game's own step would heal it) and never a delete (no death flow, no end set). It waits while an event plays in this game (a cutscene of its own: a death in the middle of it is another cutscene), then
   is asked every DEATH_RETRY_MS until her death has started (the walk sees bit 14 of her death word, and tells the kill when this game's own flow made it), and is given up after DEATH_AGE_MS from the first ask. */
static void boss_ask_death(Ctx *c, Enemy *e, int room, unsigned *done, uint64_t now) {
    if (e->gave_up) return;
    if (!events_idle(c)) {
        if (!e->wait_said && W.trace) hos_log("coop: world: boss %016llx: her death waits: an event plays", (unsigned long long)e->hash);
        e->wait_said = 1;
        return;
    }
    if (!e->tried_ms) e->tried_ms = now;
    if (now - e->tried_ms >= DEATH_AGE_MS) {
        e->gave_up = 1, W.n.b_gave_up++;
        if (W.trace)
            hos_log("coop: world: boss %016llx: her death did not start within %u s after %u requests: given up (she is never deleted)", (unsigned long long)e->hash, DEATH_AGE_MS / 1000u, e->asks);
        return;
    }
    if ((e->asked_ms && now - e->asked_ms < DEATH_RETRY_MS) || *done >= APPLY_PER_WALK) return;
    if (W.test_death == TEST_DEATH_STEP) {   /* HOS_COOP_TEST_BOSS_DEATH=step (a test switch): her last life is taken by the game's own Life step, which starts her death itself; the policy lets that one hit through */
        pol_publish(e->actor, 0, POL_BOSS_ASLEEP, 0, 0);
        const int32_t last = e->life > 0 ? e->life : 1;
        WorldWrite t = {e->actor, e->hash, e->number, WRITE_TEST_LAST, TEST_STEP_POINTS};
        const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &t, sizeof t, c);
        if (r > 0) {
            if (!e->written) e->written = 1, e->wrote_ms = now, e->by_room = room != 0;
            e->asked_ms = now, e->asks++, (*done)++, W.n.b_asked++;
            hos_log("coop: test: HOS_COOP_TEST_BOSS_DEATH: boss %016llx: %s: her last life (%d) is taken by the game's own Life step: her cell %d -> %d", (unsigned long long)e->hash,
                    room ? "the room killed her" : "all her life is counted", (int)last, (int)W.test_before, (int)W.test_after);
        } else if (r == 0 && !e->refused) {
            e->refused = 1, W.n.e_refused++;
        }
        return;
    }
    WorldWrite w = {e->actor, e->hash, e->number, WRITE_DEATH, 0};
    const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c);
    if (r > 0) {
        if (!e->written) e->written = 1, e->wrote_ms = now, e->by_room = room != 0;
        e->asked_ms = now, e->asks++, (*done)++, W.n.b_asked++, W.n.died += W.death_answer != 0;
        if (W.trace)
            hos_log("coop: world: boss %016llx: %s: Death_Request asked (answer %u)", (unsigned long long)e->hash, room ? "the room killed her" : "all her life is counted", (unsigned)W.death_answer);
    } else if (r == 0 && !e->refused) {
        e->refused = 1, W.n.e_refused++;   /* (the capability or the writer said no: the consent just ended, the actor is not the one listed any more; tried again next walk; counted once) */
    }
}

/* HOS_COOP_TEST_BOSS_DEATH (a TEST switch): "ask" (the default: Death_Request with the argument the AI's death node passes, force 0), "force" (the same with force 1, the Life step's own argument when comps+0x1d8 is 0) or "step" (her last life is
   taken by the game's own Life step with the policy letting the lethal hit through, so the step's own death request starts her death: no Death_Request from here). To find out what the game does with each. */
static void test_death_parse(const char *s) {
    W.test_death = TEST_DEATH_ASK;
    if (!s || !*s || !strcmp(s, "ask")) return;
    if (!strcmp(s, "force")) W.test_death = TEST_DEATH_FORCE;
    else if (!strcmp(s, "step")) W.test_death = TEST_DEATH_STEP;
    else {
        hos_log("coop: test: HOS_COOP_TEST_BOSS_DEATH is \"ask\", \"force\" or \"step\"; stopped at \"%s\"", s);
        return;
    }
    hos_log("coop: test: HOS_COOP_TEST_BOSS_DEATH is on: %s (a test switch)", W.test_death == TEST_DEATH_FORCE ? "her death is Death_Request with force 1" : "her death is her last life taken by the game's own Life step");
}

/* HOS_COOP_TEST_BOSS_HIT (a TEST switch, never on by itself): "points@seconds,..." at most TEST_HITS hits on Queen Gohma, each `seconds` after this game's copy of her is first seen in the fight. Each is made through
   the game's own Life step on her Life component (the writer's WRITE_TEST_HIT: the amount at +0x228 of the component, the step called, the amount put back), so the game's own damage site asks the Life policy and the room
   counts it as any hit of this game. What it does NOT exercise: aim, the eye and the stun windows, her hit zones, the real amount of a hit, her reaction animations. A hit that takes no damage (her guard: the step
   skips the swap) is tried TEST_TRIES times a TEST_GAP_MS apart, said each time, then given up. */
static void test_hits_parse(const char *s) {
    W.test_n = 0;
    if (!s || !*s) return;
    TestHit t[TEST_HITS];
    unsigned n = 0;
    for (const char *p = s; *p;) {
        char *end;
        const unsigned long points = strtoul(p, &end, 10);
        if (end == p || *end != '@' || points < 1 || points > 21 || n >= TEST_HITS) { n = 0; break; }
        p = end + 1;
        const unsigned long at = strtoul(p, &end, 10);
        if (end == p || at > 3600 || (*end && *end != ',')) { n = 0; break; }
        t[n].points = (uint32_t)points, t[n].at_s = (uint32_t)at, n++;
        p = *end ? end + 1 : end;
    }
    if (!n) {
        hos_log("coop: test: HOS_COOP_TEST_BOSS_HIT is \"points@seconds,...\" (1 to 21 points, up to %u seconds after her copy is in the fight, at most %u hits); stopped at \"%s\"", 3600u, (unsigned)TEST_HITS, s);
        return;
    }
    memcpy(W.test, t, n * sizeof *t), W.test_n = n;
    hos_log("coop: test: HOS_COOP_TEST_BOSS_HIT is on: %u hits through the game's own Life step on her Life component, each after this game's copy of her is in the fight (a test switch: aim, hit zones, her guard windows and the real hit amounts are not exercised)", n);
}

/* HOS_COOP_TEST_LINK_HIT=<quarters>@<seconds>,... (a TEST switch, H5 of the Gohma holds: what rule 52 does to the damage Link takes in her fight): hits on LINK's own Life component, made through the game's own
   Life step as the boss hits are (the amount at +0x228 of the component, put back after the call), so that the damage hook (host/oot_damage.c) scales each with rule 52's percentage and carry as it does any hit
   Link takes. Each hit is made that many seconds after the percentage first reads above 100 (the rule on, two players or more in the fight), and the seconds start again after the percentage was back at 100.
   Protect hearts must be off (it keeps Link's life). Nothing else is touched. */
static void link_hits_parse(const char *s) {
    W.ltest_n = 0;
    if (!s || !*s) return;
    TestHit t[TEST_HITS];
    unsigned n = 0;
    for (const char *p = s; *p;) {
        char *end;
        const unsigned long quarters = strtoul(p, &end, 10);
        if (end == p || *end != '@' || quarters < 1 || quarters > 40 || n >= TEST_HITS) { n = 0; break; }
        p = end + 1;
        const unsigned long at = strtoul(p, &end, 10);
        if (end == p || at > 3600 || (*end && *end != ',')) { n = 0; break; }
        t[n].points = (uint32_t)quarters, t[n].at_s = (uint32_t)at, n++;
        p = *end ? end + 1 : end;
    }
    if (!n) {
        hos_log("coop: test: HOS_COOP_TEST_LINK_HIT is \"quarters@seconds,...\" (1 to 40 quarter hearts, up to %u seconds after rule 52's percentage first reads above 100, at most %u hits); stopped at \"%s\"", 3600u, (unsigned)TEST_HITS, s);
        return;
    }
    memcpy(W.ltest, t, n * sizeof *t), W.ltest_n = n;
    hos_log("coop: test: HOS_COOP_TEST_LINK_HIT is on: %u hits through the game's own Life step on Link's Life component, each after rule 52's percentage first reads above 100 (a test switch: the damage hook scales each as any hit Link takes; Protect hearts must be off)", n);
}

static void link_test_hit(Ctx *c, uint64_t actor, uint64_t now) {
    if (W.ltest_i >= W.ltest_n) return;
    const uint32_t pct = __atomic_load_n(&DM.pct, __ATOMIC_RELAXED);
    if (pct <= 100) {   /* (the damage is the game's own: nothing is made, and the seconds start again) */
        W.ltest_start_ms = 0;
        return;
    }
    if (!W.ltest_start_ms) W.ltest_start_ms = now ? now : 1;
    const TestHit *h = &W.ltest[W.ltest_i];
    if (now - W.ltest_start_ms < (uint64_t)h->at_s * 1000u) return;
    const uint64_t parts = actor ? rd64(c, actor + A_PARTS) : 0, life = parts ? rd64(c, parts + PARTS_LIFE) : 0, cell = life ? rd64(c, life + LIFE_CELL) : 0;
    if (!cell || !a64_lookup(LIFE_STEP_FN)) {
        hos_log("coop: test: HOS_COOP_TEST_LINK_HIT: Link's Life component was not found (his actor %#llx): no hit is made", (unsigned long long)actor);
        W.ltest_i = W.ltest_n;
        return;
    }
    const uint32_t was = rd32(c, life + LIFE_HIT_AMOUNT), before = rd32(c, cell + CELL_VALUE);
    recomp_store32(c, life + LIFE_HIT_AMOUNT, h->points);
    const Call k = {.x = {life}};
    game_call(c, LIFE_STEP_FN, &k);
    recomp_store32(c, life + LIFE_HIT_AMOUNT, was);
    const uint32_t after = rd32(c, cell + CELL_VALUE);
    hos_log("coop: test: HOS_COOP_TEST_LINK_HIT: hit %u of %u (%u quarter hearts) at %u%%: Link's life %u -> %u (lost %u)", W.ltest_i + 1u, W.ltest_n, h->points, pct, before, after, before > after ? before - after : 0u);
    W.ltest_i++;
}

static void boss_test_hit(Ctx *c, Enemy *e, unsigned *done, uint64_t now) {
    if (!e->ready_ms) e->ready_ms = now ? now : 1;
    if (e->test_i >= W.test_n || *done >= APPLY_PER_WALK) return;
    const TestHit *h = &W.test[e->test_i];
    if (now - e->ready_ms < (uint64_t)h->at_s * 1000u || (e->test_ms && now - e->test_ms < TEST_GAP_MS)) return;
    const uint32_t losses = __atomic_load_n(&LP.losses, __ATOMIC_RELAXED);
    WorldWrite w = {e->actor, e->hash, e->number, WRITE_TEST_HIT, h->points};
    if (hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c) <= 0) return;   /* (no capability or consent now, or not the actor listed: tried again next walk) */
    e->test_ms = now ? now : 1, e->test_tries++, (*done)++;
    const int taken = __atomic_load_n(&LP.losses, __ATOMIC_RELAXED) != losses;
    hos_log("coop: test: HOS_COOP_TEST_BOSS_HIT: hit %u of %u (%u points, try %u) through the game's Life step: her cell %d -> %d, %s", (unsigned)e->test_i + 1u, W.test_n, (unsigned)h->points, (unsigned)e->test_tries,
            (int)W.test_before, (int)W.test_after, taken ? "the Life policy counted it" : "no damage was taken (her guard: the step skipped it)");
    if (taken || e->test_tries >= TEST_TRIES) {
        if (!taken) hos_log("coop: test: HOS_COOP_TEST_BOSS_HIT: hit %u of %u: given up after %u tries (her guard took none of them)", (unsigned)e->test_i + 1u, W.test_n, (unsigned)e->test_tries);
        e->test_i++, e->test_tries = 0;
    }
}
/* One listed boss: what the room says of her, carried out on this game's copy, and what the Life policy is told. A new life (the layer's generation went up: the fight ended without a death) starts what this
   game did over. Her cell is lowered to what the shared remainder leaves once her copy is in the fight (never up, never to 0: a copy that is not in the fight keeps the life it has, so that a fight that is
   ended later cannot leave it lowered for good); her death is asked when the room has killed her or all her life is counted (boss_ask_death). The policy holds a lethal hit on her at 1 until her death has started,
   and counts and scales her copy's hits once it is in the fight. No Baba's hand-over: her owner changes only on loss. */
static void carry_boss(Ctx *c, Enemy *e, int have, const CoopWorldEnemyView *v, int room, unsigned *done, uint64_t now) {
    const int alive = have && !e->dying && !e->removed;
    if (have && v->gen != e->gen) {   /* (nothing else of this game's is a life's: a life that ended without a death was never asked to die) */
        if (e->gen && W.trace) hos_log("coop: world: boss %016llx: her life restarted (generation %u): the totals are gone", (unsigned long long)e->hash, (unsigned)v->gen);
        e->gen = v->gen;
    }
    if (alive && v->ready && !room) {
        const int32_t target = (int32_t)((v->remaining + COOP_WORLD_LIFE_UNIT - 1) / COOP_WORLD_LIFE_UNIT);
        if (target >= 1 && e->life > target && *done < APPLY_PER_WALK) {
            WorldWrite w = {e->actor, e->hash, e->number, WRITE_LOWER, (uint32_t)target};
            const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c);
            if (r > 0) {
                e->life = target, (*done)++, W.n.lowered++;
                if (W.trace) hos_log("coop: world: enemy %016llx: life written %d (the room has %u units left)", (unsigned long long)e->hash, (int)target, v->remaining);
            } else if (r == 0 && !e->refused) {
                e->refused = 1, W.n.e_refused++;
            }
        }
    }
    if (alive && v->ready && W.test_n) boss_test_hit(c, e, done, now);
    if (alive && (room || v->remaining == 0)) boss_ask_death(c, e, room, done, now);
    pol_publish(e->actor, alive, v->ready ? POL_BOSS_READY : POL_BOSS_ASLEEP, v->remaining, v->pct);
}

/* What the room says of each listed Baba, carried out on this game's copy: its death (the room killed it, or the shared life is all counted), else its life
   cell lowered to what the shared remainder leaves (never raised); a copy whose owner is another game tells the owner election how far each Link is. */
static void carry_enemies(Ctx *c, const float link[3], Bodies *bodies, uint64_t now) {
    unsigned done = 0;
    for (unsigned i = 0; i < ENEMIES; i++) {
        Enemy *e = &W.enemy[i];
        if (!e->used || !e->listed) continue;
        CoopWorldEnemyView v = {0};   /* (a boss's carry reads it whether or not the layer has her listed) */
        AcquireSRWLockExclusive(&W.lock);
        const int have = coop_world_enemy_view(&W.world, eid(e), &v);
        const int room = have && coop_world_room_killed(&W.world, eid(e));
        ReleaseSRWLockExclusive(&W.lock);
        if (e->boss) {
            carry_boss(c, e, have, &v, room, &done, now);
            continue;
        }
        if (have && !e->dying && !e->removed) {
            if (v.owner && !v.mine) {   /* a copy: how far this Link and the owner's body are from it */
                const float mine = dist(link, e->pos), theirs = body_distance(v.owner, e->pos, bodies);
                AcquireSRWLockExclusive(&W.lock);
                coop_world_enemy_hint(&W.world, eid(e), mine, theirs, now);
                ReleaseSRWLockExclusive(&W.lock);
            }
            if (room || v.remaining == 0) {
                if (!e->tried_ms) e->tried_ms = now;
                if (!e->written && done < APPLY_PER_WALK) {
                    WorldWrite w = {e->actor, e->hash, e->number, WRITE_DIE, 0};
                    const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c);
                    if (r > 0) {
                        e->written = 1, e->wrote_ms = now, e->by_room = room != 0, done++, W.n.died++;
                        if (W.trace) {
                            if (room) hos_log("coop: world: enemy %016llx: the room killed it: its life is written 0", (unsigned long long)e->hash);
                            else hos_log("coop: world: enemy %016llx: life written 0 (the room has 0 units left)", (unsigned long long)e->hash);
                        }
                    } else if (r == 0 && !e->refused) {
                        e->refused = 1, W.n.e_refused++;   /* (the capability or the writer said no: the consent just ended, the actor is not the one listed any more; tried again next walk; counted once) */
                    }
                }
                if (now - e->tried_ms >= APPLY_DELETE_MS) {   /* no death started: it does not die by itself */
                    if (!e->by_room && !room && !e->told) tell_kill(e, now);
                    WorldWrite w = {e->actor, e->hash, e->number, WRITE_DELETE, 0};
                    if (hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c) > 0) {
                        e->removed = 1, done++, W.n.e_deleted++;
                        if (W.trace) hos_log("coop: world: enemy %016llx: did not start to die: removed", (unsigned long long)e->hash);
                    }
                }
            } else {
                const int32_t target = (int32_t)((v.remaining + COOP_WORLD_LIFE_UNIT - 1) / COOP_WORLD_LIFE_UNIT);
                if (target >= 1 && e->life > target && done < APPLY_PER_WALK) {
                    WorldWrite w = {e->actor, e->hash, e->number, WRITE_LOWER, (uint32_t)target};
                    const int r = hos_oot_coop_gameplay_dispatch(&W.ticket, &w, sizeof w, c);
                    if (r > 0) {
                        e->life = target, done++, W.n.lowered++;
                        if (W.trace) hos_log("coop: world: enemy %016llx: life written %d (the room has %u units left)", (unsigned long long)e->hash, (int)target, v.remaining);
                    } else if (r == 0 && !e->refused) {
                        e->refused = 1, W.n.e_refused++;
                    }
                }
            }
        }
        pol_set(e->actor, have && !e->dying && !e->written && !e->removed);   /* the policy holds a lethal hit on a Baba that is alive and not on its way out */
    }
}

/* The percentage of the damage the local Link takes (rule 52), published for the damage hook: with a boss in the fight (her copy is in the fight and her life has started) the count is her life's
   own n (the percentage her life was fixed at is 100 n, the same count) and the cap is the boss's; else it is the players in this game's area. Called by the walk when the rule is on. */
static void damage_publish(void) {
    unsigned members = 0;
    int boss = 0;
    AcquireSRWLockExclusive(&W.lock);
    for (unsigned i = 0; i < ENEMIES && !boss; i++) {
        const Enemy *e = &W.enemy[i];
        CoopWorldEnemyView v;
        if (!e->used || !e->listed || !e->boss || !coop_world_enemy_view(&W.world, eid(e), &v) || !v.ready || !v.started) continue;
        boss = 1, members = v.pct / 100u;
    }
    if (!boss) members = coop_world_players(&W.world);
    ReleaseSRWLockExclusive(&W.lock);
    __atomic_store_n(&DM.pct, coop_world_damage_pct(1, members, boss), __ATOMIC_RELAXED);
}

/* The damage hook (host/oot_damage.c, from the Life step of the local Link's own component): a hit scaled by the published percentage (0 and 100: the hit itself), with the carry that makes the points
   taken over a fight exactly floor(points x pct / 100). Lock-free: the carry is a compare-and-swap. */
uint32_t hos_oot_coop_world_damage(uint32_t hit) {
    const uint32_t pct = __atomic_load_n(&DM.pct, __ATOMIC_RELAXED);
    uint32_t carry = __atomic_load_n(&DM.carry, __ATOMIC_RELAXED), rest, taken;
    do taken = coop_world_damage_scaled(hit, pct, carry, &rest);
    while (!__atomic_compare_exchange_n(&DM.carry, &carry, rest, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return taken;
}

static void say(uint64_t now) {
    if (now - W.said_ms < 10000) return;
    W.said_ms = now;
    if (!memcmp(&W.n, &W.said, sizeof W.n)) return;
    W.said = W.n;
    const KindCensus *b = &W.census.kind[K_BREAKABLE], *e = &W.census.kind[K_ENEMY];
    char census[200];   /* the last census's counters: the registry's entries, the ones in the map, the family-named, the shaped, Link */
    if (W.reg_ms)
        snprintf(census, sizeof census, "the last census in %s: %u entries, %u in state 4, %u family-named (%u in state 4), %u shaped like a breakable, Link seen %u",
                 W.reg_area[0] ? W.reg_area : "no map", W.reg.entries, W.reg.state_bin[3], W.reg.family, W.reg.family_bin[1], W.reg.shaped, W.reg.link_seen);
    else
        snprintf(census, sizeof census, "no census taken (HOS_COOP_TRACE is off)");
    hos_log("coop: world: breakables listed %u, broken here %u (%u left the map beside Link), the room's applied %u and removed %u, refused %u, "
            "%u walks, %u untracked for want of room; the layer pushed %u, took %u, refused %u, kept %u of the room's; breaks held %u; "
            "the last walk saw %u named for a family (%u listed, %u with no placement, %u with no life component, %u with no death component); "
            "the last walk visited %u registry entries; %s",
            W.n.listed, W.n.breaks, W.n.vanished, W.n.applied, W.n.deleted, W.n.refused, W.n.walks, W.full, W.world.stats.pushed, W.world.stats.taken,
            W.world.stats.refused, W.world.stats.breaks_known, coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK), b->named, b->listed,
            b->no_placement, b->no_life, b->no_death, W.census.visited, census);
    /* (a second line: the log buffer is 1,024 bytes) */
    hos_log("coop: world: enemies listed %u, hits counted %u (%u lost), lowered %u, written 0 %u, removed %u, refused %u, "
            "kills asked %u (told %u, refused %u); the Life policy was asked %u times, held %u at 1 and saw %u losses (%u by its second path); "
            "hand-overs given %u and taken %u; the last walk saw %u named Dekubaba (%u listed, %u with no placement, %u with no life component, %u with no death component)",
            W.n.e_listed, W.n.hits, W.n.hits_lost, W.n.lowered, W.n.died, W.n.e_deleted, W.n.e_refused,
            W.n.kill_calls, W.n.kills, W.n.kills_refused, __atomic_load_n(&LP.asked, __ATOMIC_RELAXED), __atomic_load_n(&LP.held, __ATOMIC_RELAXED),
            __atomic_load_n(&LP.losses, __ATOMIC_RELAXED), __atomic_load_n(&LP.path1, __ATOMIC_RELAXED),
            W.world.stats.handovers_given, W.world.stats.handovers_taken, e->named, e->listed, e->no_placement, e->no_life, e->no_death);
    const KindCensus *q = &W.census.kind[K_BOSS];
    hos_log("coop: world: Queen Gohma: her copy told in the fight %u times, her death asked %u times (given up %u), the Life policy answered %u losses with her cell as the room has it; "
            "the last walk saw %u named for her (%u listed, %u with no placement, %u with no life component, %u with no death component)",
            W.n.b_ready, W.n.b_asked, W.n.b_gave_up, __atomic_load_n(&LP.scaled, __ATOMIC_RELAXED), q->named, q->listed, q->no_placement, q->no_life, q->no_death);
}

void hos_oot_coop_world_update(Ctx *c, uint64_t actor) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !hos_oot_coop_playing()) return;
    if (!TryAcquireSRWLockExclusive(&W.game_lock)) return;
    const uint64_t now = coop_now_ms();
    CoopWorldRoom room;
    if (!W.refresh_ms || now - W.refresh_ms >= REFRESH_MS) {
        W.refresh_ms = now;
        if (refresh(now, 1, &room)) {   /* (no answer when the gameplay lock was busy: the layer keeps running on the last room) */
            AcquireSRWLockExclusive(&W.lock);
            coop_world_room(&W.world, &room, now);
            ReleaseSRWLockExclusive(&W.lock);
        }
    }
    AcquireSRWLockExclusive(&W.lock);
    coop_world_frame(&W.world, now);
    const int shared_b = coop_world_on(&W.world, COOP_WORLD_BREAKABLES);
    const int shared_e = W.enemies_ok && coop_world_on(&W.world, COOP_WORLD_ENEMIES);
    const int shared_boss = W.enemies_ok && coop_world_on(&W.world, COOP_WORLD_BOSSES);   /* (is_boss_name says whether the game's death routine is there) */
    ReleaseSRWLockExclusive(&W.lock);
    policy_follow(shared_e || (shared_boss && W.enemies_live));   /* (a room that shares only bosses runs the policy once she is tracked) */
    if (!(W.damage_rule && (shared_e || shared_boss))) __atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED), __atomic_store_n(&DM.carry, 0, __ATOMIC_RELAXED);   /* (no rule, or nothing of the world runs: the damage is the game's own) */
    if (!shared_b) memset(W.item, 0, sizeof W.item);   /* nothing is shared (any more): nothing is remembered */
    if (!shared_e && !shared_boss && W.enemies_live) enemies_clear();
    if ((shared_b || shared_e || shared_boss) && W.ticketed && now - W.walk_ms >= (now < W.fast_until ? WALK_FAST_MS : WALK_MS)) {
        W.walk_ms = now;
        W.n.walks++;
        float link[3];
        for (int i = 0; i < 3; i++) link[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
        Census census = {0};
        const int count = W.trace && (!W.reg_ms || strcmp(W.area, W.reg_area) || now - W.reg_ms >= CENSUS_MS);   /* a census: each area's first walk, then every CENSUS_MS */
        if (count) memset(&W.reg, 0, sizeof W.reg);
        const unsigned n = walk(c, W.seen, (shared_b ? WANT_B : 0) | (shared_e ? WANT_E : 0) | (shared_boss ? WANT_BOSS : 0), &census, count ? &W.reg : NULL, actor, link);
        W.census = census;
        if (count) {
            W.reg_ms = now;
            snprintf(W.reg_area, sizeof W.reg_area, "%s", W.area);
            census_trace(&W.reg, W.area);
        }
        boss_note(&census.boss, link, now);   /* (without the trace the walk read nothing of her: boss_entry is not called) */
        if (shared_b) {
            note_items(W.seen, n, link, now);
            carry_out(c, now);
        }
        if (shared_e || shared_boss) {
            Bodies bodies = {0};
            note_enemies(W.seen, n, now);
            drain_hits(now);
            carry_enemies(c, link, &bodies, now);
            if (W.damage_rule) damage_publish();
        }
        say(now);
    }
    link_test_hit(c, actor, now);
    say_held();
    ReleaseSRWLockExclusive(&W.game_lock);
}

void hos_oot_coop_world_start(void) {
    if (__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    const char *e = getenv("HOS_COOP_WORLD_SHARE");
    W.share = e ? !env_value_off(e) : hos_ini_option("coop_world_share", 1) != 0;   /* (on unless one says no, as the other players are shown) */
    W.trace = env_on("HOS_COOP_TRACE");
    W.known = !strcmp(hos_main_build_id, WORLD_BUILD);
    for (size_t i = 0; W.known && i < sizeof game_fns / sizeof game_fns[0]; i++) W.known = a64_lookup(game_fns[i]) != NULL;
    W.boss_ok = W.known && a64_lookup(DEATH_REQUEST_FN) != NULL;   /* (her death is the game's own routine's: without it she is not shared, and nothing else is affected) */
    test_hits_parse(getenv("HOS_COOP_TEST_BOSS_HIT"));   /* (a test switch: no hit unless it is set) */
    test_death_parse(getenv("HOS_COOP_TEST_BOSS_DEATH"));   /* (a test switch: the death is asked as before unless it is set) */
    link_hits_parse(getenv("HOS_COOP_TEST_LINK_HIT"));   /* (a test switch: no hit on Link unless it is set) */
    if (W.known && !W.boss_ok && W.share)
        hos_log("coop: world: the shared boss is off: the game's death routine is not in the image (the breakables and the Babas are not affected)");
    if (!W.known) {
        if (W.share) hos_log("coop: world: the shared world is off: this is not the build of the game (%.8s) its actors are known for", WORLD_BUILD);
        return;
    }
    const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_WORLD, COOP_GAMEPLAY_DURABLE, sizeof(WorldWrite), world_write};
    if (!hos_oot_coop_gameplay_register(&writer)) {
        hos_log("coop: world: another world writer already owns the durable slot; the shared world stays off");
        return;
    }
    const CoopWorldSink sink = {sink_datagram, sink_event, on_owned, NULL};
    coop_world_init(&W.world, &sink);
    if (!coop_on_message(COOP_K_WORLD, on_message, NULL) || !coop_on_event(COOP_K_WORLD_EVENT, on_event, NULL)) {
        hos_log("coop: world: cannot register the world's message kinds; the shared world stays off");
        return;
    }
    lp_reset();
    W.enemies_ok = hos_oot_hits_bind(&life_policy);   /* the Life hook has one policy slot: this dispatcher, for every Life component, once */
    if (!W.enemies_ok) hos_log("coop: world: the Life policy slot is taken by another layer: the shared enemies stay off (the breakables are not affected)");
    __atomic_store_n(&W.on, 1, __ATOMIC_RELEASE);
    hos_log("coop: world: %s can be shared (the room's coop_world rule decides; %s)",
            W.enemies_ok ? (W.boss_ok ? "breakables, the Deku Baba and Queen Gohma" : "breakables and the Deku Baba") : "breakables", W.share ? "this game takes part" : "this game has opted out");
}

/* Whenever the game is not being played what this game listed is dropped: the actors may not be there when it is played again (a loading screen, an area change), and
   a pot that stood beside Link in the area left would look like one that vanished beside him in the next. The Babas are dropped the same way (the layer's waiting room
   drops what was only listed, and its started lives stay), the Life policy's table is emptied and the policy is turned off while nothing runs (it stays bound; the
   next update that runs turns it on again, from policy_follow). The next refresh and walk are not waited for. */
static void drop_listing(void) {
    __atomic_store_n(&DM.pct, 100, __ATOMIC_RELAXED), __atomic_store_n(&DM.carry, 0, __ATOMIC_RELAXED);   /* (the game is not played: its damage is its own) */
    memset(W.item, 0, sizeof W.item);
    if (W.enemies_live) enemies_clear();
    policy_follow(0);
    W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;
    W.busy_ms = 0;   /* (the count of refreshes that found the gameplay lock busy ends with the gate: the lock was not asked meanwhile) */
}

/* A closed gate, for less than CLOSED_FORGET_MS so far: the layer WAITS, as it does while the room is accepted again (CoopWorldRoom.holding): nothing runs, is sent, taken
   or written, and the breaks it knows and the list of those this game broke itself stay for the same member id and session (W.self, W.session: before the first
   refresh there are none, and the layer is empty anyway). Link's next update refreshes and brings the room back. A closed gate cannot run the owner engine that would say what
   this game is doing, so the wait says it: the status "loading" at once while the present's reason is a save that loads, else "dead" once Link's life has read 0 for DEAD_SAY_MS
   at a stretch, else "paused" once the gate has been closed for PAUSED_SAY_MS (the layer says a status once, a second after another at the earliest). game_lock is held. */
static void world_waits(uint64_t now, unsigned why) {
    CoopWorldRoom room;
    memset(&room, 0, sizeof room);
    if (W.self >= 1) room.self = W.self, room.session[W.self] = W.session, room.holding = 1;
    AcquireSRWLockExclusive(&W.lock);
    const int was = W.world.running;
    coop_world_room(&W.world, &room, now);
    const unsigned status = why & COOP_OWNER_ST_LOADING ? COOP_OWNER_ST_LOADING : W.dead_ms && now - W.dead_ms >= DEAD_SAY_MS ? COOP_OWNER_ST_DEAD :
                            now - W.closed_ms >= PAUSED_SAY_MS ? COOP_OWNER_ST_PAUSED : 0;
    const int said = status ? coop_world_status(&W.world, status, now) : 0;
    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);
    ReleaseSRWLockExclusive(&W.lock);
    drop_listing();
    if (was) W.said_state = WORLD_UNSAID;   /* (the trace said the world waits: when Link's next update brings it back, that is said too) */
    if (was && W.trace) hos_log("coop: world: the game is not being played: the shared world waits, for up to %u s (breaks held %u)", CLOSED_FORGET_MS / 1000u, held);
    if (said && W.trace) {
        if (status == COOP_OWNER_ST_LOADING) hos_log("coop: world: the game is loading a save: its status, loading, is told to the room");
        else if (status == COOP_OWNER_ST_DEAD) hos_log("coop: world: Link's life has read 0 for %u s: its status, dead, is told to the room", DEAD_SAY_MS / 1000u);
        else hos_log("coop: world: the game has not been played for %u s: its status, paused, is told to the room", PAUSED_SAY_MS / 1000u);
    }
    say_held();
}

/* The game is not played and is not soon: the layer stops and forgets what it kept (the breaks, the list of those this game broke itself), so a room that is joined
   again or a save that is loaded again starts as a newcomer does. timed: the gate has been closed for CLOSED_FORGET_MS; else a hard stop (no save, a temporary copy).
   game_lock is held. */
static void world_forgets(uint64_t now, int timed) {
    AcquireSRWLockExclusive(&W.lock);
    const int had = W.world.running || W.world.kept;
    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);
    coop_world_room(&W.world, NULL, now);
    ReleaseSRWLockExclusive(&W.lock);
    drop_listing();
    W.reg_ms = 0, W.area[0] = 0;   /* (a stopped world starts as a new one: the next walk takes a census and the area is said again) */
    if (!timed) memset(&W.bobs, 0, sizeof W.bobs);   /* (a hard stop is a save that goes: what was seen of her copy is a visit that is over; a minute's pause is not) */
    if (had) W.said_state = WORLD_UNSAID;   /* (a layer that started again from nothing: the next refresh says what it finds) */
    if (had && W.trace && timed)
        hos_log("coop: world: the game was not played for %u s: the shared world stops and forgets (breaks held %u)", CLOSED_FORGET_MS / 1000u, held);
    else if (had && W.trace)
        hos_log("coop: world: the game is not being played: the shared world stops (breaks held %u)", held);
    say_held();
}

/* The present's tick, on the presenting thread, with the gate's answer: open is 1 while the game is being played, and why a closed gate is closed (the owner engine's own words,
   COOP_OWNER_ST_LOADING when a save is loading, COOP_OWNER_ST_DEAD when Link's life reads 0, 0 for a menu, a pause, a cutscene or a scene change; an open gate has none and a
   bit that is neither says nothing of its own). A closed gate is a menu, a pause, a cutscene, a
   loading screen or an area change, which a real player does all the time: the world only WAITS (world_waits) and forgets nothing, until the gate has been closed for
   CLOSED_FORGET_MS at a stretch, and then it stops and forgets (world_forgets). The first closed tick starts the timer and an open tick cancels it, and so it does for the
   dead count, which starts with the first tick of a Link at 0 life in a stretch and ends with any tick of another reason. Never waits for
   Link's update: a tick that finds it running does nothing, and the next one (a frame later) tries again. */
void hos_oot_coop_world_tick(int open, unsigned why) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    if (open) {
        W.closed_ms = W.dead_ms = 0;
        return;
    }
    const uint64_t now = coop_now_ms();
    if (!W.closed_ms) W.closed_ms = now;
    if (!(why & COOP_OWNER_ST_DEAD)) W.dead_ms = 0;
    else if (!W.dead_ms) W.dead_ms = now;
    if (!TryAcquireSRWLockExclusive(&W.game_lock)) return;
    if (now - W.closed_ms >= CLOSED_FORGET_MS) world_forgets(now, 1);
    else world_waits(now, why);
    ReleaseSRWLockExclusive(&W.game_lock);
}

/* A hard stop, on the presenting thread: no save is loaded, or this is a temporary copy. The world forgets at once, whether it runs or waits behind a closed gate, so a
   save that is loaded or a room that is joined again starts as a newcomer does. Never waits for Link's update. */
void hos_oot_coop_world_end(void) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !TryAcquireSRWLockExclusive(&W.game_lock)) return;
    world_forgets(coop_now_ms(), 0);
    ReleaseSRWLockExclusive(&W.game_lock);
}
