/* What a game that skipped a scene gets from the room, and what it does not (included by tests/oot_coop_test.c; docs/coop.md, "Story scenes", "A game that skipped a scene").

   A story event (the owl in the field, a cutscene, a conversation) sets its played flag and then, in its own flow, whatever the event is for: other saved flags (the owl's one
   setter is the flag that lets the day clock run), items, a quest's step, counters and numbers of the game. Under the room rule Story scenes: Per player (the default) the
   played flag is each player's own, so a game never skips a scene: the scene plays in every game when its player reaches it. Under Shared, and for the played flags that other
   data of the game reads (they stay shared whatever the rule says), a game that takes the played flag from the room skips the scene, and gets of what the scene set only what
   progress sync carries: the saved Bools that are progress, the item counts and the counters the room pools. What it does not carry stays in the games that played the scene, and a
   game that skipped it never has it: a Bool of the room's own list (each game's own), a Bool that reverts at a scene change or is saved in another file or not at all, a count that
   is each player's own, a plain counter, a quest's step (an Enum, written only by a boss's end set), a UInt, text. This is a limit, written down here and in the docs, and nothing
   here changes it: this fixture states it, for a made-up scene with every kind of result, with two real engines. It found no plain bug: what a skipped scene sets as a carried
   Bool does reach the late game, the clock's included (the next block).

   The two flags the other co-op's issue names (the owl's setter and the menu's Threads tab) are saved Bools in the player's own flag list: reset by a new game, file 0, default
   0, named by no map's placement or logic graph as a story scene's played flag. A flag of that shape is progress sync's, so they cross as any carried Bool (the shapes are read
   from the player's data, docs/oot/flag-names.md of the workbench; this file hashes the names again). */

typedef struct { const char *name; uint32_t hash; } SkipNamed;
static const SkipNamed skip_named[] = {{"HyruleField_ArriveEntrance", 0x804aec99u}, {"UI_IsFinishChallengeMenuOpenEvent", 0x1450c74fu}};
enum { SK_UINT = 0x2b000002, SK_ENUM = 0x2b000003 };

/* the made-up scene: its played flag (a story scene), two saved Bools it sets (the clock's gate and a door), and the item it gives (a pouch count); and what it sets that no
   register carries: a flag of the room's own list, a Bool that reverts at a scene change, one of another save file, one not saved, a plain counter, a count that is each player's
   own, a UInt and a quest's step */
#define SK_PLAYED (plain[7])
#define SK_CLOCK (plain[8])
#define SK_DOOR (plain[9])
#define SK_ITEM I_POUCH

static void skip_world(Ctx *c, int scenes_shared) {
    make_database();
    for (int i = 0; i < NB; i++) st(entry_lookup(mgr, C_BOOL, BOOL_SIZE, plain[i]) + B_CURRENT, 0, 1);
    add(0, B_TEMP, 8 | 1, 0, 0, 0), add(0, B_FILE1, 8, 1, 0, 0), add(0, B_NOFILE, 8, -1, 0, 0), add(0, unshared_flags[8], 8, 0, 0, 0);
    add(1, SK_ITEM, 8, 0, 0, 0), add(1, I_OTHER, 8, 0, 0, 0), add(1, own_counts[5], 8, 0, 0, 0);
    add(2, SK_UINT, 8, 0, 0, 0), add(3, SK_ENUM, 8, 0, 0, 0);
    const uint32_t pouch[][2] = {{0x5101, P_ITEM}, {0x5103, P_OWN}}, item[][2] = {{M_STOCK, SK_ITEM}}, own[][2] = {{M_STOCK, own_counts[5]}};
    add_struct(S_POUCH, pouch, 2), add_struct(P_ITEM, item, 1), add_struct(P_OWN, own, 1);
    const uint32_t on_list[] = {SK_PLAYED};
    set_scenes(on_list, 1);
    G.scenes_shared = scenes_shared;
    CHECK(build_table(c, mgr) == 1);
    nsets = 0;
}

static void skip_put(uint32_t hash, int base, unsigned stride, unsigned at, uint64_t value, unsigned n) {
    st(entry_lookup(mgr, base, stride, hash) + at, value, n);
}

/* the game that saw the scene (A) tells the room what it has, a late game (B) is handed what the room has: the sets B's game is made, by hash and value */
static void skip_run(Ctx *c, int scenes_shared) {
    CoopSync *late, *saw;
    pair_up(&late, &saw);
    coop_sync_limits(late, limit_fn, NULL), coop_sync_limits(saw, limit_fn, NULL);   /* the game's own limits: a count to its counter, a flag the table has not to none */
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    CoopApply a[8];
    G.eng = late;
    for (int n; (n = coop_sync_take(late, a, 8)) > 0;) (void)n;   /* (what pair_up left the room owing: not one of these) */

    skip_world(c, scenes_shared);
    skip_put(SK_PLAYED, C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1), skip_put(SK_CLOCK, C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1), skip_put(SK_DOOR, C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1);
    skip_put(B_TEMP, C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1), skip_put(B_FILE1, C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1), skip_put(B_NOFILE, C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1);
    skip_put(unshared_flags[8], C_BOOL, BOOL_SIZE, B_CURRENT, 1, 1);
    skip_put(SK_ITEM, C_INT, INT_SIZE, I_CURRENT, 2, 4), skip_put(I_OTHER, C_INT, INT_SIZE, I_CURRENT, 3, 4), skip_put(own_counts[5], C_INT, INT_SIZE, I_CURRENT, 2, 4);
    skip_put(SK_UINT, C_UINT, INT_SIZE, I_CURRENT, 5, 4), skip_put(SK_ENUM, C_ENUM, ENUM_SIZE, I_CURRENT, 7, 4);

    /* what the game that saw the scene tells the room: the carried flags and the item; its played flag only when the room shares scenes; nothing of the rest is a register */
    G.eng = saw;
    for (int i = 0; i < G.nflags - G.npools; i++) scan_flag(c, mgr, &G.flags[i], now_ms);
    CHECK(coop_sync_flag(saw, COOP_CAT_PROGRESS, SK_CLOCK) == 1 && coop_sync_flag(saw, COOP_CAT_PROGRESS, SK_DOOR) == 1);
    CHECK(coop_sync_flag(saw, COOP_CAT_PROGRESS, SK_PLAYED) == (unsigned)(scenes_shared != 0));
    CHECK(coop_sync_flag(saw, COOP_CAT_ITEMS, SK_ITEM) == 2);
    const uint32_t not_carried[] = {unshared_flags[8], B_TEMP, B_FILE1, B_NOFILE, I_OTHER, own_counts[5], SK_UINT, SK_ENUM};
    for (size_t i = 0; i < sizeof not_carried / sizeof *not_carried; i++) {
        CHECK(!flag_by_hash(not_carried[i]));                                   /* no register: never told ... */
        CHECK(limit_fn(COOP_CAT_PROGRESS, not_carried[i], NULL) == 0 && limit_fn(COOP_CAT_ITEMS, not_carried[i], NULL) == 0);   /* ... and never taken from a member that sent one */
    }
    /* a member that tells the room one of them anyway (another table, a forged value) is refused where this game's table has no register for it: the game is never handed it */
    CoopSyncStats stats0, stats1;
    coop_sync_stats(late, &stats0);
    for (size_t i = 0; i < sizeof not_carried / sizeof *not_carried; i++) coop_sync_local(saw, COOP_CAT_PROGRESS, not_carried[i], 1, now_ms);
    ConsentLink to_late = {late, 2}, to_saw = {saw, 1};
    for (int t = 0; t < 60; t++) {
        now_ms += 100;
        coop_sync_tick(late, now_ms, consent_send, &to_saw);
        coop_sync_tick(saw, now_ms, consent_send, &to_late);
    }

    /* the late game (all its flags unset: it has not played the scene) is handed what the room has */
    skip_world(c, scenes_shared);
    G.eng = late;
    int got = 0;
    for (int n; (n = coop_sync_take(late, a, 8)) > 0;)
        for (int i = 0; i < n; i++) got += progress_write(&w, &a[i]);
    const int expected = scenes_shared ? 4 : 3;
    coop_sync_stats(late, &stats1);
    CHECK(stats1.rejected > stats0.rejected);
    CHECK(got == expected && nsets == expected);
    int clock_set = 0, door_set = 0, item_set = 0, played_set = 0;
    for (int i = 0; i < nsets; i++) {
        clock_set += sets[i].hash == SK_CLOCK && sets[i].value == 1 && sets[i].fn == 0x806a2b20ull;   /* the day clock's gate reaches the late game: it runs there */
        door_set += sets[i].hash == SK_DOOR && sets[i].value == 1 && sets[i].fn == 0x806a2b20ull;
        item_set += sets[i].hash == SK_ITEM && sets[i].value == 2 && sets[i].fn == 0x80183b70ull;
        played_set += sets[i].hash == SK_PLAYED;
    }
    CHECK(clock_set == 1 && door_set == 1 && item_set == 1 && played_set == (scenes_shared != 0));
    CHECK(nsets == clock_set + door_set + item_set + played_set);               /* and nothing else: none of what the room does not carry */

    /* the played flag: kept by the game that has not played the scene when scenes are each player's own (the scene plays there), taken under Shared (the scene is skipped) */
    GFlag *played = must(SK_PLAYED);
    int32_t v = -7;
    CoopApply ask = {0, COOP_CAT_PROGRESS, SK_PLAYED, 1};
    CHECK(played && scene_held(played) == (scenes_shared == 0) && apply_value(played, &ask, 0, &v) == (scenes_shared != 0));
    G.eng = NULL;
    coop_sync_free(late), coop_sync_free(saw);
}

static void check_skipped_scene(Ctx *c) {
    const int before = failures;
    for (size_t i = 0; i < sizeof skip_named / sizeof *skip_named; i++) {   /* the two the other co-op's issue names: saved Bools of the shape the player's list shows, shared, no scene */
        CHECK(murmur3(skip_named[i].name) == skip_named[i].hash);
        const uint32_t on_list[] = {SK_PLAYED};
        set_scenes(on_list, 1);
        Sets s = {.scenes = &G.scenes_made};
        const Class k = classify(0, skip_named[i].hash, 8, 0, 0, &s);
        CHECK(k.cat == COOP_CAT_PROGRESS && !k.scene && k.max == 1 && !k.inv);
        CHECK(!COOP_FLAG_IN(unshared_flags, skip_named[i].hash) && !COOP_FLAG_IN(heart_reward_flags, skip_named[i].hash) && !COOP_FLAG_IN(song_flags, skip_named[i].hash));
        unsigned bit = 0;
        CHECK(!boss_own(skip_named[i].hash) && boss_proof_of(skip_named[i].hash, &bit) < 0);
    }
    skip_run(c, 0);
    skip_run(c, 1);
    if (failures == before) puts("PASS: a game that skipped a scene gets the carried flags the scene set (the owl's clock gate among them), its items and, under Shared, its played flag, and nothing of what the room does not carry");
}
