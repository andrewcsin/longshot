/* longshot/camera (Modding API spec 9.10) and game.pause: the API's half. The game's half is services_input.c over
   host/game/camera.h, whose hooks sit where the free camera and the field-of-view row already do (hos_main.c
   hos_oot_free_view, host/oot_fov.c); docs/dev/reference/camera.md says where each piece comes from, docs/modding/camera.md is the guide.

     camera.state()        the gameplay view as the game last built it (or the override's, while one is on), frozen per
                           frame by the adapter. Reading it starts recording the views the game builds.
     camera.override(rig)  takes the claim `camera` (claims.c) and sets the view from the next one the game builds: the
                           game's matrix is written from the override's eye and target, and its projection's angle from
                           its field of view when it has one. Released, or its mod stopped, the game's view is back at its
                           next build.
     game.pause()          absent in this build (has() says false): no point where the game can be held still safely is
                           known yet. Its service answers so if it is ever reached.

   Everything here runs on the game's main thread at the acquire phase. */
#include "modrt_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
    ModRt *m;                 /* NULL: none */
    uint32_t gen;
    double eye[3], target[3], fov;   /* fov degrees, 0: the game's */
} over;
static uint32_t next_gen;
/* the last view read whole: what state() keeps when a read is torn by the game's threads */
static struct { int have; double eye[3], target[3], fov; int has_fov; } seen;

#define CAMERA_FAR 100000.0   /* metres from the world's origin a view may be set: past it is no place in a map */

/* The game's view now: 1, or 0 when there is none (a torn read keeps the last one) */
static int read_view(double eye[3], double target[3], double *fov, int *has_fov) {
    const int r = modrt_game_camera_read(eye, target, fov, has_fov);
    if (r > 0) {
        seen.have = 1, seen.fov = *fov, seen.has_fov = *has_fov;
        memcpy(seen.eye, eye, sizeof seen.eye), memcpy(seen.target, target, sizeof seen.target);
        return 1;
    }
    if (r == 0) {
        seen.have = 0;
        return 0;
    }
    if (!seen.have) return 0;
    memcpy(eye, seen.eye, sizeof seen.eye), memcpy(target, seen.target, sizeof seen.target);
    *fov = seen.fov, *has_fov = seen.has_fov;
    return 1;
}

static int far_off(const lsapi_vec3 *v) {
    return !(fabs(v->x) <= CAMERA_FAR && fabs(v->y) <= CAMERA_FAR && fabs(v->z) <= CAMERA_FAR);
}

static double distance(const double a[3], const lsapi_vec3 *b) {
    return hypot(hypot(b->x - a[0], b->y - a[1]), b->z - a[2]);
}

static void publish(void) { modrt_game_camera_override(over.m != NULL, over.eye, over.target, over.fov); }

static int live(ModRt *m, lsapi_handle h) { return over.m && over.m == m && h.id == 1 && h.generation == over.gen; }

lsapi_status lsapi_impl_camera_state(lsapi_ctx *ctx, bool *present, lsapi_camera_state *out) {
    (void)ctx;
    double eye[3], target[3], fov = 0;
    int has_fov = 0;
    memset(out, 0, sizeof *out);
    out->frame = modrt_frame_no;
    if (!read_view(eye, target, &fov, &has_fov)) {
        *present = false;
        return LSAPI_OK;
    }
    *present = true;
    out->position = (lsapi_vec3){eye[0], eye[1], eye[2]};
    out->target = (lsapi_vec3){target[0], target[1], target[2]};
    out->overridden = over.m != NULL;
    /* (the field of view is read where the game builds its projection; with an override that sets one, it is that; null
       while none was seen) */
    out->has_fov = (over.m && over.fov > 0) || (has_fov && isfinite(fov));
    out->fov = over.m && over.fov > 0 ? over.fov : out->has_fov ? fov : 0;
    return LSAPI_OK;
}

lsapi_status lsapi_impl_camera_override(lsapi_ctx *ctx, const lsapi_camera_rig *rig, lsapi_handle *out) {
    ModRt *m = ctx->mod;
    if (rig->has_fov && !(rig->fov >= 5 && rig->fov <= 140)) {
        modrt_message(ctx, "the rig's fov is from 5 to 140 degrees, given %g", rig->fov);
        return LSAPI_E_ARGUMENT;
    }
    if (over.m == m) {
        modrt_message(ctx, "the mod overrides the camera already: release that override first");
        return LSAPI_E_CONTEXT;
    }
    double eye[3], target[3], fov = 0;
    int has_fov = 0;
    if (!read_view(eye, target, &fov, &has_fov)) {
        modrt_message(ctx, "there is no gameplay camera now (the title screen, a map loading): override it in play");
        return LSAPI_E_CONTEXT;
    }
    char holder[160];
    if (!modrt_claim_take(m, "camera", holder, sizeof holder)) {
        modrt_message(ctx, "the claim \"camera\" is %s's: one mod at a time sets the view", holder);
        modrt_error_fields(ctx, "camera", holder);
        return LSAPI_E_CLAIM;
    }
    if (!++next_gen) ++next_gen;
    over.m = m, over.gen = next_gen;
    memcpy(over.eye, eye, sizeof eye);
    memcpy(over.target, target, sizeof target);
    over.fov = rig->has_fov ? rig->fov : 0;
    publish();
    *out = (lsapi_handle){1, over.gen};
    return LSAPI_OK;
}

static lsapi_status stale(lsapi_ctx *ctx) {
    modrt_message(ctx, "the override was released");
    return LSAPI_E_STALE_HANDLE;
}

lsapi_status lsapi_impl_camera_override_set_position(lsapi_ctx *ctx, lsapi_handle self, const lsapi_vec3 *position) {
    if (!live(ctx->mod, self)) return stale(ctx);
    if (far_off(position)) {
        modrt_message(ctx, "the position is more than %.0f m from the world's origin", CAMERA_FAR);
        return LSAPI_E_ARGUMENT;
    }
    if (!(distance(over.target, position) >= 0.01)) {
        modrt_message(ctx, "the position is on the target (less than 0.01 m from it): move the target first");
        return LSAPI_E_ARGUMENT;
    }
    over.eye[0] = position->x, over.eye[1] = position->y, over.eye[2] = position->z;
    publish();
    return LSAPI_OK;
}

lsapi_status lsapi_impl_camera_override_set_target(lsapi_ctx *ctx, lsapi_handle self, const lsapi_vec3 *target) {
    if (!live(ctx->mod, self)) return stale(ctx);
    if (far_off(target)) {
        modrt_message(ctx, "the target is more than %.0f m from the world's origin", CAMERA_FAR);
        return LSAPI_E_ARGUMENT;
    }
    const double d = distance(over.eye, target);
    if (!(d >= 0.01)) {
        modrt_message(ctx, "the target is %g m from the eye: at least 0.01 m", d);
        return LSAPI_E_ARGUMENT;
    }
    over.target[0] = target->x, over.target[1] = target->y, over.target[2] = target->z;
    publish();
    return LSAPI_OK;
}

lsapi_status lsapi_impl_camera_override_set_fov(lsapi_ctx *ctx, lsapi_handle self, double fov) {
    if (!live(ctx->mod, self)) return stale(ctx);
    if (!(fov >= 5 && fov <= 140)) {
        modrt_message(ctx, "fov is from 5 to 140 degrees, given %g", fov);
        return LSAPI_E_ARGUMENT;
    }
    over.fov = fov;
    publish();
    return LSAPI_OK;
}

static void release_override(void) {
    ModRt *m = over.m;
    memset(&over, 0, sizeof over);
    publish();
    modrt_claim_release(m, "camera");
}

lsapi_status lsapi_impl_camera_override_release(lsapi_ctx *ctx, lsapi_handle self) {
    if (live(ctx->mod, self)) release_override();
    return LSAPI_OK;
}

lsapi_status lsapi_impl_game_pause(lsapi_ctx *ctx, lsapi_handle *out) {
    (void)out;
    modrt_message(ctx, "this game build cannot be paused by a mod yet");
    modrt_error_fields(ctx, "game.pause", NULL);
    return LSAPI_E_NOT_AVAILABLE;
}

lsapi_status lsapi_impl_game_pause_release(lsapi_ctx *ctx, lsapi_handle self) {
    (void)ctx, (void)self;
    return LSAPI_OK;
}

void modrt_camera_gone(ModRt *m) {
    if (over.m == m) release_override();
}
