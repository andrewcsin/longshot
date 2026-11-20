/* The game's live actors (actors.h): the site actors.update's record of the actors updated, and the list the acquire
   phase makes of it. What was found of the game's actors and how: docs/dev/reference/actors.md. */
#include "../hos.h"
#include "actors.h"
#include "flags.h"
#include "game.h"
#include "rules.h"
#include "sites.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

unsigned game_actors_features(void) {
    if (hos_game_is_mkw() || !game_has(GAME_ACTOR_UPDATE)) return 0;
    const unsigned life = game_has(GAME_RULES_LIFE_APPLY) ? GAME_ACTORS_LIFE | GAME_ACTORS_WRITE_LIFE : 0;
    return GAME_ACTORS_LIST | life | (game_has(GAME_CCT_CHANGE_POSITION) ? GAME_ACTORS_WRITE_POS : 0);
}

/* ---- what the site records (on the game's job threads) ----

   Two sets of actor addresses, open addressing: the site adds to the current one with a compare-and-swap (an actor seen
   twice in a frame is one entry), the poll moves the sites to the other and reads this one. A site that read the index
   just before the switch may still add to the set being read: its actor is then in this poll or the next, and an actor
   missing from one frame is not removed for it (GAME_ACTORS_GONE_FRAMES). */
#define SET_SLOTS 4096u   /* (a power of two, four times GAME_ACTORS_MAX) */
#define SET_PROBES 32
static uint64_t sets[2][SET_SLOTS];
static volatile uint32_t current;    /* the set the sites add to */
static volatile uint32_t overflowed;   /* adds that found no room since the last poll */
static volatile int watching;

static inline uint32_t slot_of(uint64_t a) {
    a ^= a >> 33, a *= 0xff51afd7ed558ccdull, a ^= a >> 33;
    return (uint32_t)a & (SET_SLOTS - 1);
}

int game_actors_site_update(Ctx *c) {
    const uint64_t actor = c->x[0];
    if (!actor) return 0;
    uint64_t *set = sets[__atomic_load_n(&current, __ATOMIC_ACQUIRE) & 1];
    uint32_t i = slot_of(actor);
    for (int k = 0; k < SET_PROBES; k++, i = (i + 1) & (SET_SLOTS - 1)) {
        uint64_t seen = __atomic_load_n(&set[i], __ATOMIC_RELAXED);
        if (seen == actor) return 0;
        if (!seen) {
            if (__atomic_compare_exchange_n(&set[i], &seen, actor, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) || seen == actor)
                return 0;
        }
    }
    __atomic_add_fetch(&overflowed, 1, __ATOMIC_RELAXED);
    return 0;
}

/* ---- the list (main thread) ---- */

typedef struct {
    GameActor a;
    int used;
    int missed;               /* polls that saw actors but not this one */
    int dead;                 /* died was reported (once an actor: its life must come back above 0 first) */
    uint64_t components, life;   /* its components and its life component when last read: another actor at the same
                                    address has others (the old one deleted and its memory reused) */
} Entry;

static Entry list[GAME_ACTORS_MAX];   /* (slot i is id i + 1) */
static uint32_t generations[GAME_ACTORS_MAX];
static int order[GAME_ACTORS_MAX], norder;   /* the used slots, in the order their actors were first seen */
static int told_full, told_lost;

/* the list's actors by address: open addressing over SET_SLOTS, each a slot + 1 (0: empty), made again after removals */
static uint16_t by_address[SET_SLOTS];

static void index_add(int slot) {
    uint32_t i = slot_of(list[slot].a.address);
    while (by_address[i]) i = (i + 1) & (SET_SLOTS - 1);   /* (at most GAME_ACTORS_MAX of SET_SLOTS taken: never full) */
    by_address[i] = (uint16_t)(slot + 1);
}
static void index_rebuild(void) {
    memset(by_address, 0, sizeof by_address);
    for (int k = 0; k < norder; k++) index_add(order[k]);
}
static int find_address(uint64_t address) {
    for (uint32_t i = slot_of(address); by_address[i]; i = (i + 1) & (SET_SLOTS - 1))
        if (list[by_address[i] - 1].a.address == address) return by_address[i] - 1;
    return -1;
}

static float read_f32(uint64_t base, uint64_t off, int *ok) {
    float v = 0;
    if (!game_peek_at(base, off, &v, 4)) *ok = 0;
    return v;
}

/* its type, position and life, read now (bounded reads; a value that cannot be one is left out), and its components' and
   life component's addresses. Every pointer read from the actor is offset with game_peek_at: an actor caught half built or
   half torn down has garbage there (0xFFFFFFFFFFFFFFFF), which must not wrap round to a low address */
static void read_actor(GameActor *a, unsigned features, uint64_t *components_out, uint64_t *life_out) {
    const uint64_t actor = a->address;
    uint64_t components = 0, life = 0;
    a->have = 0;
    if (game_peek_at(actor, GAME_ACTOR_COMPONENTS_AT, &components, 8) && components &&
        !game_peek_at(components, GAME_ACTOR_LIFE_COMPONENT_AT, &life, 8))
        life = 0;
    *components_out = components, *life_out = life;
    a->type[0] = 0;
    if (life) game_life_type(life, a->type, sizeof a->type);
    int ok = 1;
    for (int k = 0; k < 3; k++) a->pos[k] = read_f32(actor, GAME_ACTOR_POS_AT + 4u * (unsigned)k, &ok);
    for (int k = 0; k < 3 && ok; k++) ok = isfinite(a->pos[k]) && fabsf(a->pos[k]) <= 1e6f;
    if (ok) a->have |= GAME_ACTOR_POS;
    if (life && (features & GAME_ACTORS_LIFE)) {
        uint64_t p = 0;
        int32_t v = 0;
        if (game_peek_at(life, GAME_LIFE_CURRENT_AT, &p, 8) && p && game_peek_at(p, 8, &v, 4) && v >= 0)
            a->life = v, a->have |= GAME_ACTOR_HAS_LIFE;
        if (game_peek_at(life, GAME_LIFE_MAX_AT, &p, 8) && p && game_peek_at(p, 8, &v, 4) && v >= 0)
            a->max_life = v, a->have |= GAME_ACTOR_HAS_MAX_LIFE;
    }
}

static void drop(int slot) {
    list[slot].used = 0;
    int k = 0;
    while (k < norder && order[k] != slot) k++;
    if (k < norder) memmove(&order[k], &order[k + 1], sizeof *order * (size_t)(norder - k - 1)), norder--;
}

void game_actors_watch(int on) {
    on = on ? 1 : 0;
    if (on == __atomic_load_n(&watching, __ATOMIC_RELAXED)) return;
    if (on) {
        memset(sets, 0, sizeof sets);
        __atomic_store_n(&overflowed, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&watching, 1, __ATOMIC_RELEASE);
        hos_site_set("actors.update", game_actors_site_update);
    } else {
        hos_site_set("actors.update", NULL);
        __atomic_store_n(&watching, 0, __ATOMIC_RELEASE);
        for (int k = 0; k < norder; k++) list[order[k]].used = 0;
        norder = 0;
        index_rebuild();
    }
}

int game_actors_watching(void) { return __atomic_load_n(&watching, __ATOMIC_ACQUIRE); }

/* the poll's events, kept until the list is whole and fired then, removed first, then spawned, then died (each a copy
   of the actor as the poll left it: a listener asking the list sees this frame's whole list) */
enum { EV_REMOVED, EV_SPAWNED, EV_DIED };
static GameActor events[3][2 * GAME_ACTORS_MAX];
static int nevents[3];
static void note(int kind, const GameActor *a) {
    if (nevents[kind] < 2 * GAME_ACTORS_MAX) events[kind][nevents[kind]++] = *a;
}

/* a new actor in the slot: its generation (never given twice), its values, dead when seen dead (it did not die now) */
static void begin(Entry *e, int slot, int64_t frame, uint64_t components, uint64_t life) {
    e->a.generation = ++generations[slot];
    e->a.first_frame = frame;
    e->components = components, e->life = life;
    e->missed = 0;
    e->dead = (e->a.have & GAME_ACTOR_HAS_LIFE) && e->a.life == 0;
    note(EV_SPAWNED, &e->a);
}

void game_actors_poll(const GameActorsSink *sink, void *user, int64_t frame) {
    if (!game_actors_watching()) return;
    const unsigned features = game_actors_features();
    /* the sites go to the other set; this one is read, then emptied for its next turn */
    const uint32_t was = __atomic_fetch_xor(&current, 1u, __ATOMIC_ACQ_REL) & 1;
    uint64_t *set = sets[was];
    static uint64_t seen[SET_SLOTS];
    int nseen = 0;
    for (uint32_t i = 0; i < SET_SLOTS; i++) {
        const uint64_t a = __atomic_exchange_n(&set[i], 0, __ATOMIC_RELAXED);
        if (a) seen[nseen++] = a;
    }
    /* an actor the set had no room for is not in seen: this frame's misses are not counted, so none is removed for it */
    const int whole = !__atomic_exchange_n(&overflowed, 0, __ATOMIC_RELAXED);
    if (!whole && !told_lost++)
        hos_log("actors: more actors updated in a frame than the record holds: such a frame removes none");
    /* a frame where no actor was updated (paused, loading, a menu) changes nothing: no actor is removed for it */
    if (!nseen) return;
    nevents[EV_REMOVED] = nevents[EV_SPAWNED] = nevents[EV_DIED] = 0;

    /* the removed: not seen for GAME_ACTORS_GONE_FRAMES whole frames that saw actors, or no longer a GameActor */
    static uint8_t mark[GAME_ACTORS_MAX];
    memset(mark, 0, sizeof mark);
    for (int i = 0; i < nseen; i++) {
        const int slot = find_address(seen[i]);
        if (slot >= 0) mark[slot] = 1;
    }
    int dropped = 0;
    for (int k = 0; k < norder;) {
        Entry *e = &list[order[k]];
        uint64_t vtable = 0;
        const int gone = !game_peek(e->a.address, &vtable, 8) || vtable != GAME_ACTOR_VTABLE;
        if (mark[order[k]]) e->missed = 0;
        else if (whole) e->missed++;
        if (gone || e->missed >= GAME_ACTORS_GONE_FRAMES) {
            note(EV_REMOVED, &e->a);
            drop(order[k]);
            dropped = 1;
            continue;   /* (order[k] is the next one now) */
        }
        k++;
    }
    if (dropped) index_rebuild();
    /* the spawned. Past GAME_ACTORS_MAX the rest are left out (said once), and the list keeps the ones it has */
    for (int i = 0; i < nseen; i++) {
        uint64_t vtable = 0;
        if (find_address(seen[i]) >= 0 || !game_peek(seen[i], &vtable, 8) || vtable != GAME_ACTOR_VTABLE) continue;
        int slot = 0;
        while (slot < GAME_ACTORS_MAX && list[slot].used) slot++;
        if (slot == GAME_ACTORS_MAX) {
            if (!told_full++) hos_log("actors: the list is full (%d actors): later ones are left out", GAME_ACTORS_MAX);
            break;
        }
        Entry *e = &list[slot];
        memset(e, 0, sizeof *e);
        e->used = 1;
        e->a.id = (uint32_t)slot + 1;
        e->a.address = seen[i];
        uint64_t components, life;
        read_actor(&e->a, features, &components, &life);
        order[norder++] = slot;
        index_add(slot);
        begin(e, slot, frame, components, life);
    }
    /* each one's values now; another actor at a known address is the old one removed and a new one spawned; died */
    for (int k = 0; k < norder; k++) {
        const int slot = order[k];
        Entry *e = &list[slot];
        if (e->a.first_frame == frame) continue;   /* (read just above) */
        const GameActor before = e->a;
        uint64_t components, life;
        read_actor(&e->a, features, &components, &life);
        if (!e->a.type[0] && before.type[0]) memcpy(e->a.type, before.type, sizeof e->a.type);   /* (unreadable now) */
        /* Another actor here when: its components or its life component are others (the game makes them with each
           actor); its type is another, or it has one now and had none (so a filter by type hears of it); or it was
           dead and lives (a dead actor's memory reused for one of the same type, or the game reviving it: a new actor
           either way, so a handle never reaches another actor and died fires for each) */
        const int other = (before.type[0] && e->a.type[0] && strcmp(before.type, e->a.type)) ||
                          (!before.type[0] && e->a.type[0]) ||
                          (components && e->components && components != e->components) ||
                          (life && e->life && life != e->life) ||
                          (e->dead && (e->a.have & GAME_ACTOR_HAS_LIFE) && e->a.life > 0);
        if (other) {
            note(EV_REMOVED, &before);
            begin(e, slot, frame, components, life);
            continue;
        }
        if (components) e->components = components;
        if (life) e->life = life;
        if (!(e->a.have & GAME_ACTOR_HAS_LIFE)) continue;
        if (e->a.life > 0) e->dead = 0;
        else if (!e->dead) {
            e->dead = 1;
            note(EV_DIED, &e->a);
        }
    }
    /* the list is whole: its events, in their order */
    for (int i = 0; sink && i < nevents[EV_REMOVED]; i++)
        if (sink->removed) sink->removed(user, &events[EV_REMOVED][i]);
    for (int i = 0; sink && i < nevents[EV_SPAWNED]; i++)
        if (sink->spawned) sink->spawned(user, &events[EV_SPAWNED][i]);
    for (int i = 0; sink && i < nevents[EV_DIED]; i++)
        if (sink->died) sink->died(user, &events[EV_DIED][i]);
}

int game_actors_count(void) { return norder; }

const GameActor *game_actors_at(int i) { return i >= 0 && i < norder ? &list[order[i]].a : NULL; }

const GameActor *game_actors_find(uint32_t id, uint32_t generation) {
    if (!id || id > GAME_ACTORS_MAX) return NULL;
    const Entry *e = &list[id - 1];
    return e->used && e->a.generation == generation ? &e->a : NULL;
}

/* ---- writes (actors.h): queued on the main thread, made by the site actors.write on the actor's own thread ---- */

/* the table the site reads (host/game/sites.def's HOS_TABLE line): NULL while no write is pending */
const void *volatile hos_actor_writes_table;

typedef struct {
    uint64_t actor, components, life;   /* the actor, and its components and life component when it was queued */
    uint32_t what, ticket;              /* GAME_ACTOR_WRITE_*; its ticket (tickets[]) */
    int32_t value;                      /* the life */
    float pos[3];
} WriteEntry;

typedef struct {
    uint32_t n, epoch;
    WriteEntry e[];   /* (sorted by actor: the site's binary search) */
} WriteTable;

/* Each pending write's ticket: (epoch << 2) | its state. A site takes a waiting ticket of its own table's epoch with a
   compare-and-swap, so a site still holding an older table (whose epoch the ticket no longer has) never takes a write
   the main thread handed on or dropped, and two sites never take one */
enum { T_WAITING, T_TAKEN, T_MADE, T_DROPPED };
#define EPOCH_MASK 0x3fffffffu
static volatile uint32_t tickets[GAME_ACTOR_WRITES_MAX];

typedef struct {
    WriteEntry e;
    int used, age;   /* age: the tables it was in without being taken (-1: new, not armed yet) */
} Pending;
static Pending pending[GAME_ACTOR_WRITES_MAX];   /* (slot i holds ticket i) */
static int npending, published;
static uint32_t epoch;
static unsigned writes_made, writes_dropped;

uint64_t game_actor_controller(uint64_t actor) {
    static const unsigned chain[] = {0x50, 0x20, 0x10, 0x08};   /* (host/hos_main.c's oot_player_controller) */
    uint64_t p = 0, vtable = 0, method = 0;
    if (!game_peek(actor + GAME_ACTOR_COMPONENTS_AT, &p, 8)) return 0;
    for (unsigned i = 0; i < sizeof chain / sizeof chain[0]; i++)
        if (!p || !game_peek(p + chain[i], &p, 8)) return 0;
    if (!p || !game_peek(p, &vtable, 8) || !vtable || !game_peek(vtable + GAME_CCT_CHANGE_POSITION_SLOT, &method, 8) ||
        method != GAME_CCT_CHANGE_POSITION)
        return 0;
    return p;
}

int game_actor_can_write(uint32_t id, uint32_t generation, unsigned what) {
    const GameActor *a = game_actors_find(id, generation);
    const unsigned features = game_actors_features();
    uint64_t vtable = 0;
    if (!a || !what || (what & ~(unsigned)(GAME_ACTOR_WRITE_LIFE | GAME_ACTOR_WRITE_POS)) ||
        !game_peek(a->address, &vtable, 8) || vtable != GAME_ACTOR_VTABLE)
        return 0;
    const unsigned both = GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE;
    if ((what & GAME_ACTOR_WRITE_LIFE) && (!(features & GAME_ACTORS_WRITE_LIFE) || (a->have & both) != both ||
                                           a->max_life < 1 || a->life < 1 || !strcmp(a->type, "Player")))
        return 0;
    if ((what & GAME_ACTOR_WRITE_POS) && (!(features & GAME_ACTORS_WRITE_POS) || !game_actor_controller(a->address)))
        return 0;
    return 1;
}

/* the life, held to the maximum now, with a compare-and-swap as the game's own writes of it */
static int write_life(const WriteEntry *e) {
    uint64_t lc = 0, at = 0, maxp = 0;
    int32_t max = 0;
    if (!game_peek(e->components + GAME_ACTOR_LIFE_COMPONENT_AT, &lc, 8) || !lc || lc != e->life ||
        !game_peek(lc + GAME_LIFE_CURRENT_AT, &at, 8) || !at || !game_peek(lc + GAME_LIFE_MAX_AT, &maxp, 8) || !maxp ||
        !game_peek(maxp + 8, &max, 4) || max < 1)
        return 0;
    int32_t *p = (int32_t *)hos_guest_range(at + 8, 4);
    if (!p || ((uintptr_t)p & 3)) return 0;
    const int32_t v = e->value < max ? e->value : max;
    int32_t old = __atomic_load_n(p, __ATOMIC_RELAXED);
    while (old != v && !__atomic_compare_exchange_n(p, &old, v, 1, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
    }
    HOS_WRITTEN(p, 4);
    return 1;
}

/* the controller moved by its own method, called on this thread (the Debug tab's flight calls it so: host/hos_main.c);
   the point below the caller's stack, as game_call's callers put what a function reads through a pointer */
static int write_pos(Ctx *c, const WriteEntry *e) {
    const uint64_t controller = game_actor_controller(e->actor);
    if (!controller || !c) return 0;
    const uint64_t arg = (c->x[31] - 0x40) & ~0xfULL;
    float *v = (float *)hos_guest_range(arg, 16);
    if (!v) return 0;
    v[0] = e->pos[0], v[1] = e->pos[1], v[2] = e->pos[2], v[3] = 0;
    HOS_WRITTEN(v, 16);
    return game_call(c, GAME_CCT_CHANGE_POSITION, arg, 2, (const uint64_t[]){controller, arg}, NULL);
}

void hos_actor_writes(Ctx *c, const void *table, uint64_t actor) {
    const WriteTable *t = (const WriteTable *)table;
    if (!t) return;
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (t->e[mid].actor < actor) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= t->n || t->e[lo].actor != actor) return;
    const WriteEntry *e = &t->e[lo];
    uint32_t want = t->epoch << 2 | T_WAITING;
    if (e->ticket >= GAME_ACTOR_WRITES_MAX ||
        !__atomic_compare_exchange_n(&tickets[e->ticket], &want, t->epoch << 2 | T_TAKEN, 0, __ATOMIC_ACQ_REL,
                                     __ATOMIC_RELAXED))
        return;
    /* (still the actor it was queued for: its class, and its components where they were. Another actor in a deleted
       one's memory has others: docs/dev/reference/actors.md) */
    uint64_t vtable = 0, components = 0;
    int ok = game_peek(actor, &vtable, 8) && vtable == GAME_ACTOR_VTABLE &&
             game_peek(actor + GAME_ACTOR_COMPONENTS_AT, &components, 8) && components == e->components;
    if (ok && (e->what & GAME_ACTOR_WRITE_LIFE)) ok = write_life(e);
    if (ok && (e->what & GAME_ACTOR_WRITE_POS)) ok = write_pos(c, e);
    __atomic_store_n(&tickets[e->ticket], t->epoch << 2 | (ok ? T_MADE : T_DROPPED), __ATOMIC_RELEASE);
}

void game_actors_writes_counts(unsigned *made, unsigned *dropped) {
    if (made) *made = writes_made;
    if (dropped) *dropped = writes_dropped;
}

static int by_actor(const void *a, const void *b) {
    const uint64_t x = ((const WriteEntry *)a)->actor, y = ((const WriteEntry *)b)->actor;
    return x < y ? -1 : x > y;
}

static void unpublish(void) {
    if (published) hos_table_publish("actors.writes", NULL);
    published = 0;
}

int game_actors_writes(const GameActorWrite *w, int n) {
    if ((n <= 0 || !w) && !npending) return 0;
    /* the last table's: made, dropped by its site, being made, or still waiting (kept for a few frames, then dropped
       with a compare-and-swap, so that a site that loads it late cannot take it after) */
    for (int i = 0; i < GAME_ACTOR_WRITES_MAX; i++) {
        Pending *p = &pending[i];
        if (!p->used || p->age < 0) continue;   /* (not armed yet: its table could not be made last time) */
        uint32_t s = __atomic_load_n(&tickets[i], __ATOMIC_ACQUIRE);
        if ((s >> 2) == epoch && (s & 3) == T_WAITING) {
            if (++p->age < GAME_ACTOR_WRITE_FRAMES) continue;
            if (__atomic_compare_exchange_n(&tickets[i], &s, epoch << 2 | T_DROPPED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                static int told;
                if (!told++)
                    hos_log("actors: a write was not taken by its actor within %d frames (frozen out of range, or gone): "
                            "dropped", GAME_ACTOR_WRITE_FRAMES);
                writes_dropped++;
            }
            else writes_made++;   /* (taken just now: its site makes it) */
        } else if ((s & 3) == T_DROPPED) writes_dropped++;
        else writes_made++;
        p->used = 0, npending--;
    }
    /* this frame's, each resolved to its actor now, and merged into a pending write of the same actor (the later field
       wins) */
    int queued = 0;
    for (int k = 0; k < n && w; k++) {
        const GameActor *a = game_actors_find(w[k].id, w[k].generation);
        uint64_t components = 0, life = 0;
        if (!a || !w[k].what || !game_peek(a->address + GAME_ACTOR_COMPONENTS_AT, &components, 8) || !components) continue;
        if (!game_peek(components + GAME_ACTOR_LIFE_COMPONENT_AT, &life, 8)) life = 0;
        int slot = -1, free_slot = -1;
        for (int i = 0; i < GAME_ACTOR_WRITES_MAX && slot < 0; i++) {
            if (pending[i].used && pending[i].e.actor == a->address && pending[i].e.components == components) slot = i;
            else if (!pending[i].used && free_slot < 0) free_slot = i;
        }
        if (slot < 0) {
            if (free_slot < 0) continue;   /* (GAME_ACTOR_WRITES_MAX pending: the API limits a frame's writes below it) */
            slot = free_slot;
            memset(&pending[slot], 0, sizeof pending[slot]);
            pending[slot].used = 1, npending++;
            pending[slot].e.actor = a->address, pending[slot].e.components = components, pending[slot].e.life = life;
            pending[slot].e.ticket = (uint32_t)slot;
            pending[slot].age = -1;
        }
        WriteEntry *e = &pending[slot].e;
        if (w[k].what & GAME_ACTOR_WRITE_LIFE) e->what |= GAME_ACTOR_WRITE_LIFE, e->value = w[k].life;
        if (w[k].what & GAME_ACTOR_WRITE_POS) e->what |= GAME_ACTOR_WRITE_POS, memcpy(e->pos, w[k].pos, sizeof e->pos);
        queued++;
    }
    if (!npending) {
        unpublish();
        return queued;
    }
    WriteTable *t = (WriteTable *)malloc(sizeof *t + sizeof(WriteEntry) * (size_t)npending);
    if (!t) return queued;   /* (out of memory: the table before stays, and the next frame tries again) */
    const uint32_t was = epoch;
    epoch = (epoch + 1) & EPOCH_MASK;
    if (!epoch) epoch = 1;
    t->n = 0, t->epoch = epoch;
    for (int i = 0; i < GAME_ACTOR_WRITES_MAX; i++) {
        Pending *p = &pending[i];
        if (!p->used) continue;
        if (p->age < 0) {   /* (new: no site holds a table with this ticket in this epoch) */
            p->age = 0;
            __atomic_store_n(&tickets[i], epoch << 2 | T_WAITING, __ATOMIC_RELEASE);
        } else {            /* (handed on, unless a site took it since the look above) */
            uint32_t want = was << 2 | T_WAITING;
            if (!__atomic_compare_exchange_n(&tickets[i], &want, epoch << 2 | T_WAITING, 0, __ATOMIC_ACQ_REL,
                                             __ATOMIC_ACQUIRE)) {
                writes_made++;
                p->used = 0, npending--;
                continue;
            }
        }
        t->e[t->n++] = p->e;
    }
    qsort(t->e, t->n, sizeof t->e[0], by_actor);
    if (!t->n) {   /* (every one taken since the look above) */
        free(t);
        unpublish();
        return queued;
    }
    if (!hos_table_publish("actors.writes", t)) {
        free(t);
        return queued;
    }
    published = 1;
    return queued;
}
