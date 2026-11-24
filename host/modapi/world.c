/* longshot/world (Modding API spec 9): questions about the game's world itself. docs/dev/reference/world.md has where each
   one stands in the game.

     world.ray(from, to, options)      the game's own synchronous ray query (host/game/world.c), run at the call on the
     world.rayAll(from, to, options)   main thread under the physics world's lock, taken only when that never waits
                                       long: busy past a short wait (a physics step), null, as a load is. The options'
                                       kinds are the game's collision layers grouped (world.h GAME_LAYERS_*); `ignore`
                                       passes through an actor's collision group; a hit's actor is found by its body,
                                       for a mod that may read the actors (the list is kept only then). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "modrt_internal.h"
#include "game/actors.h"
#include "game/world.h"

#define RAY_FAR 1e6   /* (metres: a point beyond this from the origin is no place in the game's world) */

static int place(const lsapi_vec3 *v, float out[3]) {
    if (!isfinite(v->x) || !isfinite(v->y) || !isfinite(v->z) || fabs(v->x) > RAY_FAR || fabs(v->y) > RAY_FAR ||
        fabs(v->z) > RAY_FAR)
        return 0;
    out[0] = (float)v->x, out[1] = (float)v->y, out[2] = (float)v->z;
    return 1;
}

/* the request a call makes: its places, the kinds its options turn on (ground, objects, characters and water unless
   turned off; the player only when turned on), the actor it passes through */
static lsapi_status request(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, const lsapi_ray_options *o,
                            GameRayRequest *r) {
    memset(r, 0, sizeof *r);
    if (!place(from, r->from) || !place(to, r->to)) {
        modrt_message(ctx, "%s is a place in the world: each of x, y and z within 1,000,000 metres",
                      place(from, r->from) ? "to" : "from");
        return LSAPI_E_ARGUMENT;
    }
    const struct { bool has, on, def; int kind; } k[] = {
        {o->has_ground, o->ground, true, GAME_RAY_GROUND},        {o->has_objects, o->objects, true, GAME_RAY_OBJECT},
        {o->has_characters, o->characters, true, GAME_RAY_CHARACTER}, {o->has_player, o->player, false, GAME_RAY_PLAYER},
        {o->has_water, o->water, true, GAME_RAY_WATER},
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (k[i].has ? k[i].on : k[i].def) r->kinds |= 1u << k[i].kind;
    if (o->has_ignore) {   /* (an actor's key, "<slot>.<generation>": host/modapi/actors.c key_of) */
        char key[32];
        unsigned id = 0, generation = 0;
        char end;
        const size_t n = o->ignore.len < sizeof key - 1 ? o->ignore.len : sizeof key - 1;
        memcpy(key, o->ignore.ptr, n), key[n] = 0;
        const GameActor *a = sscanf(key, "%u.%u%c", &id, &generation, &end) == 2 ? game_actors_find(id, generation) : NULL;
        r->ignore = a ? a->address : 0;   /* (a key of no live actor: no actor) */
    }
    r->frame = (uint64_t)modrt_frame_no;
    return LSAPI_OK;
}

/* whether the mod may be told the actors it hit: it reads the actors (and so the list is kept) */
static int names_actors(const lsapi_ctx *ctx) {
    return ctx->mod && !ctx->mod->stopped && (ctx->mod->granted & LSAPI_PERM_BIT(LSAPI_PERM_ACTORS_READ)) &&
           game_actors_watching();
}

/* a hit as the API's; key: room for its actor's key, valid until the next call */
static void to_api(const GameRayHit *h, lsapi_ray_hit *out, char key[24]) {
    memset(out, 0, sizeof *out);
    out->hit = h->hit != 0;
    out->position = (lsapi_vec3){h->position[0], h->position[1], h->position[2]};
    out->distance = h->distance;
    if (!out->hit) return;
    out->has_normal = true;
    out->normal = (lsapi_vec3){h->normal[0], h->normal[1], h->normal[2]};
    if (h->kind >= 0 && h->kind < LSAPI_RAY_KIND_COUNT) out->has_kind = true, out->kind = (lsapi_ray_kind)h->kind;
    out->inside = h->inside != 0;
    if (h->actor_id) {
        const int n = snprintf(key, 24, "%u.%u", h->actor_id, h->actor_generation);
        out->has_actor_key = true;
        out->actor_key = (lsapi_str){key, n > 0 ? (size_t)n : 0};
    }
}

lsapi_status lsapi_impl_world_ray(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to,
                                  const lsapi_ray_options *options, bool *present, lsapi_ray_hit *out) {
    static char key[24];
    memset(out, 0, sizeof *out);
    *present = false;
    GameRayRequest r;
    const lsapi_status st = request(ctx, from, to, options, &r);
    if (st != LSAPI_OK) return st;
    GameRayHit h;
    const int n = game_world_cast(&r, &h, 1, names_actors(ctx));
    if (n < 0) return LSAPI_OK;   /* (null: no world to ask, or its lock busy) */
    if (n == 0) {   /* (a miss: the ray's end, the whole length) */
        memset(&h, 0, sizeof h);
        memcpy(h.position, r.to, sizeof h.position);
        const float d[3] = {r.to[0] - r.from[0], r.to[1] - r.from[1], r.to[2] - r.from[2]};
        h.distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        h.kind = -1;
    }
    to_api(&h, out, key);
    *present = true;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_world_ray_all(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to,
                                      const lsapi_ray_options *options, bool *present, lsapi_ray_hit_list *out) {
    static lsapi_ray_hit hits[GAME_RAY_ALL_MAX];
    static char keys[GAME_RAY_ALL_MAX][24];
    out->ptr = hits, out->len = 0;
    *present = false;
    GameRayRequest r;
    const lsapi_status st = request(ctx, from, to, options, &r);
    if (st != LSAPI_OK) return st;
    GameRayHit h[GAME_RAY_ALL_MAX];
    const int n = game_world_cast(&r, h, GAME_RAY_ALL_MAX, names_actors(ctx));
    if (n < 0) return LSAPI_OK;
    for (int i = 0; i < n; i++) to_api(&h[i], &hits[i], keys[i]);
    out->len = (size_t)n;
    *present = true;
    return LSAPI_OK;
}
