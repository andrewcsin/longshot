/* longshot/actors' spawn and remove (modapi/schema/actors.toml), over the actor spawner (host/game/spawn.h: the game's
   own create, take and delete from Link's update, taken from co-op's #68 by mooki). What the game gives and how sure it
   is: docs/dev/reference/actors.md#spawning.

   A spawn is checked at the call (its type, place and angles; the mod's limits), handed to the spawner as a slot, and
   kept here as the mod's: the Promise it returned, and the key once the actor service lists the made actor (the
   spawner knows the actor's address; the list's key is what a mod knows actors by). At each acquire phase, after the
   actors' poll (modrt_spawn_frame), what the game made of each is read: made and listed, its Promise settles with the
   key; ended (not made, removed, gone with its map, killed), its Promise settles with null if it had not, and its slot
   is freed. A mod's actors are its own: remove() takes only those, and everything it spawned or asked for is removed
   when it stops or reloads (modrt_spawn_mod_gone). The spawner removes what exists at a map change or a load itself,
   as #68 removes its bodies (spawn.h's gate). With nothing spawned, each frame is one load (parity gate 5).

   Co-op: an actor one player spawns in a room is a change to the world every member plays in, so it cannot be made in
   one game alone. spawn_route is the one place that knows it: in a room (modrt_coop_room) it refuses with
   NotAvailableError for now; when co-op lands (#68), that is where a spawn becomes one of its shared world's events. */
#include "modrt.h"
#include "modrt_internal.h"
#include "storage.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "game/actors.h"
#include "game/spawn.h"

#define SPAWN_PER_MOD 16            /* a mod's actors spawned or waiting at once */
#define SPAWN_RATE 8                /* actors.spawn calls a mod makes ... */
#define SPAWN_RATE_FRAMES 60        /* ... in this many frames (a second at 60) */
#define SPAWN_LIST_FRAMES 120       /* a made actor the actor service has not listed in this many frames: removed, null */
#define POSITION_LIMIT 1e6          /* metres (as actors.c's setPosition) */
#define ANGLE_LIMIT 3600.0          /* degrees (as setRotation) */
#define KEY_CAP 24

typedef struct {
    ModRt *mod;                 /* NULL once the mod is gone: its actor is being removed */
    int slot;                   /* the spawner's */
    lsapi_promise promise;      /* 0 once settled (or its mod gone) */
    int64_t made_frame;         /* the frame its slot was first seen made; -1 before */
    char key[KEY_CAP];          /* the actor service's key once listed; "" before */
    int removing;               /* asked to go (remove(), the mod gone) */
} Spawned;

static Spawned spawned[GAME_SPAWN_SLOTS];
static int nspawned;

static int holds(const ModRt *m) { return m && !m->stopped && (m->granted >> LSAPI_PERM_ACTORS_SPAWN & 1u); }

static void settle_null(Spawned *s) {
    if (s->promise) lsapi_resolve_actors_spawn(s->promise, (lsapi_json){"null", 4});
    s->promise = 0;
}

static void settle_key(Spawned *s) {
    char json[KEY_CAP + 2];
    const int n = snprintf(json, sizeof json, "\"%s\"", s->key);
    if (s->promise) lsapi_resolve_actors_spawn(s->promise, (lsapi_json){json, n > 0 ? (size_t)n : 0});
    s->promise = 0;
}

static void drop(int i) {
    game_spawn_release(spawned[i].slot);
    spawned[i] = spawned[--nspawned];
}

/* the listed actor at address made since the spawn (a key of the list's, into key), or 0 */
static int listed_key(uint64_t address, char *key) {
    for (int i = 0, n = game_actors_count(); i < n; i++) {
        const GameActor *a = game_actors_at(i);
        if (a && a->address == address) {
            snprintf(key, KEY_CAP, "%u.%u", a->id, a->generation);
            return 1;
        }
    }
    return 0;
}

void modrt_spawn_frame(void) {
    if (!nspawned) return;   /* (nothing spawned: one load) */
    lsapi_game_state gs;
    memset(&gs, 0, sizeof gs);
    lsapi_impl_game_state(NULL, &gs);
    /* (the gate's first input: a save is played, in play or held by a menu, a pause or an event; the title screen and a
       load close it, and the spawner removes what exists) */
    game_spawn_play((gs.mode == LSAPI_GAME_MODE_PLAY || gs.mode == LSAPI_GAME_MODE_PAUSED || gs.mode == LSAPI_GAME_MODE_MOVIE) &&
                    modstore_save_open());
    for (int i = 0; i < nspawned; i++) {
        Spawned *s = &spawned[i];
        if (s->mod && s->mod->stopped && !s->removing) game_spawn_remove(s->slot), s->removing = 1, s->promise = 0;
        GameSpawnInfo info;
        const GameSpawnState st = game_spawn_poll(s->slot, &info);
        if (st == GAME_SPAWN_ENDED || st == GAME_SPAWN_NONE) {
            settle_null(s);
            drop(i--);
            continue;
        }
        if (st != GAME_SPAWN_MADE || s->key[0] || s->removing) continue;
        if (s->made_frame < 0) s->made_frame = modrt_frame_no;
        if (listed_key(info.actor, s->key)) {
            settle_key(s);
        } else if (modrt_frame_no - s->made_frame >= SPAWN_LIST_FRAMES) {
            /* (made, but the game never updated it where the list sees its actors: not an actor a mod can know) */
            hos_log_at(MODRT_LOG_WARN, "mods: actors.spawn: an actor %s asked for was made but never listed: removed",
                       s->mod ? s->mod->id : "a gone mod");
            game_spawn_remove(s->slot), s->removing = 1;
            settle_null(s);
        }
    }
}

int modrt_spawn_listing(void) {
    for (int i = 0; i < nspawned; i++)
        if (spawned[i].mod && !spawned[i].key[0] && !spawned[i].removing) return 1;
    return 0;
}

void modrt_spawn_mod_gone(ModRt *m) {
    for (int i = 0; i < nspawned; i++)
        if (spawned[i].mod == m) {
            spawned[i].mod = NULL, spawned[i].promise = 0;   /* (its Promises go with it) */
            if (!spawned[i].removing) game_spawn_remove(spawned[i].slot), spawned[i].removing = 1;
        }
    for (int i = 0; i < 8; i++) m->spawn_asked[i] = 0;
}

/* ---- the calls ---- */

static int finite_within(double v, double limit) { return isfinite(v) && fabs(v) <= limit; }

/* Where a mod's spawn goes: this game's spawner, alone. In a co-op room (#68) a spawn changes the world every member
   plays in: refused for now, and this is where it becomes one of co-op's shared-world events when co-op lands (made in
   every member's game, through the same spawner). LSAPI_OK with the slot in *slot, or the error */
static lsapi_status spawn_route(lsapi_ctx *ctx, const char *type, const float pos[3], const float rot[9], int *slot) {
    if (modrt_coop_room()) {
        modrt_message(ctx, "in a co-op room, spawning becomes a shared-world event when co-op lands (#68): not available "
                      "yet");
        modrt_error_fields(ctx, "actors.spawn", NULL);
        return LSAPI_E_NOT_AVAILABLE;
    }
    *slot = game_spawn_ask(type, pos, rot);
    if (!*slot) {
        modrt_message(ctx, "the mods together have %d actors spawned or waiting, the most there may be", GAME_SPAWN_SLOTS);
        return LSAPI_E_LIMIT;
    }
    return LSAPI_OK;
}

lsapi_status lsapi_impl_actors_spawn(lsapi_ctx *ctx, const lsapi_actor_spawn *a, lsapi_promise promise) {
    ModRt *m = ctx->mod;
    if (!a->has_type || !a->has_position || !a->position.has_x || !a->position.has_y || !a->position.has_z) {
        modrt_message(ctx, "an actor to spawn is { type, position: { x, y, z }, rotation? }: type and position given");
        return LSAPI_E_ARGUMENT;
    }
    /* (a mod's own actor by its id, ":id": its game name, host/modapi/content.c) */
    char type[GAME_SPAWN_NAME];
    if (memchr(a->type.ptr, ':', a->type.len)) {
        if (!modrt_content_resolve(m->id, a->type.ptr, a->type.len, type, sizeof type)) {
            modrt_message(ctx, "\"%.*s\" is not an actor of this mod's content", (int)(a->type.len > 64 ? 64 : a->type.len),
                          a->type.ptr);
            return LSAPI_E_ARGUMENT;
        }
    } else if (a->type.len >= sizeof type) {
        modrt_message(ctx, "an actor's type is 1 to %d letters, digits and _", GAME_SPAWN_NAME - 1);
        return LSAPI_E_ARGUMENT;
    } else {
        memcpy(type, a->type.ptr, a->type.len), type[a->type.len] = 0;
    }
    size_t n = strlen(type);
    for (size_t i = 0; i < n; i++)
        if (!((type[i] >= 'a' && type[i] <= 'z') || (type[i] >= 'A' && type[i] <= 'Z') || (type[i] >= '0' && type[i] <= '9') ||
              type[i] == '_')) n = 0;
    if (!n || n >= GAME_SPAWN_NAME) {
        modrt_message(ctx, "an actor's type is 1 to %d letters, digits and _ (the game's own name of its actor file, as "
                      "Obj_Pot_Middle), or :id for the mod's own", GAME_SPAWN_NAME - 1);
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_actor_point *p = &a->position;
    if (!finite_within(p->x, POSITION_LIMIT) || !finite_within(p->y, POSITION_LIMIT) || !finite_within(p->z, POSITION_LIMIT)) {
        modrt_message(ctx, "a position is finite and within %.0f m of the origin on each axis", POSITION_LIMIT);
        return LSAPI_E_ARGUMENT;
    }
    const lsapi_actor_angles *r = &a->rotation;
    const double yaw = a->has_rotation && r->has_yaw ? r->yaw : 0, pitch = a->has_rotation && r->has_pitch ? r->pitch : 0,
                 roll = a->has_rotation && r->has_roll ? r->roll : 0;
    if (!finite_within(yaw, ANGLE_LIMIT) || !finite_within(pitch, ANGLE_LIMIT) || !finite_within(roll, ANGLE_LIMIT)) {
        modrt_message(ctx, "a rotation's angles are finite and within %.0f degrees", ANGLE_LIMIT);
        return LSAPI_E_ARGUMENT;
    }
    int mine = 0;
    for (int i = 0; i < nspawned; i++) mine += spawned[i].mod == m;
    if (mine >= SPAWN_PER_MOD) {
        modrt_message(ctx, "a mod has at most %d actors spawned or waiting at once (remove one first)", SPAWN_PER_MOD);
        return LSAPI_E_LIMIT;
    }
    const int64_t oldest = m->spawn_asked[m->spawn_next];   /* (the ring's oldest of the last SPAWN_RATE calls) */
    if (oldest && modrt_frame_no - oldest < SPAWN_RATE_FRAMES) {
        modrt_message(ctx, "a mod asks for at most %d actors in %d frames", SPAWN_RATE, SPAWN_RATE_FRAMES);
        return LSAPI_E_LIMIT;
    }
    /* outside play (the title screen, a load): nothing is asked, and the Promise settles with null at the next frame */
    lsapi_game_state gs;
    memset(&gs, 0, sizeof gs);
    lsapi_impl_game_state(ctx, &gs);
    const int played = gs.mode == LSAPI_GAME_MODE_PLAY || gs.mode == LSAPI_GAME_MODE_PAUSED || gs.mode == LSAPI_GAME_MODE_MOVIE;
    const float pos[3] = {(float)p->x, (float)p->y, (float)p->z};
    float rot[9];
    game_rotation_from_angles(yaw, pitch, roll, rot);
    int slot = 0;
    if (played) {
        const lsapi_status st = spawn_route(ctx, type, pos, rot, &slot);
        if (st != LSAPI_OK) return st;
    } else if (modrt_coop_room()) {
        return spawn_route(ctx, type, pos, rot, &slot);   /* (refused the same way outside play) */
    }
    m->spawn_asked[m->spawn_next] = modrt_frame_no ? modrt_frame_no : 1;
    m->spawn_next = (m->spawn_next + 1) % SPAWN_RATE;
    if (!slot) {
        lsapi_resolve_actors_spawn(promise, (lsapi_json){"null", 4});
        return LSAPI_OK;
    }
    spawned[nspawned++] = (Spawned){m, slot, promise, -1, "", 0};
    return LSAPI_OK;
}

lsapi_status lsapi_impl_actors_remove(lsapi_ctx *ctx, lsapi_str key, bool *out) {
    *out = false;
    for (int i = 0; i < nspawned; i++) {
        Spawned *s = &spawned[i];
        if (s->mod != ctx->mod || s->removing || !s->key[0] || strlen(s->key) != key.len || memcmp(s->key, key.ptr, key.len))
            continue;
        if (!holds(s->mod)) return LSAPI_OK;
        game_spawn_remove(s->slot), s->removing = 1;
        *out = true;
        return LSAPI_OK;
    }
    return LSAPI_OK;
}
