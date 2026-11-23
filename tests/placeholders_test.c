/* tests/test_placeholders.py: the placeholder planner (host/placeholders.h), no game: the spot text, the pack name
   of a kind, and which display actors to make and take away for Link's place, the range, the hysteresis and the cap. */
#include "placeholders.h"

#include <stdio.h>
#include <string.h>

static int failed;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) failed++, printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } while (0)

int main(void) {
    PhSpot s[PH_MAX];
    int skipped = -1;
    int n = ph_parse("Enemy_Moblin 1 2 3 90\n\nEnemy_Keese 4 5 6\nbad line\nEnemy_X 1 2 nan 0\nEnemy-Bad 1 2 3 4\n  Enemy_Stalfos -1.5 0 7 270.5\r\n", s, PH_MAX, &skipped);
    CHECK(n == 3 && skipped == 3);
    CHECK(!strcmp(s[0].kind, "Enemy_Moblin") && s[0].p[2] == 3.0f && s[0].yaw == 90.0f);
    CHECK(s[1].yaw == 0.0f && !strcmp(s[2].kind, "Enemy_Stalfos") && s[2].yaw == 270.5f);
    CHECK(ph_parse("", s, PH_MAX, &skipped) == 0 && skipped == 0);
    CHECK(ph_parse("Enemy_A 1 2 3\nEnemy_B 1 2 3\n", s, 1, &skipped) == 1 && skipped == 1); /* (over the cap: counted) */

    char pack[64];
    CHECK(ph_pack("Enemy_Moblin", pack, sizeof pack) && !strcmp(pack, "Enemy_Moblin_Dictionary"));
    CHECK(!ph_pack("Enemy_Moblin_Dictionary", pack, sizeof pack) && !ph_pack("Obj_Pot", pack, sizeof pack));
    CHECK(!ph_pack("Enemy_Moblin_Dictionary_Undefeated", pack, sizeof pack) && !ph_pack("Enemy_Moblin", pack, 10));

    PhSpot sp[6];
    ph_parse("Enemy_A 0 0 5 0\nEnemy_B 0 0 10 0\nEnemy_C 0 0 20 0\nEnemy_D 0 0 30 0\nEnemy_E 0 0 100 0\nEnemy_F 0 0 12 0\n", sp, 6, &skipped);
    const float link[3] = {0, 0, 0};
    PhPlan pl;
    ph_plan(sp, 6, NULL, 0, link, 25.0f, 12, 0, &pl); /* (nearest first, in range only, PH_STEP a round) */
    CHECK(pl.nkill == 0 && pl.nspawn == 3 && pl.spawn[0] == 0 && pl.spawn[1] == 1 && pl.spawn[2] == 5);
    PhEnt held[6];
    memset(held, 0, sizeof held);
    held[0].s = sp[0], held[0].actor = 0x100;
    held[1].s = sp[1], held[1].actor = 0x200;
    held[2].s = sp[5], held[2].actor = 0x300;
    ph_plan(sp, 6, held, 3, link, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 0 && pl.nspawn == 1 && pl.spawn[0] == 2); /* (C at 20 m is in range; D at 30 m is not) */
    ph_plan(sp, 6, held, 3, link, 25.0f, 3, 0, &pl);               /* (the cap) */
    CHECK(pl.nkill == 0 && pl.nspawn == 0);
    ph_plan(sp, 6, held, 3, link, 25.0f, 4, 0, &pl);
    CHECK(pl.nkill == 0 && pl.nspawn == 1);
    const float far_link[3] = {0, 0, 40}; /* (A is 35 m away, B 30 m, F 28 m: all beyond range + hysteresis = 27 m, removed) */
    ph_plan(sp, 6, held, 3, far_link, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 3 && pl.kill[0] == 0 && pl.kill[1] == 1 && pl.kill[2] == 2);
    const float edge[3] = {0, 0, 28}; /* (A at 23 m is in, B at 18 m, F at 16 m) */
    ph_plan(sp, 6, held, 3, edge, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 0);
    const float edge2[3] = {0, 0, -21}; /* (A at 26 m: out of range for a new one but inside the hysteresis, so kept; B at 31 m and F at 33 m go) */
    ph_plan(sp, 6, held, 3, edge2, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 2 && pl.kill[0] == 1 && pl.kill[1] == 2);
    PhSpot moved[1] = {sp[0]};
    moved[0].p[2] = 5.5f; /* (a marker moved: the held one was made for the old spot) */
    ph_plan(moved, 1, held, 1, link, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 1 && pl.kill[0] == 0 && pl.nspawn == 1);
    moved[0] = sp[0];
    moved[0].skip = 1;
    ph_plan(moved, 1, held, 1, link, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 1 && pl.nspawn == 0);
    ph_plan(NULL, 0, held, 3, link, 25.0f, 12, 0, &pl); /* (off: no spots) */
    CHECK(pl.nkill == 3 && pl.nspawn == 0);
    PhSpot dup[2];
    ph_parse("Enemy_A 0 0 5 0\nEnemy_A 0 0 5 0\n", dup, 2, &skipped);
    ph_plan(dup, 2, held, 1, link, 25.0f, 12, 0, &pl); /* (two identical markers: one held, one to make) */
    CHECK(pl.nkill == 0 && pl.nspawn == 1 && pl.spawn[0] == 1);

    PhEnt pend[2];
    memset(pend, 0, sizeof pend);
    pend[0].s = sp[0], pend[0].removing = 1, pend[0].actor = 0x10;
    pend[1].s = sp[1], pend[1].actor = 0x20;
    ph_plan(sp, 6, pend, 2, link, 25.0f, 12, 0, &pl); /* (a model being removed matches no spot: its spot waits for it to be gone) */
    CHECK(pl.nkill == 0 && pl.nspawn == 3 && pl.spawn[0] == 0 && pl.spawn[1] == 5);
    ph_plan(sp, 6, pend, 2, link, 25.0f, 2, 0, &pl);
    CHECK(pl.nkill == 0 && pl.nspawn == 0); /* (cap 2: the one being removed counts, so does the held one) */
    ph_plan(sp, 6, pend, 2, link, 25.0f, 3, 0, &pl);
    CHECK(pl.nkill == 0 && pl.nspawn == 1);
    pend[0].resend = 1;
    ph_plan(sp, 6, pend, 2, link, 25.0f, 12, 0, &pl); /* (a request to send again is planned as a kill, once) */
    CHECK(pl.nkill == 1 && pl.kill[0] == 0);
    ph_plan(sp, 6, pend, 2, link, 25.0f, 4, 2, &pl); /* (two drawn display actors we do not hold count toward the cap) */
    CHECK(pl.nspawn == 0);

    /* the host's request text and answer */
    PhReq rq[2];
    memset(rq, 0, sizeof rq);
    rq[0].op = 'p', rq[0].addr = 0x1000abc0ULL, rq[0].x = 99.5f, rq[0].z = -26.0f, snprintf(rq[0].name, sizeof rq[0].name, "Enemy_Moblin_Dictionary");
    rq[1].op = 'k', rq[1].addr = 0x1000def0ULL, rq[1].x = -1.0f, rq[1].z = 2.5f, snprintf(rq[1].name, sizeof rq[1].name, "Enemy_Keese_Dictionary");
    char text[400];
    CHECK(ph_req_text(text, sizeof text, rq, 2) && !strcmp(text, "p 0x1000abc0 Enemy_Moblin_Dictionary 99.500 -26.000;k 0x1000def0 Enemy_Keese_Dictionary -1.000 2.500"));
    CHECK(!ph_req_text(text, 20, rq, 2));
    CHECK(ph_req_text(text, sizeof text, rq, 0) && !text[0]);

    static PhReply rep;
    const char* answer = "E 0x1000abc0 listed 4 105.200 0\nE 0x1000def0 killed 4 105.200 1\nG 0x1000aaa0\n"
                         "O 0x1000fff0 Enemy_Bokoblin_Dictionary 4 1.000 2.000 3.000 0\nT 3 2 1500 310.5\n";
    CHECK(ph_reply_parse(answer, &rep) && rep.ne == 2 && rep.no == 1 && rep.total == 3 && rep.drawn == 2 && rep.walked == 1500);
    CHECK(rep.e[0].id == 0x1000abc0ULL && rep.e[0].st == PH_ST_LISTED && rep.e[0].state == 4 && rep.e[0].hidden == 0 && rep.e[0].y == 105.2f);
    CHECK(rep.e[1].st == PH_ST_KILLED && rep.e[1].hidden == 1);
    CHECK(rep.o[0].id == 0x1000fff0ULL && !strcmp(rep.o[0].name, "Enemy_Bokoblin_Dictionary") && rep.o[0].p[2] == 3.0f && rep.walk_us == 310.5f);
    CHECK(!ph_reply_parse("E nonsense\n", &rep) && rep.lines_bad == 1); /* (a bad line is counted) */
    CHECK(ph_st_code("going") == PH_ST_GOING && ph_st_code("nope") == PH_ST_NONE && !strcmp(ph_st_name(PH_ST_OTHER), "other"));

    /* what an answer means for a held model: the delete is only confirmed after two empty looks; nothing is let go while it may be drawn */
    PhEnt m;
    PhRes a;
    memset(&m, 0, sizeof m);
    memset(&a, 0, sizeof a);
    a.st = PH_ST_LISTED, a.state = 4, a.y = 105.0f;
    CHECK(ph_apply(&m, &a, 1000) == PH_ACT_NONE && !m.removing);
    a.st = PH_ST_KILLED;
    CHECK(ph_apply(&m, &a, 2000) == PH_ACT_NONE && m.removing && m.kill_ms == 2000);
    a.st = PH_ST_GOING, a.state = 7;
    CHECK(ph_apply(&m, &a, 2500) == PH_ACT_NONE && m.removing && m.kill_ms == 2000 && !m.resend);
    a.st = PH_ST_GONE;
    CHECK(ph_apply(&m, &a, 3000) == PH_ACT_NONE && m.absent == 1); /* (one empty look is not enough) */
    a.st = PH_ST_GOING;
    CHECK(ph_apply(&m, &a, 3500) == PH_ACT_NONE && m.absent == 0); /* (it was back in the list: the count starts again) */
    a.st = PH_ST_GONE;
    ph_apply(&m, &a, 4000);
    a.st = PH_ST_OTHER; /* (the slot holds another actor now: that is gone as well) */
    CHECK(ph_apply(&m, &a, 4500) == PH_ACT_DROP);

    memset(&m, 0, sizeof m);
    m.removing = 1, m.kill_ms = 10000; /* (asked to go, still listed alive: sent again at 2 s, held hidden at 5 s, once each) */
    a.st = PH_ST_LISTED, a.state = 4;
    CHECK(ph_apply(&m, &a, 11000) == PH_ACT_NONE && !m.resend);
    CHECK(ph_apply(&m, &a, 12100) == PH_ACT_NONE && m.resend && m.resent);
    m.resend = 0;
    CHECK(ph_apply(&m, &a, 13000) == PH_ACT_NONE && !m.resend);
    CHECK(ph_apply(&m, &a, 15100) == PH_ACT_HOLD && m.stuck);
    CHECK(ph_apply(&m, &a, 16000) == PH_ACT_NONE); /* (the hold is asked once) */

    memset(&m, 0, sizeof m); /* (an actor in memory but not in the list: lost after 8 s when nobody asked, gone after 3 s when it was asked to go) */
    a.st = PH_ST_UNLISTED;
    CHECK(ph_apply(&m, &a, 1000) == PH_ACT_NONE && !m.removing);
    CHECK(ph_apply(&m, &a, 8000) == PH_ACT_NONE && !m.removing);
    CHECK(ph_apply(&m, &a, 9100) == PH_ACT_NONE && m.removing && m.resend);
    CHECK(ph_apply(&m, &a, 12200) == PH_ACT_DROP);
    a.st = PH_ST_REFUSED;
    memset(&m, 0, sizeof m);
    CHECK(ph_apply(&m, &a, 1) == PH_ACT_NONE && m.tries == 1);

    /* (24 Nov) the timeout holds whatever the game says: a request it keeps answering "going" (state 7 to 11 that never ends), "killed"
       or "refused" for 5 s is stuck too, once; a stuck model counts toward the cap no more */
    const int answers[3] = {PH_ST_GOING, PH_ST_KILLED, PH_ST_REFUSED};
    for (int k = 0; k < 3; k++) {
        memset(&m, 0, sizeof m);
        m.removing = 1, m.kill_ms = 1000;
        a.st = answers[k], a.state = k == 0 ? 7 : 4;
        CHECK(ph_apply(&m, &a, 5900) == PH_ACT_NONE && !m.stuck);
        CHECK(ph_apply(&m, &a, 6000) == PH_ACT_HOLD && m.stuck && !m.resend);
        CHECK(ph_apply(&m, &a, 6500) == PH_ACT_NONE);
        a.st = PH_ST_GONE; /* (a stuck model is still confirmed gone the normal way) */
        ph_apply(&m, &a, 7000);
        CHECK(ph_apply(&m, &a, 7500) == PH_ACT_DROP);
    }
    memset(pend, 0, sizeof pend);
    pend[0].s = sp[0], pend[0].removing = 1, pend[0].stuck = 1, pend[0].actor = 0x10;
    pend[1].s = sp[1], pend[1].actor = 0x20;
    ph_plan(sp, 6, pend, 2, link, 25.0f, 2, 0, &pl); /* (cap 2: the held one counts, the stuck one not, so one is made: A's spot first) */
    CHECK(pl.nkill == 0 && pl.nspawn == 1 && pl.spawn[0] == 0);
    ph_plan(sp, 6, pend, 2, link, 25.0f, 12, 0, &pl);
    CHECK(pl.nkill == 0);

    /* the flags word: the 6th field of E and the 8th of O, optional (an older host does not send it) */
    CHECK(ph_reply_parse("E 0x10 listed 4 1.000 0 0x10004\nO 0x20 Enemy_A_Dictionary 4 1.000 2.000 3.000 0 0x4\nT 2 2 9 1.0\n", &rep) && rep.e[0].flags == 0x10004u &&
          rep.o[0].flags == 4u);
    CHECK(ph_reply_parse("E 0x10 listed 4 1.000 0\nT 1 1 9 1.0\n", &rep) && rep.ne == 1 && rep.e[0].flags == 0);
    memset(&m, 0, sizeof m);
    a.st = PH_ST_LISTED, a.flags = 0x10000u;
    ph_apply(&m, &a, 1);
    CHECK(m.flags == 0x10000u);

    /* (25 Nov) the map hop race: the worker read "Market_Child", the game moved to Kakariko before the spawn. A fake game thread: the
       spawn request carries the spot's map and the host's guard (the same function the host calls) refuses it in the call that would spawn */
    {
        const float at[3] = {101.0f, 105.2f, -25.0f};
        char arg[200], map[PH_MAP], msg[160];
        CHECK(ph_spawn_text(arg, sizeof arg, "Enemy_Stalfos_Dictionary", at, 90.0f, "Market_Child"));
        CHECK(strstr(arg, " map=Market_Child") != NULL);
        char copy[200];
        snprintf(copy, sizeof copy, "%s", arg);
        CHECK(ph_arg_map(copy, map, sizeof map) == 1 && !strcmp(map, "Market_Child"));
        float x, y, z, yaw;
        char nm[64];
        int req = 0;
        CHECK(sscanf(copy, "%47s %f %f %f %f %d", nm, &x, &y, &z, &yaw, &req) == 6 && !strcmp(nm, "Enemy_Stalfos_Dictionary") && req == 3 && strstr(copy, "map") == NULL);
        CHECK(ph_arg_map(copy, map, sizeof map) == 0 && map[0] == 0);   /* (no token: nothing to check, the generic spawnat is unchanged) */
        char bad[200] = "Enemy_A 1 2 3 0 map=";
        CHECK(ph_arg_map(bad, map, sizeof map) == -1);
        CHECK(!ph_spawn_text(arg, 30, "Enemy_Stalfos_Dictionary", at, 0.0f, "Market_Child"));   /* (too long: refused, not cut) */
        CHECK(ph_map_same("Market Child", "Market_Child") && !ph_map_same("Market_Child", "KakarikoVillage_Child") && !ph_map_same("Market_Child", "Market_Child2"));
        CHECK(ph_spawn_guard("Market_Child", "Market_Child", 0, msg, sizeof msg));
        CHECK(!ph_spawn_guard("Market_Child", "KakarikoVillage_Child", 0, msg, sizeof msg) && strstr(msg, "wrong map") && strstr(msg, "KakarikoVillage_Child"));
        CHECK(!ph_spawn_guard("Market_Child", "Market_Child", 1, msg, sizeof msg) && strstr(msg, "loading"));
        CHECK(ph_spawn_guard("", "Anywhere", 0, msg, sizeof msg));   /* (a spawnat with no map keeps working for other clients) */
        /* the race, step by step: each spawn of a round re-reads the map, and a hop between the read and the guard is refused */
        const char *hops[] = {"Market_Child", "Market_Child", "KakarikoVillage_Child", "KakarikoVillage_Child"};   /* (the game's map at read, spawn, read, spawn) */
        int made = 0, refused = 0;
        for (int round = 0; round < 2; round++) {
            const char *read = hops[round * 2], *at_spawn = hops[round * 2 + 1];
            if (!ph_map_same(read, "Market_Child")) continue;   /* (the worker's re-read: not the spot's map: nothing made) */
            if (ph_spawn_guard("Market_Child", at_spawn, 0, msg, sizeof msg)) made++;
            else refused++;
        }
        CHECK(made == 1 && refused == 0);
        CHECK(!ph_spawn_guard("Market_Child", "KakarikoVillage_Child", 0, msg, sizeof msg));   /* (read said Market, the hop came after: refused) */
        CHECK(ph_is_display_name("Enemy_Stalfos_Dictionary") && !ph_is_display_name("Enemy_Stalfos") && !ph_is_display_name("_Dictionary"));
    }

    printf(failed ? "placeholders: %d FAILED\n" : "placeholders: all checks passed\n", failed);
    return failed != 0;
}
