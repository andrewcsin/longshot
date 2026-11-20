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
#include "modrt_internal.h"

#include <stdio.h>
#include <string.h>

#include "game/actors.h"

static int holds(const ModRt *m, lsapi_permission p) { return !m->stopped && (m->granted >> p & 1u); }

/* an actor's key: its handle as text, "<slot>.<generation>" (the same for every snapshot and event of it) */
#define KEY_CAP 24
static lsapi_str key_of(const GameActor *a, char *buf) {
    const int n = snprintf(buf, KEY_CAP, "%u.%u", a->id, a->generation);
    return (lsapi_str){buf, n > 0 ? (size_t)n : 0};
}

/* a snapshot of one of the service's actors, its type pointing into the service's list (valid for the frame) and its key
   into key (KEY_CAP bytes) */
static void snapshot(const GameActor *a, lsapi_actor_info *out, char *key) {
    memset(out, 0, sizeof *out);
    out->actor = (lsapi_handle){a->id, a->generation, LSAPI_HANDLE_ACTOR};
    out->key = key_of(a, key);
    out->type = (lsapi_str){a->type, strlen(a->type)};
    if (a->have & GAME_ACTOR_POS) {
        out->has_position = true;
        out->position = (lsapi_vec3){a->pos[0], a->pos[1], a->pos[2]};
    }
    if (a->have & GAME_ACTOR_HAS_LIFE) out->has_life = true, out->life = a->life;
    if (a->have & GAME_ACTOR_HAS_MAX_LIFE) out->has_max_life = true, out->max_life = a->max_life;
    out->frame = modrt_frame_no;
}

static int str_is(const char *s, lsapi_str want) { return strlen(s) == want.len && !memcmp(s, want.ptr, want.len); }

/* a filter's fields, as an event's filter takes them: each given must equal the actor's */
static int type_is(const GameActor *a, const lsapi_actor_filter *filter) {
    char key[KEY_CAP];
    return (!filter->has_type || str_is(a->type, filter->type)) &&
           (!filter->has_key || (key_of(a, key), str_is(key, filter->key)));
}

lsapi_status lsapi_impl_actors_list(lsapi_ctx *ctx, const lsapi_actor_filter *filter, lsapi_actor_info_list *out) {
    (void)ctx;
    static lsapi_actor_info items[GAME_ACTORS_MAX];
    static char keys[GAME_ACTORS_MAX][KEY_CAP];
    size_t n = 0;
    for (int i = 0; i < game_actors_count() && n < GAME_ACTORS_MAX; i++) {
        const GameActor *a = game_actors_at(i);
        if (a && type_is(a, filter)) snapshot(a, &items[n], keys[n]), n++;
    }
    out->ptr = items, out->len = n;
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
    const lsapi_actor_event e = event_of(a);
    lsapi_fire_actors_removed(&e);
}
static void on_died(void *user, const GameActor *a) {
    (void)user;
    const lsapi_actor_event e = event_of(a);
    lsapi_fire_actors_died(&e);
}

void modrt_actors_frame(void) {
    int read = 0;
    for (int k = 0; k < modrt_nrunning; k++) read |= holds(modrt_running[k], LSAPI_PERM_ACTORS_READ);
    const int watch = read && (game_actors_features() & GAME_ACTORS_LIST);
    if (watch != game_actors_watching()) game_actors_watch(watch);
    if (!watch) return;
    /* (the poll reports removed first, then spawned, then died: the events' own order, actors.toml) */
    static const GameActorsSink sink = {on_spawned, on_removed, on_died};
    game_actors_poll(&sink, NULL, modrt_frame_no);
}
