/* longshot/world (Modding API spec 9): questions about the game's world itself. docs/dev/reference/world.md has where each
   one stands in the game.

     world.ray(from, to, options)      the game's own synchronous ray query (host/game/world.c), run at the call on the
     world.rayAll(from, to, options)   main thread under the physics world's lock, taken only when that never waits
                                       long: busy past a short wait (a physics step), null, as a load is. The options'
                                       kinds are the game's collision layers grouped (world.h GAME_LAYERS_*); `ignore`
                                       passes through an actor's collision group; a hit's actor is found by its body,
                                       for a mod that may read the actors (the list is kept only then).
     world.sphereCast, capsuleCast,    the game's own shape query (game_world_shape_cast), swept from one place to
     boxCast (and each one's All),     another or put at one, with the rays' options, lock and actors; every hit from
     overlapSphere, overlapCapsule,    the one query.
     overlapBox */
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

/* the kinds the options turn on (ground, objects, characters and water unless turned off; the player only when turned
   on) and the actor passed through */
static void choose(const lsapi_ray_options *o, unsigned *kinds, uint64_t *ignore) {
    const struct { bool has, on, def; int kind; } k[] = {
        {o->has_ground, o->ground, true, GAME_RAY_GROUND},        {o->has_objects, o->objects, true, GAME_RAY_OBJECT},
        {o->has_characters, o->characters, true, GAME_RAY_CHARACTER}, {o->has_player, o->player, false, GAME_RAY_PLAYER},
        {o->has_water, o->water, true, GAME_RAY_WATER},
    };
    *kinds = 0, *ignore = 0;
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (k[i].has ? k[i].on : k[i].def) *kinds |= 1u << k[i].kind;
    if (o->has_ignore) {   /* (an actor's key, "<slot>.<generation>": host/modapi/actors.c key_of) */
        char key[32];
        unsigned id = 0, generation = 0;
        char end;
        const size_t n = o->ignore.len < sizeof key - 1 ? o->ignore.len : sizeof key - 1;
        memcpy(key, o->ignore.ptr, n), key[n] = 0;
        const GameActor *a = sscanf(key, "%u.%u%c", &id, &generation, &end) == 2 ? game_actors_find(id, generation) : NULL;
        *ignore = a ? a->address : 0;   /* (a key of no live actor: no actor) */
    }
}

/* the request a call makes: its places, its options' kinds and actor */
static lsapi_status request(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, const lsapi_ray_options *o,
                            GameRayRequest *r) {
    memset(r, 0, sizeof *r);
    if (!place(from, r->from) || !place(to, r->to)) {
        modrt_message(ctx, "%s is a place in the world: each of x, y and z within 1,000,000 metres",
                      place(from, r->from) ? "to" : "from");
        return LSAPI_E_ARGUMENT;
    }
    choose(o, &r->kinds, &r->ignore);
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

/* ---- shapes: world.sphereCast and the rest (game_world_shape_cast) ---- */

#define SHAPE_SIZE_MAX 50.0       /* (metres: a radius, a half extent) */
#define CAPSULE_HEIGHT_MAX 100.0

static int size_ok(double v, double max) {
    return isfinite(v) && v > 0 && v <= max;
}

/* the request a shape call makes: its shape (radius, height: a capsule's whole height; half: a box's), its places (to
   NULL: an overlap at from), its options' kinds and actor */
static lsapi_status shape_request(lsapi_ctx *ctx, int shape, const lsapi_vec3 *from, const lsapi_vec3 *to, double radius,
                                  double height, const lsapi_vec3 *half, const lsapi_ray_options *o, GameShapeRequest *r) {
    memset(r, 0, sizeof *r);
    r->shape = shape;
    if (!place(from, r->from) || (to && !place(to, r->to))) {
        modrt_message(ctx, "%s is a place in the world: each of x, y and z within 1,000,000 metres",
                      !to ? "center" : place(from, r->from) ? "to" : "from");
        return LSAPI_E_ARGUMENT;
    }
    if (!to) r->overlap = 1, memcpy(r->to, r->from, sizeof r->to);
    if (shape == GAME_SHAPE_BOX) {
        if (!size_ok(half->x, SHAPE_SIZE_MAX) || !size_ok(half->y, SHAPE_SIZE_MAX) || !size_ok(half->z, SHAPE_SIZE_MAX)) {
            modrt_message(ctx, "halfExtents is half a box's size along each axis: each more than 0 and at most 50 metres");
            return LSAPI_E_ARGUMENT;
        }
        r->half[0] = (float)half->x, r->half[1] = (float)half->y, r->half[2] = (float)half->z;
    } else {
        if (!size_ok(radius, SHAPE_SIZE_MAX)) {
            modrt_message(ctx, "radius is more than 0 and at most 50 metres");
            return LSAPI_E_ARGUMENT;
        }
        r->radius = (float)radius;
        if (shape == GAME_SHAPE_CAPSULE) {
            if (!isfinite(height) || height < 0 || height > CAPSULE_HEIGHT_MAX) {
                modrt_message(ctx, "height is a capsule's whole height: 0 to 100 metres");
                return LSAPI_E_ARGUMENT;
            }
            r->half_height = height / 2 > radius ? (float)(height / 2 - radius) : 0;   /* (twice the radius or less: a sphere) */
        }
    }
    choose(o, &r->kinds, &r->ignore);
    r->frame = (uint64_t)modrt_frame_no;
    return LSAPI_OK;
}

static void shape_to_api(const GameRayHit *h, lsapi_shape_hit *out, char key[24]) {
    memset(out, 0, sizeof *out);
    out->hit = h->hit != 0;
    out->position = (lsapi_vec3){h->position[0], h->position[1], h->position[2]};
    out->center = (lsapi_vec3){h->center[0], h->center[1], h->center[2]};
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

/* the nearest hit of a sweep (a miss: its end) */
static lsapi_status shape_one(lsapi_ctx *ctx, const GameShapeRequest *r, bool *present, lsapi_shape_hit *out) {
    static char key[24];
    memset(out, 0, sizeof *out);
    *present = false;
    GameRayHit h;
    const int n = game_world_shape_cast(r, &h, 1, names_actors(ctx));
    if (n < 0) return LSAPI_OK;   /* (null: no world to ask, or its lock busy) */
    if (n == 0) {
        memset(&h, 0, sizeof h);
        memcpy(h.position, r->to, sizeof h.position);
        memcpy(h.center, r->to, sizeof h.center);
        const float d[3] = {r->to[0] - r->from[0], r->to[1] - r->from[1], r->to[2] - r->from[2]};
        h.distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        h.kind = -1;
    }
    shape_to_api(&h, out, key);
    *present = true;
    return LSAPI_OK;
}

/* every hit of a sweep or an overlap */
static lsapi_status shape_all(lsapi_ctx *ctx, const GameShapeRequest *r, bool *present, lsapi_shape_hit_list *out) {
    static lsapi_shape_hit hits[GAME_SHAPE_ALL_MAX];
    static char keys[GAME_SHAPE_ALL_MAX][24];
    out->ptr = hits, out->len = 0;
    *present = false;
    GameRayHit h[GAME_SHAPE_ALL_MAX];
    const int n = game_world_shape_cast(r, h, GAME_SHAPE_ALL_MAX, names_actors(ctx));
    if (n < 0) return LSAPI_OK;
    for (int i = 0; i < n; i++) shape_to_api(&h[i], &hits[i], keys[i]);
    out->len = (size_t)n;
    *present = true;
    return LSAPI_OK;
}

/* (each call: its request, or the argument's error) */
#define SHAPE_REQUEST(shape, from, to, radius, height, half)                                                               \
    GameShapeRequest r;                                                                                                    \
    const lsapi_status st = shape_request(ctx, shape, from, to, radius, height, half, options, &r);                        \
    if (st != LSAPI_OK) {                                                                                                  \
        *present = false;                                                                                                  \
        return st;                                                                                                         \
    }

lsapi_status lsapi_impl_world_sphere_cast(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, double radius,
                                          const lsapi_ray_options *options, bool *present, lsapi_shape_hit *out) {
    memset(out, 0, sizeof *out);
    SHAPE_REQUEST(GAME_SHAPE_SPHERE, from, to, radius, 0, NULL)
    return shape_one(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_sphere_cast_all(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, double radius,
                                              const lsapi_ray_options *options, bool *present, lsapi_shape_hit_list *out) {
    out->ptr = NULL, out->len = 0;
    SHAPE_REQUEST(GAME_SHAPE_SPHERE, from, to, radius, 0, NULL)
    return shape_all(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_capsule_cast(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, double radius,
                                           double height, const lsapi_ray_options *options, bool *present,
                                           lsapi_shape_hit *out) {
    memset(out, 0, sizeof *out);
    SHAPE_REQUEST(GAME_SHAPE_CAPSULE, from, to, radius, height, NULL)
    return shape_one(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_capsule_cast_all(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to, double radius,
                                               double height, const lsapi_ray_options *options, bool *present,
                                               lsapi_shape_hit_list *out) {
    out->ptr = NULL, out->len = 0;
    SHAPE_REQUEST(GAME_SHAPE_CAPSULE, from, to, radius, height, NULL)
    return shape_all(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_box_cast(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to,
                                       const lsapi_vec3 *half_extents, const lsapi_ray_options *options, bool *present,
                                       lsapi_shape_hit *out) {
    memset(out, 0, sizeof *out);
    SHAPE_REQUEST(GAME_SHAPE_BOX, from, to, 0, 0, half_extents)
    return shape_one(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_box_cast_all(lsapi_ctx *ctx, const lsapi_vec3 *from, const lsapi_vec3 *to,
                                           const lsapi_vec3 *half_extents, const lsapi_ray_options *options,
                                           bool *present, lsapi_shape_hit_list *out) {
    out->ptr = NULL, out->len = 0;
    SHAPE_REQUEST(GAME_SHAPE_BOX, from, to, 0, 0, half_extents)
    return shape_all(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_overlap_sphere(lsapi_ctx *ctx, const lsapi_vec3 *center, double radius,
                                             const lsapi_ray_options *options, bool *present, lsapi_shape_hit_list *out) {
    out->ptr = NULL, out->len = 0;
    SHAPE_REQUEST(GAME_SHAPE_SPHERE, center, NULL, radius, 0, NULL)
    return shape_all(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_overlap_capsule(lsapi_ctx *ctx, const lsapi_vec3 *center, double radius, double height,
                                              const lsapi_ray_options *options, bool *present, lsapi_shape_hit_list *out) {
    out->ptr = NULL, out->len = 0;
    SHAPE_REQUEST(GAME_SHAPE_CAPSULE, center, NULL, radius, height, NULL)
    return shape_all(ctx, &r, present, out);
}

lsapi_status lsapi_impl_world_overlap_box(lsapi_ctx *ctx, const lsapi_vec3 *center, const lsapi_vec3 *half_extents,
                                          const lsapi_ray_options *options, bool *present, lsapi_shape_hit_list *out) {
    out->ptr = NULL, out->len = 0;
    SHAPE_REQUEST(GAME_SHAPE_BOX, center, NULL, 0, 0, half_extents)
    return shape_all(ctx, &r, present, out);
}
