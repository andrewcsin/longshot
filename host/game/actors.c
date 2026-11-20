/* The game's live actors (actors.h): the site actors.update's record of the actors updated, and the list the acquire
   phase makes of it. What was found of the game's actors and how: docs/dev/reference/actors.md. */
#include "../hos.h"
#include "actors.h"
#include "flags.h"
#include "game.h"
#include "rules.h"
#include "sites.h"
#include <math.h>
#include <string.h>

unsigned game_actors_features(void) {
    if (hos_game_is_mkw() || !game_has(GAME_ACTOR_UPDATE)) return 0;
    return GAME_ACTORS_LIST | (game_has(GAME_RULES_LIFE_APPLY) ? GAME_ACTORS_LIFE : 0);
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
