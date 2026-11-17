"""The actor filter's rules (host/oot_actor_filter.h), game-free: which kinds are never offered, the family a kind belongs to, the
rules per area (an area's switches, the last matching one deciding, a tied entry kept unless forced), the counts a layout's load
makes and the page's rows from them, the live command's parse and the environment switch's.

The header is plain C with no operating-system call, so the real code is compiled here with the checks below. Names in the
fixture are invented in the shape of the game's (a prefix, a word, a number); no game file is read.

    python -I -B tests/test_actor_filter.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS
#include "host/oot_actor_filter.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Oaf o;

static void globs(void) {
    assert(oaf_glob("Animal_Test_*", "Animal_Test_Meadow"));
    assert(oaf_glob("animal_test_*", "ANIMAL_TEST_Meadow"));          /* case does not matter */
    assert(!oaf_glob("Animal_Test_*", "Animal_Tests"));
    assert(oaf_glob("*Test*", "Animal_Test_Meadow") && oaf_glob("*Test*", "Test"));
    assert(oaf_glob("A*e*x", "Animal_Test_Meadow") == 0 && oaf_glob("A*e*x", "Animal_Test_Meadox") == 1);
    assert(oaf_glob("Npc_?", "Npc_x") && !oaf_glob("Npc_?", "Npc_xy") && !oaf_glob("Npc_?", "Npc_"));
    assert(oaf_glob("*", "") && oaf_glob("*", "anything") && oaf_glob("", "") && !oaf_glob("", "a"));
    assert(oaf_glob("**a**", "xxa") && !oaf_glob("a*", ""));
    assert(oaf_glob("Town_*", "Town_Child") && !oaf_glob("Town_*", "Plain_Child"));
}

static void refusals(void) {
    static const char *const never[] = {   /* kind, with why it is never offered */
        "Land_Test_Wall_01", "Obj_Test_Door_09", "Obj_Test_DoorHinge_01", "Obj_Test_TBox_09", "Obj_Test_ShopTBox_02", "Event_Test_Actor",
        "EventProxy_Test_Actor", "EntranceEvent_Test_Actor", "Area", "Start_Test_Pos", "Destination_Test_Anchor",
        "AnchorTest1", "Player_Test", "Player", "Npc_Test_Guard_Boss_01", "Enemy_Test_Boss",
        "Npc_Town_018_Shop_Child", "Shop_Test_Board", "Obj_Test_Switch_01", "Obj_Test_Shutter_02", "Obj_Test_GateKeeper",
        "Npc_Test_ChainLock_01", "Enemy_Test_Gate", "Animal_Test_Warp", "Obj_Test_PotWarp", "Animal_Test_Entrance", "Obj_Test_Demo",
        "BGM_Town", "Spot_Test_Actor", "", "x"};
    for (unsigned i = 0; i < sizeof never / sizeof never[0]; i++)
        if (!oaf_refusal(never[i])) { printf("should be refused: '%s'\n", never[i]); abort(); }
    assert(sizeof oaf_never_words / sizeof oaf_never_words[0] == 18);   /* (a word dropped or added is a decision: change this with it) */
    /* every word of the code's never-offered list refuses a made-up person that carries it (the list names the game's kinds: it is the code's, not a fixture's) */
    for (size_t i = 0; i < sizeof oaf_never_words / sizeof oaf_never_words[0]; i++) {
        char k[96];
        snprintf(k, sizeof k, "Npc_Test_%s_01", oaf_never_words[i].needle);
        if (!oaf_refusal(k)) { printf("should be refused: '%s'\n", k); abort(); }
    }
    static const char *const offered[] = {
        "Animal_Test_Meadow", "Npc_Town_002_Child", "Npc_Town_Guard_004_Child", "Enemy_Test_Blob", "Obj_Pot_Test_01",
        "Obj_BrokenBox_Test_06", "Obj_Plant_Test_01", "EnvironmentalAnimal_Test_Swarm", "EftLoc_Test_Fly_00",
        "Animal_Pet_Brown", "Animal_Bug"};
    for (unsigned i = 0; i < sizeof offered / sizeof offered[0]; i++)
        if (oaf_refusal(offered[i])) { printf("should be offered: '%s' (%s)\n", offered[i], oaf_refusal(offered[i])); abort(); }
    assert(strstr(oaf_refusal("Obj_Test_Door_09"), "door"));
    assert(strstr(oaf_refusal("Obj_Test_TBox_09"), "chest"));
    assert(strstr(oaf_refusal("Land_Test_Wall_01"), "person, animal"));   /* the family test's reason */
    /* the helpers the layout's tie rule shares with it */
    assert(oaf_is_door("Obj_Test_Door_09") && oaf_is_door("Obj_Test_Gate_01") && oaf_is_door("Obj_Test_Shutter_B") &&
           oaf_is_door("Obj_Test_DoorChainLock") && oaf_is_door("x_barrier_y") && !oaf_is_door("Animal_Test_Meadow"));
    assert(oaf_is_event("Event_Test_Actor") && oaf_is_event("EventProxy_Test_Link") && !oaf_is_event("Reference"));
}

static void families(void) {
    char f[OAF_NAME];
    oaf_family("Npc_Town_002_Child", f, sizeof f); assert(!strcmp(f, "Npc_Town_*"));
    oaf_family("Npc_Town_Guard_004_Child", f, sizeof f); assert(!strcmp(f, "Npc_Town_*"));
    oaf_family("Animal_Test_Meadow", f, sizeof f); assert(!strcmp(f, "Animal_Test_*"));
    oaf_family("Obj_Pot_Test_01", f, sizeof f); assert(!strcmp(f, "Obj_Pot_*"));
    oaf_family("EftLoc_Test_Fly_00", f, sizeof f); assert(!strcmp(f, "EftLoc_Test_*"));
    oaf_family("EnvironmentalAnimal_Test", f, sizeof f); assert(!strcmp(f, "EnvironmentalAnimal_Test"));
    oaf_family("Animal_Bug", f, sizeof f); assert(!strcmp(f, "Animal_Bug"));
    oaf_family("Npc_Test", f, sizeof f); assert(!strcmp(f, "Npc_Test"));
    oaf_family("", f, sizeof f); assert(!f[0]);
    char tiny[8];   /* a small buffer is cut, never overrun, and stays a C string */
    oaf_family("Npc_Town_002_Child", tiny, sizeof tiny); assert(strlen(tiny) < sizeof tiny);
    oaf_family("Npc_Town_002_Child", tiny, 0);
    char longname[200];
    memset(longname, 'a', sizeof longname - 1); longname[sizeof longname - 1] = 0; longname[3] = '_'; longname[7] = '_'; longname[11] = '_';
    oaf_family(longname, f, sizeof f); assert(strlen(f) < sizeof f && !strcmp(f, "aaa_aaa_*"));
    memset(longname, 'a', sizeof longname - 1);   /* one word of 199 letters: cut to the buffer */
    oaf_family(longname, f, sizeof f); assert(strlen(f) == sizeof f - 1);
}

static void rules(void) {
    oaf_init(&o);
    /* nothing asked: nothing is skipped */
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 1));
    assert(oaf_rule_set(&o, "Town_Child", "Animal_Test_*", 1, 0, 1) == 0);
    assert(oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 1));
    assert(oaf_wants_skip(&o, "town_child", "ANIMAL_TEST_Pen_01", 0, 0));   /* explicit rules apply with the Debug tools off */
    assert(!oaf_wants_skip(&o, "Town_Adult", "Animal_Test_Meadow", 0, 1));    /* another area */
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Pet_Brown", 0, 1));     /* another family */
    /* a tied entry stays, until the rule is forced */
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_EVENT, 1));
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_DOOR | OAF_TIE_EVENT, 1));
    assert(oaf_rule_set(&o, "Town_Child", "Animal_Test_*", 1, 1, 1) == 0 && o.nrules == 1);   /* the same rule, replaced */
    assert(oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_EVENT, 1));
    /* the leader of a behaviour group (OAF_TIE_LEADER) stays even when forced: leaving it out stopped an area's load */
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_LEADER, 1));
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_LEADER | OAF_TIE_EVENT, 1));
    /* a person or animal of a group that names an event actor (OAF_TIE_ASKED) stays even when forced: leaving a guard of such a group out froze the game */
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_ASKED, 1));
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", OAF_TIE_ASKED | OAF_TIE_DOOR, 1));
    /* never a refused kind, however it is asked or forced */
    assert(oaf_rule_set(&o, "*", "*", 1, 1, 1) == 0);
    assert(!oaf_wants_skip(&o, "Town_Child", "Obj_Test_Door_09", 0, 1));
    assert(!oaf_wants_skip(&o, "Town_Child", "Player_Test", OAF_TIE_DOOR, 1));
    assert(!oaf_wants_skip(&o, "Town_Child", "Land_Test_Wall_01", 0, 1));
    assert(oaf_wants_skip(&o, "Wood_Child", "Animal_Pet_Brown", 0, 1));   /* every area, now */
    /* the last matching rule decides: a family back on inside an area that is all off */
    assert(oaf_rule_set(&o, "Town_Child", "Animal_Test_*", 0, 0, 1) == 0);
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 1));
    assert(oaf_wants_skip(&o, "Town_Child", "Animal_Pet_Brown", 0, 1));
    assert(oaf_wants_skip(&o, "Wood_Child", "Animal_Test_Meadow", 0, 1));
    /* clearing one area leaves the others, and the rules for every area ("*") */
    assert(oaf_rule_set(&o, "Town_Adult", "Animal_Test_*", 0, 0, 1) == 0);
    oaf_clear(&o, "Town_Child");
    assert(oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 1));      /* the "*" rule covers it again */
    assert(!oaf_wants_skip(&o, "Town_Adult", "Animal_Test_Meadow", 0, 1));     /* Town_Adult's own rule stays */
    oaf_clear(&o, "Town_*");
    assert(oaf_wants_skip(&o, "Town_Adult", "Animal_Test_Meadow", 0, 1));
    oaf_clear(&o, NULL);
    assert(o.nrules == 0 && !oaf_wants_skip(&o, "Wood_Child", "Animal_Pet_Brown", 0, 1));
    /* a switch made in the menu applies only while the Debug tools are on; an explicit one always */
    assert(oaf_rule_set(&o, "Town_Child", "Npc_Town_*", 1, 0, 0) == 0);
    assert(oaf_wants_skip(&o, "Town_Child", "Npc_Town_002_Child", 0, 1));
    assert(!oaf_wants_skip(&o, "Town_Child", "Npc_Town_002_Child", 0, 0));
    assert(oaf_rule_set(&o, "Town_Child", "Animal_Test_*", 1, 0, 1) == 0);
    assert(oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 0));
    /* a suspended rule does not hide an earlier one that applies */
    oaf_clear(&o, NULL);
    assert(oaf_rule_set(&o, "Town_Child", "*Test*", 1, 0, 1) == 0 && oaf_rule_set(&o, "Town_Child", "Animal_Test_*", 0, 0, 0) == 0);
    assert(oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 0));    /* the menu's "on" is suspended: the explicit "off" stands */
    assert(!oaf_wants_skip(&o, "Town_Child", "Animal_Test_Meadow", 0, 1));
    /* bad text and a full table */
    assert(oaf_rule_set(&o, "Town_Child", "", 1, 0, 1) == -2 && oaf_rule_set(&o, "", "x", 1, 0, 1) == -2);
    assert(oaf_rule_set(&o, "Town_Child", "bad pattern", 1, 0, 1) == -2 && oaf_rule_set(&o, "Town_Child", "a/b", 1, 0, 1) == -2);
    char big[OAF_NAME + 8];
    memset(big, 'a', sizeof big - 1); big[sizeof big - 1] = 0;
    assert(oaf_rule_set(&o, "Town_Child", big, 1, 0, 1) == -2);
    oaf_clear(&o, NULL);
    for (int i = 0; i < OAF_RULES; i++) {
        char p[32];
        snprintf(p, sizeof p, "Animal_K%d_*", i);
        assert(oaf_rule_set(&o, "Town_Child", p, 1, 0, 1) == 0);
    }
    assert(oaf_rule_set(&o, "Town_Child", "Animal_Extra_*", 1, 0, 1) == -1 && o.nrules == OAF_RULES);
    assert(oaf_rule_set(&o, "Town_Child", "Animal_K0_*", 1, 0, 1) == 0 && o.nrules == OAF_RULES);   /* a replaced one needs no room */
    oaf_clear(&o, NULL);
}

static void counts(void) {
    oaf_init(&o);
    /* a load: the Static layout then the Dynamic one; the same Static again is a new load and counts afresh */
    oaf_layout(&o, "Town_Child", 1);
    oaf_note(&o, "Town_Child", "Animal_Test_Meadow", 0, 0);
    oaf_note(&o, "Town_Child", "Npc_Town_002_Child", OAF_TIE_EVENT, 0);
    oaf_note(&o, "Town_Child", "Npc_Town_003_Child", 0, 1);
    oaf_note(&o, "Town_Child", "Npc_Town_004_Child", OAF_TIE_DOOR | OAF_TIE_EVENT, 0);
    oaf_note(&o, "Town_Child", "Obj_Test_Door_09", 0, 0);                          /* never offered: counted apart */
    oaf_note(&o, "Town_Child", "Land_Test_Wall_01", 0, 0);
    oaf_layout(&o, "Town_Child", 0);
    oaf_note(&o, "Town_Child", "EftLoc_Test_Fly_00", 0, 0);
    oaf_note(&o, "Town_Child", "EftLoc_Test_Fly_00", 0, 0);
    OafFamily rows[8];
    uint32_t never = 99;
    int n = oaf_families(&o, "Town_Child", 1, rows, 8, &never);
    assert(n == 3 && never == 2);
    assert(!strcmp(rows[0].name, "Npc_Town_*") && rows[0].total == 3 && rows[0].tied == 2 && rows[0].gone == 1 && rows[0].state == 0);
    assert(!strcmp(rows[1].name, "EftLoc_Test_*") && rows[1].total == 2 && rows[1].tied == 0 && rows[1].gone == 0);   /* most placed first */
    assert(!strcmp(rows[2].name, "Animal_Test_*") && rows[2].total == 1);
    assert(oaf_families(&o, "Town_Adult", 1, rows, 8, &never) == 0 && never == 0);   /* an area never loaded */
    n = oaf_families(&o, "Town_Child", 1, rows, 2, NULL);                              /* the page's room is cut, the count is not */
    assert(n == 3);
    /* the state: a family is off when a rule covers all its kinds (the menu's only with the Debug tools on) */
    assert(oaf_rule_set(&o, "Town_Child", "Npc_Town_*", 1, 0, 0) == 0);
    n = oaf_families(&o, "Town_Child", 1, rows, 8, &never);
    assert(rows[0].state == 1 && rows[1].state == 0 && n == 3);
    n = oaf_families(&o, "Town_Child", 0, rows, 8, &never);
    assert(rows[0].state == 0);
    assert(oaf_rule_set(&o, "Town_Child", "Npc_Town_002_Child", 0, 0, 0) == 0);          /* one kind of the family back on */
    oaf_families(&o, "Town_Child", 1, rows, 8, &never);
    assert(rows[0].state == 0);
    /* a new load of the area counts afresh */
    oaf_layout(&o, "Town_Child", 1);
    assert(oaf_families(&o, "Town_Child", 1, rows, 8, &never) == 0 && never == 0);
    oaf_note(&o, "Town_Child", "Animal_Test_Meadow", 0, 0);
    assert(oaf_families(&o, "Town_Child", 1, rows, 8, &never) == 1 && o.maps[0].loads == 2);
    /* more kinds than there is room for: counted, not stored; the rest still add up */
    oaf_init(&o);
    oaf_layout(&o, "Plain_Field", 1);
    for (int i = 0; i < OAF_KINDS + 5; i++) {
        char k[48];
        snprintf(k, sizeof k, "Animal_K%d_x", i);
        oaf_note(&o, "Plain_Field", k, 0, 0);
    }
    assert(o.maps[0].nkinds == OAF_KINDS && o.maps[0].overflow == 5);
    /* only OAF_MAPS areas are remembered: the oldest goes first */
    oaf_init(&o);
    for (int i = 0; i < OAF_MAPS + 2; i++) {
        char m[32];
        snprintf(m, sizeof m, "Map%d", i);
        oaf_layout(&o, m, 1);
        oaf_note(&o, m, "Animal_Test_Meadow", 0, 0);
    }
    assert(o.nmaps == OAF_MAPS);
    assert(oaf_families(&o, "Map0", 1, rows, 8, &never) == 0 && oaf_families(&o, "Map9", 1, rows, 8, &never) == 1);
}

static OafCmd run(const char *line, const char *here, char *reply, size_t cap, char *list_map) {
    reply[0] = 0;
    return oaf_command(&o, line, here, reply, cap, list_map, OAF_NAME);
}

static void commands(void) {
    char reply[256], lm[OAF_NAME];
    oaf_init(&o);
    /* a line that is not this command's is not touched */
    assert(run("!cheat 3", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_NONE);
    assert(run("!actorsoff", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_NONE);
    assert(run("2:A", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_NONE);
    assert(run("!actors off Town_Child Animal_Test_*\n", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);
    assert(o.nrules == 1 && !strcmp(o.rules[0].map, "Town_Child") && !strcmp(o.rules[0].pattern, "Animal_Test_*") &&
           o.rules[0].off && !o.rules[0].force && o.rules[0].explicit_);
    assert(strstr(reply, "Town_Child") && strstr(reply, "Animal_Test_*") && strstr(reply, "off"));
    assert(run("  !ACTORS   OFF   here   Npc_Town_*  force \r\n", "Wood_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);
    assert(o.nrules == 2 && !strcmp(o.rules[1].map, "Wood_Child") && o.rules[1].force);
    assert(run("!actors off . EftLoc_*", "Town_Adult", reply, sizeof reply, lm) == OAF_CMD_DONE && !strcmp(o.rules[2].map, "Town_Adult"));
    assert(run("!actors off * *Test*", "Town_Adult", reply, sizeof reply, lm) == OAF_CMD_DONE && !strcmp(o.rules[3].map, "*"));
    assert(run("!actors off Town_* Obj_Pot_*", "x", reply, sizeof reply, lm) == OAF_CMD_DONE && !strcmp(o.rules[4].map, "Town_*"));
    assert(run("!actors on Town_Child Animal_Test_*", "x", reply, sizeof reply, lm) == OAF_CMD_DONE && o.rules[o.nrules - 1].off == 0);
    assert(strstr(reply, " on"));
    assert(run("!actors clear Town_Child", "x", reply, sizeof reply, lm) == OAF_CMD_DONE);
    for (int i = 0; i < o.nrules; i++) assert(strcmp(o.rules[i].map, "Town_Child"));
    assert(o.nrules == 4);
    assert(run("!actors clear", "x", reply, sizeof reply, lm) == OAF_CMD_DONE && o.nrules == 0);
    assert(run("!actors off", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && strstr(reply, "usage"));
    assert(run("!actors off Town_Child", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR);
    assert(run("!actors off Town_Child Animal_Test_* extra words", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR);
    assert(run("!actors off Town_Child bad/pattern", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && o.nrules == 0);
    assert(run("!actors frobnicate", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && strstr(reply, "frobnicate"));
    assert(run("!actors", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && strstr(reply, "usage"));
    assert(run("!actors off here Animal_Test_*", "", reply, sizeof reply, lm) == OAF_CMD_ERROR && strstr(reply, "area"));   /* no area known */
    assert(run("!actors reload", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_RELOAD);
    assert(run("!actors list", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_LIST && !strcmp(lm, "Town_Child"));
    assert(run("!actors list Wood_Child", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_LIST && !strcmp(lm, "Wood_Child"));
    assert(run("!actors list here", "", reply, sizeof reply, lm) == OAF_CMD_ERROR);
    /* a pattern that can only match kinds the tool never offers is said so at once, with why; the filter refuses those kinds at
       load whatever a rule says, so a pattern like "*" is taken */
    oaf_clear(&o, NULL);
    assert(run("!actors off Town_Child Obj_Test_Door_*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && strstr(reply, "never offered") &&
           strstr(reply, "door"));
    assert(run("!actors off Town_Child Player_*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && o.nrules == 0);
    assert(run("!actors off Town_Child *Door*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR);
    assert(run("!actors off Town_Child Land_Test_*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR && strstr(reply, "person, animal"));
    assert(run("!actors off Town_Child Obj_Test_TBox_01", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR);
    assert(run("!actors off Town_Child Animal_*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);
    assert(run("!actors off Town_Child *", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);
    assert(run("!actors off Town_Child *Test*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);
    assert(run("!actors off Town_Child A*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);
    assert(run("!actors off Town_Adult Door_*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_ERROR);
    assert(run("!actors off Town_Adult Animal_Test_Cow_*", "Town_Child", reply, sizeof reply, lm) == OAF_CMD_DONE);   /* an area not seen yet */
    assert(oaf_pattern_refusal("Animal_*") == NULL && oaf_pattern_refusal("*") == NULL && oaf_pattern_refusal("Obj_Pot_*") == NULL &&
           oaf_pattern_refusal("Npc_Town_002_Child") == NULL && oaf_pattern_refusal("Obj_Test_Door_*") && oaf_pattern_refusal("Land_Test_*"));
    /* the reply never overruns a small buffer */
    char small[12];
    assert(run("!actors off Town_Child Animal_Test_*", "Town_Child", small, sizeof small, lm) == OAF_CMD_DONE && strlen(small) < sizeof small);
    assert(oaf_command(&o, "!actors off Town_Child Animal_Test_*", "x", NULL, 0, NULL, 0) == OAF_CMD_DONE);
}

static void listing(void) {
    char text[2048];
    oaf_init(&o);
    oaf_layout(&o, "Town_Child", 1);
    oaf_note(&o, "Town_Child", "Animal_Test_Meadow", 0, 1);
    oaf_note(&o, "Town_Child", "Npc_Town_002_Child", OAF_TIE_EVENT, 0);
    oaf_note(&o, "Town_Child", "Obj_Test_Door_09", 0, 0);
    assert(oaf_rule_set(&o, "Town_Child", "Animal_Test_*", 1, 0, 1) == 0);
    assert(oaf_rule_set(&o, "*", "EftLoc_*", 1, 1, 1) == 0);
    const size_t n = oaf_list_text(&o, "Town_Child", 1, text, sizeof text);
    assert(n == strlen(text));
    assert(strstr(text, "Town_Child") && strstr(text, "2 families") && strstr(text, "1 never offered"));
    assert(strstr(text, "Animal_Test_*") && strstr(text, "tied 1"));
    assert(strstr(text, "rule Town_Child Animal_Test_* off"));
    assert(strstr(text, "rule * EftLoc_* off force"));
    assert(oaf_list_text(&o, "Town_Child", 1, text, 20) < 20);   /* cut at a small buffer */
    assert(oaf_list_text(&o, "Nowhere", 1, text, sizeof text) > 0 && strstr(text, "nothing counted"));
}

static void environment(void) {
    char err[256];
    oaf_init(&o);
    assert(oaf_parse_env(&o, "Town_Child:Animal_Test_*,Town_Child:Npc_Town_*", err, sizeof err) == 0);
    assert(o.nrules == 2 && o.rules[0].explicit_ && o.rules[0].off && !o.rules[0].force && !strcmp(o.rules[1].pattern, "Npc_Town_*"));
    oaf_clear(&o, NULL);
    assert(oaf_parse_env(&o, " *:EftLoc_*! , Town_Child : Animal_Test_* ", err, sizeof err) == 0);
    assert(o.nrules == 2 && !strcmp(o.rules[0].map, "*") && o.rules[0].force && !strcmp(o.rules[1].map, "Town_Child"));
    oaf_clear(&o, NULL);
    assert(oaf_parse_env(&o, "", err, sizeof err) == 0 && oaf_parse_env(&o, NULL, err, sizeof err) == 0 && o.nrules == 0);
    /* a bad item is said, named, and skipped; the good ones around it are kept */
    assert(oaf_parse_env(&o, "Town_Child:Animal_Test_*,nonsense,Town_Child:,:x,Town_Child:bad pattern,K:Obj_Pot_*", err, sizeof err) == 4);
    assert(o.nrules == 2 && strstr(err, "nonsense"));
    oaf_clear(&o, NULL);
    assert(oaf_parse_env(&o, "Town_Child:Animal_Test_*", NULL, 0) == 0 && o.nrules == 1);
    oaf_clear(&o, NULL);
    assert(oaf_parse_env(&o, "Town_Child:Obj_Test_Door_*,Town_Child:Animal_Test_*", err, sizeof err) == 1 && o.nrules == 1 && strstr(err, "Obj_Test_Door_*"));
}

int main(void) {
    globs();
    refusals();
    families();
    rules();
    counts();
    commands();
    listing();
    environment();
    puts("actor filter: globs, refusals, families, rules, counts, commands, list, environment ok");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="actor-filter-") as tmp:
        source, exe = Path(tmp) / "filter.c", Path(tmp) / "filter.exe"
        source.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([args.cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(source), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
