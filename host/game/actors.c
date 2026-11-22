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
    return GAME_ACTORS_LIST | life | (game_has(GAME_CCT_CHANGE_POSITION) ? GAME_ACTORS_WRITE_POS : 0) |
           (life && game_has(GAME_ACTOR_REGISTER_DAMAGE) ? GAME_ACTORS_DAMAGE : 0) |
           (game_has(GAME_QUERY_SHOOTABLE_STATE) ? GAME_ACTORS_LIGHT : 0) |
           (game_has(GAME_CCT_CHANGE_ROTATION) ? GAME_ACTORS_WRITE_ROT : 0) |
           (game_has(GAME_CCT_SET_VELOCITY) || game_has(GAME_BODY_SET_VELOCITY) ? GAME_ACTORS_WRITE_VEL : 0) |
           GAME_ACTORS_WRITE_SHOWN;   /* (a byte of the model controller this build's GameActor has: no function) */
}

/* the pointer field at base + off of guest memory, 0 unless it is one host code may follow: read with game_peek_at
   (no wrap past 2^64), and 8-aligned, as every pointer the game keeps in these records is (a torn one is anything).
   Every field read or written through it goes through game_peek_at or game_guest_at too, so no offset added to it can
   wrap (flags.h) */
static uint64_t ptr_at(uint64_t base, uint64_t off) {
    uint64_t p = 0;
    return game_peek_at(base, off, &p, 8) && !(p & 7) ? p : 0;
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

static int finite_within(const float *v, int n, float limit) {
    for (int k = 0; k < n; k++)
        if (!isfinite(v[k]) || fabsf(v[k]) > limit) return 0;
    return 1;
}

/* a 3x3 by rows whose columns are of unit length and at right angles (within 1e-2): a rotation, not a torn record */
static int is_rotation(const float *m) {
    if (!finite_within(m, 9, 2.0f)) return 0;
    for (int i = 0; i < 3; i++)
        for (int j = i; j < 3; j++) {
            const float d = m[i] * m[j] + m[3 + i] * m[3 + j] + m[6 + i] * m[6 + j];
            if (fabsf(d - (i == j ? 1.0f : 0.0f)) > 1e-2f) return 0;
        }
    return 1;
}

/* the liftable component's state as GAME_LIFT_*, or -1 without one (docs/dev/reference/actors.md#lifting-and-throwing) */
static int lift_of(uint64_t components, float thrown[3]) {
    const uint64_t l = components ? ptr_at(components, GAME_ACTOR_LIFTABLE_AT) : 0;
    uint8_t active = 0;
    uint32_t state = 0;
    if (!l || !game_peek_at(l, GAME_LIFTABLE_ACTIVE_AT, &active, 1) || !game_peek_at(l, GAME_LIFTABLE_STATE_AT, &state, 4))
        return -1;
    if (!(active & 1) || state > GAME_LIFT_PUT_AWAY) return GAME_LIFT_FREE;
    if (state == GAME_LIFT_THROWN &&
        (!game_peek_at(l, GAME_LIFTABLE_THROWN_AT, thrown, 12) || !finite_within(thrown, 3, 1e4f)))
        thrown[0] = thrown[1] = thrown[2] = 0;
    return (int)state;
}

/* the controller's ground state (QueryPhysicsCctIsOnGround's reads): 1, 0, or -1 when it cannot be read */
static int ground_of(uint64_t controller) {
    const uint64_t st = controller ? ptr_at(controller, GAME_CCT_STATE_AT) : 0;
    uint32_t i = 0, v = 0;
    if (!st || !game_peek_at(st, 0x58, &i, 4)) return -1;
    const uint64_t r = ptr_at(st, 0x40 + (i < 3 ? 8u * i : 0u));
    if (!r || !game_peek_at(r, 0x10, &v, 4)) return -1;
    return v == 0;
}

/* rotation, scale, velocity, ground, shown and lift: each read whole and checked, or left out of `have` */
static void read_more(GameActor *a, uint64_t components) {
    const uint64_t actor = a->address;
    if (game_peek_at(actor, GAME_ACTOR_ROT_AT, a->rot, sizeof a->rot) && is_rotation(a->rot)) a->have |= GAME_ACTOR_ROT;
    if (game_peek_at(actor, GAME_ACTOR_SCALE_AT, a->scale, sizeof a->scale) && finite_within(a->scale, 3, 1e4f) &&
        a->scale[0] > 0 && a->scale[1] > 0 && a->scale[2] > 0)
        a->have |= GAME_ACTOR_SCALE;
    const uint64_t controller = game_actor_controller(actor);
    uint64_t body = game_actor_body(actor);
    if (!body && controller) body = ptr_at(controller, 0x20);   /* (the controller's own body: its +0x120 getter's) */
    if (body && game_peek_at(body, GAME_BODY_LINEAR_VELOCITY_AT, a->vel, sizeof a->vel) && finite_within(a->vel, 3, 1e4f))
        a->have |= GAME_ACTOR_VEL;
    const int ground = ground_of(controller);
    if (ground >= 0) a->on_ground = ground, a->have |= GAME_ACTOR_GROUND;
    const uint64_t model = game_actor_model(actor);
    uint8_t shown = 0;
    if (model && game_peek_at(model, GAME_MODEL_SHOWN_AT, &shown, 1) && shown <= 1) a->shown = shown, a->have |= GAME_ACTOR_SHOWN;
    a->thrown[0] = a->thrown[1] = a->thrown[2] = 0;
    const int lift = lift_of(components, a->thrown);
    if (lift >= 0) a->lift = lift, a->have |= GAME_ACTOR_LIFT;
}

/* The actor's file name ([actor + GAME_ACTOR_FILE_AT], "Obj_Pot_A_01") into a->file, when it is a word of letters,
   digits and _ (a torn record's bytes are not). The text is read only when the pointer is not the one it was read from
   last (an actor's file never changes): a poll after the first costs the pointer's one load */
static void read_file(GameActor *a) {
    uint64_t p = 0;
    if (!game_peek_at(a->address, GAME_ACTOR_FILE_AT, &p, 8) || !p) {
        a->file[0] = 0, a->file_at = 0;
        return;
    }
    if (p == a->file_at && a->file[0]) return;
    char buf[GAME_ACTOR_TYPE];
    a->file[0] = 0, a->file_at = p;
    int n = 0;
    for (; n < (int)sizeof buf; n++) {
        if (!game_peek_at(p, (uint64_t)n, &buf[n], 1)) return;
        const char ch = buf[n];
        if (!ch) break;
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_')) return;
    }
    if (!n || n == (int)sizeof buf) return;
    memcpy(a->file, buf, (size_t)n + 1);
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
    read_file(a);
    if (!a->type[0] && a->file[0]) memcpy(a->type, a->file, sizeof a->type);   /* (no life component, or its name unreadable) */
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
    read_more(a, components);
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
enum { EV_REMOVED, EV_SPAWNED, EV_DIED, EV_LIFTED, EV_THROWN, EV_DROPPED, EV_KINDS };
static GameActor events[3][2 * GAME_ACTORS_MAX];
static GameActor lift_events[3][GAME_ACTORS_MAX];   /* (lifted, thrown, dropped: one an actor a poll at most) */
static int nevents[EV_KINDS];
static void note(int kind, const GameActor *a) {
    if (kind >= EV_LIFTED) {
        if (nevents[kind] < GAME_ACTORS_MAX) lift_events[kind - EV_LIFTED][nevents[kind]++] = *a;
    } else if (nevents[kind] < 2 * GAME_ACTORS_MAX) events[kind][nevents[kind]++] = *a;
}

/* a liftable's change since the poll before (GameActorsSink): the actor's copy carries both states */
static void note_lift(GameActor *a, const GameActor *before) {
    if (!(a->have & GAME_ACTOR_LIFT) || !(before->have & GAME_ACTOR_LIFT)) return;
    const int from = before->lift, to = a->lift;
    a->lift_from = from;
    if (!GAME_LIFT_BOUND(from) && GAME_LIFT_BOUND(to)) note(EV_LIFTED, a);
    else if (to == GAME_LIFT_THROWN && from != GAME_LIFT_THROWN) note(EV_THROWN, a);
    else if (GAME_LIFT_BOUND(from) && !GAME_LIFT_BOUND(to)) note(EV_DROPPED, a);
}

/* a new actor in the slot: its generation (never given twice), its values, dead when seen dead (it did not die now) */
static void begin(Entry *e, int slot, int64_t frame, uint64_t components, uint64_t life) {
    e->a.generation = ++generations[slot];
    e->a.first_frame = frame;
    e->components = components, e->life = life;
    e->missed = 0;
    e->dead = (e->a.have & GAME_ACTOR_HAS_LIFE) && e->a.life == 0;
    e->a.lift_from = e->a.lift;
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
    memset(nevents, 0, sizeof nevents);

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
        if (!e->a.file[0] && before.file[0]) memcpy(e->a.file, before.file, sizeof e->a.file), e->a.file_at = before.file_at;
        /* Another actor here when: its components or its life component are others (the game makes them with each
           actor); its type is another, or it has one now and had none (so a filter by type hears of it); or it was
           dead and lives (a dead actor's memory reused for one of the same type, or the game reviving it: a new actor
           either way, so a handle never reaches another actor and died fires for each). The same for its file */
        const int other = (before.type[0] && e->a.type[0] && strcmp(before.type, e->a.type)) ||
                          (!before.type[0] && e->a.type[0]) ||
                          (before.file[0] && e->a.file[0] && strcmp(before.file, e->a.file)) ||
                          (!before.file[0] && e->a.file[0]) ||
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
        e->a.lift_from = (before.have & GAME_ACTOR_LIFT) ? before.lift : e->a.lift;
        note_lift(&e->a, &before);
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
    for (int i = 0; sink && i < nevents[EV_LIFTED]; i++)
        if (sink->lifted) sink->lifted(user, &lift_events[0][i]);
    for (int i = 0; sink && i < nevents[EV_THROWN]; i++)
        if (sink->thrown) sink->thrown(user, &lift_events[1][i]);
    for (int i = 0; sink && i < nevents[EV_DROPPED]; i++)
        if (sink->dropped) sink->dropped(user, &lift_events[2][i], lift_events[2][i].lift == GAME_LIFT_FELL);
}

int game_actors_count(void) { return norder; }

const GameActor *game_actors_at(int i) { return i >= 0 && i < norder ? &list[order[i]].a : NULL; }

const GameActor *game_actors_find(uint32_t id, uint32_t generation) {
    if (!id || id > GAME_ACTORS_MAX) return NULL;
    const Entry *e = &list[id - 1];
    return e->used && e->a.generation == generation ? &e->a : NULL;
}

const GameActor *game_actors_by_life(uint64_t life_component) {
    if (!life_component) return NULL;
    for (int k = 0; k < norder; k++)   /* (a hit or two a frame: a walk of the list, no index) */
        if (list[order[k]].used && list[order[k]].life == life_component) return &list[order[k]].a;
    return NULL;
}

/* ---- writes (actors.h): queued on the main thread, made by the site actors.write on the actor's own thread ---- */

/* the table the site reads (host/game/sites.def's HOS_TABLE line): NULL while no write is pending */
const void *volatile hos_actor_writes_table;

typedef struct {
    uint64_t actor, components, life;   /* the actor, and its components and life component when it was queued */
    uint64_t damage_source;             /* the Player actor credited for a scripted hit */
    uint32_t what, ticket;              /* GAME_ACTOR_WRITE_*; its ticket (tickets[]) */
    int32_t value, damage;              /* the life, or a separate hit */
    float pos[3], rot[9], vel[3];
    int shown;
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

/* the controller (host/hos_main.c's oot_player_controller chain), when its class has fn at slot */
static uint64_t controller_with(uint64_t actor, unsigned slot, uint64_t fn) {
    static const unsigned chain[] = {GAME_ACTOR_PHYSICS_AT, 0x20, 0x10, 0x08};
    uint64_t p = ptr_at(actor, GAME_ACTOR_COMPONENTS_AT), vtable, method = 0;
    for (unsigned i = 0; i < sizeof chain / sizeof chain[0] && p; i++) p = ptr_at(p, chain[i]);
    if (!p || !(vtable = ptr_at(p, 0)) || !game_peek_at(vtable, slot, &method, 8) || method != fn) return 0;
    return p;
}

uint64_t game_actor_controller(uint64_t actor) {
    return controller_with(actor, GAME_CCT_CHANGE_POSITION_SLOT, GAME_CCT_CHANGE_POSITION);
}

uint64_t game_actor_body(uint64_t actor) {
    uint64_t p = ptr_at(actor, GAME_ACTOR_COMPONENTS_AT);
    if (p) p = ptr_at(p, GAME_ACTOR_PHYSICS_AT);
    if (p) p = ptr_at(p, GAME_PHYSICS_BODIES_AT);
    return p ? ptr_at(p, GAME_BODIES_MAIN_AT) : 0;
}

uint64_t game_actor_model(uint64_t actor) {
    const uint64_t p = ptr_at(actor, GAME_ACTOR_COMPONENTS_AT);
    return p ? ptr_at(p, GAME_ACTOR_MODEL_AT) : 0;
}

#define DEG (3.14159265358979323846 / 180.0)
void game_rotation_from_angles(double yaw, double pitch, double roll, float m[9]) {
    /* R = Ry(yaw) Rx(-pitch) Rz(roll): its third column, forward, is (sin yaw cos pitch, sin pitch, cos yaw cos pitch) */
    const double cy = cos(yaw * DEG), sy = sin(yaw * DEG), cp = cos(pitch * DEG), sp = sin(pitch * DEG),
                 cr = cos(roll * DEG), sr = sin(roll * DEG);
    const double r[9] = {cy * cr - sy * sp * sr, -cy * sr - sy * sp * cr, sy * cp,
                         cp * sr,                cp * cr,                 sp,
                         -sy * cr - cy * sp * sr, sy * sr - cy * sp * cr, cy * cp};
    for (int k = 0; k < 9; k++) m[k] = (float)r[k];
}

static double wrap180(double d) {
    d = fmod(d + 180.0, 360.0);
    return (d < 0 ? d + 360.0 : d) - 180.0;
}

int game_rotation_to_angles(const float m[9], double *yaw, double *pitch, double *roll) {
    if (!is_rotation(m)) return 0;
    const double s = m[5] > 1.0f ? 1.0 : m[5] < -1.0f ? -1.0 : m[5];
    *pitch = asin(s) / DEG;
    if (fabs(s) > 0.9999) *roll = 0, *yaw = wrap180(atan2(-m[6], m[0]) / DEG);   /* (straight up or down: no roll) */
    else *yaw = wrap180(atan2(m[2], m[8]) / DEG), *roll = wrap180(atan2(m[3], m[4]) / DEG);
    return 1;
}

int game_actor_can_write(uint32_t id, uint32_t generation, unsigned what) {
    const GameActor *a = game_actors_find(id, generation);
    const unsigned features = game_actors_features();
    uint64_t vtable = 0;
    if (!a || !what || (what & ~GAME_ACTOR_WRITE_ALL) || !game_peek(a->address, &vtable, 8) || vtable != GAME_ACTOR_VTABLE)
        return 0;
    const unsigned both = GAME_ACTOR_HAS_LIFE | GAME_ACTOR_HAS_MAX_LIFE;
    if ((what & GAME_ACTOR_WRITE_DAMAGE) && (!(features & GAME_ACTORS_DAMAGE) ||
        (a->have & both) != both || a->life < 1 || a->max_life < 1 || !strcmp(a->type, "Player")))
        return 0;
    if ((what & GAME_ACTOR_WRITE_LIFE) && (!(features & GAME_ACTORS_WRITE_LIFE) || (a->have & both) != both ||
                                           a->max_life < 1 || a->life < 1 || !strcmp(a->type, "Player")))
        return 0;
    const uint64_t controller = game_actor_controller(a->address), body = game_actor_body(a->address);
    /* (a rigid body's transform is set whole: its rotation and position as this poll read them complete it) */
    const int whole = (a->have & (GAME_ACTOR_POS | GAME_ACTOR_ROT)) == (GAME_ACTOR_POS | GAME_ACTOR_ROT) &&
                      game_has(GAME_BODY_SET_TRANSFORM);
    if ((what & GAME_ACTOR_WRITE_POS) && (!(features & GAME_ACTORS_WRITE_POS) || !(controller || (body && whole))))
        return 0;
    const uint64_t turner = controller_with(a->address, GAME_CCT_CHANGE_ROTATION_SLOT, GAME_CCT_CHANGE_ROTATION);
    if ((what & GAME_ACTOR_WRITE_ROT) && (!(features & GAME_ACTORS_WRITE_ROT) || !(turner || (!controller && body && whole))))
        return 0;
    const uint64_t mover = controller_with(a->address, GAME_CCT_SET_VELOCITY_SLOT, GAME_CCT_SET_VELOCITY);
    if ((what & GAME_ACTOR_WRITE_VEL) &&
        (!(features & GAME_ACTORS_WRITE_VEL) || !((mover && game_has(GAME_CCT_SET_VELOCITY)) ||
                                                  (!controller && body && game_has(GAME_BODY_SET_VELOCITY)))))
        return 0;
    if ((what & GAME_ACTOR_WRITE_SHOWN) && (!(features & GAME_ACTORS_WRITE_SHOWN) || !game_actor_model(a->address)))
        return 0;
    return 1;
}

int game_actor_life_now(uint64_t actor, int32_t *life) {
    uint64_t vtable = 0;
    if (!actor || (actor & 7) || !game_peek(actor, &vtable, 8) || vtable != GAME_ACTOR_VTABLE) return 0;
    const uint64_t components = ptr_at(actor, GAME_ACTOR_COMPONENTS_AT);
    const uint64_t lc = components ? ptr_at(components, GAME_ACTOR_LIFE_COMPONENT_AT) : 0;
    const uint64_t at = lc ? ptr_at(lc, GAME_LIFE_CURRENT_AT) : 0;
    return at && game_peek_at(at, 8, life, 4);
}

/* the life, held to the maximum now, with a compare-and-swap as the game's own writes of it */
static int write_life(const WriteEntry *e) {
    const uint64_t lc = ptr_at(e->components, GAME_ACTOR_LIFE_COMPONENT_AT);
    const uint64_t at = lc ? ptr_at(lc, GAME_LIFE_CURRENT_AT) : 0, maxp = lc ? ptr_at(lc, GAME_LIFE_MAX_AT) : 0;
    int32_t max = 0;
    if (!lc || lc != e->life || !at || !maxp || !game_peek_at(maxp, 8, &max, 4) || max < 1) return 0;
    int32_t *p = (int32_t *)game_guest_at(at, 8, 4);
    if (!p || ((uintptr_t)p & 3)) return 0;
    const int32_t v = e->value < max ? e->value : max;
    int32_t old = __atomic_load_n(p, __ATOMIC_RELAXED);
    while (old != v && !__atomic_compare_exchange_n(p, &old, v, 1, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
    }
    HOS_WRITTEN(p, 4);
    return 1;
}

/* n floats below the caller's stack, as game_call's callers put what a function reads through a pointer: its address,
   or 0 */
static uint64_t below_stack(Ctx *c, const float *v, int n) {
    const uint64_t arg = (c->x[31] - 0x80) & ~0xfULL;
    float *p = (float *)hos_guest_range(arg, 64);
    if (!p || n > 16) return 0;
    memset(p, 0, 64);
    memcpy(p, v, sizeof *v * (size_t)n);
    HOS_WRITTEN(p, 64);
    return arg;
}

/* a rigid body's transform, set whole through its setter (it takes the body's lock): rot and pos by rows, 3x4 */
static int write_body(Ctx *c, uint64_t body, const float rot[9], const float pos[3]) {
    const float m[12] = {rot[0], rot[1], rot[2], pos[0], rot[3], rot[4], rot[5], pos[1], rot[6], rot[7], rot[8], pos[2]};
    const uint64_t arg = below_stack(c, m, 12);
    return arg && game_call(c, GAME_BODY_SET_TRANSFORM, arg, 2, (const uint64_t[]){body, arg}, NULL);
}

/* the actor's rotation and position now (its frame's copy, at the entry of its update), for a body's whole transform */
static int frame_transform(uint64_t actor, float rot[9], float pos[3]) {
    return game_peek_at(actor, GAME_ACTOR_ROT_AT, rot, 36) && is_rotation(rot) &&
           game_peek_at(actor, GAME_ACTOR_POS_AT, pos, 12) && finite_within(pos, 3, 1e6f);
}

/* the controller moved by its own method, called on this thread (the Debug tab's flight calls it so: host/hos_main.c);
   without one, the main rigid body's transform with the actor's rotation now */
static int write_pos(Ctx *c, const WriteEntry *e) {
    const uint64_t controller = game_actor_controller(e->actor);
    if (!c) return 0;
    if (controller) {
        const float v[4] = {e->pos[0], e->pos[1], e->pos[2], 0};
        const uint64_t arg = below_stack(c, v, 4);
        return arg && game_call(c, GAME_CCT_CHANGE_POSITION, arg, 2, (const uint64_t[]){controller, arg}, NULL);
    }
    const uint64_t body = game_actor_body(e->actor);
    float rot[9], pos[3];
    return body && frame_transform(e->actor, rot, pos) && write_body(c, body, rot, e->pos);
}

/* the controller's rotation method (OneShotCctChangeRotation's); without a controller, the body's transform */
static int write_rot(Ctx *c, const WriteEntry *e) {
    if (!c) return 0;
    const uint64_t turner = controller_with(e->actor, GAME_CCT_CHANGE_ROTATION_SLOT, GAME_CCT_CHANGE_ROTATION);
    if (turner) {
        const uint64_t arg = below_stack(c, e->rot, 9);
        return arg && game_call(c, GAME_CCT_CHANGE_ROTATION, arg, 2, (const uint64_t[]){turner, arg}, NULL);
    }
    if (game_actor_controller(e->actor)) return 0;   /* (a controller of another class: not set) */
    const uint64_t body = game_actor_body(e->actor);
    float rot[9], pos[3];
    if (!body || !frame_transform(e->actor, rot, pos)) return 0;
    if (e->what & GAME_ACTOR_WRITE_POS) memcpy(pos, e->pos, sizeof pos);   /* (moved in the same write: where it went) */
    return write_body(c, body, e->rot, pos);
}

/* the controller's velocity method (ExecutePhysicsCctSetLinearVelocityMps's), or the main rigid body's setter
   (OneShotPhysicsRigidBodySetVelocityMps's) for an actor without a controller */
static int write_vel(Ctx *c, const WriteEntry *e) {
    if (!c) return 0;
    const float v[4] = {e->vel[0], e->vel[1], e->vel[2], 0};
    const uint64_t mover = controller_with(e->actor, GAME_CCT_SET_VELOCITY_SLOT, GAME_CCT_SET_VELOCITY);
    if (mover) {
        const uint64_t arg = below_stack(c, v, 4);
        return arg && game_call(c, GAME_CCT_SET_VELOCITY, arg, 2, (const uint64_t[]){mover, arg}, NULL);
    }
    if (game_actor_controller(e->actor)) return 0;
    const uint64_t body = game_actor_body(e->actor);
    const uint64_t arg = body ? below_stack(c, v, 4) : 0;
    return arg && game_call(c, GAME_BODY_SET_VELOCITY, arg, 3, (const uint64_t[]){body, arg, 0}, NULL);
}

/* shown, as OneShotSetModelVisible sets it: the model controller's byte, and its change bit when it changed */
static int write_shown(const WriteEntry *e) {
    const uint64_t model = game_actor_model(e->actor);
    uint8_t *b = model ? (uint8_t *)game_guest_at(model, GAME_MODEL_SHOWN_AT, 1) : NULL;
    uint32_t *dirty = model ? (uint32_t *)game_guest_at(model, GAME_MODEL_DIRTY_AT, 4) : NULL;
    if (!b || !dirty || ((uintptr_t)dirty & 3)) return 0;
    const uint8_t v = e->shown ? 1 : 0;
    if (__atomic_load_n(b, __ATOMIC_RELAXED) == v) return 1;
    __atomic_store_n(b, v, __ATOMIC_RELAXED);
    __atomic_fetch_or(dirty, GAME_MODEL_DIRTY_SHOWN, __ATOMIC_RELEASE);
    HOS_WRITTEN(b, 1);
    HOS_WRITTEN(dirty, 4);
    return 1;
}

/* A complete internal hit record, passed synchronously to the game's registrar. Type 9 is the internal
   hit used by the life component itself; attribute 1, credited to a player (flag 1). This flag also means the
   registrar does not need a collision context (x1). No guest pointer to this stack record escapes the call.
   The life apply later in this actor's update performs the subtraction and normal death processing. */
static int write_damage(Ctx *c, const WriteEntry *e) {
    if (!c || c->x[31] < 0x80 || e->damage < 1 || e->damage > GAME_ACTOR_DAMAGE_MAX) return 0;
    const uint64_t lc = ptr_at(e->components, GAME_ACTOR_LIFE_COMPONENT_AT);
    const uint64_t source_components = ptr_at(e->damage_source, GAME_ACTOR_COMPONENTS_AT);
    const uint64_t source_life = ptr_at(source_components, GAME_ACTOR_LIFE_COMPONENT_AT);
    int32_t life = 0;
    uint64_t source_vtable = 0;
    char source_type[GAME_RULE_TYPE_NAME];
    if (!lc || lc != e->life || !e->damage_source ||
        !game_peek(e->damage_source, &source_vtable, 8) || source_vtable != GAME_ACTOR_VTABLE ||
        !game_life_type(source_life, source_type, sizeof source_type) || strcmp(source_type, "Player") ||
        !game_actor_life_now(e->actor, &life) || life < 1 ||
        ptr_at(lc, 0) != GAME_LIFE_VTABLE || ptr_at(lc, GAME_ACTOR_INTERNAL_DAMAGE_AT + 8) != e->actor ||
        !game_guest_at(lc, GAME_ACTOR_INTERNAL_DAMAGE_AT, 0x570)) return 0;
    const uint64_t arg = (c->x[31] - 0x80) & ~0xfULL;
    uint32_t *record = (uint32_t *)hos_guest_range(arg, 0x28);
    if (!record) return 0;
    memset(record, 0, 0x28);
    record[0] = (uint32_t)e->damage;
    record[5] = 9;
    record[8] = 1;
    record[9] = 1;
    HOS_WRITTEN(record, 0x28);
    return game_call(c, GAME_ACTOR_REGISTER_DAMAGE, arg, 3,
                     (const uint64_t[]){lc + GAME_ACTOR_INTERNAL_DAMAGE_AT, 0, arg}, NULL);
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
    for (; lo < t->n && t->e[lo].actor == actor; lo++) {
    const WriteEntry *e = &t->e[lo];
    uint32_t want = t->epoch << 2 | T_WAITING;
    if (e->ticket >= GAME_ACTOR_WRITES_MAX ||
        !__atomic_compare_exchange_n(&tickets[e->ticket], &want, t->epoch << 2 | T_TAKEN, 0, __ATOMIC_ACQ_REL,
                                     __ATOMIC_RELAXED))
        continue;
    /* (still the actor it was queued for: its class, and its components where they were. Another actor in a deleted
       one's memory has others: docs/dev/reference/actors.md) */
    uint64_t vtable = 0;
    int ok = game_peek(actor, &vtable, 8) && vtable == GAME_ACTOR_VTABLE &&
             ptr_at(actor, GAME_ACTOR_COMPONENTS_AT) == e->components;
    /* (each field the game's own way; the write is made when every field asked for was) */
    if (ok && (e->what & GAME_ACTOR_WRITE_LIFE)) ok = write_life(e);
    if (ok && (e->what & GAME_ACTOR_WRITE_POS)) ok = write_pos(c, e);
    if (ok && (e->what & GAME_ACTOR_WRITE_ROT)) ok = write_rot(c, e);
    if (ok && (e->what & GAME_ACTOR_WRITE_VEL)) ok = write_vel(c, e);
    if (ok && (e->what & GAME_ACTOR_WRITE_SHOWN)) ok = write_shown(e);
    if (ok && (e->what & GAME_ACTOR_WRITE_DAMAGE)) ok = write_damage(c, e);
    __atomic_store_n(&tickets[e->ticket], t->epoch << 2 | (ok ? T_MADE : T_DROPPED), __ATOMIC_RELEASE);
    }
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
        if ((s & 3) == T_TAKEN) continue; /* the worker still owns this ticket; never recycle it under a game_call */
        if ((s >> 2) == epoch && (s & 3) == T_WAITING) {
            if (++p->age < GAME_ACTOR_WRITE_FRAMES) continue;
            if (__atomic_compare_exchange_n(&tickets[i], &s, epoch << 2 | T_DROPPED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                static int told;
                if (!told++)
                    hos_log("actors: a write was not taken by its actor within %d frames (frozen out of range, or gone): "
                            "dropped", GAME_ACTOR_WRITE_FRAMES);
                writes_dropped++;
            }
            else if ((s & 3) == T_TAKEN) continue;
            else writes_made++;
        } else if ((s & 3) == T_DROPPED) writes_dropped++;
        else writes_made++;
        p->used = 0, npending--;
    }
    /* this frame's, each resolved to its actor now, and merged into a pending write of the same actor (the later field
       wins) */
    int queued = 0;
    for (int k = 0; k < n && w; k++) {
        /* (by its handle in the list, or, id 0, by the address host code holds: a GameActor there now) */
        const GameActor *a = w[k].id ? game_actors_find(w[k].id, w[k].generation) : NULL;
        uint64_t address = a ? a->address : 0, components = 0, life = 0, vtable = 0;
        if (!w[k].id && w[k].address && !(w[k].address & 7) && game_peek(w[k].address, &vtable, 8) &&
            vtable == GAME_ACTOR_VTABLE)
            address = w[k].address;
        if (!address || !w[k].what || (w[k].what & ~GAME_ACTOR_WRITE_ALL) ||
            !(components = ptr_at(address, GAME_ACTOR_COMPONENTS_AT)))
            continue;
        const GameActor *source = NULL;
        if ((w[k].what & GAME_ACTOR_WRITE_DAMAGE) &&
            (w[k].what != GAME_ACTOR_WRITE_DAMAGE || w[k].damage < 1 || w[k].damage > GAME_ACTOR_DAMAGE_MAX ||
             !w[k].id || !(source = game_actors_find(w[k].damage_source_id, w[k].damage_source_generation)) ||
             strcmp(source->type, "Player") ||
             !game_actor_can_write(w[k].id, w[k].generation, GAME_ACTOR_WRITE_DAMAGE))) continue;
        life = ptr_at(components, GAME_ACTOR_LIFE_COMPONENT_AT);
        int slot = -1, free_slot = -1;
        for (int i = 0; i < GAME_ACTOR_WRITES_MAX && slot < 0; i++) {
            if (pending[i].used && !((pending[i].e.what | w[k].what) & GAME_ACTOR_WRITE_DAMAGE) &&
                (pending[i].age < 0 || (__atomic_load_n(&tickets[i], __ATOMIC_ACQUIRE) & 3) == T_WAITING) &&
                pending[i].e.actor == address && pending[i].e.components == components) slot = i;
            else if (!pending[i].used && free_slot < 0) free_slot = i;
        }
        if (slot < 0) {
            if (free_slot < 0) continue;   /* (GAME_ACTOR_WRITES_MAX pending: the API limits a frame's writes below it) */
            slot = free_slot;
            memset(&pending[slot], 0, sizeof pending[slot]);
            pending[slot].used = 1, npending++;
            pending[slot].e.actor = address, pending[slot].e.components = components, pending[slot].e.life = life;
            pending[slot].e.ticket = (uint32_t)slot;
            pending[slot].age = -1;
        }
        WriteEntry *e = &pending[slot].e;
        if (w[k].what & GAME_ACTOR_WRITE_LIFE) e->what |= GAME_ACTOR_WRITE_LIFE, e->value = w[k].life;
        if (w[k].what & GAME_ACTOR_WRITE_DAMAGE)
            e->what |= GAME_ACTOR_WRITE_DAMAGE, e->damage = w[k].damage, e->damage_source = source->address;
        if (w[k].what & GAME_ACTOR_WRITE_POS) e->what |= GAME_ACTOR_WRITE_POS, memcpy(e->pos, w[k].pos, sizeof e->pos);
        if (w[k].what & GAME_ACTOR_WRITE_ROT) e->what |= GAME_ACTOR_WRITE_ROT, memcpy(e->rot, w[k].rot, sizeof e->rot);
        if (w[k].what & GAME_ACTOR_WRITE_VEL) e->what |= GAME_ACTOR_WRITE_VEL, memcpy(e->vel, w[k].vel, sizeof e->vel);
        if (w[k].what & GAME_ACTOR_WRITE_SHOWN) e->what |= GAME_ACTOR_WRITE_SHOWN, e->shown = w[k].shown ? 1 : 0;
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
        if (p->age >= 0 && (__atomic_load_n(&tickets[i], __ATOMIC_ACQUIRE) & 3) == T_TAKEN) continue;
        if (p->age < 0) {   /* (new: no site holds a table with this ticket in this epoch) */
            p->age = 0;
            __atomic_store_n(&tickets[i], epoch << 2 | T_WAITING, __ATOMIC_RELEASE);
        } else {            /* (handed on, unless a site took it since the look above) */
            uint32_t want = was << 2 | T_WAITING;
            if (!__atomic_compare_exchange_n(&tickets[i], &want, epoch << 2 | T_WAITING, 0, __ATOMIC_ACQ_REL,
                                             __ATOMIC_ACQUIRE)) {
                if ((want & 3) == T_TAKEN) continue;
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

/* ---- lights (actors.h): the lit actors, published for a few frames ---- */

/* the table the site reads (host/game/sites.def's HOS_TABLE line): NULL while nothing is lit */
const void *volatile hos_actor_lights_table;

typedef struct { uint64_t actor, components; } LightEntry;
typedef struct {
    uint32_t n, pad;
    LightEntry e[];
} LightTable;

static struct { LightEntry e; int frames; } lit[GAME_ACTOR_LIGHTS_MAX];
static int nlit, lights_dirty, lights_published;

int game_actor_can_light(uint32_t id, uint32_t generation) {
    const GameActor *a = game_actors_find(id, generation);
    uint64_t vtable = 0;
    if (!a || !(game_actors_features() & GAME_ACTORS_LIGHT) || !game_peek(a->address, &vtable, 8) ||
        vtable != GAME_ACTOR_VTABLE)
        return 0;
    const uint64_t components = ptr_at(a->address, GAME_ACTOR_COMPONENTS_AT);
    return components && ptr_at(components, GAME_ACTOR_SHOOTABLE_AT) != 0;
}

int game_actors_light(uint32_t id, uint32_t generation) {
    if (!game_actor_can_light(id, generation)) return 0;
    const GameActor *a = game_actors_find(id, generation);
    const uint64_t components = ptr_at(a->address, GAME_ACTOR_COMPONENTS_AT);
    int k = 0;
    while (k < nlit && !(lit[k].e.actor == a->address && lit[k].e.components == components)) k++;
    if (k == nlit) {
        if (nlit >= GAME_ACTOR_LIGHTS_MAX) return 0;
        lit[nlit].e.actor = a->address, lit[nlit].e.components = components;
        nlit++;
    }
    lit[k].frames = GAME_ACTOR_LIGHT_FRAMES + 1;   /* (this frame's age is taken by the frame below) */
    lights_dirty = 1;
    return 1;
}

static int by_light(const void *a, const void *b) {
    const uint64_t x = ((const LightEntry *)a)->actor, y = ((const LightEntry *)b)->actor;
    return x < y ? -1 : x > y;
}

void game_actors_lights_frame(void) {
    if (!nlit && !lights_published) return;
    int k = 0;
    for (int i = 0; i < nlit; i++)
        if (--lit[i].frames > 0) lit[k++] = lit[i];
        else lights_dirty = 1;
    nlit = k;
    if (!lights_dirty) return;
    if (!nlit) {
        if (lights_published && hos_table_publish("actors.lights", NULL)) lights_published = 0, lights_dirty = 0;
        return;
    }
    LightTable *t = (LightTable *)malloc(sizeof *t + sizeof(LightEntry) * (size_t)nlit);
    if (!t) return;   /* (out of memory: the table before stays, tried again next frame) */
    t->n = (uint32_t)nlit, t->pad = 0;
    for (int i = 0; i < nlit; i++) t->e[i] = lit[i].e;
    qsort(t->e, t->n, sizeof t->e[0], by_light);
    if (!hos_table_publish("actors.lights", t)) {
        free(t);
        return;
    }
    lights_published = 1, lights_dirty = 0;
}

uint32_t hos_actor_lights(Ctx *c, const void *table, uint64_t slot, uint32_t state) {
    (void)c;
    const LightTable *t = (const LightTable *)table;
    if (!t || !t->n || slot < GAME_QUERY_ANSWER_AT) return state;
    /* (the node's actor, as the query reads it: node +8 -> +8 -> +0x1f0; bounded reads) */
    uint64_t p = ptr_at(slot - GAME_QUERY_ANSWER_AT, 8);
    if (p) p = ptr_at(p, 8);
    const uint64_t actor = p ? ptr_at(p, GAME_QUERY_NODE_ACTOR_AT) : 0;
    if (!actor) return state;
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (t->e[mid].actor < actor) lo = mid + 1;
        else hi = mid;
    }
    /* (still the actor it was lit for: its components where they were) */
    if (lo >= t->n || t->e[lo].actor != actor || ptr_at(actor, GAME_ACTOR_COMPONENTS_AT) != t->e[lo].components)
        return state;
    return GAME_SHOOTABLE_LIT;
}
