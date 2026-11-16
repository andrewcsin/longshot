/* Co-op's other players on a link with jitter and loss: host/coop_players.c as it is, no game, no socket, no clock but the one the
   test makes. What a receiver does when a body's poses arrive late, out of order or not at all: how long it shows a member behind
   (COOP_PLAYERS_BEHIND_MS at the least, more when the link needs it, bounded, never jumping), and what it does when the time shown
   is past its newest pose (carries on at the speed of the last two for a short while, never across a map or an age, never from poses
   far apart, then holds). A link that is clean must leave the place exactly where the first version put it.

   Two modes. No argument: the checks (exit 1 on a failure). `replay FILE`: the stream in FILE (lines `R arrival stamp pseq x y z yaw
   flags map` and `F time`, in time order) through coop_players_receive and coop_players_show_info, one line out for each F: the
   status, the place, the kind of placement and the delay behind; tests/test_coop_players_link.py compares that with an independent
   model of the rule. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_players.h"

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failures++; } } while (0)

enum { THEM = 2 };
static const uint32_t SHOWN = 1u << THEM;

static void rig(CoopPlayers *p) {
    const int ids[2] = {1, 2};
    const uint64_t sessions[2] = {11, 22};
    memset(p, 0, sizeof *p);
    coop_players_roster(p, 1, ids, sessions, 2);
}

static int rx(CoopPlayers *p, uint32_t pseq, uint32_t stamp, uint64_t now, const char *map, float x, float z, uint8_t flags) {
    uint8_t b[COOP_MAX_MESSAGE];
    CoopPos c = {.pseq = pseq, .t_ms = stamp, .flags = flags, .pos = {x, 0, z}};
    snprintf(c.area, sizeof c.area, "%s", map);
    const size_t n = coop_pos_pack(b, sizeof b, &c);
    return n && coop_players_receive(p, THEM, b, n, now);
}

static int show(const CoopPlayers *p, uint64_t now, const char *map, CoopPos *at, CoopPlaceInfo *info) {
    return coop_players_show_info(p, THEM, SHOWN, map, now, at, info);
}

/* ---- a short dry spell: carry on at the speed of the last two poses, for at most COOP_PLAYERS_EXTRAP_MS, in the same map and age */

static void extrapolation(void) {
    CoopPlayers p;
    CoopPos at;
    CoopPlaceInfo info;
    rig(&p);
    /* a body at 6 m/s along x: 0.4 m a message, 66 ms apart, each arriving 40 ms after it was sent (offset 40 ms) */
    for (uint32_t i = 0; i < 3; i++) CHECK(rx(&p, i + 1, 1000 + 66 * i, 1040 + 66 * i, "Field", 0.4f * (float)i, 0, COOP_POS_IN_WORLD));
    const double v = 0.4 / 66.0;                                 /* metres a millisecond */
    /* between the last two: as before. The time shown is now - 40 - 100. */
    CHECK(show(&p, 1271, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.behind_ms == COOP_PLAYERS_BEHIND_MS);
    CHECK(fabs(at.pos[0] - (0.4 + 0.4 * 65.0 / 66.0)) < 1e-4);
    /* exactly at the newest: the place is that pose, and the frame counts as one that ran dry (nothing carried on yet) */
    CHECK(show(&p, 1272, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && info.f == 0 && fabs(at.pos[0] - 0.8) < 1e-6);
    /* 40 ms past it: carried on 40 ms at the speed of the last two */
    CHECK(show(&p, 1312, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && info.target_t_ms == 1172);
    CHECK(fabs(at.pos[0] - (0.8 + v * 40)) < 1e-4 && at.pos[2] == 0 && info.newest_pseq == 3 && info.a_pseq == 3 && info.b_pseq == 3);
    /* 100 ms past it, and any longer: carried on for COOP_PLAYERS_EXTRAP_MS and held there */
    CHECK(COOP_PLAYERS_EXTRAP_MS == 100);
    CHECK(show(&p, 1372, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && fabs(at.pos[0] - (0.8 + v * 100)) < 1e-4);
    CHECK(show(&p, 1372 + 1500, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && fabs(at.pos[0] - (0.8 + v * 100)) < 1e-4);
    CHECK(show(&p, 1272 + COOP_PLAYERS_FRESH_MS, "Field", &at, &info) == COOP_PLAYER_HELD);      /* and the silence rules are the same */

    /* one pose is nothing to carry on from */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 5, 5, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1500, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && at.pos[0] == 5 && at.pos[2] == 5);

    /* never across a map: the last two poses are in different maps */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Forest", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", 9, 9, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1400, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && at.pos[0] == 9 && at.pos[2] == 9);

    /* never from poses far apart (a sender that stalled): the speed between them is no speed at all */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1000 + COOP_PLAYERS_EXTRAP_GAP_MS + 1, 1241, "Field", 4, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1600, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && at.pos[0] == 4);
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1000 + COOP_PLAYERS_EXTRAP_GAP_MS, 1240, "Field", 4, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1600, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && at.pos[0] > 4);   /* (just inside the bound) */

    /* a body that is not at a place carries on nowhere (a message without IN_WORLD has none) */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", 0, 0, 0));
    CHECK(show(&p, 1400, "Field", &at, &info) == COOP_PLAYER_NOT_IN_MAP);

    /* a body moving back and forth, and one standing still: a standing one stays put, a turning one is carried on at its last speed */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 3, 3, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", 3, 3, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1330, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && at.pos[0] == 3 && at.pos[2] == 3);

    /* the adult/child flag decides which pair: a change of age starts the poses anew, so one pose */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", 1, 0, COOP_POS_IN_WORLD | COOP_POS_ADULT));
    CHECK(show(&p, 1400, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && at.pos[0] == 1);
    printf("coop players on a link: a dry spell is carried on at the last speed for at most %d ms, in one map and age, from near poses\n", COOP_PLAYERS_EXTRAP_MS);
}

/* ---- a link: the poses of a body walking at 6 m/s along x, sent 15 times a second, delivered with a delay and jitter (uniform, so
   they overtake each other and an overtaken one is refused, as the game refuses an older counter) and loss, seen by a receiver
   that draws a frame every 16.7 ms. The place a frame should have is the sender's path at the time the receiver shows. */

typedef struct { double seconds, delay_ms, jitter_ms, loss_pct; } Seg;

static uint64_t rng_state;
static double rnd(void) {
    rng_state ^= rng_state >> 12, rng_state ^= rng_state << 25, rng_state ^= rng_state >> 27;
    return (double)((rng_state * 2685821657736338717ull) >> 11) / 9007199254740992.0;
}

typedef struct {
    unsigned frames, shown, between, newest, oldest, extrapolated, off_path, refused, taken;
    double max_err_m, max_behind, min_behind, max_slope;   /* the delay behind: the extremes, and the fastest change in ms of delay a second */
    unsigned slope_over;                                   /* frames whose delay changed faster than allowed */
    int behind_end;
    double sum_behind;
} Stats;

typedef struct { uint32_t stamp, arrive; uint32_t pseq; } Msg;

/* sender hitch: from message `hitch_at` on, the sender stops for hitch_ms (its stamps jump: a gap) */
static Stats simulate(const Seg *seg, int nseg, uint64_t seed, int hitch_at, uint32_t hitch_ms, uint32_t warm_ms) {
    static Msg msg[4000];
    CoopPlayers p;
    Stats s = {.min_behind = 1e9};
    double total = 0;
    for (int i = 0; i < nseg; i++) total += seg[i].seconds;
    int n = 0;
    uint32_t stamp = 1000;
    rng_state = seed * 0x9E3779B97F4A7C15ull + 1;
    for (int i = 0; stamp < 1000 + total * 1000 && n < 3990; i++) {
        double at = (stamp - 1000) / 1000.0, acc = 0;
        const Seg *g = &seg[nseg - 1];
        for (int k = 0; k < nseg; k++) {
            if (at < acc + seg[k].seconds) { g = &seg[k]; break; }
            acc += seg[k].seconds;
        }
        const double u_loss = rnd(), u_j = rnd();
        double d = g->delay_ms + (2 * u_j - 1) * g->jitter_ms;
        if (d < 0) d = 0;
        if (u_loss * 100 >= g->loss_pct) {
            msg[n].stamp = stamp, msg[n].arrive = stamp + 1 + (uint32_t)d, msg[n].pseq = (uint32_t)i + 1;
            n++;
        }
        stamp += 66 + (i % 3 == 0);                                                  /* 66.67 ms: 15 a second */
        if (i == hitch_at) stamp += hitch_ms;
    }
    /* delivery in arrival order (a stable insertion sort: n is small) */
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && msg[j].arrive < msg[j - 1].arrive; j--) { Msg t = msg[j]; msg[j] = msg[j - 1], msg[j - 1] = t; }
    rig(&p);
    int next = 0;
    int have_prev = 0;
    double prev_behind = 0;
    uint64_t prev_t = 0;
    for (unsigned f = 0;; f++) {
        const uint64_t t = 1000 + (uint64_t)f * 50 / 3;
        if (t > 1000 + (uint64_t)(total * 1000)) break;
        while (next < n && msg[next].arrive <= t) {
            const Msg *m = &msg[next++];
            const float x = 6.0f * (float)(m->stamp - 1000) / 1000.0f;
            if (rx(&p, m->pseq, m->stamp, m->arrive, "Field", x, 0, COOP_POS_IN_WORLD)) s.taken++;
            else s.refused++;
        }
        CoopPos at;
        CoopPlaceInfo info;
        if (show(&p, t, "Field", &at, &info) != COOP_PLAYER_SHOWN) continue;
        if (t < 1000 + warm_ms) continue;
        s.frames++, s.shown++;
        switch (info.at) {
        case COOP_PLACE_BETWEEN: s.between++; break;
        case COOP_PLACE_NEWEST: s.newest++; break;
        case COOP_PLACE_OLDEST: s.oldest++; break;
        case COOP_PLACE_EXTRAPOLATED: s.extrapolated++; break;
        }
        const double ideal = 6.0 * ((double)info.target_t_ms - 1000.0) / 1000.0;      /* the sender's path at the time shown */
        const double err = fabs(at.pos[0] - ideal);
        if (err > 0.05) s.off_path++;
        if (err > s.max_err_m) s.max_err_m = err;
        const double behind = info.behind_ms;
        if (behind > s.max_behind) s.max_behind = behind;
        if (behind < s.min_behind) s.min_behind = behind;
        s.sum_behind += behind;
        if (have_prev) {
            const double dt = (double)(t - prev_t) / 1000.0, slope = fabs(behind - prev_behind) / dt;
            if (slope > s.max_slope) s.max_slope = slope;
            if (behind > prev_behind + COOP_PLAYERS_GROW_MS_S * dt + 1.0 || behind < prev_behind - COOP_PLAYERS_SHRINK_MS_S * dt - 1.0) s.slope_over++;
        }
        have_prev = 1, prev_behind = behind, prev_t = t;
        s.behind_end = info.behind_ms;
    }
    return s;
}

static double share(unsigned part, unsigned whole) { return whole ? 100.0 * part / whole : 0.0; }

static void link_behaviour(void) {
    /* a clean link: the delay stays COOP_PLAYERS_BEHIND_MS and no frame is ever carried on or held */
    const Seg clean[] = {{60, 40, 0, 0}};
    Stats s = simulate(clean, 1, 1, -1, 0, 3000);
    CHECK(s.frames > 3000 && s.between == s.frames && s.extrapolated == 0 && s.newest == 0 && s.oldest == 0);
    CHECK(s.min_behind == COOP_PLAYERS_BEHIND_MS && s.max_behind == COOP_PLAYERS_BEHIND_MS && s.max_err_m < 1e-3);

    /* the sender stalls once for 700 ms (a hitch of its own): the delay does not move for one gap, the receiver holds, then catches up */
    s = simulate(clean, 1, 1, 300, 700, 3000);
    CHECK(s.max_behind == COOP_PLAYERS_BEHIND_MS && s.min_behind == COOP_PLAYERS_BEHIND_MS);

    /* a home Wi-Fi: 80 ms +- 40, 2 percent lost. Without the fix a sixth of the frames had run out of poses and stood still */
    const Seg wifi[] = {{120, 80, 40, 2}};
    for (uint64_t seed = 1; seed <= 3; seed++) {
        s = simulate(wifi, 1, seed, -1, 0, 3000);
        printf("  wifi seed %llu: %u frames: between %.1f%% extrapolated %.2f%% held %.2f%% off the path %.2f%% (max %.2f m); delay %.0f..%.0f ms, mean %.1f; %u taken %u refused\n",
               (unsigned long long)seed, s.frames, share(s.between, s.frames), share(s.extrapolated, s.frames), share(s.newest + s.oldest, s.frames),
               share(s.off_path, s.frames), s.max_err_m, s.min_behind, s.max_behind, s.sum_behind / s.frames, s.taken, s.refused);
        CHECK(s.frames > 6000);
        CHECK(share(s.newest + s.oldest, s.frames) < 0.5);                       /* held with nothing to carry on from: under half a percent */
        CHECK(share(s.off_path, s.frames) < 1.0 && s.max_err_m < 0.7);           /* off the sender's path by more than 5 cm: under one frame in a hundred */
        CHECK(s.min_behind == COOP_PLAYERS_BEHIND_MS && s.max_behind <= 170 && s.sum_behind / s.frames < 110);   /* the delay is raised a little, if at all */
        CHECK(s.slope_over == 0);
    }

    /* a bad link: 150 ms +- 80, 5 percent lost, packets overtaking each other all the time */
    const Seg bad[] = {{120, 150, 80, 5}};
    for (uint64_t seed = 1; seed <= 3; seed++) {
        s = simulate(bad, 1, seed, -1, 0, 3000);
        printf("  bad seed %llu: %u frames: between %.1f%% extrapolated %.2f%% held %.2f%% off the path %.2f%% (max %.2f m); delay %.0f..%.0f ms, mean %.1f; %u taken %u refused\n",
               (unsigned long long)seed, s.frames, share(s.between, s.frames), share(s.extrapolated, s.frames), share(s.newest + s.oldest, s.frames),
               share(s.off_path, s.frames), s.max_err_m, s.min_behind, s.max_behind, s.sum_behind / s.frames, s.taken, s.refused);
        CHECK(s.frames > 6000);
        CHECK(share(s.newest + s.oldest, s.frames) < 0.5);
        CHECK(share(s.off_path, s.frames) < 2.0 && s.max_err_m < 0.8);
        CHECK(s.max_behind > COOP_PLAYERS_BEHIND_MS + 40 && s.max_behind <= COOP_PLAYERS_BEHIND_MAX_MS);   /* it did grow, and stayed within bounds */
        CHECK(s.sum_behind / s.frames > COOP_PLAYERS_BEHIND_MS + 40 && s.sum_behind / s.frames < COOP_PLAYERS_BEHIND_MAX_MS);
        CHECK(s.slope_over == 0);
    }

    /* the delay never jumps and never leaves its bounds: it grows at most COOP_PLAYERS_GROW_MS_S ms a second, shrinks at most
       COOP_PLAYERS_SHRINK_MS_S, whatever the link does. Link: clean, then bad, then clean again for long enough to come back. */
    const Seg storm[] = {{20, 40, 0, 0}, {40, 150, 80, 5}, {40, 40, 0, 0}};
    s = simulate(storm, 3, 7, -1, 0, 3000);
    CHECK(s.slope_over == 0 && s.max_behind <= COOP_PLAYERS_BEHIND_MAX_MS && s.min_behind >= COOP_PLAYERS_BEHIND_MS);
    CHECK(s.max_behind > COOP_PLAYERS_BEHIND_MS + 40);                    /* it grew in the storm */
    CHECK(s.behind_end == COOP_PLAYERS_BEHIND_MS);                        /* and came back on the clean link: (250 - 100) / 20 ms a second = 7.5 s, plus the 32 arrivals it remembers */
    CHECK(s.max_slope > 100);                                             /* it did move, at the speed the bound allows (slope_over counts what is faster) */
    printf("coop players on a link: the delay is %d..%d ms, raised by the jitter measured, never faster than %d ms a second up and %d down; nothing holds on a Wi-Fi or a bad link\n",
           COOP_PLAYERS_BEHIND_MS, COOP_PLAYERS_BEHIND_MAX_MS, COOP_PLAYERS_GROW_MS_S, COOP_PLAYERS_SHRINK_MS_S);
}

/* a delay of its own for each member, set anew when the member is new (left and came back, another session) or after a silence */
static void delay_state(void) {
    CoopPlayers p;
    CoopPos at;
    CoopPlaceInfo info;
    rig(&p);
    /* a link that needs 200 ms (every pose arrives 150 ms later than the one before would have, but still in order): drive the delay up */
    uint32_t stamp = 1000, pseq = 0;
    uint64_t now = 1000;
    for (int i = 0; i < 80; i++) {
        stamp += 66;
        const uint32_t excess = (i % 2) ? 0 : 55;                  /* in order: a 55 ms later one is overtaken by none (66 > 55) */
        now = stamp + 40 + excess;
        CHECK(rx(&p, ++pseq, stamp, now, "Field", (float)i, 0, COOP_POS_IN_WORLD));
    }
    CHECK(show(&p, now + 5, "Field", &at, &info) == COOP_PLAYER_SHOWN);
    /* need = 66 + 55: the third largest of the last 32 is 121 (or more at the pair's gap): the delay stays at its floor under the lead */
    CHECK(info.behind_ms == COOP_PLAYERS_BEHIND_MS);
    /* the member leaves and comes back: nothing of the delay is kept */
    const int ids[2] = {1, 2};
    const uint64_t other[2] = {11, 77};
    coop_players_roster(&p, 1, ids, other, 2);
    CHECK(show(&p, now + 5, "Field", &at, &info) == COOP_PLAYER_NOT_HEARD);
    CHECK(rx(&p, 1, 90000, 90040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 90066, 90106, "Field", 1, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, 90110, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.behind_ms == COOP_PLAYERS_BEHIND_MS);
    /* a link whose delay climbs 10 ms a message (in order, so nothing is refused) to 160 ms more: the delay follows, bounded and not at once */
    rig(&p);
    stamp = 1000, pseq = 0;
    int behind_at_ramp_end = 0, behind_a_moment_later = 0;
    for (int i = 0; i < 60; i++) {
        stamp += 66;
        now = stamp + 40 + (uint32_t)(i < 16 ? 10 * i : 150);
        CHECK(rx(&p, ++pseq, stamp, now, "Field", (float)i, 0, COOP_POS_IN_WORLD));
        if (show(&p, now, "Field", &at, &info) == COOP_PLAYER_SHOWN) {
            CHECK(info.behind_ms >= COOP_PLAYERS_BEHIND_MS && info.behind_ms <= COOP_PLAYERS_BEHIND_MAX_MS);
            if (i == 15) behind_at_ramp_end = info.behind_ms;
            if (i == 30) behind_a_moment_later = info.behind_ms;
        }
    }
    CHECK(behind_at_ramp_end >= COOP_PLAYERS_BEHIND_MS && behind_at_ramp_end < behind_a_moment_later);   /* still on its way up a second after the ramp */
    CHECK(behind_a_moment_later > COOP_PLAYERS_BEHIND_MS + 40);
    /* then nothing for COOP_POS_QUIET_MS: the next message starts the sender anew, and the delay with it */
    const uint32_t silent = stamp + COOP_POS_QUIET_MS + 500;
    CHECK(rx(&p, 1, silent, silent + 40, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, silent + 66, silent + 106, "Field", 1, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, silent + 110, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.behind_ms == COOP_PLAYERS_BEHIND_MS);
    /* a change of age starts the poses anew: so does it start the delay anew */
    rig(&p);
    stamp = 1000, pseq = 0;
    for (int i = 0; i < 60; i++) {
        stamp += 66;
        now = stamp + 40 + (uint32_t)(i < 16 ? 10 * i : 150);
        rx(&p, ++pseq, stamp, now, "Field", (float)i, 0, COOP_POS_IN_WORLD);
    }
    CHECK(show(&p, now + 1, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.behind_ms > COOP_PLAYERS_BEHIND_MS + 40);
    CHECK(rx(&p, ++pseq, stamp + 66, now + 66, "Field", 60, 0, COOP_POS_IN_WORLD | COOP_POS_ADULT));
    CHECK(show(&p, now + 67, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.behind_ms == COOP_PLAYERS_BEHIND_MS);
    /* clock extremes and stamps that make no sense are bounded, not trusted: the delay stays inside its bounds */
    rig(&p);
    const uint32_t odd[] = {0x70000000u, 0, 0xe0000000u, 5, 0x7fffffffu, 0x80000000u, 1000, 1000 + 66, 1000 + 132};
    for (unsigned i = 0; i < sizeof odd / sizeof odd[0]; i++) {
        rx(&p, i + 1, odd[i], 2000 + 10 * i, "Field", (float)i, 0, COOP_POS_IN_WORLD);
        if (show(&p, 2000 + 10 * i + 5, "Field", &at, &info) == COOP_PLAYER_SHOWN)
            CHECK(info.behind_ms >= COOP_PLAYERS_BEHIND_MS && info.behind_ms <= COOP_PLAYERS_BEHIND_MAX_MS && isfinite(at.pos[0]));
    }
    printf("coop players on a link: the delay is the member's own, starts anew with a new session, and odd stamps keep it inside its bounds\n");
}

/* ---- how fast the place moves (CoopPlaceInfo.vel: what the follower, host/coop_follow.h, carries the body by) */

static void place_velocity(void) {
    CoopPlayers p;
    CoopPos at;
    CoopPlaceInfo info;
    rig(&p);
    /* a body at 6 m/s along x: 0.4 m a message, 66 ms apart, each arriving 40 ms after it was sent (offset 40 ms) */
    for (uint32_t i = 0; i < 3; i++) CHECK(rx(&p, i + 1, 1000 + 66 * i, 1040 + 66 * i, "Field", 0.4f * (float)i, 0, COOP_POS_IN_WORLD));
    const double v = 0.4 * 1000.0 / 66.0;   /* the slope of the last two poses: 6.06 m/s */
    /* between the last two: their slope */
    CHECK(show(&p, 1271, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN);
    CHECK(fabs(info.vel[0] - v) < 1e-3 && info.vel[1] == 0 && info.vel[2] == 0);
    /* between the first two: the same body, the same slope, and not the other pair's */
    CHECK(show(&p, 1205, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && fabs(info.vel[0] - v) < 1e-3);
    /* past the newest pose: carried on at that slope while it is carried on, still once it is held where the carrying on ends */
    CHECK(show(&p, 1311, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && fabs(info.vel[0] - v) < 1e-3);
    CHECK(show(&p, 1371, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && fabs(info.vel[0] - v) < 1e-3);   /* 99 ms past */
    CHECK(show(&p, 1372, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && info.f == 1.0f && !info.vel[0] && !info.vel[1] && !info.vel[2]);
    CHECK(show(&p, 1372 + 1500, "Field", &at, &info) == COOP_PLAYER_SHOWN && !info.vel[0] && !info.vel[1] && !info.vel[2]);
    /* one pose, or a body held at the oldest or the newest: no speed */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 5, 5, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1500, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && !info.vel[0] && !info.vel[2]);
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", 0.4f, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1130, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_OLDEST && !info.vel[0]);   /* the time shown (990) is before every pose kept */
    /* the slope of two poses that are too far apart in space for any speed (a cutscene's move, a teleport, a hostile number) is none, whatever the stamps */
    const float over = 61.0f * 0.066f, under = 59.0f * 0.066f;   /* metres in 66 ms: 61 and 59 m/s */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", over, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1171, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && !info.vel[0] && at.pos[0] > 0 && at.pos[0] < over);
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", under, 0, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1171, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.vel[0] > 58.0f);
    /* not between maps or ages (no blend: no speed) */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Forest", 0, 0, COOP_POS_IN_WORLD) && rx(&p, 2, 1066, 1106, "Field", 9, 9, COOP_POS_IN_WORLD));
    CHECK(show(&p, 1400, "Field", &at, &info) == COOP_PLAYER_SHOWN && !info.vel[0] && !info.vel[2]);
    /* a speed across all three axes */
    rig(&p);
    uint8_t b[COOP_MAX_MESSAGE];
    for (uint32_t i = 0; i < 2; i++) {
        CoopPos c = {.pseq = i + 1, .t_ms = 1000 + 100 * i, .flags = COOP_POS_IN_WORLD, .pos = {1.0f * (float)i, 0.5f * (float)i, -2.0f * (float)i}};
        snprintf(c.area, sizeof c.area, "Field");
        const size_t n = coop_pos_pack(b, sizeof b, &c);
        CHECK(n && coop_players_receive(&p, THEM, b, n, 1040 + 100 * i));
    }
    CHECK(show(&p, 1235, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && fabs(info.vel[0] - 10) < 1e-3 && fabs(info.vel[1] - 5) < 1e-3 &&
          fabs(info.vel[2] + 20) < 1e-3);
    printf("coop players on a link: the place says how fast it moves (the slope of the poses it is between or carried on from; none when held, alone, across maps or past %.0f m/s)\n",
           COOP_PLAYERS_VEL_MAX);
}

/* ---- a body in an event (COOP_POS_EVENT): the place says when it is a held pose's, so that the follower is told (CoopPlaceInfo.held)
   Held: the place is a held pose, goes from one to the next place, or goes on from the first pose after the event for one more gap (a pose that is not held after a
   held one is a new place, not a speed: nothing is carried on from it, and the sweep to it lands there). A body walking into the place of its event is not, nor is one
   that walks on after the gap that follows the event. Whatever poses arrived since: the sweep is on while the time shown is behind them. */

static void place_held(void) {
    CoopPlayers p;
    CoopPos at;
    CoopPlaceInfo info;
    const uint8_t FREE = COOP_POS_IN_WORLD, HELD = COOP_POS_IN_WORLD | COOP_POS_EVENT;
    rig(&p);
    /* a body walking 0.4 m a pose, 66 ms apart, each arriving 40 ms after it was sent: the time shown is the clock less 40 or 41 ms of offset less 100 ms of delay */
    for (uint32_t i = 0; i < 3; i++) CHECK(rx(&p, i + 1, 1000 + 66 * i, 1040 + 66 * i, "Field", 0.4f * (float)i, 0, FREE));
    CHECK(show(&p, 1220, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && !info.held);
    /* its event begins at the last place: a held pose, and one every 500 ms */
    CHECK(rx(&p, 4, 1198, 1238, "Field", 0.8f, 0, HELD));
    CHECK(show(&p, 1290, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && !info.held);   /* on its way to the held place: as any walk */
    CHECK(show(&p, 1345, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && info.held && at.pos[0] == 0.8f);
    CHECK(show(&p, 1500, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.held && at.pos[0] == 0.8f && !info.vel[0]);
    CHECK(rx(&p, 5, 1698, 1738, "Field", 0.8f, 0, HELD));
    CHECK(show(&p, 1800, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.held && at.pos[0] == 0.8f);
    /* the event ends 144 ms after the last held pose, 40 m away, and the body walks on, a pose every 66 ms: the place goes there between the two poses, held */
    CHECK(rx(&p, 6, 1842, 1882, "Field", 40.8f, 0, FREE));
    CHECK(show(&p, 1890, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.held && at.pos[0] > 10 && at.pos[0] < 20);
    CHECK(rx(&p, 7, 1908, 1948, "Field", 41.0f, 0, FREE));
    /* (the time shown is still behind the end's pose when the next one has come: the sweep from the last held pose goes on, held, whichever pose is the newest) */
    CHECK(show(&p, 1960, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.held && at.pos[0] > 30 && at.pos[0] < 40.8f);
    /* and the first gap after the event's last pose, which the sweep lands in, is held too */
    CHECK(show(&p, 2000, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.held && at.pos[0] > 40.8f && at.pos[0] < 41.0f);
    CHECK(rx(&p, 8, 1974, 2014, "Field", 41.2f, 0, FREE));
    CHECK(show(&p, 2040, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.held && at.pos[0] > 40.8f && at.pos[0] < 41.0f);
    /* walking on: the next gap is a stream again, followed */
    CHECK(show(&p, 2060, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && !info.held && at.pos[0] > 41.0f && at.pos[0] < 41.2f);
    CHECK(show(&p, 2300, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && !info.held);
    /* the event's last pose and no pose after it: the place stays there, held, however long (nothing is carried on from it) */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 0, 0, FREE) && rx(&p, 2, 1066, 1106, "Field", 0.4f, 0, FREE) && rx(&p, 3, 1132, 1172, "Field", 0.8f, 0, HELD));
    CHECK(rx(&p, 4, 1632, 1672, "Field", 0.8f, 0, HELD) && rx(&p, 5, 1776, 1816, "Field", 9, 0, FREE));
    CHECK(show(&p, 1850, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_BETWEEN && info.held);
    CHECK(show(&p, 2000, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && info.held && at.pos[0] == 9 && !info.vel[0]);
    CHECK(show(&p, 2900, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && info.held && at.pos[0] == 9);
    /* a held pose alone, or the oldest of those kept: held */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 5, 5, HELD));
    CHECK(show(&p, 1060, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_NEWEST && info.held && at.pos[0] == 5);
    CHECK(rx(&p, 2, 1066, 1106, "Field", 9, 9, FREE));
    CHECK(show(&p, 1110, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_OLDEST && info.held && at.pos[0] == 5);
    /* the oldest of three, held, with the time shown before all of them and the other two not held: the held one's place, held (the poses came faster than the delay is long) */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 5, 5, HELD) && rx(&p, 2, 1010, 1050, "Field", 6, 5, FREE) && rx(&p, 3, 1020, 1060, "Field", 7, 5, FREE));
    CHECK(show(&p, 1070, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_OLDEST && info.held && at.pos[0] == 5);
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 5, 5, FREE) && rx(&p, 2, 1010, 1050, "Field", 6, 5, FREE) && rx(&p, 3, 1020, 1060, "Field", 7, 5, FREE));
    CHECK(show(&p, 1070, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_OLDEST && !info.held && at.pos[0] == 5);
    /* no event, no hold: poses that are not held never say so (a stream, a stop, a pose alone) */
    rig(&p);
    CHECK(rx(&p, 1, 1000, 1040, "Field", 5, 5, FREE));
    CHECK(show(&p, 1060, "Field", &at, &info) == COOP_PLAYER_SHOWN && !info.held);
    CHECK(rx(&p, 2, 1066, 1106, "Field", 5, 5, FREE));
    CHECK(show(&p, 1110, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_OLDEST && !info.held);
    CHECK(show(&p, 1400, "Field", &at, &info) == COOP_PLAYER_SHOWN && info.at == COOP_PLACE_EXTRAPOLATED && !info.held);
    printf("coop players on a link: the place says when it is a held pose's (an event), the way out of one and the gap after the place it ends at\n");
}

/* The end of an event through the one call the adapter makes, the body walking on at once (a pose every 66 ms, 0.2 m, from the event's last pose). The poses' own sweep
   from the last held pose to the new place is the movement: told held (info.held) the follower carries and eases nothing, and the body is at the new place in the first
   frame the time shown reaches the pose (the fold's follower, told no event, eased each step of the sweep that was past COOP_SNAP_M and under COOP_SNAP_WARP_M, and
   drew 40 m at COOP_SNAP_EASE_SPEED: 2.7 s; and the sweep's last step, which lands in the first gap after the event, was eased for a quarter second more). far_m: how
   far the event moved the player. */
static void event_end_follower(float far_m) {
    typedef struct { uint32_t pseq, stamp; uint64_t arrive; float x; uint8_t flags; } In;
    In in[16] = {{1, 1000, 1040, 0.0f, COOP_POS_IN_WORLD}, {2, 1066, 1106, 0.4f, COOP_POS_IN_WORLD}, {3, 1132, 1172, 0.8f, COOP_POS_IN_WORLD},
                 {4, 1198, 1238, 0.8f, COOP_POS_IN_WORLD | COOP_POS_EVENT}, {5, 1698, 1738, 0.8f, COOP_POS_IN_WORLD | COOP_POS_EVENT}};
    size_t n = 5;
    for (uint32_t i = 0; i < 10; i++, n++) in[n] = (In){6 + i, 1842 + 66 * i, 1882 + 66 * i, 0.8f + far_m + 0.2f * (float)i, COOP_POS_IN_WORLD};
    CoopPlayers p;
    rig(&p);
    CoopFollowBody body;
    coop_follow_body_reset(&body);
    CoopCadence cadence = {0};
    CoopFollowDrawn d;
    size_t next = 0;
    int ran_held = 0, eased = 0, back = 0, over = 0, held_frames = 0, big = 0;
    uint64_t arrived = 0;
    float last = 0, newest_x = 0;
    for (uint64_t now = 1100; now <= 2600; now += 16) {
        while (next < n && in[next].arrive <= now) {
            CHECK(rx(&p, in[next].pseq, in[next].stamp, in[next].arrive, "Field", in[next].x, 0, in[next].flags));
            newest_x = in[next++].x;
        }
        CoopPos at;
        CoopPlaceInfo info;
        if (show(&p, now, "Field", &at, &info) != COOP_PLAYER_SHOWN) continue;
        coop_players_follow(&body, &cadence, &at, &info, NULL, info.held, now, &d);
        if (info.held) held_frames++, ran_held += body.follow.have || body.turn.have;
        eased += coop_smoother_easing(&body.smooth);
        if (now > 1738) over += now < 2100 && at.pos[0] > newest_x + 1e-3f, back += at.pos[0] < last - 1e-4f;   /* (past 2100 a body that walks is carried on a little past its newest pose) */
        if (arrived && fabsf(at.pos[0] - last) > COOP_SNAP_M) big++;
        if (!arrived && at.pos[0] > 0.8f + far_m - 1e-3f) arrived = now;
        last = at.pos[0];
    }
    /* never running and never easing while held; at the new place in the first frame the time shown reaches the pose (1842 and its offset and delay: 1983), with
       nothing past the newest pose and nothing back, and small steps from then on, followed again */
    CHECK(held_frames > 30 && !ran_held && !eased && !over && !back && !big && body.follow.have);
    CHECK(arrived >= 1982 && arrived < 1982 + 16);
}

static void event_end(void) {
    place_held();
    event_end_follower(40.0f);
    event_end_follower(12.0f);
    printf("coop players on a link: the follower, told by the place that an event holds, carries and eases nothing, and a body is at the new place when the time shown reaches it\n");
}

/* ---- the one call the body adapter makes */

static void follow_hook(void) {
    CoopFollowBody body;
    coop_follow_body_reset(&body);
    CoopCadence cadence = {0};
    CoopFollowDrawn d;
    CoopPos at = {.pos = {1, 2, 3}, .yaw = 0.5f, .flags = COOP_POS_IN_WORLD};
    CoopPlaceInfo info = {0};
    /* a new body is drawn where the place says; the drawn report is optional */
    coop_players_follow(&body, &cadence, &at, &info, NULL, 0, 1000, &d);
    CHECK(at.pos[0] == 1 && at.pos[1] == 2 && at.pos[2] == 3 && at.yaw == 0.5f && d.pos[0] == 1 && d.yaw == 0.5f);
    /* a quick turn (3 rad a second) is followed a little behind: as of COOP_TURN_LAG_MS before the frame, the position's own slope fed forward */
    float yaw = 0;
    for (int i = 1; i <= 60; i++) {
        const uint64_t now = 1000 + 16u * (uint64_t)i;
        yaw = 0.5f + 3.0f * (float)(now - 1000) / 1000.0f;
        at.pos[0] = 1.0f + 6.0f * (float)(now - 1000) / 1000.0f, at.yaw = yaw, info.vel[0] = 6.0f;
        coop_players_follow(&body, &cadence, &at, &info, NULL, 0, now, i % 2 ? &d : NULL);
        if (i > 30) {
            CHECK(fabsf(remainderf(at.yaw - (yaw - 3.0f * (float)COOP_TURN_LAG_MS / 1000.0f), 6.2831853f)) < 0.01f);   /* (the heading goes past pi: drawn between -pi and pi) */
            CHECK(fabsf(at.pos[0] - (1.0f + 6.0f * (float)(now - 1000) / 1000.0f)) < 0.05f);   /* on the path, the velocity fed forward: no lag */
        }
    }
    /* held (an event runs): a jump is drawn at once and the follower is afresh */
    CoopPos far = {.pos = {5, 2, 3}, .yaw = yaw, .flags = COOP_POS_IN_WORLD};
    coop_players_follow(&body, &cadence, &far, &info, NULL, 1, 2000, &d);
    CHECK(far.pos[0] == 5 && d.jump > 0 && !d.eased);
    printf("coop players on a link: the adapter's one call draws the place and the heading as the follower makes them\n");
}

/* ---- the body drawn on a link: what the follower makes of a place that is worked out at each game frame (coop_players_follow) */

/* The sender's path: it runs at 6 m/s for 3 s, stands for 1.5 s, and again. */
static float path_x(uint32_t stamp) {
    const uint32_t t = stamp - 1000, cycle = 4500;
    const uint32_t r = t % cycle;
    return (float)((double)(t / cycle) * 18.0 + (r < 3000 ? 6.0 * (double)r / 1000.0 : 18.0));
}

typedef struct { double mean_err, max_err, uneven; unsigned frames, snaps; } FollowScore;

/* One member walking that path, 15 poses a second, over a link (seg: delay, jitter, loss; one segment), seen by a receiver whose game frames are gaps[] apart in turn:
   the body drawn straight at the place worked out (follow 0: what a body is drawn at without the follower) or by coop_players_follow. The error is metres from where
   the sender's path was at the time shown; uneven the mean |1 - step / last step| over frames that both moved; snaps the steps past COOP_SNAP_M. */
static FollowScore follow_on_a_link_score(const Seg *seg, uint64_t seed, const uint32_t *gaps, int ngaps, int follow) {
    static Msg msg[4000];
    CoopPlayers p;
    int n = 0;
    uint32_t stamp = 1000;
    rng_state = seed * 0x9E3779B97F4A7C15ull + 1;
    for (int i = 0; stamp < 1000 + (uint32_t)(seg->seconds * 1000) && n < 3990; i++) {
        const double u_loss = rnd(), u_j = rnd();
        double d = seg->delay_ms + (2 * u_j - 1) * seg->jitter_ms;
        if (d < 0) d = 0;
        if (u_loss * 100 >= seg->loss_pct) msg[n].stamp = stamp, msg[n].arrive = stamp + 1 + (uint32_t)d, msg[n].pseq = (uint32_t)i + 1, n++;
        stamp += 66 + (i % 3 == 0);
    }
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && msg[j].arrive < msg[j - 1].arrive; j--) { Msg t = msg[j]; msg[j] = msg[j - 1], msg[j - 1] = t; }
    rig(&p);
    CoopFollowBody body;
    coop_follow_body_reset(&body);
    CoopCadence cadence = {0};
    FollowScore s = {0};
    double err_sum = 0, uneven_sum = 0;
    unsigned uneven_n = 0;
    int next = 0, have = 0;
    float last = 0, last_step = 0;
    uint64_t t = 1000;
    for (int f = 0; t < 1000 + (uint64_t)(seg->seconds * 1000); f++) {
        t += gaps[f % ngaps];
        while (next < n && msg[next].arrive <= t) {
            const Msg *m = &msg[next++];
            rx(&p, m->pseq, m->stamp, m->arrive, "Field", path_x(m->stamp), 0, COOP_POS_IN_WORLD);
        }
        CoopPos at;
        CoopPlaceInfo info;
        if (show(&p, t, "Field", &at, &info) != COOP_PLAYER_SHOWN || t < 1000 + 3000) continue;
        if (follow) coop_players_follow(&body, &cadence, &at, &info, NULL, 0, t, NULL);
        const double err = fabs((double)at.pos[0] - (double)path_x(info.target_t_ms));
        s.frames++, err_sum += err;
        if (err > s.max_err) s.max_err = err;
        if (have) {
            const float step = fabsf(at.pos[0] - last);
            if (step > COOP_SNAP_M) s.snaps++;
            if (step > 0.01f && last_step > 0.01f) uneven_sum += fabs(1.0 - step / last_step), uneven_n++;
            last_step = step;
        }
        last = at.pos[0], have = 1;
    }
    s.mean_err = s.frames ? err_sum / s.frames : 0;
    s.uneven = uneven_n ? uneven_sum / uneven_n : 0;
    return s;
}

static void follow_on_a_link(void) {
    static const uint32_t g28[] = {24, 38, 27, 33, 23, 41, 30, 36, 22, 35, 29, 45};   /* the owner's ~28 fps */
    static const uint32_t g60[] = {16, 17, 16, 17, 17, 16};
    static const uint32_t g10[] = {55, 140, 70, 120, 90, 60, 130, 80};                /* 7 to 18 fps */
    const Seg links[3] = {{60, 40, 0, 0}, {60, 80, 40, 2}, {60, 150, 80, 5}};
    const char *link_names[3] = {"clean (40 ms)", "home Wi-Fi (80 +- 40 ms, 2% lost)", "bad (150 +- 80 ms, 5% lost)"};
    const uint32_t *gaps[3] = {g28, g60, g10};
    const int ngaps[3] = {12, 6, 8};
    const char *gap_names[3] = {"~28 fps", "60 fps", "7-18 fps"};
    for (int l = 0; l < 3; l++)
        for (int g = 0; g < 3; g++) {
            FollowScore raw = {0}, fol = {0};
            const int seeds = 4;
            double raw_u = 0, fol_u = 0, raw_e = 0, fol_e = 0, worst = 0;
            unsigned raw_s = 0, fol_s = 0;
            for (int seed = 1; seed <= seeds; seed++) {
                raw = follow_on_a_link_score(&links[l], (uint64_t)seed, gaps[g], ngaps[g], 0);
                fol = follow_on_a_link_score(&links[l], (uint64_t)seed, gaps[g], ngaps[g], 1);
                raw_u += raw.uneven / seeds, fol_u += fol.uneven / seeds, raw_e += raw.mean_err / seeds, fol_e += fol.mean_err / seeds;
                raw_s += raw.snaps, fol_s += fol.snaps;
                if (fol.max_err > worst) worst = fol.max_err;
                CHECK(fol.frames > (g == 0 ? 1500u : g == 1 ? 3000u : 400u));
                CHECK(fol.snaps <= raw.snaps);
            }
            printf("  %s, %s: uneven raw %.3f followed %.3f; mean error raw %.3f m followed %.3f m (worst %.2f m); snaps raw %u followed %u\n", link_names[l], gap_names[g], raw_u,
                   fol_u, raw_e, fol_e, worst, raw_s, fol_s);
            CHECK(fol_u < raw_u);                      /* the steps are more even than the place as it is, on every link and at every frame rate */
            CHECK(fol_e < raw_e + 0.35);               /* and no farther from the sender's path than the even frame time puts it */
            CHECK(worst < 2.0);
        }
    printf("coop players on a link: the follower draws more even steps than the place as it is on a clean link, a Wi-Fi and a bad one, at 7 to 60 frames a second\n");
}

/* ---- replay mode: a stream from a file through the real code */

static int replay(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return perror(path), 2;
    CoopPlayers p;
    rig(&p);
    char line[512];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == 'R') {
            unsigned long long arrival;
            unsigned stamp, pseq, flags;
            float x, y, z, yaw;
            char map[COOP_POS_TEXT + 1];
            if (sscanf(line + 2, "%llu %u %u %f %f %f %f %u %47s", &arrival, &stamp, &pseq, &x, &y, &z, &yaw, &flags, map) != 9) return fprintf(stderr, "bad R line\n"), 2;
            uint8_t b[COOP_MAX_MESSAGE];
            CoopPos c = {.pseq = pseq, .t_ms = stamp, .flags = (uint8_t)flags, .pos = {x, y, z}, .yaw = yaw};
            snprintf(c.area, sizeof c.area, "%s", map);
            const size_t n = coop_pos_pack(b, sizeof b, &c);
            printf("R %d\n", n && coop_players_receive(&p, THEM, b, n, arrival));
        } else if (line[0] == 'F') {
            unsigned long long t = strtoull(line + 2, NULL, 10);
            CoopPos at = {0};
            CoopPlaceInfo info;
            const int st = show(&p, t, "Field", &at, &info);
            printf("F %llu %d %.9g %.9g %.9g %.9g %u %d\n", t, st, at.pos[0], at.pos[1], at.pos[2], at.yaw, info.at, info.behind_ms);
        }
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "replay")) return replay(argv[2]);
    extrapolation();
    link_behaviour();
    delay_state();
    place_velocity();
    event_end();
    follow_hook();
    follow_on_a_link();
    if (failures) {
        fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
