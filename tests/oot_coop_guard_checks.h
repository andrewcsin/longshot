/* A dungeon's guard flags, the game side (included by tests/oot_coop_test.c; host/oot_coop.c's guard table, hold and release, cut out with the rest of it).

   In a dungeon a room's own switch, eye or clear mark starts the room's event through an "asker" actor of the room, and the room's logic deletes that asker (or shuts an
   AND gate on its trigger) once a saved Bool of the room says the event is done. Forty-three such Bools are shared by the room like any progress, and a game that was
   inside the dungeon when one of them arrived from another player lost the asker its own switch needs (the other co-op's issue 129: its ladder stayed up). So a game
   holds such a flag while it is inside the dungeon that owns it (the map's name is the dungeon's) and sets it once it is outside. A flag that arrives while the game is
   in another map, or in another dungeon, is set at once as before: nothing of the dungeon is built there, and the dungeon's rooms find it set when they are. The names
   below are the game's own (a name is a string, its hash is the game's): each is hashed here with this file's own MurmurHash3 and must be what host/oot_coop.c lists,
   in this order; the list is the other co-op's finding (tools/puppet_pack/eye_switches.py of its tree names them), each one a saved Bool, reset by a new game, file 0,
   default 0, in the player's own flag list. */

typedef struct { const char *name, *scene; } GuardT;
static const GuardT guard_t[] = {
    {"FireTemple_FireStair_First_WasOn", "FireTemple"},
    {"FireTemple_FireStair_Second_WasOn", "FireTemple"},
    {"FireTemple_Room14_HammmerStair_Complete", "FireTemple"},
    {"ForestTemple_Room02_GoldEyeSwitch_On", "ForestTemple"},
    {"ForestTemple_Room07_Cleard", "ForestTemple"},
    {"ForestTemple_Room08_EyeSwitch_Clear", "ForestTemple"},
    {"ForestTemple_Room15_Cleard", "ForestTemple"},
    {"GerudoTrainingGround_Dungeon_Room00_EyeSwitch", "GerudoTrainingGround"},
    {"GerudoTrainingGround_Dungeon_Room03_StepSwitch", "GerudoTrainingGround"},
    {"GerudoTrainingGround_Dungeon_Room04_StoneStatue", "GerudoTrainingGround"},
    {"GerudoTrainingGround_Dungeon_Room05_StepSwitch", "GerudoTrainingGround"},
    {"GerudoTrainingGround_Dungeon_Room06_Fire", "GerudoTrainingGround"},
    {"GerudoTrainingGround_Room10_EyeSwitchTBox", "GerudoTrainingGround"},
    {"InsideGanonCastle_Dungeon_Room03_StepSwitch", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room06_HmmerSwitch", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room08_HummerSwitch", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room08_StepSwitch", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room17_HitSwitch_Bombchu", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room17_SolarSwitch", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room17_SolarSwitch_Fake01", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room17_SolarSwitch_Fake02", "InsideGanonCastle"},
    {"InsideGanonCastle_Dungeon_Room17_SolarSwitch_Fake03", "InsideGanonCastle"},
    {"InsideJabuJabuBelly_Gimmick_Onswitch_first", "InsideJabuJabuBelly"},
    {"InsideJabuJabuBelly_Room01_LiftMoveDown_GimmickClear", "InsideJabuJabuBelly"},
    {"InsideJabuJabuBelly_Room14_PlayedSwitchEvent_Lower", "InsideJabuJabuBelly"},
    {"InsideJabuJabuBelly_Room14_PlayedSwitchEvent_Upper", "InsideJabuJabuBelly"},
    {"InsideTheDekuTree_RoomC_Cleared", "InsideTheDekuTree"},
    {"InsideTheDekuTree_RoomD_StepSwitch_On_01", "InsideTheDekuTree"},
    {"InsideTheDekuTree_RoomF_Cleared", "InsideTheDekuTree"},
    {"InsideTheDekuTree_RoomG_WaterLevel", "InsideTheDekuTree"},
    {"Insidejabujabu_Gimmick_Room7Event", "InsideJabuJabuBelly"},
    {"Insidejabujabu_Room0_Cleared", "InsideJabuJabuBelly"},
    {"Insidejabujabu_Room14_Cleared", "InsideJabuJabuBelly"},
    {"Insidejabujabu_Room5_Cleared", "InsideJabuJabuBelly"},
    {"SpiritTemple_Room03_BoardNet_On", "SpiritTemple"},
    {"SpiritTemple_Room07_TBox_On", "SpiritTemple"},
    {"SpiritTemple_Room10_Unlocked", "SpiritTemple"},
    {"SpiritTemple_Room19_LightSwitch_On_01", "SpiritTemple"},
    {"SpiritTemple_Room19_LightSwitch_On_04", "SpiritTemple"},
    {"SpiritTemple_Room30_Floor_On", "SpiritTemple"},
    {"SpiritTemple_Room32_TBox_On", "SpiritTemple"},
    {"WaterTemple_Room02_00", "WaterTemple"},
    {"WaterTemple_Waterlevelrise_Room06", "WaterTemple"},
};
#define GT_N ((int)(sizeof guard_t / sizeof guard_t[0]))
/* the dungeons that own them, and how many each owns */
static const char *const gt_scenes[8] = {"FireTemple", "ForestTemple", "GerudoTrainingGround", "InsideGanonCastle", "InsideJabuJabuBelly", "InsideTheDekuTree", "SpiritTemple", "WaterTemple"};
static const int gt_counts[8] = {3, 4, 6, 9, 8, 4, 7, 2};
#define GT_CONTROL 0x20a0c001u   /* a saved Bool that is no guard's: progress, set at once wherever this game is */

#ifndef GUARD_ASK   /* (the source before the change has no guard flags: the checks below then fail, they do not stop the fixture) */
#define GUARD_ASK 0xb05500a6u
#define GUARD_SOURCE_MISSING 1
enum { GUARD_N = 43, GUARD_SCENES = 8 };
typedef struct { uint32_t hash; uint8_t scene; } GuardFlag;
static const char *const guard_scenes[GUARD_SCENES] = {"", "", "", "", "", "", "", ""};
static const GuardFlag guard_flags[GUARD_N] = {{0, 0}};
static void guard_clear(void) {}
#endif

#define CHECK_G(x, g) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s)\n", __LINE__, #x, (g)->name); failures++; } } while (0)

static int gt_scene_index(const char *scene) {
    for (int i = 0; i < 8; i++)
        if (!strcmp(gt_scenes[i], scene)) return i;
    return -1;
}
static const char *gt_other(const char *scene) { return gt_scenes[(gt_scene_index(scene) + 1) % 8]; }

/* A fresh made-up database holding the 43 guard flags as the player's own list has them (saved Bools, reset 8, file 0, default 0) and a control, a map in no
   dungeon and no event. The fake game's map, event and flag helpers are the boss checks' (bt_map, bt_event, bt_raw, bt_put). */
static void gt_world(Ctx *c) {
    make_database();
    kind_init(0, 0x008, 0x18, 512, 400);
    for (int i = 0; i < GT_N; i++) add(0, murmur3(guard_t[i].name), 8, 0, 0, 0);
    add(0, GT_CONTROL, 8, 0, 0, 0);
    bt_map_entry = add_string(0x1d6189dau, "KokiriForest");
    bt_map_buf = ld(bt_map_entry + 0x68, 8);
    const uint64_t holder = galloc(8);
    bt_events = galloc(112);
    st(0x84c9e090ull, holder, 8), st(holder, bt_events, 8), st(bt_events + 104, 0, 8);
    CHECK(build_table(c, mgr) == 1);
    boss_clear(), guard_clear();
    G.gameplay.context.room_session = 5;
    G.save_generation = 3;
    nsets = 0;
    logat = 0, logbuf[0] = 0;
}
static int gt_gives(ProgressWrite *w, uint32_t hash) { return bt_gives(w, hash); }   /* what the room hands this game (the engine's take) */
static int gt_ask(ProgressWrite *w) {   /* the present's request for the held flags (apply makes it once a frame while any is held) */
    const CoopApply a = {.cat = COOP_CAT_N, .hash = GUARD_ASK};
    return progress_write(w, &a);
}
/* exactly one set was made: this flag, to 1, by the game's own Bool setter */
static int gt_one_set(uint32_t hash) { return nsets == 1 && sets[0].hash == hash && sets[0].value == 1 && sets[0].fn == 0x806a2b20ull && sets[0].mgr == mgr; }

/* the list: the test's rows are the source's, in order, with the dungeons the names belong to; every one is shared progress, and none is the room's other lists' */
static void check_guard_table(Ctx *c) {
    const int before = failures;
#ifdef GUARD_SOURCE_MISSING
    CHECK(!"host/oot_coop.c has no guard flags (GUARD_ASK)");
#endif
    gt_world(c);
    CHECK(GT_N == 43 && (int)GUARD_N == GT_N && (int)GUARD_SCENES == 8);
    int counts[8] = {0};
    for (int i = 0; i < GT_N; i++) {
        const GuardT *g = &guard_t[i];
        const uint32_t h = murmur3(g->name);
        const int s = gt_scene_index(g->scene);
        CHECK_G(s >= 0, g);
        if (s >= 0) counts[s]++;
        CHECK_G(i < (int)GUARD_N && guard_flags[i].hash == h, g);   /* each hash is the hash of its name, in this order */
        CHECK_G(i < (int)GUARD_N && guard_flags[i].scene < GUARD_SCENES && !strcmp(guard_scenes[guard_flags[i].scene], g->scene), g);
        for (int j = 0; j < i; j++) CHECK_G(murmur3(guard_t[j].name) != h, g);
        unsigned bit = 0;
        CHECK_G(!COOP_FLAG_IN(unshared_flags, h) && !boss_own(h) && boss_proof_of(h, &bit) < 0, g);   /* in no other list: it is the room's like any progress */
        CHECK_G(!COOP_FLAG_IN(heart_reward_flags, h) && !COOP_FLAG_IN(song_flags, h) && !COOP_FLAG_IN(code_read_scenes, h), g);
        GFlag *f = flag_by_hash(h);
        CHECK_G(f && f->cat == COOP_CAT_PROGRESS && !f->is_int && f->max == 1 && !f->inv && !f->scene && !f->hud && !f->chest, g);   /* still shared: sent and merged as before */
        CHECK_G(limit_fn(COOP_CAT_PROGRESS, h, NULL) == 1, g);   /* the engine takes it from a member */
    }
    for (int s = 0; s < 8; s++) CHECK(counts[s] == gt_counts[s]);
    for (unsigned i = 0; i < (unsigned)GUARD_N; i++)             /* the source lists no more than the test does */
        for (unsigned j = 0; j < i; j++) CHECK(guard_flags[i].hash != guard_flags[j].hash);
    CHECK(flag_by_hash(GT_CONTROL) != NULL && flag_by_hash(GT_CONTROL)->cat == COOP_CAT_PROGRESS);
    if (failures == before) puts("PASS: the 43 guard flags are the names the list says, each the game's hash of its name, each shared progress and in no other list");
}

/* what a flag of a dungeon does when it arrives, for each of the 43: outside (set at once), inside its dungeon (held, set when the game is outside), inside another dungeon (set at once) */
static void check_guard_arrival(Ctx *c) {
    const int before = failures;
    gt_world(c);
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    for (int i = 0; i < GT_N; i++) {
        const GuardT *g = &guard_t[i];
        const uint32_t h = murmur3(g->name);
        guard_clear(), nsets = 0;
        bt_map("KokiriForest");                                 /* outside every dungeon: nothing of it is built, the flag is set at once */
        CHECK_G(gt_gives(&w, h) == 1 && gt_one_set(h), g);
        guard_clear(), nsets = 0;
        bt_map(gt_other(g->scene));                             /* inside another dungeon: this one's rooms are not here */
        CHECK_G(gt_gives(&w, h) == 1 && gt_one_set(h), g);
        guard_clear(), nsets = 0;
        bt_map(g->scene);                                       /* inside its own: held, nothing written, however often it is asked */
        CHECK_G(gt_gives(&w, h) == 0 && nsets == 0 && bt_raw(h) == 0, g);
        for (int k = 0; k < 5; k++) CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
        bt_map(gt_other(g->scene));                             /* it leaves for another dungeon: this one's flag is set */
        CHECK_G(gt_ask(&w) == 1 && gt_one_set(h), g);
        CHECK_G(gt_ask(&w) == 0 && nsets == 1, g);              /* once */
        guard_clear(), nsets = 0;
        bt_map(g->scene);
        CHECK_G(gt_gives(&w, h) == 0 && gt_ask(&w) == 0 && nsets == 0, g);
        bt_map("KokiriForest");                                 /* and out of every dungeon */
        CHECK_G(gt_ask(&w) == 1 && gt_one_set(h), g);
        CHECK_G(gt_ask(&w) == 0 && nsets == 1, g);
    }
    guard_clear(), nsets = 0;
    bt_map("InsideTheDekuTree");                                /* a flag that is no guard's is never held, wherever the game is */
    CHECK(gt_gives(&w, GT_CONTROL) == 1 && gt_one_set(GT_CONTROL));
    if (failures == before) puts("PASS: a guard flag is held while this game is inside the dungeon that owns it and set once it is outside, every other flag and every other place as before");
}

/* the flags of one dungeon held together, written together in the list's order; the flags of another dungeon are not held with them */
static void check_guard_set(Ctx *c) {
    const int before = failures;
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    for (int s = 0; s < 8; s++) {
        const char *scene = gt_scenes[s], *other = gt_other(scene);
        gt_world(c);
        int mine[16], n = 0, theirs = -1;
        for (int i = 0; i < GT_N; i++) {
            if (!strcmp(guard_t[i].scene, scene)) mine[n++] = i;
            else if (!strcmp(guard_t[i].scene, other) && theirs < 0) theirs = i;
        }
        CHECK(n == gt_counts[s] && theirs >= 0);
        bt_map(scene);
        for (int k = n - 1; k >= 0; k--) CHECK_G(gt_gives(&w, murmur3(guard_t[mine[k]].name)) == 0, &guard_t[mine[k]]);   /* in another order than the list's */
        CHECK(nsets == 0 && bt_lines("held until this game is outside") == 1);   /* said once for the dungeon, not once a flag or a frame */
        CHECK_G(gt_gives(&w, murmur3(guard_t[theirs].name)) == 1 && gt_one_set(murmur3(guard_t[theirs].name)), &guard_t[theirs]);   /* another dungeon's: at once */
        nsets = 0;
        for (int k = 0; k < 4; k++) CHECK(gt_ask(&w) == 0 && nsets == 0);
        bt_map("KokiriForest");
        const unsigned applied0 = G.applied[COOP_CAT_PROGRESS], total0 = G.applied_total;
        CHECK(gt_ask(&w) == 1 && nsets == n && bt_lines("set now") == 1);
        char said[160];
        snprintf(said, sizeof said, "coop: sync: this game is in KokiriForest: the %d guard flags the room gave it inside their dungeon are set now", n);
        CHECK(strstr(logbuf, said) != NULL);   /* what a run's log says: how many, and where this game is */
        CHECK(G.applied[COOP_CAT_PROGRESS] == applied0 + (unsigned)n && G.applied_total == total0 + (unsigned)n);   /* counted with the values the room gave */
        for (int k = 0; k < n; k++) CHECK_G(sets[k].hash == murmur3(guard_t[mine[k]].name) && sets[k].value == 1 && sets[k].fn == 0x806a2b20ull, &guard_t[mine[k]]);   /* the list's order */
        CHECK(gt_ask(&w) == 0 && nsets == n);
    }
    if (failures == before) puts("PASS: the guard flags held in one dungeon are set together, in the list's order, when this game is outside it; another dungeon's are not held with them");
}

/* where this game is when it is not known, a flag the game has already, a ring with no room, another room or save, and a new save */
static void check_guard_edges(Ctx *c) {
    const int before = failures;
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    const GuardT *g = &guard_t[26];   /* the Deku Tree's slingshot room, the one the other co-op's players met */
    const uint32_t h = murmur3(g->name);
    CHECK(!strcmp(g->scene, "InsideTheDekuTree"));

    /* where this game is is not known: held (it may be in the dungeon), set when it is known and outside */
    gt_world(c);
    bt_map_unreadable();
    CHECK_G(gt_gives(&w, h) == 0 && nsets == 0, g);
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 1 && gt_one_set(h), g);
    CHECK(strstr(logbuf, "coop: sync: this game is in KokiriForest: the 1 guard flag the room gave it inside their dungeon is set now") != NULL);

    /* a flag the game shows by itself already: nothing to hold, and what was held is not set over it */
    gt_world(c);
    bt_map(g->scene), bt_put(h, 1);
    CHECK_G(gt_gives(&w, h) == 0 && nsets == 0, g);
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    bt_put(h, 1);                                                /* this game's own switch set it while the room's value waited */
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    bt_put(h, 0);
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);                   /* and it was given up, not kept for later */

    /* a flag this game's table lacks by the time it is set (the table was made again without it): dropped, not set, and nothing breaks */
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, h) + E_RESET, 1, 4);   /* now one that reverts at a scene change: no register */
    CHECK(build_table(c, mgr) == 1 && !flag_by_hash(h));
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, h) + E_RESET, 8, 4);
    CHECK(build_table(c, mgr) == 1 && flag_by_hash(h));
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);                   /* given up, not kept for when the table has it again */

    /* a flag that starts true in a game's list is "changed" when it is false: held and set the same way, to false, and not over a false one */
    gt_world(c);
    st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, h) + B_DEFAULT, 1, 1), bt_put(h, 1);
    CHECK(build_table(c, mgr) == 1 && flag_by_hash(h)->inv == 1);
    bt_map("KokiriForest");
    CHECK_G(gt_gives(&w, h) == 1 && nsets == 1 && sets[0].hash == h && sets[0].value == 0, g);
    nsets = 0;
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0 && nsets == 0, g);
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 1 && nsets == 1 && sets[0].hash == h && sets[0].value == 0, g);
    nsets = 0;
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    bt_put(h, 0);                                                /* its own switch changed it first */
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);

    /* a hold is said for each stay (the release clears it), and with the trace on there is a line for the flag too */
    gt_world(c);
    G.trace = 1;
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    G.trace = 0;
    char held_line[96];
    snprintf(held_line, sizeof held_line, "held progress %08x for the dungeon this game is inside", h);
    CHECK_G(strstr(logbuf, held_line) != NULL && bt_lines("held until this game is outside") == 1, g);
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 1, g);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0 && bt_lines("held until this game is outside") == 2, g);
    CHECK_G(bt_lines(held_line) == 1, g);                        /* (no trace the second time: no second line of it) */

    /* the game's queue of pending Bool sets has no room for another: the flag stays held and is tried at the next frame; the game ends when a ring is full, so half of it is ours */
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    bt_map("KokiriForest");
    st(mgr + C_BOOL + CN_RING_CTR, 32, 4);
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    st(mgr + C_BOOL + CN_RING_CTR, 0, 4);
    CHECK_G(gt_ask(&w) == 1 && gt_one_set(h), g);
    CHECK_G(gt_ask(&w) == 0 && nsets == 1, g);
#ifndef GUARD_SOURCE_MISSING   /* (what is held is read from the source's own state: a source before the change has none) */
    /* the first flag the queue has no room for ends the pass: what comes after it stays held, a flag the game shows by now too (it is dropped at the next pass that has room) */
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    CHECK_G(gt_gives(&w, murmur3(guard_t[27].name)) == 0, &guard_t[27]);
    bt_put(murmur3(guard_t[27].name), 1);                        /* its own switch got there first */
    bt_map("KokiriForest");
    st(mgr + C_BOOL + CN_RING_CTR, 32, 4);
    CHECK_G(gt_ask(&w) == 0 && nsets == 0 && G.guard_held == (3ull << 26), g);
    st(mgr + C_BOOL + CN_RING_CTR, 0, 4);
    CHECK_G(gt_ask(&w) == 1 && gt_one_set(h) && G.guard_held == 0, g);
#endif

    /* what is held belongs to the room and the save it came in: another room or another save forgets it, and a bind does */
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    bt_map("KokiriForest");
    G.gameplay.context.room_session = 6;
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    G.gameplay.context.room_session = 5;
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);                   /* forgotten, not only held */
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    bt_map("KokiriForest");
    G.save_generation++;
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    G.save_generation--;
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    bt_map("KokiriForest");
    guard_clear();                                               /* the bind of another save, or of the same one again: the room hands its values anew */
    CHECK_G(gt_ask(&w) == 0 && nsets == 0, g);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0 && bt_lines("held until this game is outside") == 2, g);   /* held anew, and said anew (the first line was the first hold's) */
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 1 && gt_one_set(h), g);

    /* a flag that arrives from a game of another room's session is held for the session it came in: a held flag of the first is not carried to the second */
    gt_world(c);
    bt_map(g->scene);
    CHECK_G(gt_gives(&w, h) == 0, g);
    G.gameplay.context.room_session = 6;
    CHECK_G(gt_gives(&w, murmur3(guard_t[27].name)) == 0, &guard_t[27]);   /* (another flag of the same dungeon, in the new session) */
    bt_map("KokiriForest");
    CHECK(gt_ask(&w) == 1 && nsets == 1 && sets[0].hash == murmur3(guard_t[27].name));   /* only the new session's */
    if (failures == before) puts("PASS: a guard flag is held when this game does not know where it is, not set over what the game shows, kept for a ring with no room, and forgotten with its room, save and bind");
}

/* two real engines carry a guard flag as they carry any: the other game holds it while it is inside, the engine hands it over once, and a game that raises one itself still tells the room */
static void check_guard_engines(Ctx *c) {
    const int before = failures;
    CoopSync *one, *two;
    pair_up(&one, &two);
    gt_world(c);
    G.eng = one;
    const GuardT *g = &guard_t[26];
    const uint32_t h = murmur3(g->name);
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    ConsentLink to_one = {one, 2}, to_two = {two, 1};
    CoopApply a[8];
    for (int n; (n = coop_sync_take(one, a, 8)) > 0;)   /* (what pair_up left the room owing: not a guard flag) */
        for (int i = 0; i < n; i++) CHECK_G(a[i].hash == 0x10001234u && progress_write(&w, &a[i]) == 0, g);
    coop_sync_local(two, COOP_CAT_PROGRESS, h, 1, now_ms);
    for (int t = 0; t < 40; t++) {
        now_ms += 100;
        coop_sync_tick(one, now_ms, consent_send, &to_two);
        coop_sync_tick(two, now_ms, consent_send, &to_one);
    }
    bt_map(g->scene);
    int got = 0;
    for (int n; (n = coop_sync_take(one, a, 8)) > 0;)
        for (int i = 0; i < n; i++) {
            CHECK_G(a[i].cat == COOP_CAT_PROGRESS && a[i].hash == h && a[i].value == 1 && !a[i].pool, g);
            CHECK_G(progress_write(&w, &a[i]) == 0 && nsets == 0, g);   /* held while this game is inside the dungeon */
            got++;
        }
    CHECK_G(got == 1, g);
    bt_map("KokiriForest");
    CHECK_G(gt_ask(&w) == 1 && gt_one_set(h), g);
    CHECK_G(coop_sync_take(one, a, 8) == 0 && gt_ask(&w) == 0 && nsets == 1, g);   /* the engine hands each value once, the flag is set once */

    /* this game's own switch: its flag is told to the room however the room's values are held, inside the dungeon too */
    GFlag *f = must(murmur3(guard_t[28].name));
    bt_map(g->scene);
    bt_put(f->hash, 1);
    scan_flag(c, mgr, f, now_ms);
    for (int t = 0; t < 40; t++) {
        now_ms += 100;
        coop_sync_tick(one, now_ms, consent_send, &to_two);
        coop_sync_tick(two, now_ms, consent_send, &to_one);
    }
    CHECK(f && coop_sync_flag(one, COOP_CAT_PROGRESS, f->hash) == 1 && coop_sync_flag(two, COOP_CAT_PROGRESS, f->hash) == 1);
    G.eng = NULL;
    coop_sync_free(one), coop_sync_free(two);
    if (failures == before) puts("PASS: two real engines carry a guard flag, the game inside its dungeon holds it, the engine hands it over once, and a flag this game raises itself is told to the room");
}

static void check_guard_flags(Ctx *c) {
    const int before = failures;
    check_guard_table(c);
    check_guard_arrival(c);
    check_guard_set(c);
    check_guard_edges(c);
    check_guard_engines(c);
    if (failures == before) puts("PASS: a dungeon's 43 guard flags are held while this game is inside it, set once it is outside, and forgotten with the room, the save and the bind");
}
