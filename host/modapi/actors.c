/* The module longshot/actors (modapi/schema/actors.toml): the game's live actors through the actor service
   (host/game/actors.h). What the game gives, and how sure each part is: docs/dev/reference/actors.md.

   While a running mod holds actors.read, the service watches (its site on) and is polled at the acquire phase after the
   items' events (loader.c, modrt_actors_frame): what it reports fires actors.removed, actors.spawned and actors.died, in
   that order, and its list is what list() and info() read for the rest of the frame. With no such mod nothing is watched
   and nothing is read (parity gate 5).

   A handle is the service's (slot, generation): the service never gives a slot's generation twice, so a handle of an
   actor that is gone stays stale (info() null, alive() false) whatever later takes its slot. Snapshots are copied out of
   the service's list into a frame's buffer the call's result points at (valid until the next call, as the bindings
   copy it into the script's own objects at once). */
#include "modrt.h"
#include "modrt_internal.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/actors.h"
#include "game/player.h"
#include "game/rules.h"

static lsapi_lift_state lift_state(int s);

static int holds(const ModRt *m, lsapi_permission p) { return !m->stopped && (m->granted >> p & 1u); }

/* an actor's key: its handle as text, "<slot>.<generation>" (the same for every snapshot and event of it) */
#define KEY_CAP 24
static lsapi_str key_of(const GameActor *a, char *buf) {
    const int n = snprintf(buf, KEY_CAP, "%u.%u", a->id, a->generation);
    return (lsapi_str){buf, n > 0 ? (size_t)n : 0};
}

/* a snapshot of one of the service's actors, its type and file pointing into the service's list (valid for the frame) and its key
   into key (KEY_CAP bytes) */
static void snapshot(const GameActor *a, lsapi_actor_info *out, char *key) {
    memset(out, 0, sizeof *out);
    out->actor = (lsapi_handle){a->id, a->generation, LSAPI_HANDLE_ACTOR};
    out->key = key_of(a, key);
    out->type = (lsapi_str){a->type, strlen(a->type)};
    out->file = (lsapi_str){a->file, strlen(a->file)};
    if (a->have & GAME_ACTOR_POS) {
        out->has_position = true;
        out->position = (lsapi_vec3){a->pos[0], a->pos[1], a->pos[2]};
    }
    if (a->have & GAME_ACTOR_HAS_LIFE) out->has_life = true, out->life = a->life;
    if (a->have & GAME_ACTOR_HAS_MAX_LIFE) out->has_max_life = true, out->max_life = a->max_life;
    if ((a->have & GAME_ACTOR_ROT) &&
        game_rotation_to_angles(a->rot, &out->rotation.yaw, &out->rotation.pitch, &out->rotation.roll))
        out->has_rotation = true;
    if (a->have & GAME_ACTOR_SCALE) out->has_scale = true, out->scale = (lsapi_vec3){a->scale[0], a->scale[1], a->scale[2]};
    if (a->have & GAME_ACTOR_VEL) {
        out->has_velocity = out->has_speed = true;
        out->velocity = (lsapi_vec3){a->vel[0], a->vel[1], a->vel[2]};
        out->speed = sqrt((double)a->vel[0] * a->vel[0] + (double)a->vel[1] * a->vel[1] + (double)a->vel[2] * a->vel[2]);
    }
    if (a->have & GAME_ACTOR_GROUND) out->has_on_ground = true, out->on_ground = a->on_ground != 0;
    if (a->have & GAME_ACTOR_SHOWN) out->has_visible = true, out->visible = a->shown != 0;
    if (a->have & GAME_ACTOR_LIFT) out->has_lift = true, out->lift = lift_state(a->lift);
    out->frame = modrt_frame_no;
}

/* ---- list(): the frame's snapshots, made once, and each query's answer, kept for the frame ----

   The snapshots of every actor are made at the first list() of a frame (or after a poll: modrt_actors_frame), into one
   array every mod's call reads. A query (lsapi_actor_query) is answered in C over it, before any script object is made:
   its type, prefix, file and key compared, its distance to `near` measured, the nearest sorted first and the rest cut at
   `limit`. The answer is kept for the frame by its query, so another call (of this mod or another) with the same fields
   is a lookup; its number (ctx->result_key) lets the adapter keep the frozen array it made of it for the frame, in each
   mod's runtime (bindings.c api_call_core): the same array again, nothing made. Runtimes do not share objects, so each
   mod makes its own array once a frame. */
#define QUERIES 16          /* answers kept a frame; the oldest is made again when more are asked */
#define QUERY_TEXT 128      /* a query's strings, together; a longer one is answered, never kept */

static lsapi_actor_info all[GAME_ACTORS_MAX];
static char all_keys[GAME_ACTORS_MAX][KEY_CAP];
static size_t nall;
static int64_t all_frame = -1;
static uint64_t all_poll, polls;   /* (the poll the snapshots are of; polls made) */
static uint64_t answers;           /* numbers given to answers (the adapter's key): never 0, never the same twice */

typedef struct {
    lsapi_actor_query q;    /* its strings point into text */
    char text[QUERY_TEXT];
    uint64_t number;        /* 0: empty */
    lsapi_actor_info *items;
    size_t n, cap;
} Answer;
static Answer kept[QUERIES];
static int next_kept;

static void snapshots(void) {
    if (all_frame == modrt_frame_no && all_poll == polls) return;
    all_frame = modrt_frame_no, all_poll = polls;
    nall = 0;
    for (int i = 0; i < game_actors_count() && nall < GAME_ACTORS_MAX; i++) {
        const GameActor *a = game_actors_at(i);
        if (a) snapshot(a, &all[nall], all_keys[nall]), nall++;
    }
    for (int k = 0; k < QUERIES; k++) kept[k].number = 0;   /* (answers of the last frame: made again) */
}

static int same_str(int has_a, lsapi_str a, int has_b, lsapi_str b) {
    return has_a == has_b && (!has_a || (a.len == b.len && (!a.len || !memcmp(a.ptr, b.ptr, a.len))));
}
static int same_query(const lsapi_actor_query *a, const lsapi_actor_query *b) {
    if (!same_str(a->has_type, a->type, b->has_type, b->type) ||
        !same_str(a->has_type_prefix, a->type_prefix, b->has_type_prefix, b->type_prefix) ||
        !same_str(a->has_file, a->file, b->has_file, b->file) ||
        !same_str(a->has_key, a->key, b->has_key, b->key) || a->has_near_ != b->has_near_ ||
        (a->has_nearest && a->nearest) != (b->has_nearest && b->nearest) || a->has_limit != b->has_limit ||
        (a->has_limit && a->limit != b->limit))
        return 0;
    if (!a->has_near_) return 1;
    const lsapi_actor_near *x = &a->near_, *y = &b->near_;
    return x->position.x == y->position.x && x->position.y == y->position.y && x->position.z == y->position.z &&
           x->within == y->within;
}

static double dist2(const lsapi_actor_info *a, const lsapi_actor_point *p) {
    const double dx = a->position.x - p->x, dy = a->position.y - p->y, dz = a->position.z - p->z;
    return dx * dx + dy * dy + dz * dz;
}
static int matches(const lsapi_actor_info *a, const lsapi_actor_query *q) {
    if (q->has_type && !(a->type.len == q->type.len && !memcmp(a->type.ptr, q->type.ptr, q->type.len))) return 0;
    if (q->has_type_prefix &&
        !(a->type.len >= q->type_prefix.len && !memcmp(a->type.ptr, q->type_prefix.ptr, q->type_prefix.len)))
        return 0;
    if (q->has_file && !(a->file.len == q->file.len && !memcmp(a->file.ptr, q->file.ptr, q->file.len))) return 0;
    if (q->has_key && !(a->key.len == q->key.len && !memcmp(a->key.ptr, q->key.ptr, q->key.len))) return 0;
    if (q->has_near_) {
        if (!a->has_position) return 0;
        if (dist2(a, &q->near_.position) > q->near_.within * q->near_.within) return 0;
    }
    return 1;
}

/* (nearest first: a heap's sift over (distance, index) pairs, the list's order where two are as near) */
typedef struct { double d; size_t i; } Near;
static int nearer(const Near *a, const Near *b) { return a->d < b->d || (a->d == b->d && a->i < b->i); }
static void sift(Near *h, size_t n, size_t at) {   /* (a max-heap by nearer: the farthest kept on top) */
    for (;;) {
        size_t big = at, l = 2 * at + 1, r = l + 1;
        if (l < n && nearer(&h[big], &h[l])) big = l;
        if (r < n && nearer(&h[big], &h[r])) big = r;
        if (big == at) return;
        const Near t = h[at];
        h[at] = h[big], h[big] = t, at = big;
    }
}

static lsapi_status checked(lsapi_ctx *ctx, const lsapi_actor_query *q) {
    if (q->has_near_) {
        const lsapi_actor_near *n = &q->near_;
        if (!n->has_position || !n->position.has_x || !n->position.has_y || !n->position.has_z || !n->has_within) {
            modrt_message(ctx, "near is { position: { x, y, z }, within }, every field given");
            return LSAPI_E_ARGUMENT;
        }
        if (!(n->within >= 0 && n->within <= 100000)) {
            modrt_message(ctx, "near.within is 0 to 100,000 metres, not %g", n->within);
            return LSAPI_E_ARGUMENT;
        }
    }
    if (q->has_nearest && q->nearest && !q->has_near_) {
        modrt_message(ctx, "nearest needs near: the point to be nearest to");
        return LSAPI_E_ARGUMENT;
    }
    if (q->has_limit && (q->limit < 1 || q->limit > GAME_ACTORS_MAX)) {
        modrt_message(ctx, "limit is 1 to %d, not %lld", GAME_ACTORS_MAX, (long long)q->limit);
        return LSAPI_E_ARGUMENT;
    }
    return LSAPI_OK;
}

/* the answer to q made into a (its items grown as needed): 0 when out of memory */
static int answer(Answer *a, const lsapi_actor_query *q) {
    const size_t limit = q->has_limit ? (size_t)q->limit : GAME_ACTORS_MAX;
    const int nearest = q->has_nearest && q->nearest;
    if (a->cap < (nall ? nall : 1)) {
        lsapi_actor_info *grown = (lsapi_actor_info *)realloc(a->items, sizeof *grown * (nall ? nall : 1));
        if (!grown) return 0;
        a->items = grown, a->cap = nall ? nall : 1;
    }
    a->n = 0;
    if (!nearest) {
        for (size_t i = 0; i < nall && a->n < limit; i++)
            if (matches(&all[i], q)) a->items[a->n++] = all[i];
        return 1;
    }
    /* the `limit` nearest: a heap of them, the farthest on top, then sorted */
    static Near heap[GAME_ACTORS_MAX];
    size_t n = 0;
    for (size_t i = 0; i < nall; i++) {
        if (!matches(&all[i], q)) continue;
        const Near e = {dist2(&all[i], &q->near_.position), i};
        if (n < limit) {   /* (up from the end to its place) */
            size_t at = n++;
            heap[at] = e;
            while (at && nearer(&heap[(at - 1) / 2], &heap[at])) {
                const Near t = heap[at];
                heap[at] = heap[(at - 1) / 2], heap[(at - 1) / 2] = t, at = (at - 1) / 2;
            }
        } else if (nearer(&e, &heap[0])) {
            heap[0] = e;
            sift(heap, n, 0);
        }
    }
    for (size_t end = n; end > 1; end--) {   /* (heapsort: the farthest moved to the end each step) */
        const Near t = heap[0];
        heap[0] = heap[end - 1], heap[end - 1] = t;
        sift(heap, end - 1, 0);
    }
    for (size_t k = 0; k < n; k++) a->items[a->n++] = all[heap[k].i];
    return 1;
}

/* q's strings copied into a's text, q kept: 0 when they do not fit (the answer is then not kept) */
static int keep_query(Answer *a, const lsapi_actor_query *q) {
    size_t used = 0;
    a->q = *q;
    lsapi_str *strs[4] = {&a->q.type, &a->q.type_prefix, &a->q.file, &a->q.key};
    const int has[4] = {q->has_type, q->has_type_prefix, q->has_file, q->has_key};
    for (int k = 0; k < 4; k++) {
        if (!has[k]) continue;
        if (strs[k]->len > sizeof a->text - used) return 0;
        if (strs[k]->len) memcpy(a->text + used, strs[k]->ptr, strs[k]->len);
        strs[k]->ptr = a->text + used;
        used += strs[k]->len;
    }
    return 1;
}

lsapi_status lsapi_impl_actors_list(lsapi_ctx *ctx, const lsapi_actor_query *q, lsapi_actor_info_list *out) {
    /* (longshot) a mod's actor by its id ("owner/name:id", ":id" its own), as its type or its file: its game name
       (host/modapi/content.c) */
    static char named[64], named_file[64];
    lsapi_actor_query by_name = *q;
    if (q->has_type && memchr(q->type.ptr, ':', q->type.len) &&
        modrt_content_resolve(ctx->mod->id, q->type.ptr, q->type.len, named, sizeof named))
        by_name.type = (lsapi_str){named, strlen(named)};
    if (q->has_file && memchr(q->file.ptr, ':', q->file.len) &&
        modrt_content_resolve(ctx->mod->id, q->file.ptr, q->file.len, named_file, sizeof named_file))
        by_name.file = (lsapi_str){named_file, strlen(named_file)};
    q = &by_name;
    const lsapi_status st = checked(ctx, q);
    if (st != LSAPI_OK) return st;
    snapshots();
    for (int k = 0; k < QUERIES; k++)
        if (kept[k].number && same_query(&kept[k].q, q)) {
            out->ptr = kept[k].items, out->len = kept[k].n;
            ctx->result_key = kept[k].number;
            return LSAPI_OK;
        }
    Answer *a = &kept[next_kept];
    next_kept = (next_kept + 1) % QUERIES;
    a->number = 0;
    if (!answer(a, q)) {
        modrt_message(ctx, "out of memory");
        return LSAPI_E_HOST;
    }
    out->ptr = a->items, out->len = a->n;
    if (keep_query(a, q)) a->number = ++answers, ctx->result_key = a->number;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_actors_info(lsapi_ctx *ctx, lsapi_handle actor, bool *present, lsapi_actor_info *out) {
    (void)ctx;
    static char key[KEY_CAP];
    const GameActor *a = game_actors_find(actor.id, actor.generation);
    *present = a != NULL;
    if (a) snapshot(a, out, key);
    return LSAPI_OK;
}

int modrt_actor_position(uint32_t id, uint32_t generation, double out[3]) {
    const GameActor *a = game_actors_find(id, generation);
    if (!a || !(a->have & GAME_ACTOR_POS)) return 0;
    for (int k = 0; k < 3; k++) out[k] = a->pos[k];
    return 1;
}

lsapi_status lsapi_impl_actors_alive(lsapi_ctx *ctx, lsapi_handle actor, bool *out) {
    (void)ctx;
    *out = game_actors_find(actor.id, actor.generation) != NULL;
    return LSAPI_OK;
}

/* ---- the events ---- */

static lsapi_actor_event event_of(const GameActor *a) {
    static char key[KEY_CAP];   /* (each event is fired before the next is made) */
    lsapi_actor_event e;
    memset(&e, 0, sizeof e);
    e.actor = (lsapi_handle){a->id, a->generation, LSAPI_HANDLE_ACTOR};
    e.key = key_of(a, key);
    e.type = (lsapi_str){a->type, strlen(a->type)};
    e.file = (lsapi_str){a->file, strlen(a->file)};
    e.frame = modrt_frame_no;
    return e;
}

/* (the service's sink: each fired at once, at the acquire phase, as the poll reports it) */
static void on_spawned(void *user, const GameActor *a) {
    (void)user;
    const lsapi_actor_event e = event_of(a);
    lsapi_fire_actors_spawned(&e);
}
static void on_removed(void *user, const GameActor *a) {
    (void)user;
    modrt_attach_actor_gone(a->id, a->generation, 0);   /* (an attachment of it, or to it: attach.c) */
    const lsapi_actor_event e = event_of(a);
    lsapi_fire_actors_removed(&e);
}
static void on_died(void *user, const GameActor *a) {
    (void)user;
    modrt_attach_actor_gone(a->id, a->generation, 1);
    const lsapi_actor_event e = event_of(a);
    lsapi_fire_actors_died(&e);
}

/* (the liftable component's state, GAME_LIFT_*, as a LiftState: set up is free, as the game's queries take it) */
static lsapi_lift_state lift_state(int s) {
    switch (s) {
    case GAME_LIFT_LIFTING: return LSAPI_LIFT_STATE_LIFTING;
    case GAME_LIFT_CARRIED: return LSAPI_LIFT_STATE_CARRIED;
    case GAME_LIFT_PUTTING_DOWN: return LSAPI_LIFT_STATE_PUTTING_DOWN;
    case GAME_LIFT_PUT_DOWN: return LSAPI_LIFT_STATE_PUT_DOWN;
    case GAME_LIFT_THROWN: return LSAPI_LIFT_STATE_THROWN;
    case GAME_LIFT_FELL: return LSAPI_LIFT_STATE_FELL;
    case GAME_LIFT_PUTTING_AWAY: return LSAPI_LIFT_STATE_PUTTING_AWAY;
    case GAME_LIFT_PUT_AWAY: return LSAPI_LIFT_STATE_PUT_AWAY;
    default: return LSAPI_LIFT_STATE_FREE;
    }
}
static lsapi_actor_lift_event lift_event_of(const GameActor *a) {
    static char key[KEY_CAP];
    lsapi_actor_lift_event e;
    memset(&e, 0, sizeof e);
    e.actor = (lsapi_handle){a->id, a->generation, LSAPI_HANDLE_ACTOR};
    e.key = key_of(a, key);
    e.type = (lsapi_str){a->type, strlen(a->type)};
    e.file = (lsapi_str){a->file, strlen(a->file)};
    e.lift = lift_state(a->lift);
    if (a->have & GAME_ACTOR_POS) e.has_position = true, e.position = (lsapi_vec3){a->pos[0], a->pos[1], a->pos[2]};
    e.frame = modrt_frame_no;
    return e;
}
static void on_lifted(void *user, const GameActor *a) {
    (void)user;
    const lsapi_actor_lift_event e = lift_event_of(a);
    lsapi_fire_actors_lifted(&e);
}
static void on_thrown(void *user, const GameActor *a) {
    (void)user;
    lsapi_actor_lift_event e = lift_event_of(a);
    if (a->thrown[0] || a->thrown[1] || a->thrown[2])   /* (all 0: not read) */
        e.has_velocity = true, e.velocity = (lsapi_vec3){a->thrown[0], a->thrown[1], a->thrown[2]};
    lsapi_fire_actors_thrown(&e);
}
static void on_dropped(void *user, const GameActor *a, int fell) {
    (void)user;
    lsapi_actor_lift_event e = lift_event_of(a);
    e.has_how = true, e.how = fell ? LSAPI_DROP_KIND_FELL : LSAPI_DROP_KIND_PUT;
    lsapi_fire_actors_dropped(&e);
}

/* (actors.damaged: a running mod with actors.read listens; then the rules' table notes every hit: host/game/rules.h) */
static int damage_listened(void) {
    for (int k = 0; k < modrt_nrunning; k++) {
        const ModRt *m = modrt_running[k];
        if (!holds(m, LSAPI_PERM_ACTORS_READ)) continue;
        for (int i = 0; i < m->nsubs; i++)
            if (m->subs[i].event == LSAPI_EVENT_ACTORS_DAMAGED && !JS_IsUndefined(m->subs[i].fn)) return 1;
    }
    return 0;
}

/* the hits noted since the last frame, each told as its actor in the list (one the list does not have is left out) */
static void fire_damage(void) {
    static GameDamage d[64];
    static char key[KEY_CAP];
    int n;
    while ((n = game_rules_damage_take(d, (int)(sizeof d / sizeof d[0]))) > 0) {
        for (int i = 0; i < n; i++) {
            const GameActor *a = game_actors_by_life(d[i].target);
            if (!a) continue;
            lsapi_actor_damage e;
            memset(&e, 0, sizeof e);
            e.actor = (lsapi_handle){a->id, a->generation, LSAPI_HANDLE_ACTOR};
            e.key = key_of(a, key);
            e.type = (lsapi_str){a->type, strlen(a->type)};
    e.file = (lsapi_str){a->file, strlen(a->file)};
            e.amount = d[i].hit, e.life = d[i].life;
            if (d[i].from == GAME_RULE_FROM_PLAYER || d[i].from == GAME_RULE_FROM_OTHER)
                e.has_source_kind = true,
                e.source_kind = d[i].from == GAME_RULE_FROM_PLAYER ? LSAPI_DAMAGE_SOURCE_KIND_PLAYER : LSAPI_DAMAGE_SOURCE_KIND_OTHER;
            e.frame = modrt_frame_no;
            lsapi_fire_actors_damaged(&e);
        }
        if (n < (int)(sizeof d / sizeof d[0])) break;
    }
}

void modrt_actors_frame(void) {
    int read = 0;
    for (int k = 0; k < modrt_nrunning; k++) read |= holds(modrt_running[k], LSAPI_PERM_ACTORS_READ);
    read |= modrt_spawn_listing();   /* (a spawned actor's key is the list's: spawn.c) */
    read |= modrt_attach_listing() | modrt_answer_listing();   /* (attachments end with their actors; hooks are asked
                                                                   about the listed ones: attach.c) */
    const int watch = read && (game_actors_features() & GAME_ACTORS_LIST);
    if (watch != game_actors_watching()) game_actors_watch(watch);
    const int damage = watch && (game_rules_features() & GAME_RULES_DAMAGE) && damage_listened();
    if (damage != game_rules_damage_watching()) game_rules_damage_watch(damage);   /* (0: tried again next frame) */
    if (!watch) return;
    /* (the poll reports removed first, then spawned, then died, then lifted, thrown and dropped: the events' own order,
       actors.toml); then the frame's hits, damaged */
    static const GameActorsSink sink = {on_spawned, on_removed, on_died, on_lifted, on_thrown, on_dropped};
    game_actors_poll(&sink, NULL, modrt_frame_no);
    polls++;   /* (list()'s snapshots are of this poll's list from now: snapshots) */
    if (game_rules_damage_watching()) fire_damage();
}

/* ---- writes (actors.write): setLife and setPosition ----

   Checked at the call (in play, the actor listed and able to take the write, the value in range), queued for the frame,
   and handed to the actor service after every update listener (modrt_actor_writes_flush, after the writes of
   game.flags.set and player.set), which publishes them for the actors' next updates: the game's own thread for each
   actor makes its write (host/game/actors.h). A later write of the same actor's field in the frame wins. A mod may queue
   WRITES_PER_MOD a frame, all mods together GAME_ACTOR_WRITES_MAX / 2 (the rest stay for writes still pending). */
#define WRITES_PER_MOD 64
#define WRITES_FRAME (GAME_ACTOR_WRITES_MAX / 2)
#define POSITION_LIMIT 1e6   /* metres: 1,000 km (the schema's doc) */

typedef struct {
    ModRt *mod;
    lsapi_permission perm;   /* what the write needs when it is made: actors.write, or state.write for Link's move */
    GameActorWrite w;
} QueuedWrite;
static QueuedWrite queued[WRITES_FRAME];
static int nqueued;

static int in_play(lsapi_ctx *ctx) {
    lsapi_game_state gs;
    memset(&gs, 0, sizeof gs);
    return lsapi_impl_game_state(ctx, &gs) == LSAPI_OK && gs.mode == LSAPI_GAME_MODE_PLAY;
}

/* the frame's write for this actor, merged into one queued before (the same mod's or another's), or a new one */
static lsapi_status queue_write_as(lsapi_ctx *ctx, lsapi_permission perm, const GameActorWrite *w) {
    int mine = 0;
    for (int i = 0; i < nqueued; i++) {
        mine += queued[i].mod == ctx->mod;
        if (queued[i].w.id == w->id && queued[i].w.generation == w->generation && queued[i].w.address == w->address &&
            queued[i].mod == ctx->mod && queued[i].perm == perm &&
            !((queued[i].w.what | w->what) & GAME_ACTOR_WRITE_DAMAGE)) {
            GameActorWrite *q = &queued[i].w;
            if (w->what & GAME_ACTOR_WRITE_LIFE) q->what |= GAME_ACTOR_WRITE_LIFE, q->life = w->life;
            if (w->what & GAME_ACTOR_WRITE_POS) q->what |= GAME_ACTOR_WRITE_POS, memcpy(q->pos, w->pos, sizeof q->pos);
            if (w->what & GAME_ACTOR_WRITE_ROT) q->what |= GAME_ACTOR_WRITE_ROT, memcpy(q->rot, w->rot, sizeof q->rot);
            if (w->what & GAME_ACTOR_WRITE_VEL) q->what |= GAME_ACTOR_WRITE_VEL, memcpy(q->vel, w->vel, sizeof q->vel);
            if (w->what & GAME_ACTOR_WRITE_SHOWN) q->what |= GAME_ACTOR_WRITE_SHOWN, q->shown = w->shown;
            return LSAPI_OK;
        }
    }
    if (mine >= WRITES_PER_MOD || nqueued >= WRITES_FRAME) {
        modrt_message(ctx, "a mod may write to %d actors a frame, and the mods together to %d", WRITES_PER_MOD, WRITES_FRAME);
        return LSAPI_E_LIMIT;
    }
    queued[nqueued].mod = ctx->mod;
    queued[nqueued].perm = perm;
    queued[nqueued].w = *w;
    nqueued++;
    return LSAPI_OK;
}

static lsapi_status queue_write(lsapi_ctx *ctx, lsapi_handle actor, const GameActorWrite *w) {
    (void)actor;   /* (w names it: id and generation) */
    return queue_write_as(ctx, LSAPI_PERM_ACTORS_WRITE, w);
}

lsapi_status lsapi_impl_actors_set_life(lsapi_ctx *ctx, lsapi_handle actor, int64_t life, bool *out) {
    *out = false;
    const GameActor *a = game_actors_find(actor.id, actor.generation);
    if (a && (a->have & GAME_ACTOR_HAS_MAX_LIFE) && (life < 1 || life > a->max_life)) {
        modrt_message(ctx, "an actor's life is 1 to its maxLife (%d), not %lld (0 is not set: a defeat is the game's)",
                      (int)a->max_life, (long long)life);
        return LSAPI_E_ARGUMENT;
    }
    if (!a || !in_play(ctx) || !game_actor_can_write(actor.id, actor.generation, GAME_ACTOR_WRITE_LIFE)) return LSAPI_OK;
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = actor.id, w.generation = actor.generation, w.what = GAME_ACTOR_WRITE_LIFE, w.life = (int32_t)life;
    const lsapi_status st = queue_write(ctx, actor, &w);
    *out = st == LSAPI_OK;
    return st;
}

lsapi_status lsapi_impl_actors_set_position(lsapi_ctx *ctx, lsapi_handle actor, const lsapi_vec3 *position, bool *out) {
    *out = false;
    const double v[3] = {position->x, position->y, position->z};
    for (int k = 0; k < 3; k++)
        if (!isfinite(v[k]) || fabs(v[k]) > POSITION_LIMIT) {
            modrt_message(ctx, "a position is finite and within %.0f m of the origin on each axis", POSITION_LIMIT);
            return LSAPI_E_ARGUMENT;
        }
    if (!game_actors_find(actor.id, actor.generation) || !in_play(ctx) ||
        !game_actor_can_write(actor.id, actor.generation, GAME_ACTOR_WRITE_POS))
        return LSAPI_OK;
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = actor.id, w.generation = actor.generation, w.what = GAME_ACTOR_WRITE_POS;
    for (int k = 0; k < 3; k++) w.pos[k] = (float)v[k];
    const lsapi_status st = queue_write(ctx, actor, &w);
    *out = st == LSAPI_OK;
    return st;
}

/* player.setPosition (state.write): Link's actor as the player service has it now, moved by his character controller's
   method at his next update, as setPosition moves any character (the site actors.write; host/game/actors.h). Not
   through the list: no actors.read is needed, and the write is queued by his address, checked a GameActor with his
   components when it is published and again when his update takes it */
lsapi_status lsapi_impl_player_set_position(lsapi_ctx *ctx, const lsapi_vec3 *position, bool *out) {
    *out = false;
    const double v[3] = {position->x, position->y, position->z};
    for (int k = 0; k < 3; k++)
        if (!isfinite(v[k]) || fabs(v[k]) > POSITION_LIMIT) {
            modrt_message(ctx, "a position is finite and within %.0f m of the origin on each axis", POSITION_LIMIT);
            return LSAPI_E_ARGUMENT;
        }
    const uint64_t link = game_player_actor();
    if (!link || !in_play(ctx) || !(game_actors_features() & GAME_ACTORS_WRITE_POS) || !game_actor_controller(link))
        return LSAPI_OK;
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.address = link, w.what = GAME_ACTOR_WRITE_POS;
    for (int k = 0; k < 3; k++) w.pos[k] = (float)v[k];
    const lsapi_status st = queue_write_as(ctx, LSAPI_PERM_STATE_WRITE, &w);
    *out = st == LSAPI_OK;
    return st;
}

/* (writes.c, a write of Link's life made: player.set's life, or game.flags.set of PlayerStatus.Life) the same value to
   his life component, at his next update, as setLife writes any actor's. The flag alone does not hold: the game copies
   his life component's value into PlayerStatus.Life each frame, so a write of the flag only was undone a frame later
   (the feature suite's first game run, 2026-11-20). Queued by his address under state.write, the permission the flag's
   write needed; dropped by the site when his life component is not where the actors' is (write_life) */
void modrt_actor_player_life(ModRt *mod, int64_t life) {
    const uint64_t link = game_player_actor();
    /* (the life component known: host/game/actors.c gives GAME_ACTORS_LIFE and GAME_ACTORS_WRITE_LIFE together) */
    if (!mod || !link || !(game_actors_features() & GAME_ACTORS_LIFE) || nqueued >= WRITES_FRAME) return;
    QueuedWrite *q = &queued[nqueued++];
    memset(q, 0, sizeof *q);
    q->mod = mod, q->perm = LSAPI_PERM_STATE_WRITE;
    q->w.address = link, q->w.what = GAME_ACTOR_WRITE_LIFE;
    q->w.life = life < 0 ? 0 : life > INT32_MAX ? INT32_MAX : (int32_t)life;
}

#define ANGLE_LIMIT 3600.0     /* degrees (the schema's doc) */
#define VELOCITY_LIMIT 100.0   /* metres a second on each axis */

/* the checks every write but setLife shares: in play, the actor listed and able to take it now; then queued */
static lsapi_status queue_checked(lsapi_ctx *ctx, lsapi_handle actor, const GameActorWrite *w, bool *out) {
    *out = false;
    if (!game_actors_find(actor.id, actor.generation) || !in_play(ctx) ||
        !game_actor_can_write(actor.id, actor.generation, w->what))
        return LSAPI_OK;
    const lsapi_status st = queue_write(ctx, actor, w);
    *out = st == LSAPI_OK;
    return st;
}

lsapi_status lsapi_impl_actors_damage(lsapi_ctx *ctx, lsapi_handle actor, int64_t amount, lsapi_handle source,
                                      bool *out) {
    *out = false;
    if (amount < 1 || amount > GAME_ACTOR_DAMAGE_MAX) {
        modrt_message(ctx, "damage is 1 to %d quarter hearts", GAME_ACTOR_DAMAGE_MAX);
        return LSAPI_E_ARGUMENT;
    }
    const GameActor *from = game_actors_find(source.id, source.generation);
    if (from && strcmp(from->type, "Player")) {
        modrt_message(ctx, "damage source is a Player actor");
        return LSAPI_E_ARGUMENT;
    }
    if (!from) return LSAPI_OK;
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = actor.id, w.generation = actor.generation;
    w.what = GAME_ACTOR_WRITE_DAMAGE, w.damage = (int32_t)amount;
    w.damage_source_id = source.id, w.damage_source_generation = source.generation;
    return queue_checked(ctx, actor, &w, out);
}

lsapi_status lsapi_impl_actors_set_rotation(lsapi_ctx *ctx, lsapi_handle actor, const lsapi_rotation *rotation, bool *out) {
    *out = false;
    const double v[3] = {rotation->yaw, rotation->pitch, rotation->roll};
    for (int k = 0; k < 3; k++)
        if (!isfinite(v[k]) || fabs(v[k]) > ANGLE_LIMIT) {
            modrt_message(ctx, "a rotation's angles are finite and within %.0f degrees", ANGLE_LIMIT);
            return LSAPI_E_ARGUMENT;
        }
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = actor.id, w.generation = actor.generation, w.what = GAME_ACTOR_WRITE_ROT;
    game_rotation_from_angles(v[0], v[1], v[2], w.rot);
    return queue_checked(ctx, actor, &w, out);
}

lsapi_status lsapi_impl_actors_set_velocity(lsapi_ctx *ctx, lsapi_handle actor, const lsapi_vec3 *velocity, bool *out) {
    *out = false;
    const double v[3] = {velocity->x, velocity->y, velocity->z};
    for (int k = 0; k < 3; k++)
        if (!isfinite(v[k]) || fabs(v[k]) > VELOCITY_LIMIT) {
            modrt_message(ctx, "a velocity is finite and within %.0f m/s on each axis", VELOCITY_LIMIT);
            return LSAPI_E_ARGUMENT;
        }
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = actor.id, w.generation = actor.generation, w.what = GAME_ACTOR_WRITE_VEL;
    for (int k = 0; k < 3; k++) w.vel[k] = (float)v[k];
    return queue_checked(ctx, actor, &w, out);
}

lsapi_status lsapi_impl_actors_set_visible(lsapi_ctx *ctx, lsapi_handle actor, bool visible, bool *out) {
    GameActorWrite w;
    memset(&w, 0, sizeof w);
    w.id = actor.id, w.generation = actor.generation, w.what = GAME_ACTOR_WRITE_SHOWN, w.shown = visible ? 1 : 0;
    return queue_checked(ctx, actor, &w, out);
}

/* actors.light (actors.write): checked at the call (in play, listed, a Shootable component), queued for the frame and
   handed to the actor service with the writes, which tells the bomb's tree it is lit for a few frames (the site
   actors.lights; host/game/actors.h) */
static struct { ModRt *mod; lsapi_handle actor; } lights[GAME_ACTOR_LIGHTS_MAX];
static int nlights;

lsapi_status lsapi_impl_actors_light(lsapi_ctx *ctx, lsapi_handle actor, bool *out) {
    *out = false;
    if (!in_play(ctx) || !game_actor_can_light(actor.id, actor.generation)) return LSAPI_OK;
    for (int i = 0; i < nlights; i++)
        if (lights[i].actor.id == actor.id && lights[i].actor.generation == actor.generation) return *out = true, LSAPI_OK;
    if (nlights >= GAME_ACTOR_LIGHTS_MAX) return LSAPI_OK;
    lights[nlights].mod = ctx->mod, lights[nlights].actor = actor;
    nlights++;
    *out = true;
    return LSAPI_OK;
}

void modrt_actor_writes_flush(void) {
    for (int i = 0; i < nlights; i++)
        if (!lights[i].mod->stopped && holds(lights[i].mod, LSAPI_PERM_ACTORS_WRITE))
            game_actors_light(lights[i].actor.id, lights[i].actor.generation);
    nlights = 0;
    game_actors_lights_frame();   /* (nothing lit: nothing done) */
    static GameActorWrite w[WRITES_FRAME];
    int n = 0;
    for (int i = 0; i < nqueued; i++)
        if (!queued[i].mod->stopped && holds(queued[i].mod, queued[i].perm)) w[n++] = queued[i].w;
    nqueued = 0;
    static int told;
    if (n && !told++) hos_log_at(MODRT_LOG_INFO, "script runtime: a mod wrote to an actor: made at the "
                                 "actor's next update");
    game_actors_writes(w, n);   /* (n 0 with nothing pending: nothing done) */
}

void modrt_actor_writes_mod_gone(ModRt *m) {
    int j = 0;
    for (int i = 0; i < nlights; i++)
        if (lights[i].mod != m) lights[j++] = lights[i];
    nlights = j;
    int k = 0;
    for (int i = 0; i < nqueued; i++)
        if (queued[i].mod != m) queued[k++] = queued[i];
    nqueued = k;
}
