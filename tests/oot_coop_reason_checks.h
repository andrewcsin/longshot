/* Why the gate is closed, the game side (included by tests/oot_coop_test.c; host/oot_coop.c's closed_reason and its call in the present, cut out with the rest of it).

   The present tells the shared world whether the game is played (the gate's answer) and, when it is not, why: a save is loading (the game's own flag), or Link's life reads 0 in
   a save that was loaded (the Int the game keeps of it), or nothing more is known (a menu, a pause, a cutscene, a scene change, a clock that stands). The owner engine's words
   for them are COOP_OWNER_ST_LOADING and COOP_OWNER_ST_DEAD; the world adapter (tests/oot_coop_world_test.c) turns them into what the other games are told. An open gate has no
   reason, a Link at 0 life while the game runs included. */

#ifndef F_LIFE   /* (the source before the change has no reason: the checks below then fail, they do not stop the fixture) */
#define F_LIFE 0x31ab5580u
#define REASON_SOURCE_MISSING 1
static unsigned closed_reason(Ctx *c, uint64_t m) { (void)c, (void)m; return 0; }
#endif

static unsigned null_page_reads(void) { return null_reads; }

/* the present at a save's play, with the made-up database below: Link in the world, the play clock ticking; PRESENT(1) is a present in which the clock moved by a second */
static uint64_t rs_clock, rs_loading, rs_life;
static uint32_t rs_ticks;
static void rs_present(Ctx *c, int tick) {
    now_ms += 1000;
    if (tick) st(rs_clock + I_CURRENT, ++rs_ticks, 4);
    hos_oot_coop_present(c);
}
static void rs_world(void) {
    make_database();
    rs_loading = add(0, F_LOADING, 1, -1, 0, 0);
    for (int i = 0; i < 4; i++) add(0, transition_flags[i], 1, -1, 0, 0);
    rs_life = add(1, F_LIFE, 8, 0, 0, 12);
    rs_clock = add(2, F_PLAY_CLOCK, 8, 0, 0, 0);
    const uint64_t holder = galloc(0x500), actor = galloc(0x400), name = galloc(16);
    memcpy(GP(name), "Player", 7);
    st(0x84e571d0ull, holder, 8), st(holder + 0x480, actor, 8), st(actor + 0x20, name, 8);
    const float pos[3] = {12.5f, 3.0f, -40.0f};
    memcpy(GP(actor + 0x31c), pos, sizeof pos);
    G.state = ST_ON, G.on = 1, G.probe = 0, G.probed = 0, G.bound = 0, G.looked = 0, G.loaded = 0, G.titles = 0, G.mgr = 0, G.clock_entry = 0, G.clock = 0, G.clock_at = 0, G.eng = NULL;
    title_starts = 1;
    rs_ticks = 30000;
    scenes_answer = 1;
    memset(&hooks, 0, sizeof hooks);
}

static void check_gate_reason(Ctx *c) {
    const int before = failures;
    const int s_state = G.state, s_on = G.on, s_probe = G.probe, s_probed = G.probed, s_bound = G.bound, s_looked = G.looked, s_loaded = G.loaded, s_titles = G.titles, s_starts = title_starts;
    const uint64_t s_mgr = G.mgr, s_clock_entry = G.clock_entry, s_clock_at = G.clock_at;
    const uint32_t s_clock = G.clock;
    CoopSync *const s_eng = G.eng;
#ifdef REASON_SOURCE_MISSING
    CHECK(!"host/oot_coop.c has no reason for a closed gate (closed_reason)");
#endif
    rs_world();
    rs_present(c, 1);                                           /* the first look: the save's clock appears, a load as far as the gate knows: closed, nothing known */
    CHECK(hooks.world_ticks == 1 && !hooks.world_open && hooks.world_why == 0);
    rs_present(c, 1);                                           /* the clock ticks: the game is played */
    CHECK(hooks.world_ticks == 2 && hooks.world_open == 1 && hooks.world_why == 0);
    st(rs_life + I_CURRENT, 0, 4);                              /* Link dead, the game still running (the death plays): open, so no reason */
    rs_present(c, 1);
    CHECK(hooks.world_ticks == 3 && hooks.world_open == 1 && hooks.world_why == 0);
    now_ms += 2000;                                             /* the clock stands (the Game Over screen, a menu): closed, Link's life reads 0: dead */
    rs_present(c, 0);
    CHECK(hooks.world_ticks == 4 && !hooks.world_open && hooks.world_why == COOP_OWNER_ST_DEAD);
    st(rs_life + I_CURRENT, 12, 4);                             /* alive: a menu says nothing of its own */
    rs_present(c, 0);
    CHECK(hooks.world_ticks == 5 && !hooks.world_open && hooks.world_why == 0);
    st(rs_life + I_CURRENT, 0, 4), st(rs_loading + B_CURRENT, 1, 1);   /* a save loading, with the old life still read as 0: loading counts before dead */
    rs_present(c, 0);
    CHECK(hooks.world_ticks == 6 && !hooks.world_open && hooks.world_why == COOP_OWNER_ST_LOADING);
    st(rs_loading + B_CURRENT, 0, 1), st(rs_life + I_CURRENT, 12, 4);
    rs_present(c, 1);                                           /* the load is over and the clock ticks: open again, and open has no reason */
    CHECK(hooks.world_ticks == 7 && hooks.world_open == 1 && hooks.world_why == 0);
    st(rs_life + I_CURRENT, 0, 4);
    rs_present(c, 1);
    CHECK(hooks.world_ticks == 8 && hooks.world_open == 1 && hooks.world_why == 0);
    hos_oot_coop_rom_open("rom:/Event/EventFlow/TitleEvent.bfevfl");   /* the title screen: no save is played, a life of 0 is the title's, not a dead Link's */
    rs_present(c, 1);
    CHECK(hooks.world_ticks == 9 && !hooks.world_open && !G.loaded && hooks.world_why == 0);

    /* the reading itself, for a table that lacks what it reads: no life, no loading flag, and nothing read at the null page */
    make_database();
    G.loaded = 1;
    const unsigned null0 = null_page_reads();
    CHECK(closed_reason(c, mgr) == 0 && null_page_reads() == null0);
    add(1, F_LIFE, 8, 0, 0, 0);                                 /* a life entry that reads 0, no loading flag in the table: dead, and still nothing at the null page */
    CHECK(closed_reason(c, mgr) == COOP_OWNER_ST_DEAD && null_page_reads() == null0);
    G.loaded = 0;
    CHECK(closed_reason(c, mgr) == 0);
    G.loaded = 1;
    add(0, F_LOADING, 1, -1, 0, 1);
    CHECK(closed_reason(c, mgr) == COOP_OWNER_ST_LOADING);
    G.state = s_state, G.on = s_on, G.probe = s_probe, G.probed = s_probed, G.bound = s_bound, G.looked = s_looked, G.loaded = s_loaded, G.titles = s_titles, title_starts = s_starts;
    G.mgr = s_mgr, G.clock_entry = s_clock_entry, G.clock_at = s_clock_at, G.clock = s_clock, G.eng = s_eng;
    memset(&hooks, 0, sizeof hooks);
    if (failures == before) puts("PASS: the present tells the shared world why a closed gate is closed: a save loading, a Link at 0 life in a loaded save (loading counts first), nothing for an open gate, a title screen or a table that lacks what is read");
}
