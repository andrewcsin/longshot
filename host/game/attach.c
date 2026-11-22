/* Attaching an actor to a bone of another (attach.h): asked for on the main thread, made at the child's own update.

   A slot's state is the hand-over between the threads, as host/game/spawn.c's: the main thread owns a FREE or ENDED slot
   (fills its ask, reads its outcome) and moves an ASKED or UNBINDING one only with a compare-and-swap; the child's update
   takes an ASKED or UNBINDING slot with a compare-and-swap to BUSY, makes the game's call, and stores MADE or ENDED with
   release. A detach is a flag the main thread sets; the frame turns it into a cancel (not made yet) or an UNBINDING slot
   (made). Each frame that has asks or clears, the main thread publishes one table of them, by child, for the site
   actors.bind (host/game/sites.def's HOS_TABLE line), a clear before a bind of the same child, so that attaching an actor
   again is its old bind cleared and the new one made in the same update.

   A slot's state word carries its generation, counted once more by each ask the slot takes, and each entry of a table
   names the generation it was published for: a child's update may still hold a table the frame has taken back (the site
   loaded it before), and the main thread may have cancelled, released and given the slot to another ask since. The
   update's compare-and-swap expects the entry's generation with the state, so an old entry takes nothing of a new ask. */
#include "../hos.h"
#include "attach.h"
#include "actors.h"
#include "flags.h"
#include "game.h"
#include "sites.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* a slot's cells in guest memory: the request the game reads, the parent's link, the bone's name */
enum { B_REQUEST = 0x00, B_LINK = 0xa0, B_BONE = 0xc0, B_SIZE = 0x100 };
/* the request's fields (attach.h has what each is) */
enum {
    R_HOLDER = 0x00, R_LINK = 0x08, R_EMPTY = 0x10, R_EMPTY_ACTOR = 0x18, R_EMPTY_ID = 0x20, R_EMPTY_FLAG = 0x24,
    R_BONE = 0x28, R_SET_BONE = 0x30, R_TYPE = 0x38, R_FLAG = 0x3c, R_SET_FLAG = 0x3d, R_OFFSET = 0x40, R_ROT = 0x70,
    R_TRANS = 0x7c, R_CHECK = 0x88, R_SCALE = 0x8c, R_SIZE = 0x90,
};
/* an actor link's fields */
enum { L_CLASS = 0x00, L_HANDLE = 0x08, L_ID = 0x10, L_FLAG = 0x14, L_SIZE = 0x18 };

static const uint64_t game_fns[] = {GAME_MODELBIND_SET_FN, GAME_MODELBIND_CLEAR_FN, GAME_LINK_SET_FN};

enum { S_FREE, S_ASKED, S_MADE, S_UNBINDING, S_BUSY, S_ENDED };   /* (FREE and ENDED the main thread's) */
enum { S_BITS = 8, S_MASK = (1u << S_BITS) - 1 };   /* (a state word: the generation above S_BITS, the S_* below) */

typedef struct {
    unsigned word;                /* (atomic) the slot's generation and its S_* state: first, kept by a new ask */
    int unbind;                   /* (main thread) a detach asked */
    GameAttachAsk ask;
    uint64_t components;          /* the child's at the ask (another actor in its memory has others) */
    uint64_t parent_handle;       /* (made) the parent's handle object and id, as the component keeps them */
    uint32_t parent_id;
    int waited;                   /* (main thread) frames an ask or a clear has waited */
    GameAttachWhy why;
} Slot;

static Slot bind_slots[GAME_ATTACH_SLOTS];
static int busy;                  /* slots not free (main thread) */
static uint64_t blocks;           /* the slots' cells (hos_sys_alloc: never freed) */
static int storage_failed, dirty, published;
static GameAttachCounts counts;   /* (made, cleared, refused: counted on the children's threads, atomically) */

static int state_of(const Slot *s) { return (int)(__atomic_load_n(&s->word, __ATOMIC_ACQUIRE) & S_MASK); }
/* (the holder of a slot, the main thread for a FREE or ENDED one and the child's update for a BUSY one: its next state, the
   generation kept) */
static void set_state(Slot *s, int to) {
    const unsigned w = __atomic_load_n(&s->word, __ATOMIC_RELAXED);
    __atomic_store_n(&s->word, (w & ~(unsigned)S_MASK) | (unsigned)to, __ATOMIC_RELEASE);
}
/* the slot from state from to state to, whatever its generation: 1 when it was in from */
static int cas_state(Slot *s, int from, int to) {
    unsigned w = __atomic_load_n(&s->word, __ATOMIC_ACQUIRE);
    while ((int)(w & S_MASK) == from)
        if (__atomic_compare_exchange_n(&s->word, &w, (w & ~(unsigned)S_MASK) | (unsigned)to, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            return 1;
    return 0;
}

/* the table the site reads: NULL while nothing is asked */
const void *volatile hos_actor_binds_table;
typedef struct { uint64_t actor, components; uint32_t slot, op, gen, pad; } BindEntry;   /* (op 0: a clear, 1: a bind; gen:
                                                                                         the slot's when published) */
typedef struct {
    uint32_t n, pad;
    BindEntry e[];
} BindTable;

unsigned game_attach_features(void) {
    if (hos_game_is_mkw() || strcmp(hos_main_build_id, GAME_ATTACH_BUILD) || !game_has(GAME_ACTOR_UPDATE)) return 0;
    for (size_t i = 0; i < sizeof game_fns / sizeof game_fns[0]; i++)
        if (!game_has(game_fns[i])) return 0;
    return GAME_ATTACH_ON;
}

/* ---- reading and writing the game (bounded) ---- */

static uint64_t ptr_at(uint64_t base, uint64_t off) {
    uint64_t p = 0;
    return game_peek_at(base, off, &p, 8) && !(p & 7) ? p : 0;
}
static uint32_t u32_at(uint64_t base, uint64_t off, uint32_t fallback) {
    uint32_t v = fallback;
    return game_peek_at(base, off, &v, 4) ? v : fallback;
}
static void wr(uint64_t a, const void *v, size_t n) {
    void *p = game_guest_at(a, 0, n);
    if (!p) return;
    memcpy(p, v, n);
    HOS_WRITTEN(p, n);
}
static void wr64(uint64_t a, uint64_t v) { wr(a, &v, 8); }
static void wr32(uint64_t a, uint32_t v) { wr(a, &v, 4); }
static void wr8(uint64_t a, uint8_t v) { wr(a, &v, 1); }

static int is_game_actor(uint64_t a) {
    uint64_t vtable = 0;
    return a && !(a & 7) && game_peek(a, &vtable, 8) && vtable == GAME_ACTOR_VTABLE;
}

/* the actor's ModelBind component, or 0 */
static uint64_t model_bind(uint64_t actor, uint64_t *components) {
    const uint64_t comps = ptr_at(actor, GAME_ACTOR_COMPONENTS_AT);
    const uint64_t mb = comps ? ptr_at(comps, GAME_MODELBIND_AT) : 0;
    uint64_t vtable = 0;
    if (components) *components = comps;
    return mb && game_peek(mb, &vtable, 8) && vtable == GAME_MODELBIND_VTABLE ? mb : 0;
}

/* The engine's stale-handle test, on the actor itself: its handle object names it and its id, and it is not torn down */
static int alive(uint64_t actor, uint32_t *id, uint64_t *handle) {
    if (!is_game_actor(actor)) return 0;
    const uint64_t h = ptr_at(actor, GAME_ACTOR_HANDLE_AT);
    const uint32_t n = u32_at(actor, GAME_ACTOR_ID_AT, 0xffffffffu), st = u32_at(actor, GAME_ACTOR_STATE_AT, 7);
    if (!h || n == 0xffffffffu || st - 7u < 5u || ptr_at(h, GAME_HANDLE_ACTOR_AT) != actor ||
        u32_at(h, GAME_HANDLE_ID_AT, 0xffffffffu) != n)
        return 0;
    if (id) *id = n;
    if (handle) *handle = h;
    return 1;
}

int game_attach_free(uint64_t child) {
    const uint64_t mb = game_attach_features() && alive(child, NULL, NULL) ? model_bind(child, NULL) : 0;
    return mb && u32_at(mb, GAME_MODELBIND_ID_AT, 0) == 0xffffffffu;
}

int game_attach_parent_ok(uint64_t parent) { return game_attach_features() && alive(parent, NULL, NULL); }

const char *game_attach_why_not(uint64_t child, char *buf, size_t cap) {
    if (!buf || !cap) return NULL;
    uint64_t comps = 0, mb = 0, vtable = 0;
    if (!game_attach_features()) snprintf(buf, cap, "this build has no model bind to make");
    else if (!alive(child, NULL, NULL)) snprintf(buf, cap, "it is not a live GameActor now");
    else if (!(comps = ptr_at(child, GAME_ACTOR_COMPONENTS_AT))) snprintf(buf, cap, "it has no components");
    else if (!(mb = ptr_at(comps, GAME_MODELBIND_AT))) snprintf(buf, cap, "it has no ModelBind component (its components' +0x18 is 0)");
    else if (!game_peek(mb, &vtable, 8) || vtable != GAME_MODELBIND_VTABLE)
        snprintf(buf, cap, "its components' +0x18 is not a ModelBind (class %#llx)", (unsigned long long)vtable);
    else if (u32_at(mb, GAME_MODELBIND_ID_AT, 0) != 0xffffffffu)
        snprintf(buf, cap, "its ModelBind is bound already (to the actor of id %u)", u32_at(mb, GAME_MODELBIND_ID_AT, 0));
    else return NULL;
    return buf;
}

int game_attach_bone_index(int slot) {
    const Slot *s = slot >= 1 && slot <= GAME_ATTACH_SLOTS ? &bind_slots[slot - 1] : NULL;
    if (!s || state_of(s) != S_MADE) return -2;
    const uint64_t mb = model_bind(s->ask.child, NULL);
    uint16_t bone = 0;
    if (!mb || !game_peek_at(mb, GAME_MODELBIND_BONE_AT, &bone, 2)) return -2;
    return bone == 0xffff ? -1 : bone;
}

/* ---- the child's update ---- */

/* A call of the game's routine fn with x0.. args, below what the site's function holds on its stack */
static int call(Ctx *c, uint64_t fn, int nargs, const uint64_t *args, uint64_t *ret) {
    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;
    return game_call(c, fn, sp, nargs, args, ret);
}

static void end(Slot *s, GameAttachWhy why) {
    s->why = why;
    set_state(s, S_ENDED);
}

/* the bind, as the game's action asks it (attach.h): the request in the slot's cells, then the game's bind */
static void make_bind(Ctx *c, Slot *s, uint64_t b) {
    uint64_t comps = 0;
    const uint64_t mb = model_bind(s->ask.child, &comps);
    if (!mb || comps != s->components) {
        __atomic_add_fetch(&counts.refused, 1, __ATOMIC_RELAXED);
        end(s, GAME_ATTACH_WHY_REFUSED);
        return;
    }
    if (u32_at(mb, GAME_MODELBIND_ID_AT, 0) != 0xffffffffu) {   /* (the game's own bind, or another's: it stands) */
        __atomic_add_fetch(&counts.refused, 1, __ATOMIC_RELAXED);
        end(s, GAME_ATTACH_WHY_BUSY);
        return;
    }
    uint32_t pid = 0;
    uint64_t ph = 0;
    if (!alive(s->ask.parent, &pid, &ph)) {
        __atomic_add_fetch(&counts.refused, 1, __ATOMIC_RELAXED);
        end(s, GAME_ATTACH_WHY_PARENT);
        return;
    }
    const uint64_t link_class = ptr_at(GAME_LINK_CLASS_SLOT, 0);
    uint8_t zero[B_SIZE];
    memset(zero, 0, sizeof zero);
    wr(b, zero, sizeof zero);
    /* the parent's link: empty (as the action's own empty one), then pointed at the parent by the engine's setter */
    if (link_class) wr64(b + B_LINK + L_CLASS, link_class + 0x10);
    wr32(b + B_LINK + L_ID, 0xffffffffu);
    uint64_t set = 0;
    if (!call(c, GAME_LINK_SET_FN, 3, (const uint64_t[]){b + B_LINK, s->ask.parent, 0}, &set) || !(set & 1) ||
        u32_at(b + B_LINK, L_ID, 0xffffffffu) != pid) {
        __atomic_add_fetch(&counts.refused, 1, __ATOMIC_RELAXED);
        end(s, GAME_ATTACH_WHY_PARENT);
        return;
    }
    const float nan = NAN;
    wr(b + B_BONE, s->ask.bone, strlen(s->ask.bone) + 1);
    wr64(b + B_REQUEST + R_HOLDER, 0);
    wr64(b + B_REQUEST + R_LINK, b + B_LINK);
    if (link_class) wr64(b + B_REQUEST + R_EMPTY, link_class + 0x10);
    wr64(b + B_REQUEST + R_EMPTY_ACTOR, 0);
    wr32(b + B_REQUEST + R_EMPTY_ID, 0xffffffffu);
    wr32(b + B_REQUEST + R_EMPTY_FLAG, 1);
    wr64(b + B_REQUEST + R_BONE, b + B_BONE);
    wr8(b + B_REQUEST + R_SET_BONE, 1);
    wr32(b + B_REQUEST + R_TYPE, s->ask.type);
    wr8(b + B_REQUEST + R_FLAG, 1), wr8(b + B_REQUEST + R_SET_FLAG, 1);
    wr(b + B_REQUEST + R_OFFSET, s->ask.offset, sizeof s->ask.offset);
    wr(b + B_REQUEST + R_ROT, &nan, 4), wr(b + B_REQUEST + R_TRANS, &nan, 4);
    wr8(b + B_REQUEST + R_CHECK, 1);
    wr(b + B_REQUEST + R_SCALE, &nan, 4);
    call(c, GAME_MODELBIND_SET_FN, 2, (const uint64_t[]){mb, b + B_REQUEST}, NULL);
    /* (made when the component keeps the parent now) */
    if (u32_at(mb, GAME_MODELBIND_ID_AT, 0xffffffffu) != pid || ptr_at(mb, GAME_MODELBIND_HANDLE_AT) != ph) {
        __atomic_add_fetch(&counts.refused, 1, __ATOMIC_RELAXED);
        end(s, GAME_ATTACH_WHY_REFUSED);
        return;
    }
    s->parent_id = pid, s->parent_handle = ph;
    __atomic_add_fetch(&counts.made, 1, __ATOMIC_RELAXED);
    set_state(s, S_MADE);
}

/* the clear, only while the component still names the parent this slot bound */
static void make_clear(Ctx *c, Slot *s) {
    uint64_t comps = 0;
    const uint64_t mb = model_bind(s->ask.child, &comps);
    if (!mb || comps != s->components || u32_at(mb, GAME_MODELBIND_ID_AT, 0xffffffffu) != s->parent_id ||
        ptr_at(mb, GAME_MODELBIND_HANDLE_AT) != s->parent_handle) {
        __atomic_add_fetch(&counts.replaced, 1, __ATOMIC_RELAXED);
        end(s, GAME_ATTACH_WHY_REPLACED);
        return;
    }
    call(c, GAME_MODELBIND_CLEAR_FN, 1, (const uint64_t[]){mb}, NULL);
    __atomic_add_fetch(&counts.cleared, 1, __ATOMIC_RELAXED);
    end(s, GAME_ATTACH_WHY_DETACHED);
}

void hos_actor_binds(Ctx *c, const void *table, uint64_t actor) {
    const BindTable *t = (const BindTable *)table;
    if (!t || !c) return;
    uint32_t lo = 0, hi = t->n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (t->e[mid].actor < actor) lo = mid + 1;
        else hi = mid;
    }
    /* (still the actor it was asked for: its class, and its components where they were) */
    if (lo >= t->n || t->e[lo].actor != actor || !is_game_actor(actor) ||
        ptr_at(actor, GAME_ACTOR_COMPONENTS_AT) != t->e[lo].components)
        return;
    for (uint32_t i = lo; i < t->n && t->e[i].actor == actor; i++) {   /* (its clears first, then its bind) */
        const BindEntry *e = &t->e[i];
        if (e->slot < 1 || e->slot > GAME_ATTACH_SLOTS) continue;
        Slot *s = &bind_slots[e->slot - 1];
        /* (the ask the entry was published for, in its state: not a later ask the slot took since) */
        unsigned want = e->gen << S_BITS | (e->op ? S_ASKED : S_UNBINDING);
        if (!__atomic_compare_exchange_n(&s->word, &want, e->gen << S_BITS | S_BUSY, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            continue;
        if (e->op) make_bind(c, s, blocks + (uint64_t)B_SIZE * (e->slot - 1));
        else make_clear(c, s);
    }
}

/* ---- the main thread's side ---- */

static int bone_ok(const char *s) {
    size_t n = 0;
    for (; s[n]; n++)
        if (n >= GAME_ATTACH_BONE - 1 || s[n] < 0x21 || s[n] > 0x7e) return 0;
    return n > 0;
}

int game_attach_bind(const GameAttachAsk *a) {
    if (!a || !game_attach_features() || !bone_ok(a->bone) || a->type > GAME_BIND_SCALE_TRANS ||
        a->type == GAME_BIND_MULTI_BONE || !is_game_actor(a->child) || !is_game_actor(a->parent) || a->child == a->parent)
        return 0;
    for (int k = 0; k < 12; k++)
        if (!isfinite(a->offset[k])) return 0;
    if (!blocks && !storage_failed) {
        blocks = hos_sys_alloc((uint64_t)B_SIZE * GAME_ATTACH_SLOTS, 16);
        if (!blocks) storage_failed = 1;
    }
    if (storage_failed) return 0;
    uint64_t comps = 0;
    if (!model_bind(a->child, &comps)) return 0;
    for (int i = 0; i < GAME_ATTACH_SLOTS; i++) {
        Slot *s = &bind_slots[i];
        const unsigned w = __atomic_load_n(&s->word, __ATOMIC_ACQUIRE);
        if ((w & S_MASK) != S_FREE) continue;
        /* (all but the word: a child's update holding an old table may read it meanwhile) */
        memset((char *)s + offsetof(Slot, unbind), 0, sizeof *s - offsetof(Slot, unbind));
        s->ask = *a;
        s->components = comps;
        busy++, dirty = 1;
        __atomic_store_n(&s->word, ((w >> S_BITS) + 1u) << S_BITS | S_ASKED, __ATOMIC_RELEASE);   /* (a new generation) */
        return i + 1;
    }
    return 0;
}

static Slot *slot_at(int slot) { return slot >= 1 && slot <= GAME_ATTACH_SLOTS ? &bind_slots[slot - 1] : NULL; }

void game_attach_unbind(int slot) {
    Slot *s = slot_at(slot);
    if (s && !s->unbind) s->unbind = 1, dirty = 1;
}

void game_attach_forget(int slot) {
    Slot *s = slot_at(slot);
    if (!s) return;
    for (;;) {   /* (a slot the child's update holds now ends on its own) */
        unsigned w = __atomic_load_n(&s->word, __ATOMIC_ACQUIRE);
        const int st = (int)(w & S_MASK);
        if (st == S_FREE || st == S_ENDED || st == S_BUSY) return;
        if (__atomic_compare_exchange_n(&s->word, &w, (w & ~(unsigned)S_MASK) | S_ENDED, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            s->why = GAME_ATTACH_WHY_GONE;
            dirty = 1;
            return;
        }
    }
}

GameAttachState game_attach_poll(int slot, GameAttachWhy *why) {
    Slot *s = slot_at(slot);
    const int st = s ? state_of(s) : S_FREE;
    if (why) *why = st == S_ENDED ? s->why : GAME_ATTACH_WHY_NONE;
    switch (st) {
    case S_ASKED: return GAME_ATTACH_ASKED;
    case S_MADE: return GAME_ATTACH_MADE;
    case S_UNBINDING: return GAME_ATTACH_UNBINDING;
    case S_BUSY: return s->unbind ? GAME_ATTACH_UNBINDING : GAME_ATTACH_ASKED;
    case S_ENDED: return GAME_ATTACH_ENDED;
    default: return GAME_ATTACH_NONE;
    }
}

void game_attach_release(int slot) {
    Slot *s = slot_at(slot);
    if (!s || state_of(s) != S_ENDED) return;
    set_state(s, S_FREE);
    busy--;
}

int game_attach_busy(void) { return busy; }

void game_attach_counts(GameAttachCounts *out) { *out = counts; }

static int moved(Slot *s, int from, int to, GameAttachWhy why) {
    if (!cas_state(s, from, to)) return 0;
    if (to == S_ENDED) s->why = why;
    s->waited = 0, dirty = 1;
    return 1;
}

static int by_child(const void *a, const void *b) {
    const BindEntry *x = (const BindEntry *)a, *y = (const BindEntry *)b;
    if (x->actor != y->actor) return x->actor < y->actor ? -1 : 1;
    return x->op != y->op ? (x->op < y->op ? -1 : 1) : (x->slot > y->slot) - (x->slot < y->slot);
}

void game_attach_frame(void) {
    if (!busy && !published) return;   /* (nothing attached or asked: one load) */
    int pending = 0;
    for (int i = 0; i < GAME_ATTACH_SLOTS; i++) {
        Slot *s = &bind_slots[i];
        const int st = state_of(s);
        if (st == S_ASKED && s->unbind) {
            moved(s, S_ASKED, S_ENDED, GAME_ATTACH_WHY_CANCELLED);
        } else if (st == S_MADE && s->unbind) {
            moved(s, S_MADE, S_UNBINDING, GAME_ATTACH_WHY_NONE);
        } else if (st == S_MADE) {
            /* (the game bound the child to something else since: its bind stands, this one is over) */
            const uint64_t mb = model_bind(s->ask.child, NULL);
            if (mb && (u32_at(mb, GAME_MODELBIND_ID_AT, 0xffffffffu) != s->parent_id ||
                       ptr_at(mb, GAME_MODELBIND_HANDLE_AT) != s->parent_handle) &&
                moved(s, S_MADE, S_ENDED, GAME_ATTACH_WHY_REPLACED))
                __atomic_add_fetch(&counts.replaced, 1, __ATOMIC_RELAXED);
        } else if ((st == S_ASKED || st == S_UNBINDING) && ++s->waited > GAME_ATTACH_ASK_FRAMES &&
                   moved(s, st, S_ENDED, GAME_ATTACH_WHY_TIMEOUT)) {
            __atomic_add_fetch(&counts.timeouts, 1, __ATOMIC_RELAXED);
            static int told;
            if (!told++)
                hos_log("attach: a bind or a clear was not taken by its actor within %d frames (frozen out of range, or "
                        "gone): given up", GAME_ATTACH_ASK_FRAMES);
        }
        const int now = state_of(s);
        pending += now == S_ASKED || now == S_UNBINDING;
        if (now != st) dirty = 1;
    }
    if (!dirty && (pending != 0) == (published != 0)) return;
    dirty = 0;
    if (!pending) {
        if (published && hos_table_publish("actors.binds", NULL)) published = 0;
        return;
    }
    BindTable *t = (BindTable *)malloc(sizeof *t + sizeof(BindEntry) * (size_t)pending);
    if (!t) {
        dirty = 1;   /* (out of memory: the table before stays, tried again next frame) */
        return;
    }
    t->n = 0, t->pad = 0;
    for (int i = 0; i < GAME_ATTACH_SLOTS && (int)t->n < pending; i++) {
        const unsigned w = __atomic_load_n(&bind_slots[i].word, __ATOMIC_ACQUIRE);
        const int st = (int)(w & S_MASK);
        if (st != S_ASKED && st != S_UNBINDING) continue;
        t->e[t->n++] = (BindEntry){bind_slots[i].ask.child, bind_slots[i].components, (uint32_t)i + 1, st == S_ASKED,
                                   w >> S_BITS, 0};
    }
    qsort(t->e, t->n, sizeof t->e[0], by_child);
    if (!hos_table_publish("actors.binds", t)) {
        free(t);
        dirty = 1;
        return;
    }
    published = 1;
}
