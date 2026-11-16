/* Co-op's smooth movement of the other players (host/coop_follow.c as it is, no game, no socket, no clock but the one the test makes):
   the follower, the even frame time, the turner, the jump easing and the proof metrics, with the cases of daurosk's tests/lichii/follow_test.cpp
   and snap_test.cpp written again as C (the frame clock's age is not taken: co-op's poses are read inside Link's own update), then what co-op
   adds: one body's frame (coop_follow_body_frame), hostile numbers, and random walkers on frames of 7 to 60 a second against what the body
   would be drawn at without the follower. Exit 1 on a failure. tests/test_coop_follow.py compiles this and runs it against deliberately
   broken copies of the engine (each breaks one rule and must fail). Their two test files have no notice of their own: they come from
   daurosk's project, which is licensed under the GPL version 3 (its LICENSE file) and whose other files are marked GPL-3.0-or-later,
   used with his permission (docs/coop.md, "Credits and ports"). */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_follow.h"

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failures++; } } while (0)

typedef float V3[3];

/* doctest's Approx: |a - b| < eps * (1 + max(|a|, |b|)) */
static int approx(double a, double b, double eps) { return fabs(a - b) < eps * (1.0 + fmax(fabs(a), fabs(b))); }
static int eq3(const float a[3], const float b[3]) { return a[0] == b[0] && a[1] == b[1] && a[2] == b[2]; }
static void set3(float o[3], float x, float y, float z) { o[0] = x, o[1] = y, o[2] = z; }

static uint64_t rng = 1;   /* xorshift: a fixed seed makes every run the same */
static uint32_t rnd(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

#define KSPEED 6.0f   /* a run, metres a second */
#define KWALK 1.4f    /* a slow walk */

static void runner_at(uint64_t ms, float out[3]) { set3(out, KSPEED * (float)ms / 1000.0f, 0, 0); }

static void fstep(CoopFollower *f, const float t[3], const float v[3], uint64_t target_ms, double now, float out[3]) { coop_follower_step(f, t, v, target_ms, now, out); }

/* ---- the follower */

static void follow_even_steps_uneven_made(void) {
    /* the place is worked out at the last present before each game frame: 0 to 16 ms before it, changing from frame to frame (the 0.11 jitter).
       Drawn at 33 ms game frames. */
    CoopFollower f = {0};
    const uint64_t made_before[] = {0, 16, 3, 12, 16, 0, 8, 15, 1, 10};
    float steps[40], last = 0;
    int n = 0;
    for (int i = 0; i < 40; i++) {
        const uint64_t now = 1000 + 33 * (uint64_t)i, made = now - made_before[i % 10];
        V3 at, v = {KSPEED, 0, 0}, drawn, want;
        runner_at(made, at), runner_at(now, want);
        fstep(&f, at, v, made, (double)now, drawn);
        if (i > 0) steps[n++] = drawn[0] - last;
        last = drawn[0];
        CHECK(approx(drawn[0], want[0], 0.001));   /* no lag while running: drawn where the runner is at this frame */
    }
    float lo = steps[0], hi = steps[0];
    for (int i = 1; i < n; i++) lo = fminf(lo, steps[i]), hi = fmaxf(hi, steps[i]);
    CHECK(hi - lo < 0.01f);   /* even steps (raw: 0.1 to 0.29 m) */
}

static void follow_no_overshoot_no_lag_on_a_stop(void) {
    CoopFollower f = {0};
    uint64_t now = 1000;
    V3 z = {0, 0, 0}, run = {KSPEED, 0, 0}, drawn, at;
    for (int i = 0; i < 10; i++, now += 33) runner_at(now, at), fstep(&f, at, run, now, (double)now, drawn);
    /* they stop dead: the place stays, velocity 0; behind it by a late sample: the follower closes the gap without passing it */
    V3 stop;
    runner_at(now - 33, stop);
    int frames = 0;
    for (; frames < 10; frames++, now += 33) {
        fstep(&f, stop, z, now, (double)now, drawn);
        CHECK(drawn[0] <= stop[0] + 1e-5f);
        if (eq3(drawn, stop)) break;
    }
    CHECK(eq3(drawn, stop));   /* exactly there */
    CHECK(frames <= 2);
    /* from behind (a gap left by a late sample), still: settles on it in a few frames, never past it */
    CoopFollower g = {0};
    now = 5000;
    fstep(&g, z, z, now, (double)now, drawn);
    const V3 to = {0.5f, 0, 0};
    CoopFollower eased = {0};
    fstep(&eased, z, z, now, (double)now, drawn);
    fstep(&eased, to, z, now + 33, (double)now + 33, drawn);
    CHECK(drawn[0] > 0.0f && drawn[0] < to[0]);   /* a gap of 0.5 m closes over a few frames: eased, not taken at once */
    CHECK(approx(drawn[0], to[0] * (1.0f - expf(-33.0f / COOP_FOLLOW_TAU_MS)), 1e-3));   /* by the short exponential */
    CoopFollower hitch = {0};   /* a frame after a long hitch counts as at most COOP_FOLLOW_MAX_STEP_MS: a still place 0.5 m on is not reached in it */
    fstep(&hitch, z, z, now, (double)now, drawn);
    fstep(&hitch, to, z, now + 1000, (double)now + 1000, drawn);
    CHECK(drawn[0] > 0.4f && drawn[0] < 0.49f);
    frames = 0;
    for (now += 33; frames < 20; frames++, now += 33) {
        fstep(&g, to, z, now, (double)now, drawn);
        CHECK(drawn[0] <= to[0]);
        if (eq3(drawn, to)) break;
    }
    CHECK(eq3(drawn, to));
    CHECK(frames <= 8);   /* under 0.3 s */
}

static void follow_a_still_sender_whose_place_creeps_is_followed_and_a_velocity_with_no_move_is_no_hold(void) {
    CoopFollower f = {0};
    uint64_t now = 1000;
    V3 z = {0, 0, 0}, drawn, moving = {1.0f, 0, 0};
    for (int i = 0; i < 20; i++, now += 16) fstep(&f, z, z, now, (double)now, drawn);
    CHECK(coop_follower_resting(&f));
    /* the sender says it is still (velocity 0) but its place creeps a millimetre a frame: followed, never held in a band around where it landed */
    for (int i = 1; i <= 20; i++, now += 16) {
        const V3 at = {0.001f * (float)i, 0, 0};
        fstep(&f, at, z, now, (double)now, drawn);
        CHECK(approx(drawn[0], at[0], 0.005));
    }
    CHECK(drawn[0] > 0.015f);   /* it did not stay where it landed */
    for (int i = 0; i < 20; i++, now += 16) fstep(&f, drawn, z, now, (double)now, drawn);
    CHECK(coop_follower_resting(&f));
    /* a velocity with no move of the place is not a hold: followed on (the sender is moving, whatever its place says) */
    const V3 held = {drawn[0], drawn[1], drawn[2]};
    for (int i = 0; i < 3; i++, now += 16) fstep(&f, held, moving, now, (double)now, drawn);
    CHECK(!coop_follower_resting(&f));
}

static void follow_velocity_past_the_place_is_cut(void) {
    CoopFollower f = {0};
    V3 z = {0, 0, 0}, drawn, at = {0.02f, 0, 0}, v = {6, 0, 0};
    fstep(&f, z, z, 1000, 1000, drawn);
    fstep(&f, at, v, 1033, 1033, drawn);   /* 2 cm ahead, but a velocity that would carry it 20 cm in a frame */
    CHECK(drawn[0] <= 0.02f + 1e-6f);
}

static void follow_a_big_jump_is_taken_at_once(void) {
    CoopFollower f = {0};
    V3 z = {0, 0, 0}, drawn, far = {30, 2, -4}, near_jump = {31, 2, -4};
    fstep(&f, z, z, 1000, 1000, drawn);
    fstep(&f, far, z, 1033, 1033, drawn);
    CHECK(eq3(drawn, far));
    fstep(&f, near_jump, z, 1066, 1066, drawn);   /* past COOP_FOLLOW_JUMP_M: the smoother eases it (coop_snap), here it is taken at once */
    CHECK(eq3(drawn, near_jump));
}

static void follow_ahead_is_capped_both_ways_bad_input_passes(void) {
    CoopFollower f = {0};
    V3 z = {0, 0, 0}, v = {6, 0, 0}, drawn;
    fstep(&f, z, v, 1000, 1500, drawn);   /* worked out 500 ms ago (a stall): taken forward by at most COOP_FOLLOW_AHEAD_MAX_MS */
    CHECK(approx(drawn[0], 6.0f * COOP_FOLLOW_AHEAD_MAX_MS / 1000.0f, 1e-5));
    CoopFollower g = {0};
    const V3 at = {1, 0, 0};
    V3 back, again;
    fstep(&g, at, v, 2000, 1990, back);   /* made after now (an even time runs a little behind): taken back by the velocity */
    CHECK(approx(back[0], 0.94f, 1e-5));
    fstep(&g, at, v, 0, 1990, again);
    CHECK(eq3(again, back));   /* the same frame twice: unchanged */
    CoopFollower h = {0};
    V3 far;
    fstep(&h, z, v, 2000, 1000, far);
    CHECK(approx(far[0], -6.0f * COOP_FOLLOW_AHEAD_MAX_MS / 1000.0f, 1e-5));
    const V3 bad = {NAN, 0, 0};
    V3 out;
    fstep(&g, bad, z, 0, 3000, out);
    CHECK(isnan(out[0]) && !g.have);
    const V3 badv = {0, INFINITY, 0};
    fstep(&h, at, badv, 0, 3100, out);
    CHECK(eq3(out, at) && !h.have);   /* a velocity that is no number: the place as it is, and the follower starts afresh */
    CoopFollower k = {0};
    fstep(&k, z, v, 0, 5000, drawn);   /* no time of its own (0: now): taken forward by nothing */
    CHECK(eq3(drawn, z));
}

static void follow_even_steps_at_60_and_10_fps(void) {
    const uint64_t frame_ms[2] = {16, 100};
    for (int k = 0; k < 2; k++) {
        CoopFollower f = {0};
        float last = 0, steps[30];
        int n = 0;
        for (int i = 0; i < 30; i++) {
            const uint64_t now = 1000 + frame_ms[k] * (uint64_t)i;
            const uint64_t made = now - (frame_ms[k] == 16 ? (uint64_t)(i % 2) * 8 : (uint64_t)((i * 37) % 95));
            V3 at, v = {KSPEED, 0, 0}, drawn, want;
            runner_at(made, at), runner_at(now, want);
            fstep(&f, at, v, made, (double)now, drawn);
            CHECK(approx(drawn[0], want[0], 0.001));
            if (i > 0) steps[n++] = drawn[0] - last;
            last = drawn[0];
        }
        float lo = steps[0], hi = steps[0];
        for (int i = 1; i < n; i++) lo = fminf(lo, steps[i]), hi = fmaxf(hi, steps[i]);
        CHECK(hi - lo < 0.01f);
    }
}

/* ---- the even frame time */

/* The owner's B game: ~28 fps, frames 22 to 40 ms apart, now and then one over 40 ms. A fixed pattern, so the test is the same every run. */
static uint64_t owner_frame(int i, uint64_t *t) {
    static const uint64_t gaps[16] = {24, 38, 27, 33, 23, 41, 30, 36, 22, 35, 29, 45, 26, 31, 39, 25};
    const uint64_t at = *t;
    *t += gaps[i % 16];
    return at;
}

static void cadence_uneven_frames_become_even(void) {
    CoopCadence c = {0};
    uint64_t t = 10000;
    double last = 0, lo = 1e9, hi = 0;
    for (int i = 0; i < 300; i++) {
        const uint64_t frame = owner_frame(i, &t);
        const double s = coop_cadence_at(&c, frame);
        CHECK(s <= (double)frame + COOP_CADENCE_RESYNC_MS);
        CHECK(fabs(s - (double)frame) < 40.0);
        if (i >= 60) lo = fmin(lo, s - last), hi = fmax(hi, s - last);
        last = s;
    }
    CHECK(lo > 25.0);   /* raw: 22 to 45 ms */
    CHECK(hi < 36.0);
    CHECK(fabs(coop_cadence_period_ms(&c) - 31.5) < 0.08 * 32.5);
}

static void cadence_same_frame_hitch_and_a_clock_going_back(void) {
    CoopCadence c = {0};
    CHECK(coop_cadence_at(&c, 1000) == 1000.0);
    CHECK(coop_cadence_at(&c, 1033) > 1000.0);
    const double t = coop_cadence_at(&c, 1066);
    CHECK(coop_cadence_at(&c, 1066) == t);
    CHECK(coop_cadence_at(&c, 1067) == t);   /* a caller reading the clock per call, same frame */
    CHECK(coop_cadence_at(&c, 2000) == 2000.0);   /* a load: from the real time again */
    CHECK(coop_cadence_at(&c, 500) == 500.0);     /* back: afresh */
}

static void cadence_slow_even_frames_stay_smooth_a_resync_never_goes_back(void) {
    const uint64_t frame_ms[2] = {143, 250};   /* 7 and 4 fps */
    for (int k = 0; k < 2; k++) {
        CoopCadence c = {0};
        double last = coop_cadence_at(&c, 1000);
        double lo = 1e9, hi = 0;
        for (uint64_t i = 1; i < 40; i++) {
            const uint64_t jitter = (i % 3) * 20;   /* uneven too */
            const double t = coop_cadence_at(&c, 1000 + i * frame_ms[k] + jitter);
            if (i > 10) {
                CHECK(t - last > 0.6 * (double)frame_ms[k]);
                CHECK(t - last < 1.4 * (double)frame_ms[k]);
                lo = fmin(lo, t - last), hi = fmax(hi, t - last);
            }
            last = t;
        }
        CHECK(hi - lo < 25.0);   /* the raw gaps differ by 60 ms: slow frames are made even too, not resynced to the raw time each frame */
    }
    /* slow frames, then a burst of fast ones, a hitch and slow again: the time never goes back */
    CoopCadence c = {0};
    uint64_t now = 1000;
    double last = coop_cadence_at(&c, now);
    const uint64_t gaps[] = {140, 150, 145, 10, 8, 9, 7, 400, 33, 33, 200, 5, 140, 6, 6, 6, 6, 300};
    for (int round = 0; round < 5; round++)
        for (size_t i = 0; i < sizeof gaps / sizeof gaps[0]; i++) {
            now += gaps[i];
            const double t = coop_cadence_at(&c, now);
            CHECK(t >= last);
            CHECK(t <= (double)now + 2.5 * 150.0);
            last = t;
        }
}

/* ---- the proof metrics */

static void steps_reads_even_steps_a_wobble_and_a_second_writer(void) {
    CoopFollowSteps s = {0};
    CoopFollowStepsReport r = {0};
    int got = 0;
    for (uint64_t i = 0; i <= 160 && !got; i++) {
        const float x = 0.2f * (float)i + (i % 2 ? 0.05f : 0.0f);   /* 0.25 / 0.15 steps */
        const V3 drawn = {x, 0, 0}, read = {x - 0.15f, 0, 0};   /* 0.15 m after our last write: the game moved it */
        got = coop_follow_steps_step(&s, i == 0 ? NULL : read, drawn, 1000 + i * 33, &r);
    }
    CHECK(got && r.frames > 100);
    CHECK(approx(r.mean_step, 0.2f, 0.02));
    CHECK(r.uneven > 0.4f);
    CHECK(r.uneven_max < 0.7f && r.uneven_max > 0.6f);   /* the worst frame: |1 - 0.25 / 0.15| */
    CHECK(r.game_moved > 0.0f);
    CoopFollowSteps even = {0};
    CoopFollowStepsReport e = {0};
    got = 0;
    for (uint64_t i = 0; i <= 160 && !got; i++) {
        const V3 drawn = {0.2f * (float)i, 0, 0};
        got = coop_follow_steps_step(&even, drawn, drawn, 1000 + i * 33, &e);
    }
    CHECK(got && e.uneven < 0.01f);
    CHECK(approx(e.game_moved, 0.2f, 0.02));   /* read = this frame's draw */
}

/* the Steps metric of a runner followed at the owner's frames, on the raw or the Cadence time; the place is worked out at a present up to 16 ms before the frame */
static CoopFollowStepsReport run_owner(int even) {
    CoopFollower f = {0};
    CoopCadence cadence = {0};
    CoopFollowSteps steps = {0};
    CoopFollowStepsReport last = {0}, r;
    uint64_t t = 10000;
    int have = 0;
    for (int i = 0; i < 400; i++) {
        const uint64_t now = owner_frame(i, &t), made = now - (uint64_t)((i * 7) % 17);
        const double time = even ? coop_cadence_at(&cadence, now) : (double)now;
        V3 at, v = {KSPEED, 0, 0}, drawn;
        runner_at(made, at);
        fstep(&f, at, v, made, time, drawn);
        if (coop_follow_steps_step(&steps, NULL, drawn, now, &r)) last = r, have = 1;
    }
    CHECK(have);
    return last;
}

static void follow_owner_frames_even_on_the_cadence_not_on_the_raw_time(void) {
    const CoopFollowStepsReport raw = run_owner(0), even = run_owner(1);
    printf("  owner's ~28 fps frames: uneven raw %.3f, on the even time %.3f\n", raw.uneven, even.uneven);
    CHECK(raw.uneven > 0.2f);   /* the owner's "jitter a little, a little choppy" */
    CHECK(even.uneven < 0.08f);
    CHECK(approx(even.mean_step, raw.mean_step, 0.05));   /* no slower */
}

/* the place and velocity handed in wobble around the true path as the poses' curve does: a fixed pseudo-random +-1 cm on the place and
   +-0.3 m/s on the velocity, each frame */
static uint32_t wobble_state;
static float wobble(void) {
    wobble_state = wobble_state * 1664525u + 1013904223u;
    return (float)(wobble_state >> 8) / (float)(1u << 23) - 1.0f;   /* -1 to 1 */
}

/* a walker followed on the even time at frames gap_ms apart in turn, the place worked out at a present up to 16 ms before each frame, with the wobble */
static CoopFollowStepsReport walk(const uint64_t *gap_ms, int ngaps, float wobble_m, float wobble_v, float *worst_off) {
    CoopFollower f = {0};
    CoopCadence cadence = {0};
    CoopFollowSteps steps = {0};
    CoopFollowStepsReport last = {0}, r;
    uint64_t now = 10000;
    float off = 0;
    int have = 0;
    wobble_state = 12345;
    for (int i = 0; i < 2000 && now < 10000 + 12000; i++) {
        now += gap_ms[i % ngaps];
        const uint64_t made = now - (uint64_t)((i * 7) % 17);
        const float t = (float)made / 1000.0f;
        const V3 at = {KWALK * t + wobble_m * wobble(), 0, wobble_m * wobble()};
        const V3 v = {KWALK + wobble_v * wobble(), 0, wobble_v * wobble()};
        const double even = coop_cadence_at(&cadence, now);
        V3 drawn;
        fstep(&f, at, v, made, even, drawn);
        if (i > 20) off = fmaxf(off, fabsf(drawn[0] - KWALK * (float)even / 1000.0f));
        if (coop_follow_steps_step(&steps, NULL, drawn, now, &r)) last = r, have = 1;
    }
    if (worst_off) *worst_off = off;
    CHECK(have);
    return last;
}

static void follow_a_slow_walk_with_a_wobbling_place_is_even_at_7_28_60_fps(void) {
    static const uint64_t p7[] = {55, 140, 70, 120, 90, 60, 130, 80};                          /* the owner's 7-18 fps */
    static const uint64_t p28[] = {24, 38, 27, 33, 23, 41, 30, 36, 22, 35, 29, 45};            /* the owner's ~28 fps */
    static const uint64_t p60[] = {16, 17, 16, 17, 17, 16};                                    /* 60 fps */
    const uint64_t *patterns[3] = {p7, p28, p60};
    const int sizes[3] = {8, 12, 6};
    for (int k = 0; k < 3; k++) {
        float off = 0;
        const CoopFollowStepsReport clean = walk(patterns[k], sizes[k], 0, 0, NULL), r = walk(patterns[k], sizes[k], 0.01f, 0.3f, &off);
        printf("  frames from %llu ms: uneven %.3f (clean %.3f, worst %.3f), mean step %.4f, worst off the path %.3f\n", (unsigned long long)patterns[k][0], r.uneven,
               clean.uneven, r.uneven_max, r.mean_step, off);
        CHECK(r.uneven < 0.1f);                                 /* daurosk's target (jitter-3) */
        CHECK(approx(r.mean_step, clean.mean_step, 0.05));      /* no slower */
        CHECK(off < 0.03f);                                     /* and still on the path, within 3 cm */
    }
}

static void follow_the_velocity_is_smoothed_a_stop_still_stops_at_once(void) {
    CoopFollower f = {0};
    uint64_t now = 1000;
    V3 z = {0, 0, 0}, w = {KWALK, 0, 0}, drawn;
    fstep(&f, z, w, now, (double)now, drawn);
    now += 33;   /* one frame's velocity far off (a wobble): the step moves only part of the way toward it */
    const V3 at = {KWALK * 0.033f, 0, 0}, off = {KWALK + 1.0f, 0, 0};
    fstep(&f, at, off, now, (double)now, drawn);
    CHECK(drawn[0] < KWALK * 0.033f + 1.0f * 0.033f * 0.5f);
    /* stopped: still at once, settled exactly where they stopped, never past it */
    const V3 stop = {0.1f, 0, 0};
    for (int i = 0; i < 6; i++) {
        now += 33;
        fstep(&f, stop, z, now, (double)now, drawn);
        CHECK(drawn[0] <= stop[0] + 1e-6f);
    }
    CHECK(eq3(drawn, stop));
}

/* ---- the heading */

static float turn_diff(float a, float b) { return coop_turn_between(a, b); }

static void turn_a_steady_turn_worked_out_at_uneven_times_is_even(void) {
    CoopTurner t = {0};
    const float rate = 3.0f;   /* rad a second (a quick turn) */
    const uint64_t made_before[] = {0, 16, 3, 12, 16, 0, 8, 15, 1, 10};
    float turns[40], last = 0, lo = 0, hi = 0;
    int n = 0;
    for (int i = 0; i < 40; i++) {
        const uint64_t now = 1000 + 33 * (uint64_t)i, made = now - made_before[i % 10];
        float yaw;
        coop_turner_step(&t, rate * (float)(made - 1000) / 1000.0f, made, (double)now, &yaw);
        if (i > 15) {   /* the turn rate learnt */
            turns[n++] = turn_diff(yaw, last);
            const float at = (float)((double)(now - 1000) - COOP_TURN_LAG_MS) / 1000.0f;   /* drawn COOP_TURN_LAG_MS behind (never past a turn that stops) */
            CHECK(fabsf(turn_diff(yaw, rate * at)) < 0.01f * (1.0f + rate * at));
        }
        last = yaw;
    }
    lo = hi = turns[0];
    for (int i = 1; i < n; i++) lo = fminf(lo, turns[i]), hi = fmaxf(hi, turns[i]);
    CHECK(hi - lo < 0.01f);   /* raw: 0.05 to 0.14 rad */
}

static void turn_settles_when_the_turn_stops_a_big_turn_is_at_once_bad_input_passes(void) {
    CoopTurner t = {0};
    uint64_t now = 1000;
    float drawn;
    for (int i = 0; i < 20; i++, now += 33) coop_turner_step(&t, 2.0f * (float)(now - 1000) / 1000.0f, now, (double)now, &drawn);
    const float stop = 2.0f * (float)(now - 33 - 1000) / 1000.0f;
    for (int i = 0; i < 40; i++, now += 33) coop_turner_step(&t, stop, now, (double)now, &drawn);
    CHECK(fabsf(turn_diff(drawn, stop)) < 1e-3f);
    const float back = stop + 3.0f;   /* a respawn facing the other way: at once */
    coop_turner_step(&t, back, now, (double)now, &drawn);
    CHECK(fabsf(turn_diff(drawn, back)) < 1e-4f);
    coop_turner_step(&t, NAN, now + 33, (double)now + 33, &drawn);
    CHECK(isnan(drawn));
    /* across the seam at pi: the short way round, a turn of a tenth of a radian is followed as one */
    CoopTurner seam = {0};
    float yaw, last_yaw = 0;
    for (int i = 0; i < 60; i++) {
        const uint64_t t0 = 5000 + 33u * (uint64_t)i;
        const float h = 2.8f + 3.0f * (float)(t0 - 5000) / 1000.0f;   /* 2.8 rad on at 3 rad a second: through pi to the other side */
        coop_turner_step(&seam, h, t0, (double)t0, &yaw);
        if (i > 20) CHECK(fabsf(turn_diff(yaw, last_yaw)) < 0.2f);
        last_yaw = yaw;
    }
    CHECK(t.rate == 0.0f && !t.have);
}

static void turn_a_quick_turn_that_stops_never_passes_the_heading_and_settles(void) {
    const float rates[3] = {3.0f, 6.0f, 10.0f};   /* rad a second */
    const uint64_t frames[3] = {16, 33, 100};
    const uint64_t made_before[] = {0, 16, 3, 12, 16, 0, 8, 15, 1, 10};
    for (int a = 0; a < 3; a++)
        for (int b = 0; b < 3; b++) {
            CoopTurner t = {0};
            CoopCadence cadence = {0};
            uint64_t now = 1000;
            const uint64_t stop_ms = 1600;
            const float stop = rates[a] * (float)(stop_ms - 1000) / 1000.0f;
            float most = -10.0f, drawn = 0, unwrapped = 0, previous = 0;   /* (the heading goes past pi: followed unwrapped, as the heading it follows is) */
            for (int i = 0; now < 3000; i++, now += frames[b]) {
                const uint64_t made = now - made_before[i % 10], m = made < stop_ms ? made : stop_ms;
                const float yaw = rates[a] * (float)(m - 1000) / 1000.0f;
                coop_turner_step(&t, yaw, made, coop_cadence_at(&cadence, now), &drawn);
                unwrapped = i ? unwrapped + turn_diff(drawn, previous) : drawn;
                previous = drawn;
                most = fmaxf(most, unwrapped - stop);
            }
            CHECK(most <= 0.001f);                          /* never past the heading */
            CHECK(fabsf(turn_diff(drawn, stop)) < 1e-3f);   /* and settled on it */
        }
}

static void turn_an_easing_stop_never_passes_the_heading(void) {
    CoopTurner t = {0};
    CoopCadence cadence = {0};
    /* turning, then slowing to a stop over 0.3 s (the poses' curve eases it), then still: the smoothed rate would carry it past; it is cut at the heading */
    float h = 0, most = 0, drawn = 0;
    uint64_t now = 1000;
    for (int i = 0; i < 60; i++, now += 30) {
        const float slow = i < 20 ? 1.0f : fmaxf(0.0f, 1.0f - (float)(i - 20) / 10.0f);
        h += 3.0f * slow * 0.030f;
        coop_turner_step(&t, h, now, coop_cadence_at(&cadence, now), &drawn);
        if (i >= 20) most = fmaxf(most, turn_diff(drawn, h));
        if (i == 59) CHECK(fabsf(turn_diff(drawn, h)) < 1e-3f);   /* settled on the heading they stopped at */
    }
    CHECK(most <= 0.001f);
    /* a turn that slows to a crawl, speeds up, reverses and stops, at random, on frames of 16 to 140 ms: the drawn heading is never carried across the heading
       it follows within a frame (the rate it was learnt at, smoothed over 60 ms, would carry it past it: it is cut at it) */
    rng = 5;
    int crossings = 0, frames_seen = 0;
    for (int seed = 0; seed < 40; seed++) {
        CoopTurner turn = {0};
        CoopCadence cadence2 = {0};
        float h2 = 0, rate = 0, last_drawn = 0;
        now = 1000;
        for (int i = 0; i < 400; i++) {
            now += 16 + (uint64_t)(rnd() % 125);
            if (rnd() % 6 == 0) rate = (float)((int)(rnd() % 17) - 8) * (rnd() % 3 ? 1.0f : 0.05f);   /* -8 to 8 rad a second, now and then a crawl */
            h2 += rate * 0.05f;
            coop_turner_step(&turn, h2, now, coop_cadence_at(&cadence2, now), &drawn);
            if (i > 3) {
                const float before = turn_diff(last_drawn, turn.want), after = turn_diff(drawn, turn.want);
                frames_seen++;
                if (before * after < -1e-9f) crossings++;
            }
            last_drawn = drawn;
        }
    }
    CHECK(frames_seen > 10000);
    CHECK(crossings == 0);
}

static void follow_an_easing_stop_passes_the_stop_by_at_most_the_pass_distance(void) {
    CoopFollower f = {0};
    CoopCadence cadence = {0};
    /* walking, then slowing to a stop over 0.3 s (the poses' curve eases it), then still */
    float x = 0, most = 0;
    uint64_t now = 1000;
    for (int i = 0; i < 60; i++, now += 30) {
        const float slow = i < 20 ? 1.0f : fmaxf(0.0f, 1.0f - (float)(i - 20) / 10.0f), v = KWALK * slow;
        x += v * 0.030f;
        const V3 at = {x, 0, 0}, vel = {v, 0, 0};
        V3 drawn;
        fstep(&f, at, vel, now, coop_cadence_at(&cadence, now), drawn);
        if (i >= 20) most = fmaxf(most, drawn[0] - x);
        if (i == 59) CHECK(approx(drawn[0], x, 1e-5));   /* settled where they stopped */
    }
    CHECK(most <= COOP_FOLLOW_PASS_M + 1e-3f);   /* 2 cm (and float rounding) */
}

/* ---- a body that is really still */

static void idle_a_really_still_player_is_drawn_exactly_still_after_a_stop(void) {
    CoopFollower f = {0};
    CoopTurner turner = {0};
    CoopCadence cadence = {0};
    CoopFollowStillness meter = {0};
    uint64_t now = 1000;
    float x = 0;
    V3 drawn, z = {0, 0, 0}, walk_v = {KWALK, 0, 0};
    float turned;
    /* walking and turning, then still (the sender's velocity 0, one place, one heading) */
    for (int i = 0; i < 30; i++) {
        now += 16 + (uint64_t)(i % 3) * 8;
        x += KWALK * 0.02f;
        const double t = coop_cadence_at(&cadence, now);
        const V3 at = {x, 0, 0};
        fstep(&f, at, walk_v, now - 5, t, drawn);
        coop_turner_step(&turner, 0.02f * (float)i, now - 5, t, &turned);
    }
    const V3 at = {x, 0, 0};
    const float heading = 0.58f;
    V3 first_held = {0};
    float first_turn = 0;
    int have_first = 0, moved = 0, got = 0;
    CoopFollowStillReport report = {0};
    for (int i = 0; i < 400; i++) {
        now += 16 + (uint64_t)(i % 3) * 8;   /* uneven frames */
        const double t = coop_cadence_at(&cadence, now);
        fstep(&f, at, z, now - 5, t, drawn);
        coop_turner_step(&turner, heading, now - 5, t, &turned);
        if (i < 20) continue;   /* landing */
        if (coop_follow_stillness_step(&meter, 1, at, &heading, drawn, &turned, now, &report)) got = 1;
        if (!have_first) memcpy(first_held, drawn, sizeof drawn), first_turn = turned, have_first = 1;
        moved += !eq3(drawn, first_held) || turned != first_turn;
    }
    CHECK(moved == 0);
    CHECK(coop_follower_resting(&f));
    CHECK(eq3(first_held, at));
    CHECK(fabsf(turn_diff(first_turn, heading)) < 1e-4f);
    CHECK(got);
    CHECK(report.held == report.frames);
    CHECK(report.drawn_step == 0.0f);
    CHECK(report.drawn_turn == 0.0f);
}

static void idle_a_steady_slow_move_and_a_slow_turn_are_drawn_every_frame_never_stop_go(void) {
    const float speeds[3] = {0.01f, 0.05f, 0.09f};   /* metres a second, all under COOP_FOLLOW_IDLE_SPEED */
    const float rates[3] = {0.05f, 0.2f, 0.29f};     /* rad a second, ~3-17 degrees */
    for (int a = 0; a < 3; a++)
        for (int b = 0; b < 3; b++) {
            const float speed = speeds[a], rate = rates[b];
            CoopFollower f = {0};
            CoopTurner turner = {0};
            CoopCadence cadence = {0};
            uint64_t now = 1000;
            V3 z = {0, 0, 0}, drawn;
            float yaw;
            /* still first (it lands and holds), then the slow move and turn start */
            for (int i = 0; i < 30; i++, now += 16) {
                fstep(&f, z, z, now, coop_cadence_at(&cadence, now), drawn);
                coop_turner_step(&turner, 0.0f, now, coop_cadence_at(&cadence, now), &yaw);
            }
            CHECK(coop_follower_resting(&f));
            const uint64_t start = now;
            float last_x = 0, last_yaw = 0, worst_lag = 0;
            int stalled = 0, turn_stalled = 0, frames = 0, have = 0;
            for (int i = 0; i < 250; i++) {
                now += 16 + (uint64_t)(i % 3) * 8;
                const float s = (float)(now - start) / 1000.0f;
                const double t = coop_cadence_at(&cadence, now);
                const V3 at = {speed * s, 0, 0}, v = {speed, 0, 0};
                fstep(&f, at, v, now, t, drawn);
                coop_turner_step(&turner, rate * s, now, t, &yaw);
                if (i >= 10 && have) {   /* past the start */
                    frames++;
                    stalled += drawn[0] <= last_x;
                    turn_stalled += yaw <= last_yaw;
                    worst_lag = fmaxf(worst_lag, speed * s - drawn[0]);
                }
                last_x = drawn[0], last_yaw = yaw, have = 1;
            }
            CHECK(frames > 200);
            CHECK(stalled == 0);        /* it moves on every frame */
            CHECK(turn_stalled == 0);   /* and turns on every frame */
            CHECK(worst_lag < 0.005f);  /* within 5 mm of the place, no band built up */
            CHECK(!coop_follower_resting(&f));
        }
}

static void idle_a_real_start_a_walk_away_and_a_turn_follow_at_once_from_the_hold(void) {
    CoopFollower f = {0};
    CoopTurner turner = {0};
    uint64_t now = 1000;
    V3 z = {0, 0, 0}, drawn;
    float yaw;
    for (int i = 0; i < 30; i++, now += 16) {
        fstep(&f, z, z, now, (double)now, drawn);
        coop_turner_step(&turner, 0.0f, now, (double)now, &yaw);
    }
    CHECK(coop_follower_resting(&f));
    /* they walk off at 1.4 m/s along x and turn at 6 rad/s: it moves on the first frame */
    const uint64_t start = now;
    for (int i = 0; i < 30; i++, now += 16) {
        const float s = (float)(now - start) / 1000.0f;
        const V3 at = {1.4f * s, 0, 0}, v = {1.4f, 0, 0};
        fstep(&f, at, v, now, (double)now, drawn);
        coop_turner_step(&turner, fminf(6.0f * s, 1.5f), now, (double)now, &yaw);
        if (i >= 1) {
            CHECK(!coop_follower_resting(&f));
            CHECK(drawn[0] > 0.0f);
            CHECK(drawn[0] >= 1.4f * s - 0.03f);   /* no more lag than the follow has anyway */
        }
        if (i == 2) CHECK(yaw > 0.05f);   /* turning too */
    }
}

static void idle_a_place_and_heading_that_settle_a_little_away_are_landed_on_exactly(void) {
    CoopFollower f = {0};
    CoopTurner turner = {0};
    uint64_t now = 1000;
    V3 z = {0, 0, 0}, drawn = {0};
    float turned = 0;
    for (int i = 0; i < 20; i++, now += 16) {
        fstep(&f, z, z, now, (double)now, drawn);
        coop_turner_step(&turner, 0.0f, now, (double)now, &turned);
    }
    CHECK(coop_follower_resting(&f));
    /* a stop's last millimetres: the place moves 8 mm slowly, then holds still exactly there */
    const V3 to = {0.008f, 0, 0};
    for (int i = 0; i < 60; i++, now += 16) {
        const float k = fminf(1.0f, (float)i / 10.0f);
        const int moving = i < 10;
        const V3 at = {to[0] * k, 0, 0}, v = {moving ? 0.05f : 0.0f, 0, 0};
        fstep(&f, at, v, now, (double)now, drawn);
        coop_turner_step(&turner, 0.012f * k, now, (double)now, &turned);
    }
    CHECK(eq3(drawn, to));
    CHECK(coop_follower_resting(&f));
    CHECK(fabsf(turn_diff(turned, 0.012f)) < 1e-4f);
}

static void idle_a_hold_ignores_the_noise_of_a_sender_that_is_not_quite_still(void) {
    CoopFollower f = {0};
    CoopTurner turner = {0};
    CoopCadence cadence = {0};
    uint64_t now = 1000;
    V3 z = {0, 0, 0}, drawn, first = {0};
    float turned = 0, first_turn = 0;
    for (int i = 0; i < 120; i++) {
        now += 16 + (uint64_t)(i % 3) * 8;
        const double t = coop_cadence_at(&cadence, now);
        const float noise = i < 40 ? 0.0f : 4e-6f * (float)(i % 2);   /* past landing: the handed-in place and heading wobble by a few micro-units */
        const V3 at = {1.0f + noise, 2.0f, 3.0f - noise};
        fstep(&f, at, z, now - 5, t, drawn);
        coop_turner_step(&turner, 0.5f + noise, now - 5, t, &turned);
        if (i == 39) memcpy(first, drawn, sizeof first), first_turn = turned;
        if (i >= 40) {
            CHECK(eq3(drawn, first));   /* exactly where it landed: no closing arithmetic at all */
            CHECK(turned == first_turn);
        }
    }
    CHECK(coop_follower_resting(&f) && turner.resting);
}

static void idle_the_still_meter_counts_only_still_frames_and_reads_a_drawn_wobble(void) {
    CoopFollowStillness meter = {0};
    CoopFollowStillReport report = {0};
    int got = 0;
    uint64_t now = 1000;
    for (int i = 0; i < 400 && !got; i++, now += 16) {
        const int still = i % 2 == 0;
        const V3 p = {0.001f * (float)(i % 2), 0, 0};
        got = coop_follow_stillness_step(&meter, still, p, NULL, p, NULL, now, &report);
    }
    CHECK(got);
    CHECK(report.frames > 100);
    CHECK(report.held == 0);
    CHECK(approx(report.drawn_step, 0.001f, 1e-5));
    CHECK(report.in_turn == 0.0f);
}

/* ---- the jump after a cutscene */

/* Draws `frames` frames 33 ms apart toward target, from now; the longest drawn step. */
static float run_smoother(CoopSmoother *s, const float target[3], uint64_t *now, int frames, float *last) {
    CoopSnapMeter m = {0};
    float worst = 0, snap;
    if (s->have_drawn) coop_snap_meter_step(&m, s->drawn, &snap);
    for (int i = 0; i < frames; i++) {
        *now += 33;
        V3 d;
        coop_smoother_step(s, target, *now, 1, NULL, d);
        if (s->have_drawn && coop_snap_meter_step(&m, d, &snap)) worst = fmaxf(worst, snap);
        if (last) memcpy(last, d, sizeof(V3));
    }
    return worst;
}

static void snap_the_first_place_and_walking_are_drawn_as_given(void) {
    CoopSmoother s = {0};
    V3 out;
    const V3 a = {1, 2, 3}, b = {1.2f, 2, 3};
    coop_smoother_step(&s, a, 0, 1, NULL, out);
    CHECK(eq3(out, a));
    coop_smoother_step(&s, b, 33, 1, NULL, out);
    CHECK(eq3(out, b));
    CHECK(!coop_smoother_easing(&s));
}

static void snap_a_cutscene_end_of_4_m_is_eased_no_drawn_step_past_the_snap_distance(void) {
    CoopSmoother s = {0};
    uint64_t now = 0;
    V3 z = {0, 0, 0}, out, last;
    coop_smoother_step(&s, z, now, 1, NULL, out);
    float jump = 0;
    now += 33;
    const V3 four = {4, 0, 0};
    coop_smoother_step(&s, four, now, 1, &jump, out);   /* the place jumps 4 m at once (the end of a door cutscene before the fix) */
    CHECK(eq3(out, z));
    CHECK(approx(jump, 4.0f, 1e-5));
    CHECK(coop_smoother_easing(&s));
    CHECK(run_smoother(&s, four, &now, 30, last) == 0.0f);   /* no snap */
    CHECK(approx(last[0], 4.0f, 1e-5));                      /* and it got there */
    CHECK(!coop_smoother_easing(&s));
}

static void snap_a_long_jump_closes_at_the_ease_speed_still_no_snap_at_30_fps(void) {
    CoopSmoother s = {0};
    uint64_t now = 0;
    V3 z = {0, 0, 0}, last;
    coop_smoother_step(&s, z, now, 1, NULL, last);
    CHECK(coop_snap_ease_ms(15.0f) == 1000);
    CHECK(coop_snap_ease_ms(1.0f) == 250);
    CHECK(coop_snap_ease_ms(1.0f) == COOP_SNAP_EASE_MS);
    CHECK(coop_snap_ease_ms(NAN) == COOP_SNAP_EASE_MS);
    const V3 far = {15, 0, 0};
    CHECK(run_smoother(&s, far, &now, 60, last) == 0.0f);
    CHECK(approx(last[0], 15.0f, 1e-5));
}

static void snap_while_easing_the_targets_own_movement_is_followed(void) {
    CoopSmoother s = {0};
    uint64_t now = 0;
    V3 z = {0, 0, 0}, out, t = {3, 0, 0};
    coop_smoother_step(&s, z, now, 1, NULL, out);
    now += 33;
    coop_smoother_step(&s, t, now, 1, NULL, out);   /* jump: the ease starts */
    /* they walk on 0.2 m a frame; the drawn place keeps closing in and ends on them */
    CoopSnapMeter m = {0};
    float snap, x = 3.0f;
    coop_snap_meter_step(&m, s.drawn, &snap);
    for (int i = 0; i < 20; i++) {
        now += 33;
        x += 0.2f;
        const V3 at = {x, 0, 0};
        coop_smoother_step(&s, at, now, 1, NULL, out);
        CHECK(!coop_snap_meter_step(&m, out, &snap));
    }
    CHECK(approx(out[0], x, 1e-5));
}

static void snap_a_warp_is_drawn_at_once_and_counted_as_a_warp_not_a_near_snap(void) {
    CoopSmoother s = {0};
    CoopSnapMeter m = {0};
    V3 z = {0, 0, 0}, out;
    float snap = 0;
    coop_smoother_step(&s, z, 0, 1, NULL, out);
    coop_snap_meter_step(&m, z, &snap);
    const V3 far = {50, 0, 0};
    coop_smoother_step(&s, far, 33, 1, NULL, out);
    CHECK(eq3(out, far));
    CHECK(!coop_smoother_easing(&s));
    CHECK(coop_snap_meter_step(&m, out, &snap));
    CHECK(approx(snap, 50.0f, 1e-5));
    CHECK(m.snaps == 1);
    CHECK(m.near_snaps == 0);
}

static void snap_the_meter_counts_a_near_snap_and_set_starts_again_with_no_ease(void) {
    CoopSnapMeter m = {0};
    float snap;
    const V3 z = {0, 0, 0}, half = {0.5f, 0, 0}, three = {3, 0, 0}, hundred = {100, 0, 0};
    coop_snap_meter_step(&m, z, &snap);
    CHECK(!coop_snap_meter_step(&m, half, &snap));
    CHECK(coop_snap_meter_step(&m, three, &snap));
    CHECK(m.near_snaps == 1);
    coop_snap_meter_reset(&m);
    CHECK(!coop_snap_meter_step(&m, hundred, &snap));
    CoopSmoother s = {0};
    V3 out;
    const V3 five = {5, 0, 0};
    coop_smoother_step(&s, z, 0, 1, NULL, out);
    coop_smoother_set(&s, five);   /* hidden at their place: shown again there, no ease from the old spot */
    coop_smoother_step(&s, five, 33, 1, NULL, out);
    CHECK(eq3(out, five));
    CHECK(!coop_smoother_easing(&s));
    /* a set in the middle of an ease ends it: the body is drawn where it was set and the old gap is not closed */
    CoopSmoother e = {0};
    coop_smoother_step(&e, z, 0, 1, NULL, out);
    coop_smoother_step(&e, three, 33, 1, NULL, out);
    CHECK(coop_smoother_easing(&e));
    coop_smoother_set(&e, five);
    CHECK(!coop_smoother_easing(&e));
    coop_smoother_step(&e, five, 66, 1, NULL, out);
    CHECK(eq3(out, five));
}

static void snap_a_broken_place_is_passed_through_not_eased(void) {
    CoopSmoother s = {0};
    V3 z = {0, 0, 0}, out;
    coop_smoother_step(&s, z, 0, 1, NULL, out);
    const V3 bad = {NAN, 0, 0}, ok = {0.1f, 0, 0};
    coop_smoother_step(&s, bad, 33, 1, NULL, out);
    CHECK(isnan(out[0]));
    coop_smoother_step(&s, ok, 66, 1, NULL, out);
    CHECK(eq3(out, ok));
}

static void snap_while_held_a_jump_is_a_real_teleport_drawn_at_once(void) {
    CoopSmoother s = {0};
    V3 z = {0, 0, 0}, out;
    float jump = 0;
    coop_smoother_step(&s, z, 0, 0, NULL, out);
    const V3 two = {2, 0, 0}, moved = {2.3f, 0, 0};
    coop_smoother_step(&s, two, 33, 0, &jump, out);
    CHECK(eq3(out, two));
    CHECK(approx(jump, 2.0f, 1e-5));
    CHECK(!coop_smoother_easing(&s));
    coop_smoother_step(&s, moved, 66, 0, &jump, out);   /* their event moving them smoothly is no jump */
    CHECK(eq3(out, moved));
    CHECK(jump == 0.0f);
}

static void snap_a_jump_is_the_targets_own_move_so_running_during_a_long_ease_starts_no_new_one(void) {
    CoopSmoother s = {0};
    uint64_t now = 0;
    V3 z = {0, 0, 0}, out;
    coop_smoother_step(&s, z, now, 1, NULL, out);
    now += 33;
    float jump = 0;
    const V3 far = {15, 0, 0};
    coop_smoother_step(&s, far, now, 1, &jump, out);   /* a 15 m gap: closes over 1 s */
    CHECK(approx(jump, 15.0f, 1e-5));
    /* they run on at 0.5 m a frame: ease plus run is more than the snap distance a frame, but the target's own move is not, so the ease goes on with no stop */
    float x = 15.0f, last = s.drawn[0];
    for (int i = 0; i < 20; i++) {
        now += 33;
        x += 0.5f;
        const V3 at = {x, 0, 0};
        coop_smoother_step(&s, at, now, 1, &jump, out);
        CHECK(jump == 0.0f);
        CHECK(out[0] > last);
        last = out[0];
    }
    CHECK(coop_smoother_easing(&s));
}

static void snap_a_new_puppet_eases_from_where_the_game_made_it(void) {
    CoopSmoother s = {0};
    uint64_t now = 0;
    V3 z = {0, 0, 0}, out, last;
    const V3 target = {0.835f, 0, 0};
    /* the game made it where its player was a few frames ago; the player is 0.835 m on now */
    coop_smoother_spawned(&s, z, target);
    float jump = 0;
    coop_smoother_step(&s, target, now, 1, &jump, out);
    CHECK(eq3(out, z));   /* drawn where it was made */
    CHECK(coop_smoother_from_spawn(&s));
    CHECK(approx(jump, 0.835f, 1e-5));
    CHECK(run_smoother(&s, target, &now, 15, last) == 0.0f);   /* no drawn step past the snap distance */
    CHECK(approx(last[0], 0.835f, 1e-5));
    CHECK(!coop_smoother_from_spawn(&s));   /* later steps are ordinary */
    /* spawned after the first step changes nothing (only a new puppet) */
    const V3 f50 = {50, 0, 0}, p9 = {0.9f, 0, 0};
    coop_smoother_spawned(&s, f50, p9);
    coop_smoother_step(&s, p9, now + 33, 1, NULL, out);
    CHECK(eq3(out, p9));
    /* reset (a new puppet in the slot) forgets it */
    const V3 made = {1.5f, 1, 1}, there = {1, 1, 1};
    coop_smoother_spawned(&s, made, there);
    coop_smoother_reset(&s);
    coop_smoother_step(&s, there, now + 66, 1, NULL, out);
    CHECK(eq3(out, there));
    CHECK(!coop_smoother_from_spawn(&s));
    /* a made spot farther than the spawn lag (a half-made actor's place): drawn at the target at once */
    CoopSmoother far = {0};
    const V3 m0 = {0, 0, 0}, t456 = {4, 5, 6};
    coop_smoother_spawned(&far, m0, t456);
    coop_smoother_step(&far, t456, 0, 1, NULL, out);
    CHECK(eq3(out, t456));
    CHECK(!coop_smoother_from_spawn(&far));
}

static void snap_a_long_frames_run_is_no_jump(void) {
    /* at 7 fps a running player moves about 0.9 m a frame. That is no jump: drawn where they are, not eased (each ease held the puppet back again) */
    CoopSmoother s = {0};
    uint64_t now = 1000;
    float jump = 0;
    V3 z = {0, 0, 0}, out;
    coop_smoother_step(&s, z, now, 1, NULL, out);
    for (int i = 1; i <= 10; i++) {
        now += 143;   /* 7 frames a second */
        const V3 at = {0.86f * (float)i, 0, 0};
        coop_smoother_step(&s, at, now, 1, &jump, out);
        CHECK(eq3(out, at));
        CHECK(jump == 0.0f);
        CHECK(!coop_smoother_easing(&s));
    }
    /* the same move in one 33 ms frame is a jump, eased */
    now += 33;
    const V3 more = {8.6f + 1.5f, 0, 0}, held = {8.6f, 0, 0};
    coop_smoother_step(&s, more, now, 1, &jump, out);
    CHECK(eq3(out, held));
    CHECK(jump > 0.0f);
    CHECK(coop_smoother_easing(&s));
}

static void snap_a_jump_after_a_long_silence_is_still_a_jump(void) {
    /* the time since the last frame counts for at most a quarter second: a load or a pause of seconds does not make a 5 m move a run */
    CoopSmoother s = {0};
    float jump = 0;
    V3 z = {0, 0, 0}, out;
    coop_smoother_step(&s, z, 1000, 1, NULL, out);
    const V3 five = {5, 0, 0};
    coop_smoother_step(&s, five, 1000 + 5000, 1, &jump, out);
    CHECK(approx(jump, 5.0f, 1e-5) && coop_smoother_easing(&s) && eq3(out, z));
}

/* ---- what co-op adds: one body's frame */

static void body_a_new_body_is_drawn_where_the_poses_say_then_followed(void) {
    CoopFollowBody b;
    coop_follow_body_reset(&b);
    CoopFollowDrawn d;
    V3 at = {5, 1, 2}, v = {0, 0, 0};
    coop_follow_body_frame(&b, NULL, at, v, 1.0f, 0, 1000, 1000.0, &d);
    CHECK(eq3(d.pos, at) && d.yaw == 1.0f && d.jump == 0.0f && !d.snap && !d.eased && !d.warp);
    /* a body the game made 1 m from where it is wanted: drawn from there, eased in (no spawn pop) */
    coop_follow_body_reset(&b);
    const V3 made = {4, 1, 2};
    coop_follow_body_frame(&b, made, at, v, 1.0f, 0, 2000, 2000.0, &d);
    CHECK(eq3(d.pos, made) && d.from_spawn && d.eased && approx(d.jump, 1.0f, 1e-5));
    uint64_t now = 2000;
    for (int i = 0; i < 40; i++) {
        now += 16;
        V3 read;
        memcpy(read, d.pos, sizeof read);
        coop_follow_body_frame(&b, read, at, v, 1.0f, 0, now, (double)now, &d);
        CHECK(!d.snap && !d.warp);
    }
    CHECK(eq3(d.pos, at));
}

static void body_the_heading_is_followed_a_little_behind_a_steady_turn(void) {
    CoopFollowBody b;
    coop_follow_body_reset(&b);
    CoopFollowDrawn d;
    const V3 at = {1, 2, 3}, z = {0, 0, 0};
    for (int i = 0; i < 60; i++) {
        const uint64_t now = 1000 + 16u * (uint64_t)i;
        const float yaw = 3.0f * (float)(now - 1000) / 1000.0f;   /* a quick turn, 3 rad a second (the whole run stays under pi) */
        coop_follow_body_frame(&b, NULL, at, z, yaw, 0, now, (double)now, &d);
        if (i > 25) CHECK(fabsf(d.yaw - (yaw - 3.0f * (float)COOP_TURN_LAG_MS / 1000.0f)) < 0.01f);   /* drawn as of the heading's lag before the frame: never on past a turn that stops */
    }
}

static void body_held_is_drawn_at_once_and_the_follower_is_afresh_after_it(void) {
    CoopFollowBody b;
    coop_follow_body_reset(&b);
    CoopFollowDrawn d;
    V3 a = {0, 0, 0}, v = {0, 0, 0}, far = {3, 0, 0};
    coop_follow_body_frame(&b, NULL, a, v, 0.0f, 0, 1000, 1000.0, &d);
    coop_follow_body_frame(&b, NULL, far, v, 0.0f, 1, 1033, 1033.0, &d);   /* their event: a jump is a real teleport */
    CHECK(eq3(d.pos, far) && d.jump > 0.0f && !d.eased && !d.warp);
    CHECK(!b.follow.have && !b.turn.have);   /* the follower and the turner start afresh when it runs again */
    const V3 near = {3.1f, 0, 0};
    coop_follow_body_frame(&b, NULL, near, v, 0.0f, 0, 1066, 1066.0, &d);
    CHECK(eq3(d.pos, near) && d.jump == 0.0f);
    /* a warp far past the warp distance is drawn at once even when not held */
    const V3 warp = {100, 0, 0};
    coop_follow_body_frame(&b, NULL, warp, v, 0.0f, 0, 1100, 1100.0, &d);
    CHECK(eq3(d.pos, warp) && d.warp && !d.eased && d.jump >= COOP_SNAP_WARP_M);
}

static void body_the_game_moving_the_body_is_read_back_and_logged_as_a_snap(void) {
    CoopFollowBody b;
    coop_follow_body_reset(&b);
    CoopFollowDrawn d;
    V3 a = {0, 0, 0}, v = {0, 0, 0};
    coop_follow_body_frame(&b, a, a, v, 0.0f, 0, 1000, 1000.0, &d);
    CHECK(!d.snap);
    const V3 read = {2, 0, 0};   /* the game moved the actor 2 m between two of our writes */
    coop_follow_body_frame(&b, read, a, v, 0.0f, 0, 1033, 1033.0, &d);
    CHECK(d.snap && approx(d.snap_m, 2.0f, 1e-5));
}

static void body_metrics_report_every_five_seconds(void) {
    CoopFollowBody b;
    coop_follow_body_reset(&b);
    CoopFollowDrawn d;
    int steps_reports = 0, still_reports = 0;
    uint64_t now = 1000;
    float x = 0;
    for (int i = 0; i < 700; i++) {
        now += 16;
        x += KSPEED * 0.016f;
        const V3 at = {x, 0, 0}, v = {KSPEED, 0, 0};
        coop_follow_body_frame(&b, NULL, at, v, 0.0f, 0, now, (double)now, &d);
        steps_reports += d.steps_report;
        still_reports += d.still_report;
    }
    CHECK(steps_reports == 2 && still_reports == 0);   /* 11 s of frames: a report at 5 s and at 10 s; it never stood still */
}

/* ---- hostile numbers (a pose the receiver did not make is never a number a machine can choke on) */

static void hostile_numbers_never_leave_a_machine_stuck_or_not_a_number(void) {
    rng = 99;
    static const float weird[] = {0.0f, -0.0f, 1e-30f, -1e-30f, 1e9f, -1e9f, 3.4e38f, -3.4e38f, NAN, INFINITY, -INFINITY, 7.0f, -3.5f};
    CoopFollowBody b;
    coop_follow_body_reset(&b);
    CoopCadence cadence = {0};
    CoopFollowDrawn d;
    int finite_out = 0;
    uint64_t now = 1000;
    for (int i = 0; i < 20000; i++) {
        V3 at, v;
        for (int k = 0; k < 3; k++) at[k] = weird[rnd() % (sizeof weird / sizeof weird[0])], v[k] = weird[rnd() % (sizeof weird / sizeof weird[0])];
        if (rnd() % 3 == 0) now += rnd() % 400;                       /* time that stands, runs, leaps */
        if (rnd() % 50 == 0) now -= rnd() % 5000 < now ? rnd() % 5000 : 0;   /* and goes back */
        const double even = coop_cadence_at(&cadence, now);
        CHECK(isfinite(even));
        V3 read;
        float *rp = NULL;
        if (rnd() % 2) set3(read, weird[rnd() % 13], weird[rnd() % 13], weird[rnd() % 13]), rp = read;
        coop_follow_body_frame(&b, rp, at, v, weird[rnd() % 13], (int)(rnd() % 4 == 0), now, even, &d);
        if (isfinite(at[0]) && isfinite(at[1]) && isfinite(at[2]) && isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2])) finite_out += isfinite(d.pos[0]) && isfinite(d.pos[1]) && isfinite(d.pos[2]);
        if (rnd() % 97 == 0) coop_follow_body_reset(&b);
    }
    CHECK(finite_out > 0);
    /* and a place that is fine after garbage is drawn as given: nothing of the garbage is carried */
    coop_follow_body_reset(&b);
    const V3 bad = {NAN, NAN, NAN}, ok = {1, 2, 3}, z = {0, 0, 0};
    coop_follow_body_frame(&b, NULL, bad, z, 0.0f, 0, 5000, 5000.0, &d);
    coop_follow_body_frame(&b, NULL, ok, z, 0.0f, 0, 5033, 5033.0, &d);
    CHECK(eq3(d.pos, ok));
}

/* a velocity that is a few hundred times a run, or a time that is far off, never carries the drawn place far from the place it follows */
static void hostile_velocity_and_time_are_bounded(void) {
    CoopFollower f = {0};
    V3 z = {0, 0, 0}, drawn;
    fstep(&f, z, z, 1000, 1000, drawn);
    const V3 at = {0.1f, 0, 0}, huge = {1e6f, 0, 0};
    fstep(&f, at, huge, 1033, 1033, drawn);
    CHECK(fabsf(drawn[0]) < 1e6f * 0.1f + 1.0f);   /* a frame counts as at most COOP_FOLLOW_MAX_STEP_MS: not a million metres a frame ... */
    CHECK(fabsf(drawn[0]) <= 1e6f * (float)COOP_FOLLOW_MAX_STEP_MS / 1000.0f + 1.0f);
    /* a target time 10 minutes before now carries the place on by at most COOP_FOLLOW_AHEAD_MAX_MS */
    CoopFollower g = {0};
    const V3 v6 = {6, 0, 0};
    fstep(&g, z, v6, 1, 600000.0 + 1.0, drawn);
    CHECK(approx(drawn[0], 6.0f * COOP_FOLLOW_AHEAD_MAX_MS / 1000.0f, 1e-5));
}

/* ---- random walkers on frames of 7 to 60 a second */

typedef struct { float x, z, yaw, vx, vz; } Walker;

/* A walker that runs, walks, stops and turns, its place at every millisecond for 35 s from a seed. Its speed changes at 20 m/s squared (a player's
   start and stop) so the velocity handed in is the true slope of the place. */
#define PATH_MS 35000
static Walker path[PATH_MS + 2];
static void build_path(uint64_t seed) {
    double x = 0, z = 0, yaw = 0, speed = 0, speed_to = 0, heading = 0;
    uint64_t s = seed * 0x9E3779B97F4A7C15ull + 7;
    int t = 0;
    while (t <= PATH_MS) {
        s ^= s << 13, s ^= s >> 7, s ^= s << 17;
        const int seg = 400 + (int)(s % 1600);
        speed_to = (s >> 20) % 4 == 0 ? 0.0 : 0.8 + (double)((s >> 24) % 60) / 10.0;
        heading += ((double)((s >> 32) % 200) - 100.0) / 100.0;
        for (int k = 0; k < seg && t <= PATH_MS; k++, t++) {
            const double acc = 20.0 / 1000.0, dv = speed_to - speed;
            speed += dv > acc ? acc : dv < -acc ? -acc : dv;
            yaw += (heading - yaw) / 200.0;
            const double vx = speed * cos(yaw), vz = speed * sin(yaw);
            x += vx / 1000.0, z += vz / 1000.0;
            path[t] = (Walker){(float)x, (float)z, (float)yaw, (float)vx, (float)vz};
        }
    }
}
static void walker_at(double t_ms, Walker *w) {
    const int i = t_ms <= 0 ? 0 : t_ms >= PATH_MS ? PATH_MS : (int)t_ms;
    const float f = (float)(t_ms - i);
    const Walker *a = &path[i], *b = &path[i + 1];
    w->x = a->x + (b->x - a->x) * f, w->z = a->z + (b->z - a->z) * f, w->yaw = a->yaw + (b->yaw - a->yaw) * f;
    w->vx = a->vx + (b->vx - a->vx) * f, w->vz = a->vz + (b->vz - a->vz) * f;
}

typedef struct { double mean_err, max_err, uneven; int snaps; } WalkScore;

/* what the body is drawn at on frames gap_ms apart (a pattern): the place worked out at the frame's own real time, as co-op does it inside Link's update
   (coop_players_show_info at coop_now_ms), either as it is (raw: what the body does today) or followed (the even time and the velocity). Error: metres
   from where the player really is at the frame's real time; uneven: the mean |1 - step / last step| over frames that both moved. */
static WalkScore score_walk(const uint64_t *gaps, int ngaps, int follow) {
    CoopFollowBody body;
    coop_follow_body_reset(&body);
    CoopCadence cadence = {0};
    WalkScore sc = {0};
    uint64_t now = 20000;
    double sum = 0, uneven_sum = 0;
    int n = 0, uneven_n = 0;
    V3 last = {0}, drawn;
    int have = 0;
    float last_step = 0;
    for (int i = 0; now < 20000 + 30000; i++) {
        now += gaps[i % ngaps];
        Walker w;
        walker_at((double)(now - 20000), &w);
        V3 place = {w.x, 0, w.z}, v = {w.vx, 0, w.vz};
        if (follow) {
            CoopFollowDrawn d;
            coop_follow_body_frame(&body, NULL, place, v, w.yaw, 0, now, coop_cadence_at(&cadence, now), &d);
            memcpy(drawn, d.pos, sizeof drawn);
        } else {
            memcpy(drawn, place, sizeof drawn);
        }
        const double err = coop_follow_distance(drawn, place);
        if (i > 20) {
            sum += err, n++;
            if (err > sc.max_err) sc.max_err = err;
            if (have) {
                const float step = coop_follow_distance(drawn, last);
                if (step > COOP_SNAP_M) sc.snaps++;
                if (step > 0.01f && last_step > 0.01f) uneven_sum += fabs(1.0 - step / last_step), uneven_n++;
                last_step = step;
            }
            memcpy(last, drawn, sizeof last), have = 1;
        }
    }
    sc.mean_err = n ? sum / n : 0;
    sc.uneven = uneven_n ? uneven_sum / uneven_n : 0;
    return sc;
}

static void random_walkers_on_every_frame_rate(void) {
    static const uint64_t p7[] = {55, 140, 70, 120, 90, 60, 130, 80};
    static const uint64_t p28[] = {24, 38, 27, 33, 23, 41, 30, 36, 22, 35, 29, 45};
    static const uint64_t p60[] = {16, 17, 16, 17, 17, 16};
    const uint64_t *patterns[3] = {p7, p28, p60};
    const int sizes[3] = {8, 12, 6};
    const char *names[3] = {"7-18 fps", "~28 fps", "60 fps"};
    double raw_uneven[3] = {0}, follow_uneven[3] = {0}, raw_err[3] = {0}, follow_err[3] = {0}, worst_err[3] = {0};
    int raw_snaps[3] = {0}, follow_snaps[3] = {0};
    const int seeds = 12;
    for (int k = 0; k < 3; k++)
        for (int s = 1; s <= seeds; s++) {
            build_path((uint64_t)s);
            const WalkScore raw = score_walk(patterns[k], sizes[k], 0), fol = score_walk(patterns[k], sizes[k], 1);
            raw_uneven[k] += raw.uneven / seeds, follow_uneven[k] += fol.uneven / seeds;
            raw_err[k] += raw.mean_err / seeds, follow_err[k] += fol.mean_err / seeds;
            raw_snaps[k] += raw.snaps, follow_snaps[k] += fol.snaps;
            if (fol.max_err > worst_err[k]) worst_err[k] = fol.max_err;
            CHECK(fol.snaps <= raw.snaps);                             /* never more snaps than the place as it is */
        }
    for (int k = 0; k < 3; k++) {
        printf("  %s, 12 walkers: uneven raw %.3f followed %.3f; mean error raw %.3f m followed %.3f m (worst %.3f m); snaps raw %d followed %d\n", names[k], raw_uneven[k],
               follow_uneven[k], raw_err[k], follow_err[k], worst_err[k], raw_snaps[k], follow_snaps[k]);
        CHECK(follow_uneven[k] < raw_uneven[k]);                       /* steps are more even than the place as it is ... */
        CHECK(follow_err[k] < 0.12);                                   /* ... and on average within a hand's breadth of where the player is */
    }
    CHECK(follow_uneven[1] < 0.5 * raw_uneven[1]);                     /* at the owner's frame rate by a good half */
    /* the worst a body is ever drawn from where the player really is at the frame's time: the even time is up to a few tens of ms off it, so it grows with the frame time */
    CHECK(worst_err[0] < 1.0 && worst_err[1] < 0.2 && worst_err[2] < 0.1);
}

int main(void) {
    follow_even_steps_uneven_made();
    follow_no_overshoot_no_lag_on_a_stop();
    follow_a_still_sender_whose_place_creeps_is_followed_and_a_velocity_with_no_move_is_no_hold();
    follow_velocity_past_the_place_is_cut();
    follow_a_big_jump_is_taken_at_once();
    follow_ahead_is_capped_both_ways_bad_input_passes();
    follow_even_steps_at_60_and_10_fps();
    cadence_uneven_frames_become_even();
    cadence_same_frame_hitch_and_a_clock_going_back();
    cadence_slow_even_frames_stay_smooth_a_resync_never_goes_back();
    steps_reads_even_steps_a_wobble_and_a_second_writer();
    follow_owner_frames_even_on_the_cadence_not_on_the_raw_time();
    follow_a_slow_walk_with_a_wobbling_place_is_even_at_7_28_60_fps();
    follow_the_velocity_is_smoothed_a_stop_still_stops_at_once();
    turn_a_steady_turn_worked_out_at_uneven_times_is_even();
    turn_settles_when_the_turn_stops_a_big_turn_is_at_once_bad_input_passes();
    turn_a_quick_turn_that_stops_never_passes_the_heading_and_settles();
    follow_an_easing_stop_passes_the_stop_by_at_most_the_pass_distance();
    turn_an_easing_stop_never_passes_the_heading();
    idle_a_really_still_player_is_drawn_exactly_still_after_a_stop();
    idle_a_steady_slow_move_and_a_slow_turn_are_drawn_every_frame_never_stop_go();
    idle_a_real_start_a_walk_away_and_a_turn_follow_at_once_from_the_hold();
    idle_a_place_and_heading_that_settle_a_little_away_are_landed_on_exactly();
    idle_the_still_meter_counts_only_still_frames_and_reads_a_drawn_wobble();
    idle_a_hold_ignores_the_noise_of_a_sender_that_is_not_quite_still();
    snap_the_first_place_and_walking_are_drawn_as_given();
    snap_a_cutscene_end_of_4_m_is_eased_no_drawn_step_past_the_snap_distance();
    snap_a_long_jump_closes_at_the_ease_speed_still_no_snap_at_30_fps();
    snap_while_easing_the_targets_own_movement_is_followed();
    snap_a_warp_is_drawn_at_once_and_counted_as_a_warp_not_a_near_snap();
    snap_the_meter_counts_a_near_snap_and_set_starts_again_with_no_ease();
    snap_a_broken_place_is_passed_through_not_eased();
    snap_while_held_a_jump_is_a_real_teleport_drawn_at_once();
    snap_a_jump_is_the_targets_own_move_so_running_during_a_long_ease_starts_no_new_one();
    snap_a_new_puppet_eases_from_where_the_game_made_it();
    snap_a_long_frames_run_is_no_jump();
    snap_a_jump_after_a_long_silence_is_still_a_jump();
    body_a_new_body_is_drawn_where_the_poses_say_then_followed();
    body_held_is_drawn_at_once_and_the_follower_is_afresh_after_it();
    body_the_heading_is_followed_a_little_behind_a_steady_turn();
    body_the_game_moving_the_body_is_read_back_and_logged_as_a_snap();
    body_metrics_report_every_five_seconds();
    hostile_numbers_never_leave_a_machine_stuck_or_not_a_number();
    hostile_velocity_and_time_are_bounded();
    random_walkers_on_every_frame_rate();
    if (failures) {
        fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    puts("coop follow: all checks passed");
    return 0;
}
