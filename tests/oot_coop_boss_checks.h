/* A beaten boss, the game side (included by tests/oot_coop_test.c; host/oot_coop.c's boss sets, cut out with the rest of it).

   What the game's own end of a boss fight sets is one set, and it is given to a game that did not fight as one set: the flags the fight
   itself sets (where one player stands, the door, the arena's lighting, the intro and the warp's played events) are each game's own and
   in no register; the flags the end sets are carried by the room only as its PROOF (the saved Bools the game's own death flow sets: the
   dungeon's death setting played, the boss's outro played, a defeat flag where there is one), held back by this game until every one is
   here, and then written together with the rest of the end set (the intro played, the arena's ground, the appear flags back to 0) and the
   quest's step, in one frame, once, only while this game is outside the boss's dungeon and no event plays. The names below are the
   game's own (a name is a string, its hash is the game's): each is hashed here with this file's own MurmurHash3 and must be what
   host/oot_coop.c lists; the tables are the player's GameDataList read in place (reports/Fold68-files/boss/spec.py). */

static uint32_t boss_murmur3(const char *s) {
    const uint32_t c1 = 0xcc9e2d51u, c2 = 0x1b873593u;
    const size_t n = strlen(s), rest = n & 3;
    const uint8_t *b = (const uint8_t *)s;
    uint32_t h = 0, k;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        k = (uint32_t)b[i] | (uint32_t)b[i + 1] << 8 | (uint32_t)b[i + 2] << 16 | (uint32_t)b[i + 3] << 24;
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    if (rest) {
        k = 0;
        if (rest == 3) k ^= (uint32_t)b[i + 2] << 16;
        if (rest >= 2) k ^= (uint32_t)b[i + 1] << 8;
        k ^= (uint32_t)b[i];
        k *= c1, k = k << 15 | k >> 17, k *= c2;
        h ^= k;
    }
    h ^= (uint32_t)n, h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

#ifndef BOSS_ASK   /* (the source before the change has no boss sets: the checks below then fail, they do not stop the fixture) */
#define BOSS_ASK 0xb05500a5u
#define BOSS_SOURCE_MISSING 1
static void boss_clear(void) {}
#endif

/* name, hash, the value the end leaves it at, its default */
typedef struct { const char *name; uint32_t hash; int end, def; } BossTFlag;
enum { BT_PROOF = 3, BT_MEMBERS = 3, BT_FIGHT = 8, BT_STEPS = 24, BT_ALL = 8 };
typedef struct {
    const char *boss, *scene, *quest, *end;   /* the quest's step is the Enum Step_<quest>, its end the step the end of the fight leaves it at */
    uint32_t quest_hash;
    BossTFlag proof[BT_PROOF], members[BT_MEMBERS], fight[BT_FIGHT];
    const char *steps[BT_STEPS];   /* the Enum's enumerators, in the game's order */
} BossT;
static const BossT boss_t[BT_ALL] = {
    {"Gohma", "InsideTheDekuTree", "Get_StoneOfForest", "GoToWarpPoint", 0x7d776b61,
     {{"Gohma_DefeatBoss", 0x6b093b51, 1, 0},
      {"HavePlayedEvent.InsideTheDekuTree_BossDie", 0x3419ccb3, 1, 0},
      {"HavePlayedEvent.Dm_Deku_BossOut", 0x5882768c, 1, 0}},
     {{"HavePlayedEvent.Dm_Deku_BossIn", 0x00c0a2f6, 1, 0}},
     {{"Gohma_IsLightingForBattle", 0x3d5c0bad, 0, 0},
      {"InsideTheDekuTree_BossArea_ChangeENVForBoss", 0x88b1b922, 0, 0},
      {"InsideTheDekuTree_BossArea_ShutIn", 0xe44433dc, 0, 0},
      {"HavePlayedEvent.InsideTheDekuTree_BossAppear", 0x6eef10c6, 0, 0},
      {"HavePlayedEvent.InsideTheDekuTree_BossArea_ShutIn", 0xffde6400, 0, 0},
      {"HavePlayedEvent.Dm_Deku_0003", 0x7f08acdb, 0, 0},
      {"HavePlayedEvent.InsideTheDekuTree_BossArea_Warp", 0x66b97a4a, 0, 0},
      {"HavePlayedEvent.Dm_Deku_0010", 0x1776df84, 0, 0}},
     {"NotReady", "Ready", "GoInside", "MeetBoss", "GoToBossRoom", "DefeatBoss",
      "GoToWarpPoint", "Complete"}},
    {"Dodongo", "DodongoCavern", "Get_StoneOfFire", "EscapeDungeon", 0x1002b466,
     {{"HavePlayedEvent.Get_StoneOfFire_DefeatBoss", 0xc1df671e, 1, 0},
      {"HavePlayedEvent.Dm_DodongoCave_BossOut", 0x764b65d6, 1, 0}},
     {{"HavePlayedEvent.Dm_DodongoCave_BossIn", 0xa3003ce0, 1, 0},
      {"DodongoCavern_BossGroundChange", 0x8046b089, 1, 0},
      {"Enemy_DungeonBoss_Dodongo_BossAppear", 0xe7922fed, 0, 0}},
     {{"Enemy_DungeonBoss_Dodongo_BossAppear", 0xe7922fed, 0, 0},
      {"DodongoCavern_BossGroundChange", 0x8046b089, 0, 0},
      {"HavePlayedEvent.Get_StoneOfFire_AppearBoss", 0x7653b7e0, 0, 0}},
     {"NotReady", "Ready", "KakarikoVillageNpc", "KakarikoVillageLetter", "DeathMtTrailIn", "DeathMtTrailNpc",
      "GoronCityIn", "GoronCityDarniaroomNpcTalk01", "GoronCityDarniaroomOpen", "GoronCityDarniaTalk", "DarniaRoomKokiriTalk", "KokiriForestNPCTalk",
      "KokiriForestFire", "KokiriForestIn", "SariaMelodyGet", "SariaMelodyPlay", "DodongoCavernOpne", "DungeonStart",
      "BossBattle", "EscapeDungeon", "Complete"}},
    {"Barinade", "InsideJabuJabuBelly", "Get_StoneOfWater", "Step14", 0x5bca02a6,
     {{"HavePlayedEvent.Get_StoneOfWater_DestroyBoss", 0xc930ec0e, 1, 0},
      {"HavePlayedEvent.Dm_InsideJabu_Jabu_BossOut", 0x8ad33d7f, 1, 0}},
     {{"HavePlayedEvent.Dm_InsideJabu_Jabu_BossIn", 0x5c3d744e, 1, 0}},
     {{"HavePlayedEvent.Get_StoneOfWater_BossAppear", 0x234d84c4, 0, 0}},
     {"NotReady", "Ready", "Step01", "Step02", "Step03", "Step03_Impa",
      "Step04", "Step05", "Step05_01", "Step06", "Step07", "Step08",
      "Step09", "Step10", "Step11", "Step12", "Step13", "Step13_01",
      "Step14", "Complete"}},
    {"PhantomGanon", "ForestTemple", "SageOfForest", "Step09", 0xa9632cca,
     {{"HavePlayedEvent.ForestTemple_SageOfForest_PhantomGanonDefeat", 0x7a50372a, 1, 0},
      {"HavePlayedEvent.Dm_ForestTemple_BossOut", 0xda2c0485, 1, 0},
      {"SageOfForest_IsBefore_Step08", 0x94a743fb, 0, 1}},
     {{"HavePlayedEvent.Dm_ForestTemple_BossIn", 0x06c2973a, 1, 0}},
     {{"ForestTemple_SageOfForest_BossAppearance", 0xd99e718a, 0, 0},
      {"HavePlayedEvent.ForestTemple_SageOfForest_PhantomGanonAppearance", 0x9d5dc65e, 0, 0}},
     {"NotReady", "Ready", "Step01", "Step02", "Step03", "Step04",
      "Step05", "Step06", "Step06_1_0", "Step06_1_1", "Step06_1_2", "Step06_2",
      "Step07", "Step08", "Step09", "Complete"}},
    {"Volvagia", "FireTemple", "SageOfFire", "GoToWarpPoint", 0xeea87aec,
     {{"Volvagia_TemporaryDelete", 0xe8a30d2a, 1, 0},
      {"HavePlayedEvent.SageOfFire_DefeatBoss", 0x19b706f1, 1, 0},
      {"HavePlayedEvent.Dm_FireTemple_BossOut", 0x9aed592a, 1, 0}},
     {{"HavePlayedEvent.Dm_FireTemple_BossIn", 0xdfe6ba57, 1, 0},
      {"FireTemple_BossGroundChange", 0x0d94327f, 1, 0},
      {"Enemy_DungeonBoss_Volvagia_BossAppear", 0xb0d64502, 0, 0}},
     {{"Enemy_DungeonBoss_Volvagia_BossAppear", 0xb0d64502, 0, 0},
      {"FireTemple_BossGroundChange", 0x0d94327f, 0, 0},
      {"HavePlayedEvent.SageOfFire_BossAppear", 0xbda88571, 0, 0}},
     {"NotReady", "Ready", "StopDaruniaJr", "TalkDaruniaJr", "MoveStatue", "EnterCrater",
      "MeetSheik", "EnterTemple", "MeetDarunia", "GetBossKey", "MeetBoss", "DefeatBoss",
      "GoToWarpPoint", "Complete"}},
    {"Morpha", "WaterTemple", "SageOfWater", "Step08", 0x560a64af,
     {{"Morpha_DeleteWater", 0xcbcb98fc, 1, 0},
      {"HavePlayedEvent.Demo_SageOfWater_BossDefeat", 0x4a9f3392, 1, 0},
      {"HavePlayedEvent.Dm_WaterTemple_BossOut", 0x65f3ba2e, 1, 0}},
     {{"HavePlayedEvent.Dm_WaterTemple_BossIn", 0xfe39c09c, 1, 0}},
     {{"WaterTemple_Room23_LightSwitch", 0xfa2798b1, 0, 1},
      {"HavePlayedEvent.Demo_SageOfWater_BossAppears", 0x713abc8f, 0, 0}},
     {"NotReady", "Ready", "Step00", "Step01", "Step03", "Step04",
      "Step05", "Step06", "Step07", "Step07_00", "Step07_1", "Step07_1_Safety",
      "Step07_2", "Step08", "Complete"}},
    {"BongoBongo", "ShadowTemple", "SageOfShadow", "GoToWarpPoint", 0x7a91dbd5,
     {{"HavePlayedEvent.ShadowTemple_BossWin", 0x6f8c3f4d, 1, 0},
      {"HavePlayedEvent.Dm_ShadowTemple_BossOut", 0x3dfbf016, 1, 0}},
     {{"HavePlayedEvent.Dm_ShadowTemple_BossIn", 0x9789a176, 1, 0}},
     {{"ShadowTemple_Level_StartBossBattle", 0xf0adbc2e, 0, 0},
      {"HavePlayedEvent.ShadowTemple_BossAppear", 0x64eabea6, 0, 0},
      {"HavePlayedEvent.ShadowTemple_BossArea_Warp", 0x24c35501, 0, 0},
      {"HavePlayedEvent.Dm_ShadowTemple_0020", 0x1960bfaf, 0, 0},
      {"HavePlayedEvent.ShadowTemple_BossRoomIn_AfterBossWin", 0xd044d7f8, 0, 0}},
     {"NotReady", "Ready", "GoToDungeon", "GotGlassTruth", "GetGlassTruth", "MeetBoss",
      "BattleOnShip", "BeforeBossRoom", "DefeatBoss", "GoToWarpPoint", "Complete"}},
    {"Twinrova", "SpiritTemple", "SageOfSpirit", "Step10", 0x19189e9d,
     {{"HavePlayedEvent.SageOfSpirit_BossEnd", 0x0a789ead, 1, 0},
      {"HavePlayedEvent.Dm_SpiritTemple_BossOut", 0x9c48fb26, 1, 0}},
     {{"HavePlayedEvent.Dm_SpiritTemple_BossIn", 0xae65c8f6, 1, 0}},
     {{"SageOfSpirit_BossIn", 0xfadc6f48, 0, 0},
      {"HavePlayedEvent.SageOfSpirit_BossStart", 0xb1c575c1, 0, 0},
      {"HavePlayedEvent.SageOfSpirit_BossChange", 0x97cda54b, 0, 0},
      {"HavePlayedEvent.Dm_SpiritTemple_0030", 0x8191398d, 0, 0},
      {"SageOfSpirit_DungeonBoss_KotakeKoume_Off", 0xc2a38cd0, 0, 0}},
     {"NotReady", "Ready", "Step01", "Step02", "Step03", "Step04",
      "Step05", "Step05_01", "Step05_02", "Step05_03", "Step06", "Step07",
      "Step07_pre00", "Step07_00", "Step08", "Step08_01", "Step09", "Step09_01",
      "Step10", "Complete"}},
};

#define CHECK_B(x, b) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (%s)\n", __LINE__, #x, (b)->boss); failures++; } } while (0)

static int bt_n(const BossTFlag *l, int cap) {
    int n = 0;
    while (n < cap && l[n].name) n++;
    return n;
}
static int bt_end_at(const BossT *b) {
    for (int i = 0; i < BT_STEPS && b->steps[i]; i++)
        if (!strcmp(b->steps[i], b->end)) return i;
    return -1;
}
static int bt_steps(const BossT *b) {
    int n = 0;
    while (n < BT_STEPS && b->steps[n]) n++;
    return n;
}

/* the fake game around the boss: the map's name (Sequence_CurrentBanc, a String64), the event manager's current event, the flags' values */
static uint64_t bt_events, bt_map_entry, bt_map_buf;
static void bt_event(int on) { st(bt_events + 104, (uint64_t)on, 8); }
static void bt_map(const char *text) {
    st(bt_map_entry + 0x68, bt_map_buf, 8);
    memcpy(GP(bt_map_buf), text, strlen(text) + 1);
}
static void bt_map_unreadable(void) { st(bt_map_entry + 0x68, 0, 8); }
static int bt_raw(uint32_t hash) {
    const uint64_t e = entry_lookup(mgr, 0x008, 0x18, hash);
    return e ? (int)ld(e + 0x16, 1) : -1;
}
static void bt_put(uint32_t hash, int value) { st(entry_lookup(mgr, 0x008, 0x18, hash) + 0x16, (uint64_t)value, 1); }
static uint32_t bt_step_of(const BossT *b) { return (uint32_t)ld(entry_lookup(mgr, 0x248, 0x38, b->quest_hash) + 0x1c, 4); }
static void bt_step_put(const BossT *b, uint32_t value) { st(entry_lookup(mgr, 0x248, 0x38, b->quest_hash) + 0x1c, value, 4); }

typedef struct { uint32_t omit_bool; int omit_enum; } BossWorld;
/* A fresh made-up database holding every flag of the eight bosses as the player's own list has it (saved Bools, reset 8, file 0, the
   default the list says), each fight and member flag beside a control (the same entry under a hash that no list names: it is progress),
   the eight quest Enums at NotReady, a map and no event. */
static void bt_world(Ctx *c, BossWorld w) {
    make_database();
    kind_init(0, 0x008, 0x18, 512, 400);
    uint32_t seen[BT_ALL * 16];
    int nseen = 0;
    for (int i = 0; i < BT_ALL; i++) {
        const BossT *b = &boss_t[i];
        const BossTFlag *lists[3] = {b->proof, b->members, b->fight};
        const int caps[3] = {BT_PROOF, BT_MEMBERS, BT_FIGHT};
        for (int l = 0; l < 3; l++)
            for (int k = 0; k < bt_n(lists[l], caps[l]); k++) {
                const BossTFlag *f = &lists[l][k];
                int dup = 0;
                for (int s = 0; s < nseen; s++) dup |= seen[s] == f->hash;
                if (dup || f->hash == w.omit_bool) continue;
                seen[nseen++] = f->hash;
                add(0, f->hash, 8, 0, f->def, f->def);
                if (l) add(0, f->hash ^ 0x00408000u, 8, 0, 0, 0);
            }
        if (!w.omit_enum) add(3, b->quest_hash, 8, 0, (int32_t)boss_murmur3("NotReady"), (int32_t)boss_murmur3("NotReady"));
    }
    bt_map_entry = add_string(0x1d6189dau, "KokiriForest");
    bt_map_buf = ld(bt_map_entry + 0x68, 8);
    const uint64_t holder = galloc(8);
    bt_events = galloc(112);
    st(0x84c9e090ull, holder, 8), st(holder, bt_events, 8), st(bt_events + 104, 0, 8);
    CHECK(build_table(c, mgr) == 1);
    boss_clear();
    G.gameplay.context.room_session = 5;
    nsets = 0;
}

/* what the room hands this game (the engine's take) and the present's request for the end sets (apply makes it once a frame) */
static int bt_gives(ProgressWrite *w, uint32_t hash) {
    const CoopApply a = {0, COOP_CAT_PROGRESS, hash, 1};
    return progress_write(w, &a);
}
static int bt_ask_here(ProgressWrite *w) {   /* in the scene the flags came in: no scene has loaded since */
    const CoopApply a = {.cat = COOP_CAT_N, .hash = BOSS_ASK};
    return progress_write(w, &a);
}
static int bt_ask(ProgressWrite *w) {         /* after the next scene has loaded (a load counts a scene change, area_generation) */
    G.area_generation++;
    return bt_ask_here(w);
}

/* the sets one frame must make for b now: its proof flags and the rest of its end set not at the value the end leaves them at, in the order
   of the list, then the quest step (the game's Enum setter), when the step is before the end */
typedef struct { uint32_t hash; uint64_t value, fn; } BtSet;
static int bt_expected(const BossT *b, int step_write, BtSet out[16]) {
    int n = 0;
    const BossTFlag *lists[2] = {b->proof, b->members};
    for (int l = 0; l < 2; l++)
        for (int k = 0; k < bt_n(lists[l], l ? BT_MEMBERS : BT_PROOF); k++)
            if (bt_raw(lists[l][k].hash) != lists[l][k].end) out[n++] = (BtSet){lists[l][k].hash, (uint64_t)lists[l][k].end, 0x806a2b20ull};
    if (step_write) out[n++] = (BtSet){b->quest_hash, boss_murmur3(b->end), 0x80400980ull};
    return n;
}
static int bt_made(const BtSet *want, int n) {
    if (nsets != n) return 0;
    for (int i = 0; i < n; i++)
        if (sets[i].hash != want[i].hash || sets[i].value != want[i].value || sets[i].fn != want[i].fn || sets[i].mgr != mgr) return 0;
    return 1;
}
static unsigned bt_lines(const char *needle) {
    unsigned n = 0;
    for (const char *at = logbuf; (at = strstr(at, needle)) != NULL; at++) n++;
    return n;
}
static unsigned bt_skipped(void) {   /* the count the last "skipped as a whole" line gives, 0 when there is none */
    unsigned n = 0;
    const char *at = logbuf, *last = NULL;
    while ((at = strstr(at, "skipped as a whole (")) != NULL) last = at++;
    return last && sscanf(last, "skipped as a whole (%u so far)", &n) == 1 ? n : 0;
}

/* the flags: the in-fight ones are in no register, the proof ones are, and nothing in the set is the heart container's or an age */
static void check_boss_classification(Ctx *c) {
    const int before = failures;
    static const uint32_t boss_area[] = {0xe44433dc, 0x88b1b922, 0xf0adbc2e, 0x3822d87a, 0x8046b089, 0x0d94327f};
    bt_world(c, (BossWorld){0});
    Sets none;
    memset(&none, 0, sizeof none);
    int fight_flags = 0, proof_flags = 0;
    for (int i = 0; i < BT_ALL; i++) {
        const BossT *b = &boss_t[i];
        const int np = bt_n(b->proof, BT_PROOF), nm = bt_n(b->members, BT_MEMBERS), nf = bt_n(b->fight, BT_FIGHT);
        CHECK_B(np >= 2 && nm >= 1 && nf >= 1 && bt_steps(b) >= 7, b);
        CHECK_B(boss_murmur3(b->scene) != 0 && boss_murmur3(b->quest) != 0, b);
        char step_name[96];
        snprintf(step_name, sizeof step_name, "Step_%s", b->quest);
        CHECK_B(boss_murmur3(step_name) == b->quest_hash, b);   /* the quest's step is an Enum of that name */
        CHECK_B(!flag_by_hash(b->quest_hash), b);               /* an Enum is no register: the step is carried by the set, not shared */
        const int end_at = bt_end_at(b);
        CHECK_B(end_at > 3 && end_at == bt_steps(b) - 2, b);    /* the end step is the last but Complete: never Complete itself */
        CHECK_B(!strcmp(b->steps[0], "NotReady") && !strcmp(b->steps[bt_steps(b) - 1], "Complete"), b);
        const BossTFlag *lists[3] = {b->proof, b->members, b->fight};
        const int counts[3] = {np, nm, nf};
        for (int l = 0; l < 3; l++)
            for (int k = 0; k < counts[l]; k++) {
                const BossTFlag *f = &lists[l][k];
                CHECK_B(boss_murmur3(f->name) == f->hash, b);   /* each hash is the hash of its name */
                for (size_t h = 0; h < sizeof heart_reward_flags / sizeof *heart_reward_flags; h++)
                    CHECK_B(f->hash != heart_reward_flags[h], b);   /* the heart container is no member of any set */
                CHECK_B(f->hash != 0xcea220d3u, b);                   /* nor Link's age */
                if (l == 0) {   /* proof: shared, the one register carrying the end */
                    GFlag *g = flag_by_hash(f->hash);
                    CHECK_B(g && g->cat == COOP_CAT_PROGRESS && !g->is_int && g->max == 1 && g->inv == (f->def != 0), b);
                    CHECK_B(f->end == !f->def, b);   /* the end leaves it changed: the register of a flag that starts true is its 0 */
                    proof_flags++;
                } else {        /* in no register; its control (the same entry under a hash no list names) is progress */
                    CHECK_B(!flag_by_hash(f->hash), b);
                    CHECK_B(classify(0, f->hash, 8, 0, f->def, &none).cat < 0 && classify(0, f->hash, 16, 0, f->def, &none).cat < 0 &&
                            classify(0, f->hash, 32, 0, f->def, &none).cat < 0, b);
                    GFlag *g = flag_by_hash(f->hash ^ 0x00408000u);
                    CHECK_B(g && g->cat == COOP_CAT_PROGRESS, b);
                    CHECK_B(limit_fn(COOP_CAT_PROGRESS, f->hash, NULL) == 0, b);   /* the engine would refuse a member that sent it, as for any flag out of the table */
                    fight_flags++;
                }
            }
        for (int k = 0; k < np; k++)   /* a flag is in one list of its boss, but the fight's own appear flags and ground are also in the set (back to 0 / changed) */
            for (int j = 0; j < nm + nf; j++) CHECK_B(b->proof[k].hash != (j < nm ? b->members[j].hash : b->fight[j - nm].hash), b);
        for (int k = 0; k < nm; k++)
            for (int other = 0; other < BT_ALL; other++)
                if (other != i)
                    for (int j = 0; j < bt_n(boss_t[other].proof, BT_PROOF); j++) CHECK_B(b->members[k].hash != boss_t[other].proof[j].hash, b);
    }
    for (size_t i = 0; i < sizeof boss_area / sizeof *boss_area; i++) {   /* the six the line had stay out; five of them are also named as a fight's flag of the eight */
        CHECK(!flag_by_hash(boss_area[i]));
        int named = 0;
        for (int b = 0; b < BT_ALL; b++)
            for (int k = 0; k < bt_n(boss_t[b].fight, BT_FIGHT); k++) named |= boss_t[b].fight[k].hash == boss_area[i];
        CHECK(named == (boss_area[i] != 0x3822d87au));   /* (Ganon's Castle's entry to the boss room, InsideGanonCastle_IsEnterBossRoom, is the ninth boss's: no set of the eight) */
    }
    CHECK(fight_flags == 41 && proof_flags == 20);   /* 29 flags only a fight or its warp sets, 12 the end sets besides the proof (two of them also in the fight's list), 20 proof flags */
    if (failures == before) puts("PASS: the in-fight flags of all eight bosses are in no register (shaped like the real entries), their proof flags are, and the heart container and Link's age are in no set");
}

/* one boss, the scenarios of its end set */
static void check_boss(Ctx *c, const BossT *b) {
    const int np = bt_n(b->proof, BT_PROOF);
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    BtSet want[16];
    const uint32_t not_ready = boss_murmur3("NotReady");
    logat = 0, logbuf[0] = 0;   /* (the log is kept across the worlds below: the skip count and the lines said once are read from it) */

    /* a partial set is not applied: the room's proof flags are held back one by one, never written; with one missing, nothing is given */
    bt_world(c, (BossWorld){0});
    for (int i = 0; i + 1 < np; i++) {
        CHECK_B(bt_gives(&w, b->proof[i].hash) == 0, b);
        CHECK_B(nsets == 0 && bt_raw(b->proof[i].hash) == b->proof[i].def, b);
    }
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    CHECK_B(!strstr(logbuf, "given in one frame"), b);

    /* the last proof flag completes it: the whole set in the one frame, in the order of its list, the step after the flags, once */
    CHECK_B(bt_gives(&w, b->proof[np - 1].hash) == 0 && nsets == 0, b);
    const int n = bt_expected(b, 1, want);
    CHECK_B(n >= np + 2, b);
    CHECK_B(bt_ask(&w) == 1 && bt_made(want, n), b);
    CHECK_B(strstr(logbuf, b->boss) && strstr(logbuf, "was beaten in the room") && strstr(logbuf, "its end set is given in one frame"), b);
    const int made = nsets;
    CHECK_B(bt_ask(&w) == 0 && nsets == made, b);
    for (int i = 0; i < np; i++) bt_put(b->proof[i].hash, b->proof[i].end);   /* (the game's drain shows them) */
    CHECK_B(bt_gives(&w, b->proof[0].hash) == 0 && bt_ask(&w) == 0 && nsets == made, b);   /* given once: the room's value of a flag the game shows is not held again */
    CHECK_B(bt_lines("its end set is given in one frame") == 1, b);

    /* never in the scene the proof became whole in (K6): the end set waits for the next scene to load, then is given whole, once; a last flag that comes after a load waits for the one after */
    bt_world(c, (BossWorld){0});
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    for (int k = 0; k < 6; k++) CHECK_B(bt_ask_here(&w) == 0 && nsets == 0, b);
    CHECK_B(!strstr(logbuf, "given in one frame") || bt_lines("its end set is given in one frame") == 1, b);
    G.area_generation++;
    const int k6 = bt_expected(b, 1, want);
    CHECK_B(bt_ask_here(&w) == 1 && bt_made(want, k6), b);
    const int k6made = nsets;
    CHECK_B(bt_ask_here(&w) == 0 && nsets == k6made, b);
    bt_world(c, (BossWorld){0});
    for (int i = 0; i + 1 < np; i++) bt_gives(&w, b->proof[i].hash);
    G.area_generation++;
    CHECK_B(bt_gives(&w, b->proof[np - 1].hash) == 0 && bt_ask_here(&w) == 0 && nsets == 0, b);
    G.area_generation++;
    CHECK_B(bt_ask_here(&w) == 1, b);

    /* the other end flags: an appear flag still set (the fight began and was left) goes back to 0 with the set, an intro played stays */
    bt_world(c, (BossWorld){0});
    for (int k = 0; k < bt_n(b->members, BT_MEMBERS); k++)
        if (b->members[k].end == 0 && b->members[k].def == 0) bt_put(b->members[k].hash, 1);
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    const int m = bt_expected(b, 1, want);
    CHECK_B(bt_ask(&w) == 1 && bt_made(want, m), b);
    for (int k = 0; k < bt_n(b->members, BT_MEMBERS); k++)
        if (b->members[k].end == 0 && b->members[k].def == 0) {
            int found = 0;
            for (int s = 0; s < nsets; s++) found |= sets[s].hash == b->members[k].hash && sets[s].value == 0;
            CHECK_B(found, b);   /* lowered by the set: the room's registers only raise, so this is the one place a flag goes back */
        }

    /* only outside the boss's dungeon and in no event: a game in the fight keeps its fight, one that fights later is not handed a dead boss in it */
    logat = 0, logbuf[0] = 0;   /* (what the scenarios above said is not this one's: the wait is said once for each world) */
    bt_world(c, (BossWorld){0});
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    char waits[160];
    snprintf(waits, sizeof waits, "waits until this game is outside %s and no event plays", b->scene);
    bt_event(1);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    bt_event(0), bt_map(b->scene);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0 && strstr(logbuf, waits), b);
    bt_map("DreamWorld");                                    /* a rematch in the dream world plays the same death settings: never given there either */
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    bt_map_unreadable();                                     /* where this game is is not known: held */
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    CHECK_B(bt_lines(waits) == 1, b);                        /* said once, not every frame */
    bt_map("KokiriForest");
    bt_event(1);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    bt_event(0);
    const int k2 = bt_expected(b, 1, want);
    CHECK_B(bt_ask(&w) == 1 && bt_made(want, k2), b);        /* outside and idle: the whole set in this frame */

    /* one frame or none: a ring that cannot take the whole set (the game ends when a ring is full: half of it is ours to use) waits for the next frame */
    bt_world(c, (BossWorld){0});
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    const int nb = bt_expected(b, 0, want);
    st(mgr + C_BOOL + CN_RING_CTR, (uint64_t)(32 - nb + 1), 4);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    st(mgr + C_ENUM + CN_RING_CTR, 32, 4), st(mgr + C_BOOL + CN_RING_CTR, 0, 4);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);               /* the step's ring is full: not even the flags */
    st(mgr + C_ENUM + CN_RING_CTR, 0, 4), st(mgr + C_BOOL + CN_RING_CTR, (uint64_t)(32 - nb), 4);
    const int full = bt_expected(b, 1, want);
    CHECK_B(bt_ask(&w) == 1 && bt_made(want, full), b);      /* exactly the room it needs */
    st(mgr + C_BOOL + CN_RING_CTR, 0, 4);

    /* a game that fought and won itself is not given the set again; one that has part of it from its own game is given the rest only */
    bt_world(c, (BossWorld){0});
    for (int i = 0; i < np; i++) bt_put(b->proof[i].hash, b->proof[i].end);
    for (int i = 0; i < np; i++) CHECK_B(bt_gives(&w, b->proof[i].hash) == 0, b);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    bt_world(c, (BossWorld){0});   /* the room's proof is held and the game wins the fight itself before the ask: its own end stands, nothing is written over it */
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    for (int i = 0; i < np; i++) bt_put(b->proof[i].hash, b->proof[i].end);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    bt_world(c, (BossWorld){0});
    bt_put(b->proof[0].hash, b->proof[0].end);
    for (int i = 1; i < np; i++) bt_gives(&w, b->proof[i].hash);
    const int rest = bt_expected(b, 1, want);
    CHECK_B(rest == n - 1, b);
    CHECK_B(bt_ask(&w) == 1 && bt_made(want, rest), b);
    for (int s = 0; s < nsets; s++) CHECK_B(sets[s].hash != b->proof[0].hash, b);

    /* the quest's step is raised from a step before the end and never lowered: at the end or after it (Complete) only the flags are given, and
       a value the Enum does not list leaves the whole set unwritten (the step could be lowered by a guess) */
    const uint32_t before_end = boss_murmur3(b->steps[bt_end_at(b) - 1]);
    const struct { uint32_t step; int write; int whole; } steps[] = {{not_ready, 1, 1}, {before_end, 1, 1}, {boss_murmur3(b->end), 0, 1},
                                                                    {boss_murmur3("Complete"), 0, 1}, {0x12345678u, 0, 0}};
    for (size_t t = 0; t < sizeof steps / sizeof *steps; t++) {
        bt_world(c, (BossWorld){0});
        bt_step_put(b, steps[t].step);
        for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
        if (steps[t].whole) {
            const int e = bt_expected(b, steps[t].write, want);
            CHECK_B(bt_ask(&w) == 1 && bt_made(want, e), b);
            CHECK_B(strstr(logbuf, "its end set is given in one frame"), b);
        } else {
            CHECK_B(bt_ask(&w) == 0 && nsets == 0 && strstr(logbuf, "skipped as a whole"), b);
        }
    }

    /* a set this game cannot make whole is not made in pieces: a flag it lacks, or the quest's step it lacks, and the skip is counted */
    bt_world(c, (BossWorld){b->members[0].hash, 0});
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    const unsigned s0 = bt_skipped();
    CHECK_B(bt_ask(&w) == 0 && nsets == 0 && bt_skipped() == s0 + 1 && strstr(logbuf, b->boss), b);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0 && bt_skipped() == s0 + 1, b);   /* skipped, not tried every frame */
    bt_world(c, (BossWorld){0, 1});
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    const unsigned s1 = bt_skipped();
    CHECK_B(bt_ask(&w) == 0 && nsets == 0 && bt_skipped() == s1 + 1 && strstr(logbuf, "skipped as a whole"), b);

    /* a new save (the game's flags made anew) or another room forgets what the room gave: the proof must come again */
    bt_world(c, (BossWorld){0});
    for (int i = 0; i + 1 < np; i++) bt_gives(&w, b->proof[i].hash);
    boss_clear();
    bt_gives(&w, b->proof[np - 1].hash);
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    bt_world(c, (BossWorld){0});
    for (int i = 0; i < np; i++) bt_gives(&w, b->proof[i].hash);
    G.gameplay.context.room_session = 6;
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);
    G.gameplay.context.room_session = 5;
    CHECK_B(bt_ask(&w) == 0 && nsets == 0, b);               /* (forgotten, not only held) */
}

/* The room's carriage is the progress engine, unchanged: two real engines, the proof flags raised by one player in different moments reach the
   other as separate values (one each, once), the game side holds them, and the set is made when the last is here. */
static void check_boss_engines(Ctx *c) {
    const int before = failures;
    CoopSync *one, *two;
    pair_up(&one, &two);
    bt_world(c, (BossWorld){0});
    G.eng = one;
    const BossT *b = &boss_t[0];
    const int np = bt_n(b->proof, BT_PROOF);
    ProgressWrite w = {.ctx = c, .mgr = mgr};
    ConsentLink to_one = {one, 2}, to_two = {two, 1};
    CoopApply a[8];
    int got = 0;
    for (int n; (n = coop_sync_take(one, a, 8)) > 0;)   /* (what pair_up left the room owing: not a boss flag) */
        for (int i = 0; i < n; i++) CHECK_B(a[i].hash == 0x10001234u && progress_write(&w, &a[i]) == 0, b);
    for (int i = 0; i < np; i++) {
        coop_sync_local(two, COOP_CAT_PROGRESS, b->proof[i].hash, 1, now_ms);
        for (int t = 0; t < 40; t++) {
            now_ms += 100;
            coop_sync_tick(one, now_ms, consent_send, &to_two);
            coop_sync_tick(two, now_ms, consent_send, &to_one);
        }
        int n;
        while ((n = coop_sync_take(one, a, 8)) > 0)
            for (int k = 0; k < n; k++) {
                CHECK_B(a[k].cat == COOP_CAT_PROGRESS && a[k].hash == b->proof[i].hash && a[k].value == 1 && !a[k].pool, b);
                CHECK_B(progress_write(&w, &a[k]) == 0, b);   /* held: this flag alone is not the boss's death */
                got++;
            }
        CHECK_B(got == i + 1 && (i + 1 == np || (bt_ask(&w) == 0 && nsets == 0)), b);
    }
    BtSet want[16];
    const int n = bt_expected(b, 1, want);
    CHECK_B(bt_ask(&w) == 1 && bt_made(want, n), b);
    CHECK_B(coop_sync_take(one, a, 8) == 0 && bt_ask(&w) == 0 && nsets == n, b);   /* the engine hands each value once, the set is made once */
    G.eng = NULL;
    coop_sync_free(one), coop_sync_free(two);
    if (failures == before) puts("PASS: two real engines carry a boss's proof flags one by one, the game holds them, and the set is made whole when the last is here");
}

static void check_boss_sets(Ctx *c) {
    const int before = failures;
#ifdef BOSS_SOURCE_MISSING
    CHECK(!"host/oot_coop.c has no boss sets (BOSS_ASK)");
#endif
    check_boss_classification(c);
    for (int i = 0; i < BT_ALL; i++) check_boss(c, &boss_t[i]);
    check_boss_engines(c);
    if (failures == before) puts("PASS: a beaten boss is one set for all eight bosses: held back until whole, given in one frame, once, outside its dungeon and in no event; a set this game cannot make whole is skipped and counted");
}
