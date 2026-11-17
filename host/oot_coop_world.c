/* (longshot) Co-op's shared world, the game side, for the supported build e0f3ccfa (host/coop_world.h is the layer, docs/coop.md "The shared world").

   What this file does today: a pot or a crate that one game breaks is broken in the other games of the same area too, also in a game that enters
   later. Nothing else of the world is shared yet (enemies, drops and bosses are later changes) and nothing changes with co-op off, the rule absent,
   this game opted out (coop_world_share=0 or HOS_COOP_WORLD_SHARE=0) or on a temporary copy: Link's update then reads one value and returns.

   Where it runs. Everything that reads or calls the game runs in Link's own update (host/hos_main.c hos_oot_lift_player), on the guest thread that
   updates him, once a frame at most and the walk at most every WALK_MS: never on the session's, the network's or the render thread. The session's
   thread only pushes what arrives into the layer's ring (under W.lock); the game's thread takes it from there.

   When the game is not played. The present ticks the adapter (hos_oot_coop_world_tick) with the gate's answer. A closed gate (the menu, a pause, a cutscene, a loading
   screen, an area change: a real player does all of these all the time) does not make the world forget: the layer WAITS, as it does while the room is accepted
   again (nothing runs, is sent, taken or written; the breaks it knows and the list of those this game broke itself stay for the same member id and session; what
   this game listed is dropped), until the gate has been closed for CLOSED_FORGET_MS at a stretch; then it stops and forgets. The first closed tick starts that
   timer and an open tick cancels it, so Link's next update brings the room back at once. A hard stop (no save is loaded, a temporary copy) calls
   hos_oot_coop_world_end and forgets at once. The breaks themselves are the layer's (the ledger and its list of own breaks): this file keeps no copy of them.

   What it reads. The live actors, from the actor system's name-indexed tree (the same registry the game's own lookups walk), each pointer checked
   against the guest window, at most WALK_MAX entries. An actor counts when it is in the map (state 4), is a placed one (its instance record holds a
   placement hash, not all ones: the same in every game, unlike its number and address) and is a breakable: its actor file name starts with a family
   named below, it is not a respawning or a dream one, and it has a life component that points back to it and a death component.

   What it counts. Each walk counts the entries it visited. With HOS_COOP_TRACE, the first walk in each area and then one walk every CENSUS_MS is a
   census of the whole registry, whatever it lists: entries and tree nodes, actors that cannot be read, the state of every readable one, how many have a
   printable file name, the first 24 distinct names with their count and first state, whether Link's own actor and the other players' bodies are in it,
   the family-named ones by state, the ones whose components have a breakable's shape whatever they are called, and the 12 nearest to Link. A first run
   in the real game that lists nothing says which step of the walk fails. The reads it rests on (the tree's root, an entry's actor and next, an actor's
   state and file name) are the small functions at the start of "reading the game".

   What it detects. A breakable has broken when its death component says a death was requested (bit 14 of the death flags: the game's own state for any
   break, a sword, a bomb, a throw that lands, which does not touch the pot's life) or its life reads 0 (the same moment for a sword or a bomb). One that
   leaves the registry within BREAK_NEAR_M of Link (8 m if it was moved) and stays away for BREAK_HOLD_MS has broken too; one that leaves from farther
   away was unloaded and is not a break. Each break is told to the layer once (coop_world_break), which sends it to the members in the area.

   What it does. A breakable the room has broken and this game has not (coop_world_room_broke) is broken the game's own way: its life value is written 0,
   which the game's own life step takes for a life that ran out (a death request, its drop, its effect, the game's own note that the placement is gone).
   Only a death that is already requested (bit 14 of the death flags) or a life that already reads 0 stops that write: no other bit of the death word is
   read for any decision (see the death component below). Only when the write is not seen to start a death within APPLY_DELETE_MS is the actor removed
   with the game's generic delete (no drop, no effect). Both go through the WORLD writer (durable capability: a normal save, the room accepted and backed
   up, never a temporary copy), so a revoked consent never reaches the game, and only for an actor this game itself lists, never one a packet names.

   What a run says about a break (HOS_COOP_TRACE). The walk is every WALK_MS, and every WALK_FAST_MS while a listed breakable's death word or life changed
   in the last FAST_HOLD_MS or a room break is being carried out, so a short death is seen. Each time a listed breakable's death word or life differs from
   the walk before, one line says both (`placement H: death word 0xA -> 0xB, life X -> Y`; also after the room's write); a listed breakable that leaves
   the registry says its last word, its last life and how long before it was last seen. The summary line carries the last census's counters and `breaks held N`
   (the layer's count of breaks in this game's area: what this game knows). A game that is given the area's set (a SET with something in it, sent to a member)
   is a line too: `member M is given the area's set: B breaks, K kills; breaks held N`. A closed gate says once that the world waits and once that it stops.

   The game's routines and structures (this build's addresses; the other players' adapter names the first two):
   - the actor system [0x84eb0d90]: its tree at +56 (a node's left at +0, right at +8), an entry is the node minus 8, the entry's actor at +40 and the
     next actor of the same key at +56. The system's lock (f_851047f0, unlock f_851048a0, a recursive mutex) is held around the walk.
   - an actor: its number +0x18, its state +0x2c (4: in the map), its file name's pointer +0x260, its components +0x270 (the death component at +0x1c0,
     the life component at +0x2b8), its instance record +0x3d8 (the placement hash at record +0x88, the record's flags at +0x14: bit 3 says the game keeps the
     placement's state by its hash, which is only logged here), its place +0x31c.
   - a life component: its vtable (0x84b6c460), its actor at +0x18, the pointer to its value cell at +0x1c10 (the value, quarter hearts, at cell +8).
   - a death component: its flags at +0x20. Bit 14 (0x4000) is a death that was requested: the game's own state for any break, which the adapter reads and
     never writes a life over. No other bit is read for a decision. The h3 hold (two real games) showed an idle placed pot's word as 0x0, so bit 13 is not an
     "armed" flag (that was an inference from reading the code, and the game disproved it); what a sword, a bomb or a throw leaves in the word is what the
     change lines of the next run say.
   - the generic delete f_800c6490(actor, mode).
   Switches: HOS_COOP_WORLD_SHARE=0 or coop_world_share=0 in longshot_options.ini is the player's own opt-out (the environment wins). HOS_COOP_TRACE
   logs every listed, broken, applied and removed breakable. On another build of the game than e0f3ccfa, or when a routine is not in the image, the
   shared world is off and one line says so. */
#include "coop_net.h"   /* (first: winsock2.h before windows.h) */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hos.h"
#include "coop.h"
#include "coop_gameplay.h"
#include "coop_world.h"
#include "oot_coop.h"
#include "../gpu/vk/compat/longshot_env.h"

int hos_ini_option(const char *key, int otherwise);   /* (nn_applet.c: the options file) */
int hos_oot_current_map(char *out, size_t cap);        /* (hos_main.c) */

#define WORLD_BUILD "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
#define ACTOR_SYS 0x84eb0d90ULL        /* [..]: the actor system */
#define SYS_LOCK_FN 0x851047f0ULL      /* (system): its mutex */
#define SYS_UNLOCK_FN 0x851048a0ULL
#define ACTOR_DELETE_FN 0x800c6490ULL  /* (actor, mode): the generic delete */
#define LIFE_VTABLE 0x84b6c460ULL

enum {
    A_ID = 0x18, A_STATE = 0x2c, A_FILE = 0x260, A_PARTS = 0x270, A_RECORD = 0x3d8, A_POS = 0x31c, A_SIZE = 0x400,
    PARTS_DEATH = 0x1c0, PARTS_LIFE = 0x2b8, PARTS_DESTRUCTION = 0xf0, PARTS_DROP = 0x1c8, PARTS_TARGET = 0x418,
    LIFE_OWNER = 0x18, LIFE_CELL = 0x1c10, CELL_VALUE = 8,
    DEATH_FLAGS = 0x20, DEATH_REQUESTED = 0x4000,
    RECORD_FLAGS = 0x14, RECORD_KEYED_BIT = 3,
    RECORD_HASH = 0x88,
    SYS_TREE = 56, ENTRY_ACTOR = 40, ENTRY_NEXT = 56,
    STATE_IN_MAP = 4,
    WALK_MAX = 4096,       /* entries of one walk */
    ITEMS = 192,           /* breakables this game keeps track of */
    NAME_MAX_LEN = 63,
    STATE_BINS = 7,        /* the census's states: 0-1, 2, 3, 4, 5, 6, 7 and more */
    NAMES_KEPT = 24,       /* distinct file names the census keeps ... */
    NAME_SHOWN = 31,       /* ... this many characters of each */
    NAMES_PER_LINE = 8,
    SHAPED_KEPT = 8,
    NEAR_KEPT = 12,        /* actors nearest to Link the census keeps ... */
    NEAR_PER_LINE = 6,     /* ... and says this many to a line (a log line stays under 400 characters) */
    APPLY_PER_WALK = 8     /* the room's breaks carried out in one walk: the guest thread is not flooded */
};
enum { WALK_MS = 100, WALK_FAST_MS = 33, FAST_HOLD_MS = 500, BREAK_HOLD_MS = 700, APPLY_DELETE_MS = 1500, FORGET_MS = 5000, REFRESH_MS = 100, CENSUS_MS = 10000,
       CLOSED_FORGET_MS = 60000 };   /* a gate closed for this long at a stretch (a menu, a pause, a cutscene, a load) stops the world and makes it forget */
#define BREAK_NEAR_M 3.0f
#define BREAK_NEAR_MOVED_M 8.0f
#define MOVED_M 0.5f
static const uint64_t game_fns[] = {ACTOR_DELETE_FN};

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

/* What one walk saw: the entries it visited, the actors a family's name picked out (in the map), and how many of them were listed and why each of the
   others was not. */
typedef struct { unsigned visited, named, listed, no_placement, no_life, no_death; } Census;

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

typedef struct { uint64_t actor, hash; uint32_t number; int mode; } WorldWrite;
enum { WRITE_LIFE, WRITE_DELETE };

static struct {
    int on;                      /* registered with the session: Link's update runs (atomic) */
    int trace, share, known, locks;
    SRWLOCK lock;                /* around the layer (the session's thread pushes, the game's thread does the rest) */
    SRWLOCK game_lock;           /* Link's update: one guest worker at a time */
    CoopWorld world;
    uint64_t refresh_ms, walk_ms, said_ms, area_token, fast_until;   /* fast_until: the walks come every WALK_FAST_MS until then */
    uint64_t closed_ms;          /* when the present first saw the gate closed in this stretch, 0 when it is open (the present's thread only: tick and end) */
    int self;                    /* this game's member id and session as the last refresh read them: what a closed gate makes the layer wait with */
    uint64_t session;
    char area[COOP_POS_TEXT + 1];
    Item item[ITEMS];
    unsigned full;               /* breakables not tracked for want of room */
    struct { unsigned listed, breaks, vanished, applied, deleted, refused, walks; } n, said;
    Census census;               /* the last walk's: what a first run in the real game reads when nothing is listed */
    Registry reg;                /* the last census walk's */
    uint64_t reg_ms;
    char reg_area[COOP_POS_TEXT + 1];
    CoopGameplayTicket ticket;
    int ticketed;
} W = {.lock = SRWLOCK_INIT, .game_lock = SRWLOCK_INIT};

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

/* One actor of the registry: 1 when it is a placed breakable in the map; its facts in out. dying: its death component says a death was requested (bit 14
   of its word: the one bit read for a decision; an idle placed pot's word reads 0x0 in the real game, so no other bit means "armed"). keyed: the record says
   the game keeps this placement's state by its hash (only logged: a wrong guess at that bit must not take a pot out of the world). flags: the death
   component's word as it is (logged, and logged again when it changes).
   census (may be NULL): counts the actors a family's name picked out and why each was or was not listed. */
typedef struct { uint64_t actor, hash; uint32_t number, flags; int32_t life; float pos[3]; uint8_t dying, keyed; } Seen;
static int seen_of(Ctx *c, uint64_t actor, Seen *out, Census *census) {
    if (!actor_readable(actor) || actor_state(c, actor) != STATE_IN_MAP) return 0;
    char name[NAME_MAX_LEN + 1];
    actor_name(c, actor, name, sizeof name);
    if (!is_breakable_name(name)) return 0;
    if (census) census->named++;
    const uint64_t record = rd64(c, actor + A_RECORD);
    const uint64_t hash = rd_ok(record + RECORD_HASH, 8) ? rd64(c, record + RECORD_HASH) : ~0ULL;
    if (hash == ~0ULL || !hash) { if (census) census->no_placement++; return 0; }   /* an actor the game made (a thrown or a dropped one) has no placement */
    const uint64_t parts = rd64(c, actor + A_PARTS);
    const uint64_t life = rd64(c, parts + PARTS_LIFE), death = rd64(c, parts + PARTS_DEATH);
    if (!rd_ok(life, LIFE_CELL + 8) || rd64(c, life) != LIFE_VTABLE || rd64(c, life + LIFE_OWNER) != actor) { if (census) census->no_life++; return 0; }
    if (!rd_ok(death, DEATH_FLAGS + 4)) { if (census) census->no_death++; return 0; }
    const uint64_t cell = rd64(c, life + LIFE_CELL);
    if (!rd_ok(cell, CELL_VALUE + 4)) { if (census) census->no_life++; return 0; }
    const uint32_t flags = rd32(c, death + DEATH_FLAGS);
    if (census) census->listed++;
    out->actor = actor, out->hash = hash, out->number = rd32(c, actor + A_ID), out->life = (int32_t)rd32(c, cell + CELL_VALUE), out->flags = flags;
    out->dying = (flags & DEATH_REQUESTED) != 0;
    out->keyed = (uint8_t)(rd_ok(record + RECORD_FLAGS, 4) && (rd32(c, record + RECORD_FLAGS) >> RECORD_KEYED_BIT & 1));
    for (int i = 0; i < 3; i++) out->pos[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
    return 1;
}

/* The registry walk: every placed breakable in the map into out (up to cap). */
static unsigned walk(Ctx *c, Seen *out, unsigned cap, Census *census, Registry *reg, uint64_t self, const float link[3]) {
    const uint64_t system = rd64(c, ACTOR_SYS);
    if (!rd_ok(system, SYS_TREE + 8)) return 0;
    const int locked = a64_lookup(SYS_LOCK_FN) && a64_lookup(SYS_UNLOCK_FN);
    uint64_t pending[64];
    unsigned depth = 0, visited = 0, n = 0;
    int stop = 0;
    if (reg) reg->locked = locked != 0;
    if (locked) { const Call k = {.x = {system}}; game_call(c, SYS_LOCK_FN, &k); }
    uint64_t node = tree_root(c, system);
    while ((node || depth) && !stop && visited < WALK_MAX && (n < cap || reg)) {   /* (a census walk goes on to the end of the registry) */
        if (!node) { node = pending[--depth]; continue; }
        if (!rd_ok(node, 16) || depth >= 64) break;
        if (reg) reg->nodes++, reg->depth_max = depth > reg->depth_max ? depth : reg->depth_max;
        const uint64_t left = node_left(c, node), right = node_right(c, node);
        if (right) pending[depth++] = right;
        uint64_t entry = node_entry(node);
        for (; entry && visited < WALK_MAX && (n < cap || reg); visited++) {
            if (!rd_ok(entry, ENTRY_NEXT + 8)) { stop = 1; break; }
            const uint64_t actor = entry_actor(c, entry);
            if (reg) census_entry(c, reg, actor, self, link);
            if (n < cap && seen_of(c, actor, &out[n], census)) n++;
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
    if (!w->actor || !w->hash || (w->mode != WRITE_LIFE && w->mode != WRITE_DELETE)) return 0;
    Seen s;
    if (!seen_of(c, w->actor, &s, NULL) || s.hash != w->hash || s.number != w->number) return 0;   /* the actor this game listed, still that one */
    if (w->mode == WRITE_LIFE) {
        if (s.life <= 0 || s.dying) return 0;                       /* its life ran out already, or a death is already requested: it breaks by itself */
        const uint64_t cell = rd64(c, rd64(c, rd64(c, w->actor + A_PARTS) + PARTS_LIFE) + LIFE_CELL);
        recomp_store32(c, cell + CELL_VALUE, 0);
        return 1;
    }
    const Call k = {.x = {w->actor, 0}};
    game_call(c, ACTOR_DELETE_FN, &k);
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

/* ---- Link's update */

/* What the room and the game say now, for the layer: the rule's bits (0 unless every consent is there), the roster's sessions, the accepted
   members, this game's area. Called from Link's update; the session's own locks are only tried, so a busy thread means the last answer stands.
   When everything but the room's acceptance is there (the rule is on, nothing opted out, a normal save, in the room) the room says holding: a member
   arrived or left, so every game must accept the room again (or the relay went silent and this member joins it again), and the layer keeps what it
   knew until then, so the member that arrives is given the breaks. Any other missing consent says nothing at all, and the layer forgets. Once it has
   validated the member id it remembers it and the session (W.self, W.session): a closed gate makes the layer wait with them (world_waits). A layer
   that runs was given them by the last refresh (a refresh that says nothing stops it in the same update), so they are never stale where they are used. */
static void refresh(uint64_t now, int playing, CoopWorldRoom *room) {
    memset(room, 0, sizeof *room);
    W.ticketed = 0;
    CoopOffer offer;
    CoopGameplayTicket ticket;
    if (!playing || !W.share || coop_profile_active() || !hos_oot_coop_offer(&offer)) return;
    const unsigned bits = coop_world_rule_bits(&offer.rules);
    if (!bits) return;
    CoopView v;
    coop_view_get(&v);
    if ((v.state != COOP_JOINED && v.state != COOP_RECONNECTING) || v.self < 1 || v.self > COOP_OWNER_MEMBERS) return;
    W.self = v.self, W.session = v.session;
    if (v.state == COOP_RECONNECTING || !offer.accepted || !hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, 0, &ticket)) {
        room->self = v.self, room->session[v.self] = v.session, room->holding = 1;
        return;
    }
    room->bits = bits, room->self = v.self;
    room->session[v.self] = v.session;
    for (int m = 1; m <= COOP_OWNER_MEMBERS; m++) {
        CoopGameplayTicket t;
        if (m != v.self && hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_WORLD, (unsigned)m, &t)) {
            room->accepted |= 1u << m, room->session[m] = t.session;
        }
    }
    char area[COOP_POS_TEXT + 1] = {0};
    if (hos_oot_current_map(area, sizeof area) > 0 && area[0]) room->area = coop_owner_area_token(area);
    if (strcmp(area, W.area)) {
        snprintf(W.area, sizeof W.area, "%s", area);
        if (W.trace) hos_log("coop: world: this game is in %s", area[0] ? area : "no map");
    }
    W.ticket = ticket, W.ticketed = 1;
    (void)now;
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

/* One walk's facts against what was listed before: new ones, ones that broke, ones that left, a death word or a life that changed. link: Link's place. */
static void note(const Seen *seen, unsigned n, const float link[3], uint64_t now) {
    for (unsigned i = 0; i < ITEMS; i++) W.item[i].listed = 0;
    for (unsigned k = 0; k < n; k++) {
        const Seen *s = &seen[k];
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
            const float near = dist(it->first, it->pos) > MOVED_M ? BREAK_NEAR_MOVED_M : BREAK_NEAR_M;
            if (dist(it->pos, link) <= near && W.area[0]) {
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
        WorldWrite w = {it->actor, it->hash, it->number, WRITE_LIFE};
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

static void say(uint64_t now) {
    if (now - W.said_ms < 10000) return;
    W.said_ms = now;
    if (!memcmp(&W.n, &W.said, sizeof W.n)) return;
    W.said = W.n;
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
            W.world.stats.refused, W.world.stats.breaks_known, coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK), W.census.named, W.census.listed,
            W.census.no_placement, W.census.no_life, W.census.no_death, W.census.visited, census);
}

void hos_oot_coop_world_update(Ctx *c, uint64_t actor) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !hos_oot_coop_playing()) return;
    if (!TryAcquireSRWLockExclusive(&W.game_lock)) return;
    const uint64_t now = coop_now_ms();
    CoopWorldRoom room;
    if (!W.refresh_ms || now - W.refresh_ms >= REFRESH_MS) {
        W.refresh_ms = now;
        refresh(now, 1, &room);
        AcquireSRWLockExclusive(&W.lock);
        coop_world_room(&W.world, &room, now);
        ReleaseSRWLockExclusive(&W.lock);
    }
    AcquireSRWLockExclusive(&W.lock);
    coop_world_frame(&W.world, now);
    const int shared = coop_world_on(&W.world, COOP_WORLD_BREAKABLES);
    ReleaseSRWLockExclusive(&W.lock);
    if (shared && W.ticketed && now - W.walk_ms >= (now < W.fast_until ? WALK_FAST_MS : WALK_MS)) {
        W.walk_ms = now;
        W.n.walks++;
        float link[3];
        for (int i = 0; i < 3; i++) link[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);
        Seen seen[ITEMS];
        Census census = {0};
        const int count = W.trace && (!W.reg_ms || strcmp(W.area, W.reg_area) || now - W.reg_ms >= CENSUS_MS);   /* a census: each area's first walk, then every CENSUS_MS */
        if (count) memset(&W.reg, 0, sizeof W.reg);
        const unsigned n = walk(c, seen, ITEMS, &census, count ? &W.reg : NULL, actor, link);
        W.census = census;
        if (count) {
            W.reg_ms = now;
            snprintf(W.reg_area, sizeof W.reg_area, "%s", W.area);
            census_trace(&W.reg, W.area);
        }
        note(seen, n, link, now);
        carry_out(c, now);
        say(now);
    } else if (!shared) {
        memset(W.item, 0, sizeof W.item);   /* nothing is shared (any more): nothing is remembered */
    }
    ReleaseSRWLockExclusive(&W.game_lock);
}

void hos_oot_coop_world_start(void) {
    if (__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    const char *e = getenv("HOS_COOP_WORLD_SHARE");
    W.share = e ? !env_value_off(e) : hos_ini_option("coop_world_share", 1) != 0;   /* (on unless one says no, as the other players are shown) */
    W.trace = env_on("HOS_COOP_TRACE");
    W.known = !strcmp(hos_main_build_id, WORLD_BUILD);
    for (size_t i = 0; W.known && i < sizeof game_fns / sizeof game_fns[0]; i++) W.known = a64_lookup(game_fns[i]) != NULL;
    if (!W.known) {
        if (W.share) hos_log("coop: world: the shared world is off: this is not the build of the game (%.8s) its actors are known for", WORLD_BUILD);
        return;
    }
    const CoopGameplayWriter writer = {COOP_GAMEPLAY_VERSION, sizeof writer, COOP_GAMEPLAY_WORLD, COOP_GAMEPLAY_DURABLE, sizeof(WorldWrite), world_write};
    if (!hos_oot_coop_gameplay_register(&writer)) {
        hos_log("coop: world: another world writer already owns the durable slot; the shared world stays off");
        return;
    }
    const CoopWorldSink sink = {sink_datagram, sink_event, NULL, NULL};
    coop_world_init(&W.world, &sink);
    if (!coop_on_message(COOP_K_WORLD, on_message, NULL) || !coop_on_event(COOP_K_WORLD_EVENT, on_event, NULL)) {
        hos_log("coop: world: cannot register the world's message kinds; the shared world stays off");
        return;
    }
    __atomic_store_n(&W.on, 1, __ATOMIC_RELEASE);
    hos_log("coop: world: breakables can be shared (the room's coop_world rule decides; %s)", W.share ? "this game takes part" : "this game has opted out");
}

/* Whenever the game is not being played what this game listed is dropped: the actors may not be there when it is played again (a loading screen, an area change), and
   a pot that stood beside Link in the area left would look like one that vanished beside him in the next. The next refresh and walk are not waited for. */
static void drop_listing(void) {
    memset(W.item, 0, sizeof W.item);
    W.ticketed = 0, W.refresh_ms = W.walk_ms = 0;
}

/* A closed gate, for less than CLOSED_FORGET_MS so far: the layer WAITS, as it does while the room is accepted again (CoopWorldRoom.holding): nothing runs, is sent, taken
   or written, and the breaks it knows and the list of those this game broke itself stay for the same member id and session (W.self, W.session: before the first
   refresh there are none, and the layer is empty anyway). Link's next update refreshes and brings the room back. game_lock is held. */
static void world_waits(uint64_t now) {
    CoopWorldRoom room;
    memset(&room, 0, sizeof room);
    if (W.self >= 1) room.self = W.self, room.session[W.self] = W.session, room.holding = 1;
    AcquireSRWLockExclusive(&W.lock);
    const int was = W.world.running;
    coop_world_room(&W.world, &room, now);
    const unsigned held = coop_ledger_count(&W.world.ledger, COOP_LEDGER_BREAK);
    ReleaseSRWLockExclusive(&W.lock);
    drop_listing();
    if (was && W.trace) hos_log("coop: world: the game is not being played: the shared world waits, for up to %u s (breaks held %u)", CLOSED_FORGET_MS / 1000u, held);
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
    if (had && W.trace && timed)
        hos_log("coop: world: the game was not played for %u s: the shared world stops and forgets (breaks held %u)", CLOSED_FORGET_MS / 1000u, held);
    else if (had && W.trace)
        hos_log("coop: world: the game is not being played: the shared world stops (breaks held %u)", held);
}

/* The present's tick, on the presenting thread, with the gate's answer: open is 1 while the game is being played. A closed gate is a menu, a pause, a cutscene, a
   loading screen or an area change, which a real player does all the time: the world only WAITS (world_waits) and forgets nothing, until the gate has been closed for
   CLOSED_FORGET_MS at a stretch, and then it stops and forgets (world_forgets). The first closed tick starts the timer and an open tick cancels it. Never waits for
   Link's update: a tick that finds it running does nothing, and the next one (a frame later) tries again. */
void hos_oot_coop_world_tick(int open) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE)) return;
    if (open) {
        W.closed_ms = 0;
        return;
    }
    const uint64_t now = coop_now_ms();
    if (!W.closed_ms) W.closed_ms = now;
    if (!TryAcquireSRWLockExclusive(&W.game_lock)) return;
    if (now - W.closed_ms >= CLOSED_FORGET_MS) world_forgets(now, 1);
    else world_waits(now);
    ReleaseSRWLockExclusive(&W.game_lock);
}

/* A hard stop, on the presenting thread: no save is loaded, or this is a temporary copy. The world forgets at once, whether it runs or waits behind a closed gate, so a
   save that is loaded or a room that is joined again starts as a newcomer does. Never waits for Link's update. */
void hos_oot_coop_world_end(void) {
    if (!__atomic_load_n(&W.on, __ATOMIC_ACQUIRE) || !TryAcquireSRWLockExclusive(&W.game_lock)) return;
    world_forgets(coop_now_ms(), 0);
    ReleaseSRWLockExclusive(&W.game_lock);
}
