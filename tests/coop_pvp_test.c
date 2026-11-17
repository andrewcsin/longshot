/* The native duel observer and match driver on synthetic poses. No game, no coordinates from the game: the arena, the
   poses and the native readings (guard, invulnerability, power) are authored numbers. Two receivers (two CoopPvp, one
   per game) are driven in one process with a lossless wire between them, the way two games are. */
#include "coop_pvp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { A = 0, B = 1 };
static const float PI = 3.14159265f;

static CoopArena arena(void) {
    CoopArena a = {.version = 1, .id = 1, .vertices = 4, .environment = COOP_ARENA_CLEAR,
        .spawn = {{0,0,-2,0},{0,0,2,3.141592654f}}, .ymin = -1, .ymax = 1, .margin = .1f,
        .boundary = {{-10,-10},{10,-10},{10,10},{-10,10}}};
    memset(a.build, 1, 20); memset(a.variant, 2, 32); memset(a.source, 3, 32); memset(a.survey, 4, 32);
    strcpy(a.map, "synthetic-fixture"); return a;
}
static CoopRules rules(int hearts, int damage) {
    CoopRules r; coop_rules_default(&r); r.epoch = 3;
    const int values[][2] = {{80,1},{16,1},{18,damage},{19,1},{20,700},{21,0},{31,hearts},{32,0},
        {34,3},{35,0},{36,0},{37,1},{38,0},{39,0},{40,3},{83,1},{97,1}};
    for (unsigned i = 0; i < sizeof values / sizeof *values; i++) CHECK(coop_feature_set(&r, values[i][0], values[i][1]));
    return r;
}
static CoopDuelTerms terms(const CoopRules *r) {
    CoopDuelTerms t; CoopArena a = arena(); uint8_t members[] = {1, 2}; uint64_t sessions[] = {101, 202};
    CHECK(coop_duel_terms(&t, r, &a, 1, 33, members, sessions)); return t;
}
static CoopDuelContext context(unsigned self, uint64_t now) {
    CoopDuelContext c = {.enabled=1,.diagnostic=1,.joined=1,.accepted=1,.temporary=1,.playing=1,
        .self=self,.capabilities=COOP_DUEL_CAP_REQUIRED,.offer=55+self,.epoch=3,
        .save_generation=9+self,.area_generation=10+self,.kit_generation=11+self,.sampled_ms=now};
    return c;
}

/* ---- the two games */
typedef struct {
    float pos[3], yaw; char node[COOP_POS_TEXT + 1]; float frame;
    unsigned sword, hands; int guard, invulnerable; unsigned native_units;
} Body;
typedef struct { CoopPvp p; CoopDuelContext ctx; int peer_valid; } Game;
static Game G[2];
static Body body[2];
static uint64_t T;
static CoopPvpTune tune;
static char notes[2][64][COOP_PVP_NOTE];
static unsigned note_n[2];

static CoopPos pose_of(const Body *b) {
    CoopPos p; memset(&p, 0, sizeof p);
    p.flags = COOP_POS_IN_WORLD | COOP_POS_LOADED; strcpy(p.area, "synthetic-fixture");
    memcpy(p.pos, b->pos, sizeof p.pos); p.yaw = b->yaw;
    p.sword = (uint8_t)b->sword; p.shield = COOP_SHIELD_DEKU; p.hands = (uint8_t)b->hands;
    if (b->node[0]) { p.nslots = 1; strcpy(p.slot[0].node, b->node); p.slot[0].frame = b->frame; }
    return p;
}
static void set_body(unsigned i, float x, float y, float z, float yaw) {
    body[i].pos[0] = x; body[i].pos[1] = y; body[i].pos[2] = z; body[i].yaw = yaw;
}
static void reset_bodies(void) {
    memset(body, 0, sizeof body);
    for (unsigned i = 0; i < 2; i++) { strcpy(body[i].node, "Wait"); body[i].sword = COOP_SWORD_KOKIRI; body[i].hands = 1;
        body[i].native_units = 1; }
    set_body(A, 0, 0, -2, 0); set_body(B, 0, 0, -0.7f, PI);   /* B 1.3 m from A, facing A; A faces B */
}
static CoopPvpFrame frame_of(unsigned self) {
    const Body *me = &body[self], *peer = &body[1 - self];
    CoopPvpFrame f; memset(&f, 0, sizeof f);
    f.now_ms = T; f.peer_valid = G[self].peer_valid;
    f.local.tune = tune; f.local.peer = pose_of(peer);
    memcpy(f.local.self_pos, me->pos, sizeof f.local.self_pos); f.local.self_yaw = me->yaw; f.local.self_adult = 0;
    f.local.guard = me->guard; f.local.invulnerable = me->invulnerable; f.local.native_units = me->native_units;
    f.local.kit_sword = COOP_SWORD_KOKIRI;
    return f;
}
static void harvest(unsigned i) {
    char tmp[COOP_PVP_NOTES][COOP_PVP_NOTE]; unsigned n = coop_pvp_take_notes(&G[i].p, tmp, COOP_PVP_NOTES);
    for (unsigned k = 0; k < n && note_n[i] < 64; k++) memcpy(notes[i][note_n[i]++], tmp[k], COOP_PVP_NOTE);
}
static unsigned wire_out;
static uint64_t sess[2] = {101, 202};   /* the session each game's messages carry (the opponent's session changes when it comes back) */
static void deliver(unsigned from) {
    CoopPvpMsg m[COOP_PVP_OUT]; unsigned n = coop_pvp_take_out(&G[from].p, m, COOP_PVP_OUT);
    for (unsigned k = 0; k < n; k++) {
        wire_out++;
        CHECK(coop_pvp_push(&G[1 - from].p, from + 1, sess[from], m[k].bytes, sizeof m[k].bytes));
    }
}
/* one game frame of both games, dt ms apart; what one sent is queued at the other before its next frame */
static void step(uint64_t dt) {
    T += dt;
    for (unsigned i = 0; i < 2; i++) {
        G[i].ctx.sampled_ms = T; CoopPvpFrame f = frame_of(i);
        coop_pvp_frame(&G[i].p, &G[i].ctx, &f); harvest(i);
    }
    deliver(A); deliver(B);
}
static void run_ms(uint64_t ms) { for (uint64_t t = 0; t < ms; t += 33) step(33); }
/* the attacker's slash: the node CutS1 from frame 0 to frame 23, one frame a step, then back to LockOnWait */
static void slash(unsigned who) {
    strcpy(body[who].node, "CutS1");
    for (unsigned fr = 0; fr < 24; fr++) { body[who].frame = (float)fr; step(33); }
    strcpy(body[who].node, "LockOnWait"); body[who].frame = 0; step(33);
}
static void both_slash(void) {
    strcpy(body[A].node, "CutS1"); strcpy(body[B].node, "CutS1");
    for (unsigned fr = 0; fr < 24; fr++) { body[A].frame = body[B].frame = (float)fr; step(33); }
    strcpy(body[A].node, "Wait"); strcpy(body[B].node, "Wait"); step(33);
}
static int has_note(unsigned i, const char *text) {
    for (unsigned k = 0; k < note_n[i]; k++) if (strstr(notes[i][k], text)) return 1;
    return 0;
}
static const char *last_swing(unsigned i) {
    for (unsigned k = note_n[i]; k-- > 0;) if (strstr(notes[i][k], "coop: duel: swing")) return notes[i][k];
    return "";
}
static void fresh_pair(const CoopRules *r) {
    memset(G, 0, sizeof G); memset(notes, 0, sizeof notes); memset(note_n, 0, sizeof note_n);
    T = 100000; wire_out = 0; reset_bodies(); sess[0] = 101; sess[1] = 202;
    CoopDuelTerms t = terms(r);
    for (unsigned i = 0; i < 2; i++) {
        coop_pvp_init(&G[i].p, &tune); G[i].ctx = context(i, T); G[i].peer_valid = 1; coop_pvp_prepare(&G[i].p, &t);
    }
}
static void ready(unsigned who) {
    G[who].ctx.sampled_ms = T;
    CHECK(coop_pvp_ready(&G[who].p, &G[who].ctx, T) == COOP_DUEL_OK); harvest(who); deliver(who);
}
static void to_active(void) {
    ready(A); step(33); ready(B); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_COUNTDOWN && G[B].p.duel.state == COOP_DUEL_COUNTDOWN);
    run_ms(3100);
    CHECK(G[A].p.duel.state == COOP_DUEL_ACTIVE && G[B].p.duel.state == COOP_DUEL_ACTIVE);
}
static unsigned hp(unsigned game, unsigned participant) { return G[game].p.duel.hp[participant]; }
static void expect_hp(unsigned a_hp, unsigned b_hp) {   /* both games agree on both participants' hearts */
    CHECK(hp(A, 0) == a_hp && hp(B, 0) == a_hp && hp(A, 1) == b_hp && hp(B, 1) == b_hp);
}

/* ---- pieces */
static void tune_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t);
    CHECK(t.reach[0] > 0 && t.reach[1] > t.reach[0] && t.cone_deg > 0 && t.cone_deg < 90 && t.height > 0.2f);
    CHECK(t.window_lo >= 0 && t.window_hi > t.window_lo && t.fresh_ms >= 250 && t.shield_deg > 45 && t.shield_deg < 135);
    CHECK(t.overlap > 0 && t.overlap < 0.5f * t.reach[0]);             /* about a body's width, well inside the reach */
    CHECK(coop_pvp_tune_parse(&t, "reach_child=1.1,reach_adult=2.2,cone=45,height=0.5,shield=80,window_lo=4,window_hi=9,fresh=900"));
    CHECK(t.reach[0] == 1.1f && t.reach[1] == 2.2f && t.cone_deg == 45 && t.height == 0.5f && t.shield_deg == 80);
    CHECK(t.window_lo == 4 && t.window_hi == 9 && t.fresh_ms == 900);
    CoopPvpTune keep = t;
    CHECK(!coop_pvp_tune_parse(&t, "cone=45,bogus=1") && !memcmp(&t, &keep, sizeof t));
    CHECK(!coop_pvp_tune_parse(&t, "cone=0") && !coop_pvp_tune_parse(&t, "cone=120") && !coop_pvp_tune_parse(&t, "reach_child=-1"));
    CHECK(!coop_pvp_tune_parse(&t, "window_lo=9,window_hi=4") && !coop_pvp_tune_parse(&t, "cone=nan") && !coop_pvp_tune_parse(&t, "fresh=5"));
    CHECK(!coop_pvp_tune_parse(&t, "cone") && !coop_pvp_tune_parse(&t, "=1") && !coop_pvp_tune_parse(&t, "cone=45,,height=1"));
    CHECK(!memcmp(&t, &keep, sizeof t));
    CHECK(coop_pvp_tune_parse(&t, "") && !memcmp(&t, &keep, sizeof t));
    CHECK(coop_pvp_tune_parse(&t, "overlap=0.2") && t.overlap == 0.2f && coop_pvp_tune_parse(&t, "overlap=0") && t.overlap == 0);
    keep = t;
    CHECK(!coop_pvp_tune_parse(&t, "overlap=-0.1") && !coop_pvp_tune_parse(&t, "overlap=1.5") && !coop_pvp_tune_parse(&t, "overlap=nan") && !memcmp(&t, &keep, sizeof t));
    puts("PASS: authored duel numbers, parsing, bounds, nothing changed by a refused setting");
}
static void geometry_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); CoopPvpGeometry g;
    const float a[3] = {0, 0, 0};
    float v[3] = {0, 0, 1.0f};
    coop_pvp_geometry(&t, 0, a, 0, v, PI, &g);
    CHECK(g.in_reach && g.in_cone && g.in_height && fabsf(g.dist - 1.0f) < 1e-4f && fabsf(g.facing_err_deg) < 1e-3f);
    CHECK(g.shield_err_deg < 1e-3f);                                   /* the victim faces the attacker: the front */
    v[2] = t.reach[0] + 0.01f; coop_pvp_geometry(&t, 0, a, 0, v, PI, &g); CHECK(!g.in_reach && g.in_cone);
    coop_pvp_geometry(&t, 1, a, 0, v, PI, &g); CHECK(g.in_reach);      /* an adult's longer reach */
    v[2] = t.reach[1] - 0.01f; coop_pvp_geometry(&t, 1, a, 0, v, PI, &g); CHECK(g.in_reach);
    v[2] = 1.0f; coop_pvp_geometry(&t, 0, a, PI, v, PI, &g); CHECK(!g.in_cone && fabsf(g.facing_err_deg - 180) < 1e-2f);
    coop_pvp_geometry(&t, 0, a, 0.9f * PI * t.cone_deg / 180.0f, v, PI, &g); CHECK(g.in_cone);
    coop_pvp_geometry(&t, 0, a, 1.1f * PI * t.cone_deg / 180.0f, v, PI, &g); CHECK(!g.in_cone);
    v[1] = t.height - 0.01f; coop_pvp_geometry(&t, 0, a, 0, v, PI, &g); CHECK(g.in_height);
    v[1] = t.height + 0.01f; coop_pvp_geometry(&t, 0, a, 0, v, PI, &g); CHECK(!g.in_height);
    v[1] = -(t.height + 0.01f); coop_pvp_geometry(&t, 0, a, 0, v, PI, &g); CHECK(!g.in_height);
    v[1] = 0; v[0] = 1.0f; v[2] = 0;                                   /* the victim stands to the attacker's +x */
    coop_pvp_geometry(&t, 0, a, 0.5f * PI, v, 0, &g);                  /* attacker yaw +90 degrees faces +x */
    CHECK(g.in_cone && fabsf(g.facing_err_deg) < 1e-2f && fabsf(g.shield_err_deg - 90) < 1e-2f);
    v[0] = 0; v[2] = 0;                                                /* the same place: no direction, no hit */
    coop_pvp_geometry(&t, 0, a, 0, v, 0, &g); CHECK(g.dist == 0 && g.in_reach);
    /* two bodies inside each other have no direction between them (pvp2-f-02: 31 swings from 0.01 m, every one "facing"): inside the overlap
       distance the facing test passes whichever way the attacker looks, outside it the cone decides; the reported facing error stays the real one */
    v[0] = 0; v[1] = 0; v[2] = t.overlap - 0.01f;
    coop_pvp_geometry(&t, 0, a, PI, v, PI, &g); CHECK(g.dist < t.overlap && g.in_cone && g.in_reach && fabsf(g.facing_err_deg - 180) < 1e-2f);
    v[2] = 0.01f; coop_pvp_geometry(&t, 0, a, PI, v, PI, &g); CHECK(g.in_cone);
    v[2] = t.overlap + 0.01f; coop_pvp_geometry(&t, 0, a, PI, v, PI, &g); CHECK(!g.in_cone && g.in_reach);
    t.overlap = 0; v[2] = 0.01f; coop_pvp_geometry(&t, 0, a, PI, v, PI, &g); CHECK(!g.in_cone);   /* the setting 0 switches it off */
    coop_pvp_tune_default(&t);
    puts("PASS: reach by age, facing cone, height, the victim's front arc");
}
static void swing_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); CoopPvpSwing s; memset(&s, 0, sizeof s);
    Body b; memset(&b, 0, sizeof b); strcpy(b.node, "Wait"); CoopPos p = pose_of(&b);
    CoopPvpSwingState st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.started && !st.in_window && !st.ended && !st.id);
    strcpy(b.node, "CutS1"); b.frame = 0; p = pose_of(&b);
    st = coop_pvp_swing_update(&s, &p, &t); CHECK(st.started && st.id == 1 && !st.in_window);
    b.frame = t.window_lo; p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.started && st.in_window && st.id == 1);
    b.frame = t.window_hi; p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(st.in_window && st.id == 1);
    b.frame = t.window_hi + 1; p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.in_window && st.id == 1 && !st.ended);
    b.frame = 3; p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(st.started && st.id == 2);   /* the frame ran back: a new swing */
    strcpy(b.node, "CutS2"); b.frame = 5; p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(st.started && st.id == 3);
    strcpy(b.node, "LockOnWait"); b.frame = 0; p = pose_of(&b);
    st = coop_pvp_swing_update(&s, &p, &t); CHECK(st.ended && !st.started && !st.in_window && st.id == 3);
    st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.ended && !st.id);
    strcpy(b.node, "ChargeWait"); p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.started && !st.id);
    strcpy(b.node, "CutS1"); b.frame = 6; p = pose_of(&b); st = coop_pvp_swing_update(&s, &p, &t); CHECK(st.started && st.id == 4);
    memset(&s, 0, sizeof s);
    CoopPos two = p; two.nslots = 2; strcpy(two.slot[0].node, "Wait"); strcpy(two.slot[1].node, "CutS1"); two.slot[1].frame = 6;
    st = coop_pvp_swing_update(&s, &two, &t); CHECK(st.started && st.id == 1);   /* a slash on another slot counts too */
    memset(&s, 0, sizeof s); strcpy(p.slot[0].node, "Cut"); st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.started && !st.id);
    strcpy(p.slot[0].node, "cutS1"); st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.started && !st.id);
    strcpy(p.slot[0].node, "CutS1"); p.nslots = 0; st = coop_pvp_swing_update(&s, &p, &t); CHECK(!st.started && !st.id);
    puts("PASS: slash identity, window, a run-back frame is a new swing, the end is reported once");
}
static CoopDuelAttack attack(const CoopDuel *d, uint64_t now) {
    CoopDuelAttack a = {.duel=d->terms.id,.session=d->terms.session[1-d->context.self],.attack=1,.observed_ms=now,
        .epoch=3,.round=d->round,.from=d->terms.member[1-d->context.self]};
    return a;
}
static CoopPvpLocal local_for(void) {
    reset_bodies(); CoopPvpFrame f = frame_of(A); return f.local;
}
static void observer_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400); CoopDuelTerms tm = terms(&r); CoopDuel d; CoopDuelContext c = context(A, 100);
    CHECK(!coop_duel_begin(&d, &tm, &c, 100));
    CoopDuelAttack a = attack(&d, 4000); CoopDuelContact out; CoopPvpLocal l;
    #define OBS(set, expect_contact, expect_shield, expect_inv, expect_ret, expect_why) do { l = local_for(); set; memset(&out, 0, sizeof out); \
        CHECK(coop_pvp_observe(&a, &out, &l) == (expect_ret)); if (expect_ret) { CHECK(out.contact == (expect_contact) && out.shielded == (expect_shield) \
        && out.invulnerable == (expect_inv)); } CHECK(l.why && !strcmp(l.why, expect_why)); } while (0)
    OBS((void)0, 1, 0, 0, 1, "hit"); CHECK(out.native_units == 1);
    OBS(l.native_units = 7, 1, 0, 0, 1, "hit"); CHECK(out.native_units == 7);
    OBS(l.guard = 1, 1, 1, 0, 1, "shielded");                          /* B in front of A: the front arc */
    OBS((l.guard = 1, l.self_yaw = PI), 1, 0, 0, 1, "hit");            /* A turned his back: the shield is behind him */
    OBS(l.guard = 0, 1, 0, 0, 1, "hit");
    OBS(l.invulnerable = 1, 1, 0, 1, 1, "invulnerable");
    OBS(l.guard = -1, 0, 0, 0, 0, "capability");                       /* a native proof is missing: refuse, never guess */
    OBS(l.invulnerable = -1, 0, 0, 0, 0, "capability");
    OBS(l.native_units = 0, 0, 0, 0, 0, "capability");
    OBS(l.peer.sword = COOP_SWORD_MASTER, 0, 0, 0, 1, "kit");
    OBS(l.peer.sword = COOP_SWORD_NONE, 0, 0, 0, 1, "kit");
    OBS(l.peer.hands = 0, 0, 0, 0, 1, "kit");                          /* a sheathed sword is no swing */
    OBS(l.peer.hands = 2, 0, 0, 0, 1, "kit");
    OBS(l.peer.pos[2] = -2 + t.reach[0] + 0.05f, 0, 0, 0, 1, "range");
    OBS(l.peer.yaw = 0, 0, 0, 0, 1, "facing");
    OBS(l.peer.pos[1] = t.height + 0.05f, 0, 0, 0, 1, "height");
    OBS((l.self_adult = 1, l.kit_sword = COOP_SWORD_MASTER), 0, 0, 0, 1, "kit"); /* an adult arena wants the Master Sword */
    l = local_for(); l.peer.flags = 0; memset(&out, 0, sizeof out);
    CHECK(!coop_pvp_observe(&a, &out, &l));                            /* a pose that stands in no map proves nothing: refuse */
    CHECK(!coop_pvp_observe(&a, &out, NULL) && !coop_pvp_observe(NULL, &out, &l));
    puts("PASS: kit, range, facing, height, front shield, rear hit, invulnerability, missing native proof refuses");
}

/* ---- two games */
static void duel_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);   /* 2 hearts = 8 units; native power 1 at 400% is one heart (4 units) a hit */
    fresh_pair(&r);
    /* nothing happens before Ready: the engine is idle, no wire traffic, a swing is no event */
    slash(B); CHECK(!G[A].p.has && !wire_out && !note_n[A]);
    ready(A); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_PREVIEW && G[B].p.duel.state == COOP_DUEL_PREVIEW);   /* B took A's Ready: a match, not yet ready */
    CHECK(G[B].p.duel.ready[A] && !G[B].p.duel.ready[B]);
    CHECK(G[A].p.duel.terms.id == G[B].p.duel.terms.id && (G[A].p.duel.terms.id >> 32) == 1);
    ready(B); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_COUNTDOWN && G[B].p.duel.state == COOP_DUEL_COUNTDOWN);
    slash(B); CHECK(hp(A, 0) == 8);                                    /* a swing in the countdown does nothing */
    run_ms(3100); CHECK(G[A].p.duel.state == COOP_DUEL_ACTIVE && G[B].p.duel.state == COOP_DUEL_ACTIVE);

    /* round 1: B slashes A twice (A ends at 0), 1.2 s apart (the grace is 0.7 s) */
    slash(B); run_ms(100);
    expect_hp(4, 8);
    CHECK(strstr(last_swing(A), "result hit") && strstr(last_swing(A), "native 1 amount 4") && strstr(last_swing(A), "self_hearts 4"));
    CHECK(G[A].p.duel.hp[1] == 8 && has_note(B, "coop: duel: state Duel"));
    slash(B); run_ms(600);
    CHECK(hp(A, 0) == 0 && hp(B, 0) == 0);
    run_ms(1200);
    CHECK(G[A].p.duel.state == COOP_DUEL_ROUND_END && G[B].p.duel.state == COOP_DUEL_ROUND_END);
    CHECK(G[A].p.duel.score[0] == 0 && G[A].p.duel.score[1] == 1 && G[B].p.duel.score[1] == 1 && !G[B].p.duel.score[0]);
    CHECK(has_note(A, "state Round ended match") && has_note(A, "score 0-1") && has_note(B, "score 0-1"));

    /* round 2: B is ready first; A, still at the round's end, takes it and then readies; A slashes B */
    ready(B); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_PREVIEW && G[A].p.duel.round == 2 && G[A].p.duel.ready[B] && !G[A].p.duel.ready[A]);
    ready(A); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_COUNTDOWN && G[B].p.duel.state == COOP_DUEL_COUNTDOWN && hp(A, 0) == 8 && hp(A, 1) == 8);
    run_ms(3100); body[A].pos[2] = -0.7f; body[A].yaw = PI; body[B].pos[2] = -2; body[B].yaw = 0;   /* they swap places */
    slash(A); run_ms(100); slash(A); run_ms(1800);
    CHECK(G[A].p.duel.state == COOP_DUEL_ROUND_END && G[B].p.duel.state == COOP_DUEL_ROUND_END);
    CHECK(G[A].p.duel.score[0] == 1 && G[A].p.duel.score[1] == 1 && G[B].p.duel.score[0] == 1 && G[B].p.duel.score[1] == 1);

    /* round 3 decides the match; the second to ready here is B */
    ready(A); step(33); ready(B); step(33); run_ms(3100);
    slash(A); run_ms(100); slash(A); run_ms(1800);
    CHECK(G[A].p.duel.state == COOP_DUEL_FINISHED && G[B].p.duel.state == COOP_DUEL_FINISHED);
    CHECK(G[A].p.duel.score[0] == 2 && G[A].p.duel.score[1] == 1 && G[B].p.duel.score[0] == 2 && G[B].p.duel.score[1] == 1);
    CHECK(has_note(A, "state Match ended") && has_note(B, "state Match ended"));
    /* a finished match is a result, not a state to keep proving: the menu opening or a lost capability afterwards changes nothing */
    G[A].ctx.menu_or_chat = 1; G[B].ctx.capabilities = 0; step(33); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_FINISHED && G[B].p.duel.state == COOP_DUEL_FINISHED && G[A].p.duel.score[0] == 2);
    G[A].ctx.menu_or_chat = 0; G[B].ctx.capabilities = COOP_DUEL_CAP_REQUIRED;

    /* a new match needs its own Ready and a fresh id; the other game, still at the end of the old one, takes it */
    const uint64_t old_id = G[A].p.duel.terms.id;
    ready(B); step(33);
    CHECK(G[B].p.duel.terms.id > old_id && G[A].p.duel.terms.id == G[B].p.duel.terms.id && G[A].p.duel.state == COOP_DUEL_PREVIEW);
    CHECK(!G[A].p.duel.score[0] && !G[A].p.duel.score[1] && G[A].p.duel.round == 1);
    ready(A); step(33); run_ms(3100);
    CHECK(G[A].p.duel.state == COOP_DUEL_ACTIVE && G[B].p.duel.state == COOP_DUEL_ACTIVE);
    puts("PASS: Ready, adoption of the other game's match, countdown, hits on the victim, status, round end, best of three, a fresh match");
}
static void interference_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);
    /* the shield: front blocks and loses nothing, the back does not */
    fresh_pair(&r); to_active();
    body[A].guard = 1; slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result shielded"));
    body[A].yaw = PI; run_ms(800); slash(B); run_ms(100); expect_hp(4, 8); CHECK(strstr(last_swing(A), "result hit"));
    /* the grace: a second swing 0.26 s after a hit is ignored (the result says grace), one after the grace counts */
    fresh_pair(&r); to_active();
    strcpy(body[B].node, "CutS1");
    for (unsigned fr = 0; fr < 9; fr++) { body[B].frame = (float)fr; step(33); }
    for (unsigned fr = 0; fr < 9; fr++) { body[B].frame = (float)fr; step(33); }   /* the frame ran back: a new swing */
    strcpy(body[B].node, "Wait"); run_ms(200); expect_hp(4, 8); CHECK(strstr(last_swing(A), "result grace"));
    run_ms(900); slash(B); run_ms(100); expect_hp(0, 8);
    /* invulnerable, out of range, facing away, height, the window: each ends in its result and no hearts */
    fresh_pair(&r); to_active();
    body[A].invulnerable = 1; slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result invulnerable"));
    body[A].invulnerable = 0; run_ms(800);
    body[B].pos[2] = 1.0f; slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result range"));
    body[B].pos[2] = -0.7f; body[B].yaw = 0; run_ms(800); slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result facing"));
    body[B].yaw = PI; body[B].pos[1] = 1.5f; run_ms(800); slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result height"));
    body[B].pos[1] = 0; body[B].sword = COOP_SWORD_MASTER; run_ms(800); slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result kit"));
    body[B].sword = COOP_SWORD_KOKIRI; body[A].guard = -1; run_ms(800); slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result capability"));
    body[A].guard = 0; body[A].native_units = 0; run_ms(800); slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result capability"));
    body[A].native_units = 1;
    /* a swing that is only in reach after its window ends has no contact: the swing is reported as a miss in the window */
    body[B].pos[2] = 1.0f; strcpy(body[B].node, "CutS1");
    for (unsigned fr = 0; fr < 24; fr++) { body[B].frame = (float)fr; if (fr == 20) body[B].pos[2] = -0.7f; step(33); }
    strcpy(body[B].node, "Wait"); step(33); run_ms(200); expect_hp(8, 8);
    /* a swing with a stale remote pose is never offered */
    G[A].peer_valid = 0; run_ms(800); slash(B); run_ms(100); expect_hp(8, 8); G[A].peer_valid = 1;
    /* a good swing still lands afterwards: the refusals consumed only their own swings */
    run_ms(800); slash(B); run_ms(100); expect_hp(4, 8);
    puts("PASS: front shield, rear hit, grace, invulnerability, range, facing, height, kit, missing native proof, window, stale pose");
}
static void overlap_tests(void) {
    CoopRules r = rules(2, 400);
    /* the same in a duel: B stands inside A, looking away from him; every swing of B is judged on this geometry (pvp2-f-02) */
    coop_pvp_tune_default(&tune);
    fresh_pair(&r); to_active();
    body[B].pos[2] = -2 + 0.01f; body[B].yaw = 0;
    slash(B); run_ms(100); expect_hp(4, 8); CHECK(strstr(last_swing(A), "result hit") && strstr(last_swing(A), "dist 0.01"));
    run_ms(800); slash(B); run_ms(100); expect_hp(0, 8);                /* every swing lands, not only the first */
    /* just past the overlap the cone decides again: the same look away is a miss */
    fresh_pair(&r); to_active();
    body[B].pos[2] = -2 + tune.overlap + 0.05f; body[B].yaw = 0;
    slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result facing"));
    /* and with the setting at 0 the overlap is a miss again */
    tune.overlap = 0; fresh_pair(&r); to_active();
    body[B].pos[2] = -2 + 0.01f; body[B].yaw = 0;
    slash(B); run_ms(100); expect_hp(8, 8); CHECK(strstr(last_swing(A), "result facing"));
    coop_pvp_tune_default(&tune);
    puts("PASS: bodies inside each other hit whichever way the attacker looks; past the overlap distance the cone decides; overlap=0 switches it off");
}
static void draw_and_budget_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);
    fresh_pair(&r); to_active();
    slash(B); run_ms(800); expect_hp(4, 8);
    body[B].pos[2] = -0.7f; set_body(A, 0, 0, -2, 0); body[B].yaw = PI;
    slash(A);                                                           /* A hits B once: 4 each */
    run_ms(800); expect_hp(4, 4);
    both_slash();                                                      /* both land the last heart together: a draw */
    run_ms(2500);
    CHECK(G[A].p.duel.state == COOP_DUEL_ROUND_END && G[B].p.duel.state == COOP_DUEL_ROUND_END);
    CHECK(!G[A].p.duel.score[0] && !G[A].p.duel.score[1] && !G[B].p.duel.score[0] && !G[B].p.duel.score[1] && !G[A].p.duel.last_winner);
    /* the score text is the receiver's own: "you" first */
    char hud[200]; coop_pvp_hud(&G[A].p, hud, sizeof hud); CHECK(strstr(hud, "Round ended") && strstr(hud, "0-0") && strstr(hud, "you"));
    coop_pvp_hud(&G[B].p, hud, sizeof hud); CHECK(strstr(hud, "you"));
    puts("PASS: a simultaneous last hit is a draw with no point; the display is the receiver's own");
}
static void interruption_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);
    /* the menu opens on one game: it is interrupted, says cancel, the other follows and neither scores */
    fresh_pair(&r); to_active();
    G[A].ctx.menu_or_chat = 1; step(33); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_INTERRUPTED && G[B].p.duel.state == COOP_DUEL_INTERRUPTED);
    CHECK(!G[A].p.duel.score[0] && !G[A].p.duel.score[1] && has_note(A, "state Interrupted") && has_note(B, "state Interrupted"));
    slash(B); expect_hp(8, 8);                                         /* no hit after the interruption */
    G[A].ctx.menu_or_chat = 0;
    /* a missing capability (the remote pose lost) interrupts an active duel, and Ready then refuses */
    fresh_pair(&r); to_active();
    G[B].ctx.capabilities &= ~COOP_DUEL_CAP_CONTACT; step(33);
    CHECK(G[B].p.duel.state == COOP_DUEL_INTERRUPTED); step(33); CHECK(G[A].p.duel.state == COOP_DUEL_INTERRUPTED);
    G[B].ctx.capabilities = COOP_DUEL_CAP_REQUIRED;
    /* the player's cancel */
    fresh_pair(&r); to_active();
    coop_pvp_cancel(&G[A].p, &G[A].ctx, T); harvest(A); deliver(A); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_INTERRUPTED && G[B].p.duel.state == COOP_DUEL_INTERRUPTED);
    /* a new match after an interruption takes a fresh id */
    const uint64_t old = G[A].p.duel.terms.id;
    ready(A); step(33); ready(B); step(33);
    CHECK(G[A].p.duel.terms.id > old && G[B].p.duel.terms.id == G[A].p.duel.terms.id && G[A].p.duel.state == COOP_DUEL_COUNTDOWN);
    /* a Ready with a missing capability refuses and sends nothing */
    fresh_pair(&r); G[A].ctx.capabilities &= ~COOP_DUEL_CAP_SPAWN; unsigned sent = wire_out;
    CHECK(coop_pvp_ready(&G[A].p, &G[A].ctx, T) == COOP_DUEL_CAPABILITY); deliver(A); CHECK(wire_out == sent);
    puts("PASS: menu/chat, a lost capability and a cancel stop both games with no point; a new match takes a fresh id; a refused Ready sends nothing");
}
static void wire_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);
    fresh_pair(&r);
    uint8_t junk[COOP_DUEL_CONTROL_BYTES] = {0};
    CHECK(!coop_pvp_push(&G[A].p, 2, 202, junk, sizeof junk - 1));      /* the wrong size */
    CHECK(!coop_pvp_push(&G[A].p, 2, 202, NULL, sizeof junk));
    CHECK(!coop_pvp_push(&G[A].p, 0, 202, junk, sizeof junk));          /* no member 0 */
    CHECK(coop_pvp_push(&G[A].p, 2, 202, junk, sizeof junk));           /* unparseable content is dropped later, bounded */
    for (unsigned i = 0; i < COOP_PVP_IN + 4; i++) coop_pvp_push(&G[A].p, 2, 202, junk, sizeof junk);
    CHECK(G[A].p.in_n <= COOP_PVP_IN);
    step(33); CHECK(G[A].p.in_n == 0 && !G[A].p.has && !wire_out);
    CHECK(has_note(A, "a message from member 2 is not a duel control message") && G[A].p.drop_more == 15);   /* the first is said, the rest of that frame counted */
    run_ms(1100); CHECK(coop_pvp_push(&G[A].p, 2, 202, junk, sizeof junk)); note_n[A] = 0; step(33);
    CHECK(has_note(A, "(+15 more)") && !G[A].p.drop_more);             /* the count goes into the next line, a second later */
    /* a Ready from a participant that is not the opponent never starts a match */
    fresh_pair(&r); ready(A);
    uint8_t forged[COOP_DUEL_CONTROL_BYTES];
    CoopDuelTerms two; CoopArena sa = arena(); uint8_t sm[] = {1, 2}; uint64_t ss[] = {101, 202};
    CHECK(coop_duel_terms(&two, &r, &sa, (2ull << 32) | 3, 33, sm, ss));
    CoopDuelControl c = {.kind = COOP_DUEL_READY, .epoch = 3, .round = 1, .duel = (2ull << 32) | 3, .session = 303,
        .capabilities = COOP_DUEL_CAP_REQUIRED, .save_generation = 1, .area_generation = 1, .kit_generation = 1};
    memcpy(c.digest, two.digest, 32);                                  /* a perfectly valid Ready for a newer match, from a stranger */
    CHECK(coop_duel_control_pack(forged, sizeof forged, &c));
    CHECK(coop_pvp_push(&G[A].p, 3, 303, forged, sizeof forged)); step(33);
    CHECK(G[A].p.duel.terms.id == ((uint64_t)1 << 32 | 3));            /* a stranger's id is no adoption */
    CHECK(has_note(A, "a Ready message from member 3") && has_note(A, "was ignored") && has_note(A, "did not match"));   /* and it is said why */
    c.session = 999; CHECK(coop_duel_control_pack(forged, sizeof forged, &c));
    CHECK(coop_pvp_push(&G[A].p, 2, 999, forged, sizeof forged)); step(33);
    CHECK(G[A].p.duel.terms.id == ((uint64_t)1 << 32 | 3));            /* nor is the opponent's member id under a session the roster does not list */
    CHECK(G[A].p.drop_more == 1);                                       /* within the second: counted, not said again */
    /* adoption needs the digest to match the terms under that id: a Ready that only claims a newer id changes nothing */
    fresh_pair(&r); to_active();
    const uint64_t id = G[A].p.duel.terms.id;
    CoopDuelTerms tn; CoopArena ar = arena(); uint8_t members[] = {1, 2}; uint64_t sessions[] = {101, 202};
    CHECK(coop_duel_terms(&tn, &r, &ar, id + (1ull << 32), 33, members, sessions));
    c.session = 202; c.duel = id + (1ull << 32); memcpy(c.digest, tn.digest, 32);   /* a perfectly valid Ready for a newer match */
    CHECK(coop_duel_control_pack(forged, sizeof forged, &c)); CHECK(coop_pvp_push(&G[A].p, 2, 202, forged, sizeof forged)); step(33);
    CHECK(G[A].p.duel.terms.id == id && G[A].p.duel.state == COOP_DUEL_ACTIVE);   /* a running duel is never replaced */
    /* with no match yet: a Ready under a newer id is adopted only when its digest is the terms' digest under exactly that id */
    fresh_pair(&r); const uint64_t five = (5ull << 32) | 3; CoopDuelTerms t5;
    CHECK(coop_duel_terms(&t5, &r, &ar, five, 33, members, sessions));
    c.session = 202; c.duel = five; memcpy(c.digest, G[A].p.duel.terms.digest, 32); memset(c.digest, 7, 32);
    CHECK(coop_duel_control_pack(forged, sizeof forged, &c)); CHECK(coop_pvp_push(&G[A].p, 2, 202, forged, sizeof forged)); step(33);
    CHECK(!G[A].p.has);
    memcpy(c.digest, t5.digest, 32); CHECK(coop_duel_control_pack(forged, sizeof forged, &c)); CHECK(coop_pvp_push(&G[A].p, 2, 202, forged, sizeof forged)); step(33);
    CHECK(G[A].p.has && G[A].p.duel.terms.id == five && G[A].p.duel.ready[B] && G[A].p.duel.state == COOP_DUEL_PREVIEW);
    ready(A); CHECK(G[A].p.duel.terms.id == five);                     /* the next match from here continues after the adopted serial */
    /* a Ready that meets a closed menu is held and said once, then dropped after 10 s and said again */
    fresh_pair(&r); G[A].ctx.menu_or_chat = 1;
    ready(B); step(33);
    CHECK(has_note(A, "a Ready message from member 2") && has_note(A, "is held for up to 10 s") && G[A].p.in_n == 1 && !G[A].p.has);
    note_n[A] = 0; run_ms(5000); CHECK(!has_note(A, "was dropped after 10 s") && G[A].p.in_n == 1);   /* held, quietly */
    run_ms(5500); CHECK(has_note(A, "was dropped after 10 s") && G[A].p.in_n == 0 && !G[A].p.has);
    /* a status for a match this game never began is ignored, and says so */
    fresh_pair(&r);
    CoopDuelControl st = {.kind = COOP_DUEL_STATUS, .epoch = 3, .round = 1, .duel = (1ull << 32) | 3, .session = 202, .sequence = 2, .hp = 4};
    memcpy(st.digest, G[A].p.base.digest, 32);
    CHECK(coop_duel_control_pack(forged, sizeof forged, &st)); CHECK(coop_pvp_push(&G[A].p, 2, 202, forged, sizeof forged)); step(33);
    CHECK(has_note(A, "a status message from member 2") && has_note(A, "was ignored"));
    /* pvp2-c-01: the other game's Ready arrived while this game was still being placed (no spawn capability). The engine demands every
       capability from the first ready flag on, so adopting it interrupted both games and cancelled the other. It waits for the placement. */
    fresh_pair(&r); G[A].ctx.capabilities &= ~(unsigned)COOP_DUEL_CAP_SPAWN;
    ready(B); step(33); step(33);
    CHECK(!G[A].p.has && G[A].p.in_n == 1 && has_note(A, "is held for up to 10 s") && has_note(A, "Both grounded arena spawns must be surveyed and checked"));
    CHECK(G[B].p.duel.state == COOP_DUEL_PREVIEW && G[B].p.duel.ready[B] && !G[B].p.cancel_sent);   /* the readied game waits, it is not cancelled */
    run_ms(3000); CHECK(!G[A].p.has && G[A].p.in_n == 1 && G[B].p.duel.state == COOP_DUEL_PREVIEW);
    G[A].ctx.capabilities = COOP_DUEL_CAP_REQUIRED; step(33);        /* placed: the held Ready is taken */
    CHECK(G[A].p.has && G[A].p.duel.ready[B] && !G[A].p.duel.ready[A] && G[A].p.duel.state == COOP_DUEL_PREVIEW && !G[A].p.in_n);
    ready(A); step(33); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_COUNTDOWN && G[B].p.duel.state == COOP_DUEL_COUNTDOWN && G[A].p.duel.terms.id == G[B].p.duel.terms.id);
    run_ms(3100); CHECK(G[A].p.duel.state == COOP_DUEL_ACTIVE && G[B].p.duel.state == COOP_DUEL_ACTIVE);
    /* a stranger's Ready is still ignored at once, not held: only this game's own missing capability makes the opponent's Ready wait */
    fresh_pair(&r); G[A].ctx.capabilities &= ~(unsigned)COOP_DUEL_CAP_SPAWN;
    c.session = 303; c.duel = (2ull << 32) | 3; memcpy(c.digest, two.digest, 32);
    CHECK(coop_duel_control_pack(forged, sizeof forged, &c)); CHECK(coop_pvp_push(&G[A].p, 3, 303, forged, sizeof forged)); step(33);
    CHECK(G[A].p.in_n == 0 && has_note(A, "was ignored") && !has_note(A, "is held"));
    puts("PASS: wire size and member bounds, bounded queue, no match from a stranger or from a claimed id, a running duel is never replaced");
}
/* PvpNight: the opponent comes back (it left the room and joined again, or the relay gave it a new session). This game's room read has prepared the terms with the
   new session, but the last match this game kept (finished or interrupted) still names the old one. A Ready from the returned player opens a NEW match and is judged
   against the CURRENT terms: it used to be dropped as a stranger's, so the game that pressed Ready second counted down alone (the other waited 30 s and gave up). */
static void rejoin_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);
    CoopArena ar = arena(); uint8_t members[] = {1, 2}; uint64_t sessions[] = {101, 303};
    CoopDuelTerms back;
    CHECK(coop_duel_terms(&back, &r, &ar, 1, 33, members, sessions));
    for (unsigned who = 0; who < 2; who++) {                       /* B presses Ready first, then A; and the other way round */
        fresh_pair(&r); to_active();
        coop_pvp_cancel(&G[A].p, &G[A].ctx, T); harvest(A); deliver(A); step(33); step(33);
        CHECK(G[A].p.duel.state == COOP_DUEL_INTERRUPTED && G[B].p.duel.state == COOP_DUEL_INTERRUPTED);
        sess[B] = 303; coop_pvp_prepare(&G[A].p, &back); coop_pvp_prepare(&G[B].p, &back);
        const unsigned first = who ? A : B, second = who ? B : A;
        ready(first); step(33); step(33);
        ready(second); step(33); step(33);
        CHECK(G[A].p.duel.state == COOP_DUEL_COUNTDOWN && G[B].p.duel.state == COOP_DUEL_COUNTDOWN);
        CHECK(G[A].p.duel.terms.id == G[B].p.duel.terms.id && G[A].p.duel.terms.session[B] == 303 && G[B].p.duel.terms.session[B] == 303);
        run_ms(3100); CHECK(G[A].p.duel.state == COOP_DUEL_ACTIVE && G[B].p.duel.state == COOP_DUEL_ACTIVE);
        slash(B); run_ms(800); expect_hp(4, 8);                    /* the new match plays: B's slash cost A a heart, both games agree */
    }
    /* a Ready under the OLD session, once the terms name the new one, is a stranger's again (nothing is adopted from it) */
    fresh_pair(&r); to_active();
    coop_pvp_cancel(&G[A].p, &G[A].ctx, T); harvest(A); deliver(A); step(33); step(33);
    coop_pvp_prepare(&G[A].p, &back);                              /* A's terms name B's NEW session; B still sends under the old one */
    ready(B); step(33); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_INTERRUPTED && !G[A].p.duel.ready[B] && has_note(A, "was ignored"));
    puts("PASS: the opponent that comes back under a new session is judged against the current terms: its first Ready opens a new match whichever game pressed first");
}
/* PvpNight F4 (hold n1, clean link): both players swing for the last heart, but one game learns that the other is out BEFORE it has judged the other's swing, because
   a status message beats the swing's in-window frames. Its round was then in Finishing round, where a swing was never judged, so the round did not end as a draw: the
   player whose swing had been under way for 100 ms won. A swing whose first frame was seen before that round began is judged during it (the engine's 500 ms collection
   barrier admits hits observed before the settle began). A's swing runs two steps ahead of B's here, so B is out first and A hears it before B's swing reaches its window. */
static void staggered_swing_tests(void) {
    CoopPvpTune t; coop_pvp_tune_default(&t); tune = t;
    CoopRules r = rules(2, 400);
    fresh_pair(&r); to_active();
    slash(B); run_ms(800); expect_hp(4, 8);
    body[B].pos[2] = -0.7f; set_body(A, 0, 0, -2, 0); body[B].yaw = PI;
    slash(A); run_ms(800); expect_hp(4, 4);
    for (unsigned fr = 0; fr < 26; fr++) {
        if (fr < 24) { strcpy(body[A].node, "CutS1"); body[A].frame = (float)fr; } else strcpy(body[A].node, "Wait");
        if (fr >= 2) { strcpy(body[B].node, "CutS1"); body[B].frame = (float)(fr - 2); }
        step(33);
    }
    strcpy(body[B].node, "Wait"); step(33); run_ms(2500);
    CHECK(hp(B, 1) == 0);                                                          /* B is out (its own game) */
    CHECK(hp(A, 0) == 0 && hp(B, 0) == 0);                                         /* and A's swing-for-swing hit landed: both out, in both games */
    CHECK(G[A].p.duel.state == COOP_DUEL_ROUND_END && G[B].p.duel.state == COOP_DUEL_ROUND_END);
    CHECK(!G[A].p.duel.score[0] && !G[A].p.duel.score[1] && !G[B].p.duel.score[0] && !G[B].p.duel.score[1]);   /* a draw: no point for either */
    /* a swing that BEGAN after the round was settling is still nobody's hit */
    fresh_pair(&r); to_active();
    slash(B); run_ms(800); expect_hp(4, 8);
    body[B].pos[2] = -0.7f; set_body(A, 0, 0, -2, 0); body[B].yaw = PI;
    slash(A); run_ms(800); expect_hp(4, 4);
    unsigned fr = 0;                                                                 /* A's lethal swing, stepped until both games are in Finishing round */
    strcpy(body[A].node, "CutS1");
    for (; fr < 24 && !(G[A].p.duel.state == COOP_DUEL_SETTLING && G[B].p.duel.state == COOP_DUEL_SETTLING); fr++) { body[A].frame = (float)fr; step(33); }
    strcpy(body[A].node, "Wait"); step(33);
    CHECK(G[A].p.duel.state == COOP_DUEL_SETTLING && G[B].p.duel.state == COOP_DUEL_SETTLING);
    slash(B); run_ms(2500);                                                          /* a swing begun now cannot take A's last hearts */
    CHECK(hp(A, 0) == 4 && hp(B, 0) == 4 && G[A].p.duel.state == COOP_DUEL_ROUND_END && G[A].p.duel.score[0] == 1 && G[B].p.duel.score[0] == 1);
    puts("PASS: a swing under way when the other game's death arrives is judged in Finishing round (a draw); one begun after it is not");
}
int main(void) {
    coop_pvp_tune_default(&tune);
    tune_tests(); geometry_tests(); swing_tests(); observer_tests(); duel_tests(); interference_tests(); overlap_tests();
    draw_and_budget_tests(); interruption_tests(); wire_tests(); rejoin_tests(); staggered_swing_tests();
    printf("PASS: %u duel observer fixture assertions\n", checks);
    return 0;
}
