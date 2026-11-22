/* The actor spawner (spawn.h): asked for on the main thread, made from Link's update.

   Taken from pull request #68 (co-op, by mooki): the request, take, drop, cancel, delete and placement are
   host/oot_coop_players.c's actor_ask, actor_take, request_cancel, actor_alive, actor_place and puppet_remove, and the
   gate is host/oot_coop.c's gate() with oot_coop_players.c's update(), with the same routines called in the same order
   with the same arguments. What changed: the calls go through game_call (host/game/game.h) and the reads and writes
   through game_peek_at and game_guest_at (host/game/flags.h), the host's one way for each; a slot stands for one
   asker's actor instead of a member's body; and an actor is placed once, when it is taken, not every frame.

   A slot's state is the hand-over between the two threads: the main thread owns a FREE or ENDED slot (fills its
   request, reads its outcome), Link's update owns a WANT, ASKED or MADE one; each side stores the next state with
   release after writing the fields, and the other reads it with acquire before reading them. A removal is a flag the
   main thread sets on a slot Link's update owns. Link's update runs on whichever worker updates Link this frame: one at
   a time (a flag tried, never waited for), and never at all while no slot is in use (one load). */
#include "../hos.h"
#include "spawn.h"
#include "flags.h"
#include "game.h"
#include "state.h"

#include <math.h>
#include <string.h>

/* the actor's fields (#68's A_*) */
enum { A_ID = 0x18, A_STATE = 0x2c, A_FILE = 0x260, A_POS2 = 0x2ec, A_ROT2 = 0x2f8, A_POS = 0x31c, A_ROT = 0x328, A_SIZE = 0x400 };
/* a slot's cells in guest memory (#68's B_*: the create's x1 points at B_NAME, x3 at B_REQUEST, x2 at B_PLACE) */
enum {
    B_NAME = 0x00, B_REQUEST = 0x08, B_OUTCOME = 0x10, B_PLACE = 0x20, B_MATCHER = 0xc0, B_TEXT = 0xd0, B_SIZE = 0x120,
    SCRATCH_MTX = 0x00, SCRATCH_SIZE = 0x40,
};
static const uint64_t game_fns[] = {GAME_SPAWN_CREATE_FN, GAME_SPAWN_TAKE_FN, GAME_SPAWN_DROP_FN, GAME_SPAWN_QUEUE_FIND_FN,
                                    GAME_SPAWN_REQUEST_FREE_FN, GAME_SPAWN_REQUEST_DELETE_FN, GAME_SPAWN_ACTOR_DELETE_FN,
                                    GAME_SPAWN_SET_MTX_FN};
/* scene changes in progress (#68's transition_flags, Bools, not saved) */
static const uint32_t transition_flags[] = {0x9a9506e7u, 0xf8633c7fu, 0xf96989b6u, 0xe19dfdd6u};

enum { S_FREE, S_WANT, S_ASKED, S_MADE, S_ENDED };   /* (a slot's state: FREE and ENDED the main thread's) */

typedef struct {
    int state;                     /* S_* (atomic) */
    int remove;                    /* the main thread asks for its removal (atomic) */
    char name[GAME_SPAWN_NAME];
    float pos[3], rot[9];
    int64_t want_ns, asked_ns;     /* when it was asked of the spawner; of the game */
    int64_t again_ns;              /* (main thread) its cells are not asked with again before this */
    uint64_t actor;
    uint32_t actor_id;
    GameSpawnWhy why;
} Slot;

static Slot spawn_slots[GAME_SPAWN_SLOTS];
static int busy;                   /* slots not free (atomic: the one load Link's update makes while there are none) */
static int played;                 /* game_spawn_play's (atomic) */
static volatile char worker_flag;  /* (one Link's update at a time) */

/* Link's update's own (under worker_flag) */
static uint64_t blocks, scratch;   /* the slots' cells and the placement's matrix, the host's block of the guest's system
                                      region (hos_sys_alloc: the game keeps their addresses over frames, never freed) */
static int storage_failed;
static int was_active;             /* the gate was open at an update since it last closed (#68's was_playing) */
static uint64_t clock_last;
static int clock_read;
static int64_t clock_at;           /* when the clock last ticked; 0 when not since it was first read or jumped */
static GameSpawnCounts counts;

unsigned game_spawn_features(void) {
    if (hos_game_is_mkw() || strcmp(hos_main_build_id, GAME_SPAWN_BUILD)) return 0;
    for (size_t i = 0; i < sizeof game_fns / sizeof game_fns[0]; i++)
        if (!game_has(game_fns[i])) return 0;
    return GAME_SPAWN_ON;
}

/* ---- reading and writing the game (bounded: a pointer the game holds is followed only inside the guest window) ---- */

static int rd_ok(uint64_t a, uint64_t n) { return game_guest_at(a, 0, (size_t)n) != NULL; }
static uint64_t rd64(uint64_t a) {
    uint64_t v = 0;
    return game_peek_at(a, 0, &v, 8) ? v : 0;
}
static uint32_t rd32(uint64_t a) {
    uint32_t v = 0;
    return game_peek_at(a, 0, &v, 4) ? v : 0;
}
static void wr(uint64_t a, const void *v, size_t n) {
    void *p = game_guest_at(a, 0, n);
    if (!p) return;
    memcpy(p, v, n);
    HOS_WRITTEN(p, n);
}
static void wr64(uint64_t a, uint64_t v) { wr(a, &v, 8); }
static void wr8(uint64_t a, uint8_t v) { wr(a, &v, 1); }

/* The text at a when all of it (at most cap - 1 bytes) is printable ASCII, else "" (#68's text_at) */
static const char *text_at(uint64_t a, char *out, size_t cap) {
    size_t i = 0;
    out[0] = 0;
    for (; i + 1 < cap; i++) {
        char ch;
        if (!game_peek_at(a, i, &ch, 1)) break;
        if (!ch) break;
        if (ch < 0x20 || ch > 0x7e) return out[0] = 0, out;
        out[i] = ch;
    }
    out[i] = 0;
    return out;
}

/* A call of the game's routine fn with x0.. args (nargs) and, below them on its stack, nstack words; its x0 */
static uint64_t call(Ctx *c, uint64_t fn, int nargs, const uint64_t *args, int nstack, const uint64_t *stack) {
    const uint64_t sp = (c->x[31] - 0x100) & ~0xfULL;   /* below what the hook's function holds under its stack pointer (#68) */
    for (int i = 0; i < nstack; i++) wr64(sp + 8u * (unsigned)i, stack[i]);
    uint64_t r = 0;
    return game_call(c, fn, sp, nargs, args, &r) ? r : 0;
}

/* ---- an actor asked for, taken, placed and removed (#68's actor_ask, actor_take, request_cancel, actor_alive,
   actor_place, puppet_remove) ---- */

/* Asks the game for the slot's actor file at its place. 1 when the game took the request */
static int actor_ask(Ctx *c, Slot *s, uint64_t b) {
    const uint64_t mgr = rd64(GAME_SPAWN_ACTOR_MGR);
    if (!mgr || !rd_ok(b, B_SIZE)) return 0;
    uint8_t zero[B_SIZE] = {0};
    wr(b, zero, B_SIZE);
    wr(b + B_TEXT, s->name, strlen(s->name) + 1);
    wr64(b + B_NAME, b + B_TEXT);
    const float one[3] = {1, 1, 1};
    wr(b + B_PLACE + 0x00, s->pos, 12);
    wr(b + B_PLACE + 0x0c, s->rot, 36);
    wr(b + B_PLACE + 0x30, one, 12);
    wr64(b + B_PLACE + 0x40, GAME_SPAWN_EMPTY_TEXT);
    wr8(b + B_PLACE + 0x98, 1);   /* (as the game's own node that makes an actor in play sets it) */
    const uint64_t x[8] = {mgr, b + B_NAME, b + B_PLACE, b + B_REQUEST, 1, 0, 0, 0};
    const uint64_t stack[3] = {0, b + B_OUTCOME, 0};
    const int taken = (int)(call(c, GAME_SPAWN_CREATE_FN, 8, x, 3, stack) & 1);
    const uint64_t request = rd64(b + B_REQUEST);
    counts.asked++;
    hos_log("spawn: asked the game for %s at %.2f %.2f %.2f: %s (outcome %u)", s->name, s->pos[0], s->pos[1], s->pos[2],
            taken && request ? "taken" : "refused", (unsigned)rd32(b + B_OUTCOME));
    return taken && request;
}

/* The actor is still the one made for the request and alive: its number and file name the ones noted at the take (a
   removed actor's memory may hold another), its state made (3) or in the map (4). Checked before every later access
   and before the delete: the address alone is never trusted. It is the engine's own stale-handle test (the model
   bind's execute f_829108c0 checks an actor link so: an id that must still match, and a state not 7 to 11, being torn
   down; #68's piece_at reads equipment links the same way), made on the actor itself, as the take (f_8038fbd0) hands
   over the actor and no link: the number noted at the take is the id, and only the two live states pass, which leaves
   the teardown's 7 to 11 out */
static int actor_alive(const Slot *s) {
    char n[GAME_SPAWN_NAME];
    const uint64_t a = s->actor;
    if (!a || !rd_ok(a, A_SIZE)) return 0;
    const uint32_t st = rd32(a + A_STATE);
    return (st == 3 || st == 4) && rd32(a + A_ID) == s->actor_id && !strcmp(text_at(rd64(a + A_FILE), n, sizeof n), s->name);
}

/* Cancels a request whose actor was not taken: out of the pending queue and freed, or its actor deleted */
static void request_cancel(Ctx *c, uint64_t b) {
    const uint64_t request = rd64(b + B_REQUEST), queue = rd64(rd64(GAME_SPAWN_ACTOR_SYS) + 0x458);
    if (!request || !rd_ok(request, 0x30)) return;
    wr64(b + B_MATCHER, GAME_SPAWN_MATCH_VTBL);
    wr64(b + B_MATCHER + 8, b + B_REQUEST);
    const uint64_t find[2] = {queue, b + B_MATCHER};
    const int pending = queue && (call(c, GAME_SPAWN_QUEUE_FIND_FN, 2, find, 0, NULL) & 1);
    const uint64_t end[2] = {request, 1};
    call(c, pending ? GAME_SPAWN_REQUEST_FREE_FN : GAME_SPAWN_REQUEST_DELETE_FN, 2, end, 0, NULL);
    wr64(b + B_REQUEST, 0);
}

enum { TAKE_FAILED = -1, TAKE_WAIT = 0, TAKE_MADE = 1 };

/* Follows a request: once the actor is made (state 3) it is taken, as the game's own askers take theirs */
static int actor_take(Ctx *c, Slot *s, uint64_t b, GameSpawnWhy *why) {
    const uint64_t request = rd64(b + B_REQUEST);
    if (!request || !rd_ok(request, 0x30)) return *why = GAME_SPAWN_WHY_FAILED, TAKE_FAILED;
    const uint32_t st = rd32(request) & 0xffff;
    if (st == 3) {
        const uint64_t k[3] = {request, 1, 0};
        const uint64_t a = call(c, GAME_SPAWN_TAKE_FN, 3, k, 0, NULL);
        wr64(b + B_REQUEST, 0);
        if (!rd_ok(a, A_SIZE)) return *why = GAME_SPAWN_WHY_FAILED, TAKE_FAILED;
        s->actor = a, s->actor_id = rd32(a + A_ID);
        return TAKE_MADE;
    }
    if (st == 4) {   /* the game gave the request up */
        const uint64_t k[1] = {request};
        call(c, GAME_SPAWN_DROP_FN, 1, k, 0, NULL);
        wr64(b + B_REQUEST, 0);
        return *why = GAME_SPAWN_WHY_GIVEN_UP, TAKE_FAILED;
    }
    if (st == 5 || st == 6) {
        request_cancel(c, b);
        return *why = GAME_SPAWN_WHY_FAILED, TAKE_FAILED;
    }
    return TAKE_WAIT;
}

static void actor_place(Ctx *c, const Slot *s) {
    float m[12];
    for (int r = 0; r < 3; r++) memcpy(m + 4 * r, s->rot + 3 * r, 12), m[4 * r + 3] = s->pos[r];
    wr(scratch + SCRATCH_MTX, m, sizeof m);
    const uint64_t k[3] = {s->actor, scratch + SCRATCH_MTX, 0};
    call(c, GAME_SPAWN_SET_MTX_FN, 3, k, 0, NULL);
    wr(s->actor + A_POS, s->pos, 12), wr(s->actor + A_ROT, s->rot, 36);
    wr(s->actor + A_POS2, s->pos, 12), wr(s->actor + A_ROT2, s->rot, 36);
}

static uint64_t block_of(const Slot *s) { return blocks + (uint64_t)B_SIZE * (uint64_t)(s - spawn_slots); }

static void end(Slot *s, GameSpawnWhy why) {
    s->why = why;
    __atomic_store_n(&s->state, S_ENDED, __ATOMIC_RELEASE);
}

/* Removes what was asked or made for the slot: nothing of it is left in the game (#68's puppet_remove) */
static void slot_remove(Ctx *c, Slot *s, GameSpawnWhy why) {
    const int st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
    if (st == S_WANT) {   /* (never asked of the game: nothing to undo) */
        end(s, GAME_SPAWN_WHY_CANCELLED);
    } else if (st == S_ASKED) {
        request_cancel(c, block_of(s));
        counts.failed++;
        hos_log("spawn: the request for %s is cancelled (%s)", s->name, why == GAME_SPAWN_WHY_CLOSED ? "play stopped" : "removed");
        end(s, why == GAME_SPAWN_WHY_CLOSED ? why : GAME_SPAWN_WHY_CANCELLED);
    } else if (st == S_MADE && actor_alive(s)) {
        const uint64_t k[2] = {s->actor, 0};
        call(c, GAME_SPAWN_ACTOR_DELETE_FN, 2, k, 0, NULL);
        if (why == GAME_SPAWN_WHY_CLOSED) counts.closed++;
        else counts.removed++;
        hos_log("spawn: %s is removed (%s)", s->name, why == GAME_SPAWN_WHY_CLOSED ? "play stopped" : "as asked");
        end(s, why);
    } else if (st == S_MADE) {
        counts.gone++;   /* the game removed it (its map went): no longer this file's to delete */
        end(s, GAME_SPAWN_WHY_GONE);
    }
}

/* One active update of a slot: asked, followed, taken and placed, or removed */
static void fail(Slot *s, GameSpawnWhy why) {
    counts.failed++;
    end(s, why);
}

/* A slot not asked of the game yet, at any update: its removal or its time up need no call (1: it ended) */
static int want_kept(Slot *s, int64_t now) {
    if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != S_WANT) return 0;
    if (__atomic_load_n(&s->remove, __ATOMIC_ACQUIRE)) {
        end(s, GAME_SPAWN_WHY_CANCELLED);
        return 1;
    }
    if (now - s->want_ns >= (int64_t)GAME_SPAWN_ASK_MS * 1000000) {
        fail(s, GAME_SPAWN_WHY_TIMEOUT);
        return 1;
    }
    return 0;
}

static void slot_step(Ctx *c, Slot *s, int64_t now) {
    if (__atomic_load_n(&s->remove, __ATOMIC_ACQUIRE)) {
        slot_remove(c, s, GAME_SPAWN_WHY_REMOVED);
        return;
    }
    if (want_kept(s, now)) return;
    int st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
    if (st == S_WANT) {
        if (!actor_ask(c, s, block_of(s))) {
            fail(s, GAME_SPAWN_WHY_REFUSED);
            return;
        }
        s->asked_ns = now;
        __atomic_store_n(&s->state, st = S_ASKED, __ATOMIC_RELEASE);
    }
    if (st == S_ASKED) {
        GameSpawnWhy why = GAME_SPAWN_WHY_NONE;
        const int r = actor_take(c, s, block_of(s), &why);
        if (r == TAKE_WAIT && now - s->asked_ns < (int64_t)GAME_SPAWN_ASK_MS * 1000000) return;
        if (r != TAKE_MADE) {
            if (r == TAKE_WAIT) request_cancel(c, block_of(s)), why = GAME_SPAWN_WHY_TIMEOUT;
            hos_log("spawn: %s was not made (%s)", s->name, r == TAKE_WAIT ? "not after 20 s" : "the game gave it up");
            fail(s, why);
            return;
        }
        counts.made++;
        hos_log("spawn: %s is made at %.2f %.2f %.2f (in %u ms)", s->name, s->pos[0], s->pos[1], s->pos[2],
                (unsigned)((now - s->asked_ns) / 1000000));
        if (!actor_alive(s)) {
            counts.gone++;
            end(s, GAME_SPAWN_WHY_GONE);
            return;
        }
        actor_place(c, s);   /* (once: at the take, as #68's first frame of a body) */
        __atomic_store_n(&s->state, S_MADE, __ATOMIC_RELEASE);
        return;
    }
    if (st == S_MADE && !actor_alive(s)) {   /* the game removed it: no longer this file's to delete */
        hos_log("spawn: %s is gone (the game removed it)", s->name);
        counts.gone++;
        end(s, GAME_SPAWN_WHY_GONE);
    }
}

/* ---- the gate (#68's) ---- */

GameSpawnGate game_spawn_gate(const GameSpawnGateIn *in) {
    const int scene = in->played && !in->loading && !in->moving && in->clock_seen;
    if (!scene) return GAME_SPAWN_CLOSED;
    if (in->clock_age_ms >= GAME_SPAWN_CLOCK_MS || in->event) return GAME_SPAWN_HELD;   /* (-1: nothing known, nothing done) */
    return GAME_SPAWN_ACTIVE;
}

static GameSpawnGate gate_now(int64_t now) {
    GameSpawnGateIn in = {.played = __atomic_load_n(&played, __ATOMIC_ACQUIRE)};
    const uint64_t mgr = game_flags_mgr();
    int64_t clock = 0;
    int v = 0;
    if (!mgr || !game_flag_number(mgr, GAME_FLAG_UINT, GAME_SPAWN_F_PLAY_CLOCK, &clock)) {
        clock_read = 0, clock_at = 0;   /* (no clock: as #68 with no entry, closed) */
        return GAME_SPAWN_CLOSED;
    }
    if (!clock_read) clock_read = 1, clock_last = (uint64_t)clock, clock_at = 0;
    else if ((uint64_t)clock != clock_last) {
        /* the clock counts seconds one by one; any other change is a save being loaded: closed until it ticks again */
        const int tick = (uint64_t)clock > clock_last && (uint64_t)clock - clock_last <= 5;
        clock_last = (uint64_t)clock;
        clock_at = tick ? now : 0;
    }
    in.loading = game_flag_bool(mgr, GAME_SPAWN_F_LOADING, &v) && v;
    for (int i = 0; i < 4; i++) in.moving |= (unsigned)(game_flag_bool(mgr, transition_flags[i], &v) && v) << i;
    in.clock_seen = clock_at != 0;
    in.clock_age_ms = clock_at ? (now - clock_at) / 1000000 : 0;
    const uint64_t events = rd64(rd64(GAME_EVENTMGR_SLOT));   /* (#68's event_read: +104 the event that plays now) */
    in.event = !events ? -1 : rd64(events + 104) != 0;
    return game_spawn_gate(&in);
}

void game_spawn_link_update(Ctx *c) {
    if (!__atomic_load_n(&busy, __ATOMIC_RELAXED)) return;   /* (nothing asked: one load, parity gate 5) */
    if (__atomic_test_and_set(&worker_flag, __ATOMIC_ACQUIRE)) return;   /* (another worker updates Link now) */
    const int64_t now = hos_now_ns();
    const GameSpawnGate g = gate_now(now);
    if (g != GAME_SPAWN_ACTIVE)   /* (what was never asked of the game ends without a call: removed, or its time up) */
        for (int i = 0; i < GAME_SPAWN_SLOTS; i++) want_kept(&spawn_slots[i], now);
    if (g == GAME_SPAWN_CLOSED) {
        if (was_active)   /* (a map change, a load, the title screen: nothing of it is left in the game, #68's remove_all) */
            for (int i = 0; i < GAME_SPAWN_SLOTS; i++) {
                const int st = __atomic_load_n(&spawn_slots[i].state, __ATOMIC_ACQUIRE);
                if (st == S_ASKED || st == S_MADE) slot_remove(c, &spawn_slots[i], GAME_SPAWN_WHY_CLOSED);
            }
        was_active = 0;
    } else if (g == GAME_SPAWN_ACTIVE) {
        was_active = 1;
        if (!blocks && !storage_failed) {
            blocks = hos_sys_alloc((uint64_t)B_SIZE * GAME_SPAWN_SLOTS + SCRATCH_SIZE, 16);
            if (!blocks) {
                storage_failed = 1;
                hos_log("spawn: the request cells could not be allocated: no actor is spawned this start");
            }
            scratch = blocks + (uint64_t)B_SIZE * GAME_SPAWN_SLOTS;
        }
        for (int i = 0; i < GAME_SPAWN_SLOTS; i++) {
            Slot *s = &spawn_slots[i];
            const int st = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
            if (st == S_FREE || st == S_ENDED) continue;
            if (storage_failed) {
                if (st == S_WANT) end(s, GAME_SPAWN_WHY_NO_MEMORY);
                continue;
            }
            slot_step(c, s, now);
        }
    }
    __atomic_clear(&worker_flag, __ATOMIC_RELEASE);
}

/* ---- the main thread's side ---- */

static int name_ok(const char *s) {
    size_t n = 0;
    for (; s[n]; n++)
        if (n >= GAME_SPAWN_NAME - 1 || !((s[n] >= 'a' && s[n] <= 'z') || (s[n] >= 'A' && s[n] <= 'Z') ||
                                           (s[n] >= '0' && s[n] <= '9') || s[n] == '_')) return 0;
    return n > 0;
}

int game_spawn_ask(const char *type, const float pos[3], const float rot[9]) {
    if (!game_spawn_features() || !type || !name_ok(type)) return 0;
    for (int i = 0; i < 12; i++)
        if (!isfinite(i < 3 ? pos[i] : rot[i - 3])) return 0;
    const int64_t now = hos_now_ns();
    for (int i = 0; i < GAME_SPAWN_SLOTS; i++) {
        Slot *s = &spawn_slots[i];
        if (__atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != S_FREE || now < s->again_ns) continue;
        memset(s->name, 0, sizeof s->name);
        memcpy(s->name, type, strlen(type));
        memcpy(s->pos, pos, sizeof s->pos), memcpy(s->rot, rot, sizeof s->rot);
        s->want_ns = now, s->asked_ns = 0, s->actor = 0, s->actor_id = 0, s->why = GAME_SPAWN_WHY_NONE;
        __atomic_store_n(&s->remove, 0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&busy, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&s->state, S_WANT, __ATOMIC_RELEASE);
        return i + 1;
    }
    return 0;
}

static Slot *slot_at(int slot) { return slot >= 1 && slot <= GAME_SPAWN_SLOTS ? &spawn_slots[slot - 1] : NULL; }

void game_spawn_remove(int slot) {
    Slot *s = slot_at(slot);
    if (s) __atomic_store_n(&s->remove, 1, __ATOMIC_RELEASE);
}

GameSpawnState game_spawn_poll(int slot, GameSpawnInfo *out) {
    Slot *s = slot_at(slot);
    GameSpawnInfo info = {GAME_SPAWN_NONE, GAME_SPAWN_WHY_NONE, 0, 0};
    const int st = s ? __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) : S_FREE;
    info.state = st == S_FREE ? GAME_SPAWN_NONE : st == S_MADE ? GAME_SPAWN_MADE : st == S_ENDED ? GAME_SPAWN_ENDED :
                 GAME_SPAWN_WAITING;
    if (st == S_MADE || st == S_ENDED) info.actor = s->actor, info.actor_id = s->actor_id;
    if (st == S_ENDED) info.why = s->why;
    if (out) *out = info;
    return info.state;
}

void game_spawn_release(int slot) {
    Slot *s = slot_at(slot);
    if (!s || __atomic_load_n(&s->state, __ATOMIC_ACQUIRE) != S_ENDED) return;
    s->again_ns = hos_now_ns() + (int64_t)GAME_SPAWN_AGAIN_MS * 1000000;
    __atomic_store_n(&s->state, S_FREE, __ATOMIC_RELEASE);
    __atomic_sub_fetch(&busy, 1, __ATOMIC_RELEASE);
}

void game_spawn_play(int on) { __atomic_store_n(&played, on != 0, __ATOMIC_RELEASE); }

int game_spawn_busy(void) { return __atomic_load_n(&busy, __ATOMIC_ACQUIRE); }

void game_spawn_counts(GameSpawnCounts *out) { *out = counts; }
