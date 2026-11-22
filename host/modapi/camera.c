/* longshot/camera (Modding API spec 9.10) and game.pause: the API's half. The game's half is services_input.c over
   host/game/camera.h, whose hooks sit where the free camera and the field-of-view row already do (hos_main.c
   hos_oot_free_view, host/oot_fov.c); docs/dev/reference/camera.md says where each piece comes from, assets/modding/docs/camera.md is the guide.

     camera.state()        the gameplay view as the game last built it (or the override's, while one is on), frozen per
                           frame by the adapter. Reading it starts recording the views the game builds.
     camera.override(rig)  takes the claim `camera` (claims.c) and sets the view from the next one the game builds: the
                           game's matrix is written from the override's eye and target, and its projection's angle from
                           its field of view when it has one. Released, or its mod stopped, the game's view is back at its
                           next build.
     game.pause()          holds the game still (services_input.c, host/game/pause.h: the game's own pause manager), counted
                           over every mod's pauses: the game runs again when the last is released or its mod stops. No
                           claim: any number of mods may hold it, each its handles. In play or paused only.
     hideGameHud()         (longshot/ui, through ui_module.c's native.hideGameHud) the game's 2D layer hidden while any hide
                           is held, counted the same way.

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

/* ---- the game held still (game.pause) and its HUD hidden (longshot/ui hideGameHud): holders counted over every mod ---- */

#define HOLDS_MAX 32   /* pauses, and hides, held at once by all mods together */

typedef struct {
    struct { ModRt *m; uint32_t gen; } at[HOLDS_MAX];
    int n;
    uint32_t next_gen;
} Holds;
static Holds pauses, hides;

/* A slot taken for m: its handle's id (slot + 1) and generation, or 0 when every slot is held */
static int hold_take(Holds *h, ModRt *m, uint32_t *gen) {
    for (int i = 0; i < HOLDS_MAX; i++)
        if (!h->at[i].m) {
            if (!++h->next_gen) ++h->next_gen;
            h->at[i].m = m, h->at[i].gen = *gen = h->next_gen;
            h->n++;
            return i + 1;
        }
    return 0;
}

/* The slot of a live handle given back: 1, or 0 when it was not live (released, another mod's, or stale) */
static int hold_give(Holds *h, ModRt *m, uint32_t id, uint32_t gen) {
    if (id < 1 || id > HOLDS_MAX || h->at[id - 1].m != m || h->at[id - 1].gen != gen) return 0;
    h->at[id - 1].m = NULL, h->at[id - 1].gen = 0;
    h->n--;
    return 1;
}

int modrt_pause_held(void) { return pauses.n > 0; }

lsapi_status lsapi_impl_game_pause(lsapi_ctx *ctx, lsapi_handle *out) {
    ModRt *m = ctx->mod;
    const int mode = modrt_game_mode();
    if (mode != LSAPI_GAME_MODE_PLAY && mode != LSAPI_GAME_MODE_PAUSED) {
        modrt_message(ctx, "the game is held still in play (or while paused), not %s",
                      mode == LSAPI_GAME_MODE_LOADING ? "while a map loads" : mode == LSAPI_GAME_MODE_MOVIE ? "in a movie"
                                                                                                  : "on the title screen");
        return LSAPI_E_CONTEXT;
    }
    uint32_t gen = 0;
    const int id = hold_take(&pauses, m, &gen);
    if (!id) {
        modrt_message(ctx, "%d pauses are held at once, all mods together: release one first", HOLDS_MAX);
        return LSAPI_E_LIMIT;
    }
    if (pauses.n == 1 && !modrt_game_pause(1)) {   /* (the first: the game asked; the others count on it) */
        hold_give(&pauses, m, (uint32_t)id, gen);
        modrt_message(ctx, "the game cannot be held still now (its pause manager is not there yet)");
        return LSAPI_E_CONTEXT;
    }
    *out = (lsapi_handle){(uint32_t)id, gen};
    return LSAPI_OK;
}

static void pause_given(void) {
    if (!pauses.n && !modrt_game_pause(0))
        hos_log_at(MODRT_LOG_WARN, "mods: the game's pause could not be released (not the game's thread)");
}

lsapi_status lsapi_impl_game_pause_release(lsapi_ctx *ctx, lsapi_handle self) {
    if (hold_give(&pauses, ctx->mod, self.id, self.generation)) pause_given();
    return LSAPI_OK;
}

int modrt_hud_hide(ModRt *m, uint32_t *gen, char *why, size_t why_cap) {
    const int id = hold_take(&hides, m, gen);
    if (!id) {
        snprintf(why, why_cap, "%d hides are held at once, all mods together: release one first", HOLDS_MAX);
        return -LSAPI_E_LIMIT;
    }
    if (hides.n == 1 && !modrt_game_hud(1)) {
        hold_give(&hides, m, (uint32_t)id, *gen);
        snprintf(why, why_cap, "the game's HUD cannot be hidden now (its 2D layer is not there yet)");
        return -LSAPI_E_CONTEXT;
    }
    return id;
}

static void hud_given(void) {
    if (!hides.n && !modrt_game_hud(0))
        hos_log_at(MODRT_LOG_WARN, "mods: the game's HUD could not be shown again (not the game's thread)");
}

void modrt_hud_show(ModRt *m, uint32_t id, uint32_t gen) {
    if (hold_give(&hides, m, id, gen)) hud_given();
}

void modrt_hud_frame(void) {
    if (hides.n) modrt_game_hud_frame();
}

void modrt_camera_gone(ModRt *m) {
    if (over.m == m) release_override();
    int had_pause = 0, had_hide = 0;
    for (int i = 0; i < HOLDS_MAX; i++) {
        if (pauses.at[i].m == m) had_pause |= hold_give(&pauses, m, (uint32_t)i + 1, pauses.at[i].gen);
        if (hides.at[i].m == m) had_hide |= hold_give(&hides, m, (uint32_t)i + 1, hides.at[i].gen);
    }
    if (had_pause) pause_given();
    if (had_hide) hud_given();
}

/* ---- projecting: World roots (ui.c) and ui.project (ui.c's native project) ----

   A world position goes through this frame's view (read once a frame: modrt_game_camera_view) to view space, then
   through a perspective of the projection's vertical angle and the picture's ratio, as the game's own does:

     view space   v = R p + t, R's rows right, up and back (the game's matrix, host/game/camera.h; when none was recorded,
                  one built from the eye and the target with the world's up, as hos_main.c oot_write_view lays the free
                  camera's out); the view looks along -back, so depth = -v.z
     the picture  u = v.x / (depth tan(fov / 2)), w = v.y / (depth tan(fov / 2)): u from -aspect to aspect left to right,
                  w from -1 to 1 bottom to top; fx = 0.5 + u / (2 aspect), fy = 0.5 - w / 2

   The 1920x1080 virtual space of a picture of ratio a filling the window: 1080 high and 1080 a wide when a >= 16:9 (the
   HUD reaches the edges of a wider picture, gpu/vk/modui_layout.cpp screen_for), else 1920 wide and 1920 / a high. */
static struct {
    int64_t frame;            /* (the frame it was read at; -1 never) */
    int have;
    double rows[3][4], tan_half, aspect;
    const char *why;          /* (what the view was made from, or why there is none: modrt_camera_view_said) */
} pv = {-1, 0, {{0}}, 0, 0, "not looked at yet"};

/* The rows right, up and back of a view from eye to target with the world's up (oot_write_view's): 0 looking straight up
   or down, or with the eye on the target */
static int rows_of(const double eye[3], const double target[3], double rows[3][4]) {
    const double x = eye[0] - target[0], y = eye[1] - target[1], z = eye[2] - target[2];
    if (!(hypot(x, z) > 1e-6)) return 0;
    const double yaw = atan2(x, z), pitch = atan2(y, hypot(x, z));
    const double sy = sin(yaw), cy = cos(yaw), sp = sin(pitch), cp = cos(pitch);
    const double axes[3][3] = {{cy, 0, -sy}, {-sp * sy, cp, -sp * cy}, {cp * sy, sp, cp * cy}};
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) rows[r][k] = axes[r][k];
        rows[r][3] = -(axes[r][0] * eye[0] + axes[r][1] * eye[1] + axes[r][2] * eye[2]);
    }
    return 1;
}

/* Rows of unit length at right angles (a rotation): what a view matrix is; anything else is no matrix of a view */
static int orthonormal(const double rows[3][4]) {
    for (int a = 0; a < 3; a++)
        for (int b = a; b < 3; b++) {
            const double d = rows[a][0] * rows[b][0] + rows[a][1] * rows[b][1] + rows[a][2] * rows[b][2];
            if (!(fabs(d - (a == b ? 1.0 : 0.0)) < 0.02)) return 0;
        }
    return 1;
}

static int frame_view(void) {
    if (pv.frame == modrt_frame_no) return pv.have;
    ModRtView v;
    const int r = modrt_game_camera_view(&v);
    if (r < 0) return pv.have;   /* (torn: the last one kept, as camera.state()'s) */
    pv.frame = modrt_frame_no, pv.have = 0;
    if (r == 0) return pv.why = "no gameplay view recorded in the last 250 ms", 0;
    if (!(v.fov > 0.01 && v.fov < 3.1)) return pv.why = "no field of view recorded", 0;
    if (!(v.aspect > 0.1 && v.aspect < 10)) return pv.why = "no picture ratio", 0;
    if (v.has_matrix && orthonormal(v.rows)) memcpy(pv.rows, v.rows, sizeof pv.rows), pv.why = "the game's matrix";
    else if (!rows_of(v.eye, v.target, pv.rows)) return pv.why = "the eye straight over its target", 0;
    else pv.why = v.has_matrix ? "the eye and target (the matrix recorded is no rotation)" : "the eye and target (no matrix recorded)";
    pv.tan_half = tan(v.fov * 0.5), pv.aspect = v.aspect, pv.have = 1;
    return 1;
}

const char *modrt_camera_view_said(void) { return pv.why; }

int modrt_camera_project(const double world[3], ModRtProjected *out) {
    memset(out, 0, sizeof *out);
    if (!frame_view()) return 0;
    double v[3];
    for (int r = 0; r < 3; r++) v[r] = pv.rows[r][0] * world[0] + pv.rows[r][1] * world[1] + pv.rows[r][2] * world[2] + pv.rows[r][3];
    out->depth = -v[2];
    out->distance = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);   /* (a rotation keeps lengths: from the eye) */
    out->in_front = out->depth > MODRT_PROJECT_NEAR;
    const double d = out->in_front ? out->depth : MODRT_PROJECT_NEAR;
    const double u = v[0] / (d * pv.tan_half), w = v[1] / (d * pv.tan_half);
    out->fx = 0.5 + u / (2 * pv.aspect), out->fy = 0.5 - w * 0.5;
    const double vh = pv.aspect >= 16.0 / 9.0 ? 1080.0 : 1920.0 / pv.aspect, vw = vh * pv.aspect;
    out->x = out->fx * vw, out->y = out->fy * vh;
    out->px_per_metre = vh / (2.0 * d * pv.tan_half);   /* (the picture's height spans 2 d tan(fov / 2) metres) */
    out->on_screen = out->in_front && out->fx >= 0 && out->fx <= 1 && out->fy >= 0 && out->fy <= 1;
    return 1;
}
