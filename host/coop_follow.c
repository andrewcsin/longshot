// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ported from daurosk/oot-remake-multiplayer dbb31c81, lichii/hook/coop_follow.h and lichii/hook/coop_snap.h (both GPL-3.0-or-later),
// translated to C and fitted to Longshot co-op's consent rules. The rules and their comments are in coop_follow.h.
#include "coop_follow.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265f
#define TWO_PI_F 6.28318531f

static void copy3(float to[3], const float from[3]) { to[0] = from[0], to[1] = from[1], to[2] = from[2]; }
static int finite3(const float v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }
static int still3(const float v[3]) { return fabsf(v[0]) < 1e-3f && fabsf(v[1]) < 1e-3f && fabsf(v[2]) < 1e-3f; }
static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

float coop_follow_distance(const float a[3], const float b[3]) {
    float d2 = 0.0f;
    for (int i = 0; i < 3; i++) d2 += (a[i] - b[i]) * (a[i] - b[i]);
    return sqrtf(d2);
}

// ---- the follower

void coop_follower_reset(CoopFollower *f) { f->have = f->resting = 0; }
int coop_follower_resting(const CoopFollower *f) { return f->resting; }

static void follower_set(CoopFollower *f, const float at[3], double now_ms, float out[3]) {
    copy3(f->drawn, at), f->have = 1, f->last_ms = now_ms;
    copy3(out, at);
}

void coop_follower_step(CoopFollower *f, const float target_in[3], const float velocity_in[3], uint64_t target_ms, double now_ms, float out[3]) {
    float target[3], velocity[3];
    copy3(target, target_in), copy3(velocity, velocity_in);   // (out may be either)
    if (!finite3(target) || !finite3(velocity)) {
        coop_follower_reset(f);
        copy3(out, target);
        return;
    }
    const int first = !f->have || now_ms < f->last_ms;
    const double dt_ms = first ? 0.0 : fmin(now_ms - f->last_ms, (double)COOP_FOLLOW_MAX_STEP_MS);
    if (!first && dt_ms <= 0.0) {
        copy3(out, f->drawn);   // twice in one frame
        return;
    }
    const int still = still3(velocity);
    // The velocity smoothed (a first frame: as handed in; still: still at once, so a stop is not carried on).
    if (first || still) {
        copy3(f->vel, velocity);
    } else {
        const float k = 1.0f - expf(-(float)dt_ms / COOP_FOLLOW_VEL_TAU_MS);
        for (int i = 0; i < 3; i++) f->vel[i] += (velocity[i] - f->vel[i]) * k;
    }
    const double ahead_ms = target_ms == 0 ? 0.0 : clampd(now_ms - (double)target_ms, -(double)COOP_FOLLOW_AHEAD_MAX_MS, (double)COOP_FOLLOW_AHEAD_MAX_MS);
    float want[3];
    for (int i = 0; i < 3; i++) want[i] = target[i] + f->vel[i] * (float)(ahead_ms / 1000.0);
    if (first) {
        f->resting = 0;
        follower_set(f, want, now_ms, out);
        return;
    }
    // Really still (velocity ~0, the same place): held exactly where it landed.
    if (f->resting) {
        if (still && coop_follow_distance(want, f->rest) < COOP_FOLLOW_SAME_M) {
            float rest[3];
            copy3(rest, f->rest);
            follower_set(f, rest, now_ms, out);
            return;
        }
        f->resting = 0;
    }
    float drawn[3];
    copy3(drawn, f->drawn);
    const float gap = coop_follow_distance(drawn, want);
    if (gap > COOP_FOLLOW_JUMP_M) {
        follower_set(f, want, now_ms, out);
        return;
    }
    // The velocity carries it; it never passes the place it follows. While moving, a place up to COOP_FOLLOW_PASS_M behind where the
    // velocity carries it is the wobble (about every other frame): it is closed below like any gap, not taken at once.
    float next[3], along = 0.0f;   // along: (want - next) . (want - drawn)
    copy3(next, drawn);
    for (int i = 0; i < 3; i++) {
        next[i] += f->vel[i] * (float)dt_ms / 1000.0f;
        along += (want[i] - next[i]) * (want[i] - drawn[i]);
    }
    if (along < 0.0f && (still || coop_follow_distance(next, want) > COOP_FOLLOW_PASS_M)) copy3(next, want);
    const float tau = still || gap >= COOP_FOLLOW_SOFT_M ? COOP_FOLLOW_TAU_MS
                                                         : COOP_FOLLOW_SOFT_TAU_MS + (COOP_FOLLOW_TAU_MS - COOP_FOLLOW_SOFT_TAU_MS) * (gap / COOP_FOLLOW_SOFT_M);
    const float close = 1.0f - expf(-(float)dt_ms / tau);
    for (int i = 0; i < 3; i++) drawn[i] = next[i] + (want[i] - next[i]) * close;
    if (still && coop_follow_distance(drawn, want) <= COOP_FOLLOW_REST_M) {
        copy3(drawn, want);
        copy3(f->rest, drawn), f->resting = 1;   // landed; held from the next frame
    }
    follower_set(f, drawn, now_ms, out);
}

// ---- the frame's even time

double coop_cadence_period_ms(const CoopCadence *c) { return c->period_ms; }

// From the real time again, never back (a step back made the follower start afresh, one frame unsmoothed); a time ahead of the real one waits for it.
static double cadence_resync(CoopCadence *c, double now) { return c->smooth_ms = fmax(now, c->smooth_ms); }

double coop_cadence_at(CoopCadence *c, uint64_t now_ms) {
    const double now = (double)now_ms;
    if (c->have && now_ms >= c->raw_ms && now_ms - c->raw_ms < COOP_CADENCE_SAME_FRAME_MS) return c->smooth_ms;   // the same frame
    if (!c->have || now_ms < c->raw_ms) {
        c->have = 1, c->raw_ms = now_ms, c->period_ms = 0.0;
        return c->smooth_ms = now;
    }
    const double dt = now - (double)c->raw_ms;
    c->raw_ms = now_ms;
    // The limit grows with the frame time, so slow but even frames (7 fps) stay smooth; a first frame up to COOP_CADENCE_SLOWEST_MS sets the frame time.
    const double base = c->period_ms != 0.0 ? c->period_ms : (dt <= COOP_CADENCE_SLOWEST_MS ? dt : 0.0);
    const double limit = fmax(COOP_CADENCE_RESYNC_MS, COOP_CADENCE_RESYNC_FRAMES * base);
    if (dt > limit) return cadence_resync(c, now);   // a hitch: the mean frame time stays
    c->period_ms = c->period_ms == 0.0 ? dt : c->period_ms + (dt - c->period_ms) * COOP_CADENCE_PERIOD_BLEND;
    const double guess = c->smooth_ms + c->period_ms;
    const double off = now - guess;
    if (off > limit || off < -limit) return cadence_resync(c, now);
    c->smooth_ms = fmax(guess + off * COOP_CADENCE_PULL, c->smooth_ms);
    return c->smooth_ms;
}

// ---- the heading

float coop_turn_between(float a, float b) {
    if (!isfinite(a) || !isfinite(b)) return 0.0f;
    float d = remainderf(a - b, TWO_PI_F);   // -pi..pi
    if (d > PI_F) d = PI_F;
    if (d < -PI_F) d = -PI_F;
    return d;
}

static float wrap_pi(float a) { return coop_turn_between(a, 0.0f); }

void coop_turner_reset(CoopTurner *t) {
    t->have = t->resting = t->have_target = 0;
    t->target_ms = 0, t->rate = 0.0f;
}

static void turner_set(CoopTurner *t, float yaw, double now_ms, float *out) {
    t->drawn = yaw, t->have = 1, t->last_ms = now_ms;
    *out = yaw;
}

void coop_turner_step(CoopTurner *t, float target, uint64_t target_ms, double now_ms, float *out) {
    if (!isfinite(target)) {
        coop_turner_reset(t);
        *out = target;
        return;
    }
    const float to = wrap_pi(target);
    const int first = !t->have || now_ms < t->last_ms;
    const double dt_ms = first ? 0.0 : fmin(now_ms - t->last_ms, (double)COOP_FOLLOW_MAX_STEP_MS);
    if (!first && dt_ms <= 0.0) {
        *out = t->drawn;   // twice in one frame
        return;
    }
    // The turn rate from the last heading handed in (rad a second).
    if (first) {
        t->rate = 0.0f;
    } else if (target_ms != 0 && t->have_target && target_ms > t->target_ms) {
        const float turn = coop_turn_between(to, t->target);
        const float seconds = (float)(target_ms - t->target_ms) / 1000.0f;
        const float k = 1.0f - expf(-(float)dt_ms / COOP_FOLLOW_VEL_TAU_MS);
        const int jump = fabsf(turn) > COOP_TURN_JUMP_RAD;
        // No turn since the last heading handed in (a stop): no rate at once, as the follower's velocity (else it turned on past the heading for ~60 ms).
        const int stopped = fabsf(turn) / seconds < COOP_TURN_STILL_RAD;
        t->rate = stopped ? 0.0f : t->rate + ((jump ? 0.0f : turn / seconds) - t->rate) * k;
    }
    if (!t->have_target || target_ms != t->target_ms) {
        t->target = to, t->target_ms = target_ms, t->have_target = 1;
    }
    // Drawn as of COOP_TURN_LAG_MS before the frame, so it is only ever taken back along the turn, never on past it.
    const double ahead_ms = target_ms == 0 ? 0.0 : clampd(now_ms - (double)target_ms - COOP_TURN_LAG_MS, -(double)COOP_FOLLOW_AHEAD_MAX_MS, 0.0);
    const float want = wrap_pi(to + t->rate * (float)(ahead_ms / 1000.0));
    t->want = want;
    if (first) t->resting = 0;
    // Really still (no turn rate, the same heading): held exactly where it landed.
    if (t->resting && !first) {
        if (fabsf(t->rate) < 1e-3f && fabsf(coop_turn_between(want, t->rest)) < COOP_TURN_SAME_RAD) {
            turner_set(t, t->rest, now_ms, out);
            return;
        }
        t->resting = 0;
    }
    if (first || fabsf(coop_turn_between(t->drawn, want)) > COOP_TURN_JUMP_RAD) {
        turner_set(t, want, now_ms, out);
        return;
    }
    float next = wrap_pi(t->drawn + t->rate * (float)(dt_ms / 1000.0));
    // It never turns past the heading it follows (a quick turn that stops overshot by 5-18 degrees): a rate that carries it past is cut at the heading.
    const float left = coop_turn_between(want, next), gap = coop_turn_between(want, t->drawn);
    if (left * gap < 0.0f) next = want;
    const float close = 1.0f - expf(-(float)dt_ms / COOP_FOLLOW_TAU_MS);
    float drawn = wrap_pi(next + coop_turn_between(want, next) * close);
    if (fabsf(t->rate) < 1e-3f && fabsf(coop_turn_between(drawn, want)) <= COOP_TURN_REST_RAD) {
        drawn = want;
        t->rest = drawn, t->resting = 1;   // landed; held from the next frame
    }
    turner_set(t, drawn, now_ms, out);
}

// ---- the jump after a cutscene

uint64_t coop_snap_ease_ms(float gap) {
    const float ms = gap / COOP_SNAP_EASE_SPEED * 1000.0f;
    if (!isfinite(ms) || ms <= (float)COOP_SNAP_EASE_MS) return COOP_SNAP_EASE_MS;
    return (uint64_t)ms;
}

void coop_smoother_set(CoopSmoother *s, const float at[3]) {
    copy3(s->drawn, at), s->have_drawn = 1;
    copy3(s->last_target, at), s->have_last_target = 1;
    s->have_last_ms = 0, s->have_offset = 0;
}

void coop_smoother_reset(CoopSmoother *s) { memset(s, 0, sizeof *s); }
int coop_smoother_easing(const CoopSmoother *s) { return s->have_offset; }
int coop_smoother_from_spawn(const CoopSmoother *s) { return s->from_spawn; }

void coop_smoother_spawned(CoopSmoother *s, const float made_at[3], const float target[3]) {
    if (!s->have_drawn && finite3(made_at) && finite3(target) && coop_follow_distance(made_at, target) <= COOP_SNAP_SPAWN_LAG_M) {
        coop_smoother_set(s, made_at);
        s->spawned = 1;
    }
}

void coop_smoother_step(CoopSmoother *s, const float target_in[3], uint64_t now_ms, int ease, float *jump, float out[3]) {
    float target[3];
    copy3(target, target_in);   // (out may be target)
    if (jump) *jump = 0.0f;
    if (!finite3(target)) {
        copy3(out, target);
        return;
    }
    s->from_spawn = s->spawned, s->spawned = 0;
    if (!s->have_drawn || !s->have_last_target) {
        coop_smoother_set(s, target);
        s->last_ms = now_ms, s->have_last_ms = 1;
        copy3(out, target);
        return;
    }
    const float moved = coop_follow_distance(target, s->last_target);
    copy3(s->last_target, target);
    float allowed = COOP_SNAP_M;
    if (s->have_last_ms && now_ms >= s->last_ms) {
        const uint64_t frame = now_ms - s->last_ms;
        allowed += COOP_SNAP_MOVE_SPEED * (float)(frame < COOP_SNAP_MOVE_FRAME_MS ? frame : COOP_SNAP_MOVE_FRAME_MS) / 1000.0f;
    }
    s->last_ms = now_ms, s->have_last_ms = 1;
    // Where the current ease draws it now.
    float at[3];
    copy3(at, target);
    if (s->have_offset) {
        if (now_ms < s->start_ms || now_ms - s->start_ms >= s->ease_ms) {
            s->have_offset = 0;
        } else {
            const float left = 1.0f - (float)(now_ms - s->start_ms) / (float)s->ease_ms;
            for (int i = 0; i < 3; i++) at[i] = target[i] + s->offset[i] * left;
        }
    }
    if (moved > allowed && isfinite(moved)) {
        if (jump) *jump = moved;
        if (ease && moved < COOP_SNAP_WARP_M) {
            // Drawn where it was this frame; the gap closes over the ease time.
            for (int i = 0; i < 3; i++) s->offset[i] = s->drawn[i] - target[i];
            s->have_offset = 1, s->start_ms = now_ms;
            s->ease_ms = coop_snap_ease_ms(coop_follow_distance(s->drawn, target));
            copy3(at, s->drawn);
        } else {
            s->have_offset = 0;
            copy3(at, target);
        }
    }
    copy3(s->drawn, at);
    copy3(out, at);
}

void coop_snap_meter_reset(CoopSnapMeter *m) { m->have = 0; }

int coop_snap_meter_step(CoopSnapMeter *m, const float drawn[3], float *snap) {
    int out = 0;
    if (m->have) {
        const float d = coop_follow_distance(drawn, m->last);
        if (isfinite(d) && d > COOP_SNAP_M) {
            if (snap) *snap = d;
            out = 1;
            m->snaps++;
            if (d < COOP_SNAP_WARP_M) m->near_snaps++;
        }
    }
    copy3(m->last, drawn), m->have = 1;
    return out;
}

// ---- the proof metrics

void coop_follow_steps_break(CoopFollowSteps *s) { s->have_last = 0, s->last_step = 0.0f; }

int coop_follow_steps_step(CoopFollowSteps *s, const float *read, const float drawn[3], uint64_t now_ms, CoopFollowStepsReport *out) {
    if (s->start_ms == 0 || now_ms < s->start_ms) s->start_ms = now_ms;
    if (s->have_last) {
        const float step = coop_follow_distance(drawn, s->last_drawn);
        s->frames++;
        s->sum_step += step;
        if (step > COOP_FOLLOW_MOVING_M && s->last_step > COOP_FOLLOW_MOVING_M) {
            const float u = fabsf(1.0f - step / s->last_step);
            s->moving++;
            s->sum_uneven += u;
            if (u > s->uneven_max) s->uneven_max = u;
        }
        s->last_step = step;
        if (read) {
            const float g = coop_follow_distance(read, s->last_drawn);
            s->reads++;
            s->sum_game += g;
            if (g > s->game_max) s->game_max = g;
        }
    }
    copy3(s->last_drawn, drawn), s->have_last = 1;
    if (now_ms - s->start_ms < COOP_FOLLOW_REPORT_MS) return 0;
    CoopFollowStepsReport r = {.frames = s->frames, .moving = s->moving};
    r.mean_step = s->frames ? s->sum_step / (float)s->frames : 0.0f;
    r.uneven = s->moving ? s->sum_uneven / (float)s->moving : 0.0f;
    r.uneven_max = s->uneven_max;
    r.game_moved = s->reads ? s->sum_game / (float)s->reads : 0.0f;
    r.game_moved_max = s->game_max;
    float keep[3];
    copy3(keep, s->last_drawn);
    memset(s, 0, sizeof *s);
    copy3(s->last_drawn, keep), s->have_last = 1, s->start_ms = now_ms;
    if (out) *out = r;
    return 1;
}

void coop_follow_stillness_break(CoopFollowStillness *s) { s->have_last = 0; }

static float turn_of(int has_a, float a, int has_b, float b) { return has_a && has_b && a != b ? fabsf(coop_turn_between(a, b)) : 0.0f; }

int coop_follow_stillness_step(CoopFollowStillness *s, int still, const float in[3], const float *in_yaw, const float drawn[3],
                               const float *drawn_yaw, uint64_t now_ms, CoopFollowStillReport *out) {
    if (s->start_ms == 0 || now_ms < s->start_ms) s->start_ms = now_ms;
    if (still && s->have_last && s->last_ms < now_ms) {
        const float ds = coop_follow_distance(drawn, s->last.drawn), is = coop_follow_distance(in, s->last.in);
        const float dt = turn_of(drawn_yaw != NULL, drawn_yaw ? *drawn_yaw : 0.0f, s->last.has_drawn_turn, s->last.drawn_turn);
        const float it = turn_of(in_yaw != NULL, in_yaw ? *in_yaw : 0.0f, s->last.has_in_turn, s->last.in_turn);
        s->r.frames++;
        if (ds == 0.0f && dt == 0.0f) s->r.held++;
        if (ds > s->r.drawn_step) s->r.drawn_step = ds;
        if (is > s->r.in_step) s->r.in_step = is;
        if (dt > s->r.drawn_turn) s->r.drawn_turn = dt;
        if (it > s->r.in_turn) s->r.in_turn = it;
        s->r.drawn_path += ds, s->r.in_path += is;
        s->still_ms += now_ms - s->last_ms;
    }
    copy3(s->last.in, in), copy3(s->last.drawn, drawn);
    s->last.has_in_turn = in_yaw != NULL, s->last.in_turn = in_yaw ? *in_yaw : 0.0f;
    s->last.has_drawn_turn = drawn_yaw != NULL, s->last.drawn_turn = drawn_yaw ? *drawn_yaw : 0.0f;
    s->have_last = 1, s->last_ms = now_ms;
    if (now_ms - s->start_ms < COOP_FOLLOW_REPORT_MS) return 0;
    int reported = 0;
    if (s->r.frames > 0) {
        CoopFollowStillReport r = s->r;
        const float seconds = fmaxf((float)s->still_ms / 1000.0f, 1e-3f);
        r.drawn_path /= seconds, r.in_path /= seconds;
        if (out) *out = r;
        reported = 1;
    }
    memset(&s->r, 0, sizeof s->r);
    s->still_ms = 0, s->start_ms = now_ms;
    return reported;
}

// ---- one body, one game frame

void coop_follow_body_reset(CoopFollowBody *b) { memset(b, 0, sizeof *b); }

void coop_follow_body_break(CoopFollowBody *b) {
    coop_follower_reset(&b->follow);
    coop_turner_reset(&b->turn);
    coop_follow_steps_break(&b->steps);
    coop_follow_stillness_break(&b->still);
}

void coop_follow_body_frame(CoopFollowBody *b, const float *read, const float place[3], const float velocity[3], float yaw, int held,
                            uint64_t now_ms, double even_ms, CoopFollowDrawn *out) {
    memset(out, 0, sizeof *out);
    if (read) {
        float snap;
        if (coop_snap_meter_step(&b->meter, read, &snap)) out->snap = 1, out->snap_m = snap;
        coop_smoother_spawned(&b->smooth, read, place);   // a new body: eased from where the game made it (no spawn pop)
    }
    // The place taken to this game frame and followed in even steps; held (the player's event) it is drawn where the poses say.
    float followed[3];
    copy3(followed, place);
    float heading = yaw;
    if (!held) {
        coop_follower_step(&b->follow, place, velocity, now_ms, even_ms, followed);
        coop_turner_step(&b->turn, yaw, now_ms, even_ms, &heading);
    } else {
        coop_follower_reset(&b->follow);
        coop_turner_reset(&b->turn);
    }
    float jump = 0.0f;
    coop_smoother_step(&b->smooth, followed, now_ms, !held, &jump, out->pos);
    out->yaw = heading;
    if (jump > 0.0f) {
        out->jump = jump;
        out->from_spawn = coop_smoother_from_spawn(&b->smooth);
        out->warp = jump >= COOP_SNAP_WARP_M;
        out->eased = !held && !out->warp;
        coop_follow_steps_break(&b->steps);
        coop_follow_stillness_break(&b->still);
    }
    const int still = !held && sqrtf(velocity[0] * velocity[0] + velocity[1] * velocity[1] + velocity[2] * velocity[2]) < COOP_FOLLOW_IDLE_SPEED;
    out->still_report = coop_follow_stillness_step(&b->still, still, place, &yaw, out->pos, !held ? &heading : NULL, now_ms, &out->still);
    out->steps_report = coop_follow_steps_step(&b->steps, read, out->pos, now_ms, &out->steps);
}
