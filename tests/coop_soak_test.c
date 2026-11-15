/* Join/leave, relay-restart and vanishing-member soaks of the co-op session layer (tests/soak_coop.py drives it).
   The sessions are the real host/coop.c ones, two or more in one process as tests/coop_session_test.c runs them, and the
   relay is another process: scripts/coop_relay.py (tests/soak_relay.py) or host/coop_relay.c (--serve-soak, below).
   Linux only: it counts threads, files, sockets and memory in /proc.

     coop_soak_test --soak cycle|newroom|restart|vanish|gone --server HOST:PORT --cycles N [--every K] [--log FILE]
                    [--real-timing] [--retry 0|1] [--members M] [--skew MS] [--max-back MS] [--window S]
                    [--direct probe|on --ports N]   (--direct: built with libjuice, COOP_SOAK_DIRECT)
     coop_soak_test --serve-soak PORT        host/coop_relay.c as a standalone process, SIGUSR1 prints "relay-stat {...}"

   Each scenario prints "soak-cycle ..." per cycle and "soak-stat ..." every K cycles (threads, files, sockets, RSS and
   the allocator's bytes in use) and ends with "soak-end ..." and "coop-session-test: passed" or FAILED. */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#define main session_fixture_main
#include "coop_session_test.c"
#undef main
#include "../host/coop_relay.c"

#include <malloc.h>
#ifdef COOP_SOAK_DIRECT
#include "coop_path.h"   // (the path layer and libjuice, as tests/coop_direct_test.c --real builds them)
#include "coop_ice.h"
#endif

extern size_t __sanitizer_get_current_allocated_bytes(void) __attribute__((weak));

typedef struct {
    Player p;                   // (first: a Soak * is a Player *)
    volatile unsigned events;   // reliable events delivered here
} Soak;

typedef struct { int threads, fds, sockets; long rss_kb; size_t heap; } Metrics;

static int g_real_timing, g_retry;
static int g_skew_ms;        // --skew: the maker's session notices a lost relay this much later than the joiner's (+), or earlier (-): the order they ask for the room in
static unsigned g_max_back_ms, g_window_s = 25;   // --max-back: a restart must end with both in the room within this (0: not checked); --window: how long scenario gone watches
static int g_direct;       // COOP_DIRECT_PROBE or COOP_DIRECT_ON: Alice and Bob look for a direct path (libjuice over loopback); 0: off
static unsigned g_ports;   // --direct: the first of the agents' UDP ports, 16 a player
static FILE *g_log_file;
static uint32_t g_first = 1;   // the next probe number (the receivers' windows never see one twice)

static void on_soak_event(int from, uint64_t session, uint64_t id, const uint8_t *bytes, size_t n, void *user) {
    (void)from, (void)session, (void)id, (void)bytes, (void)n;
    __atomic_add_fetch(&((Soak *)user)->events, 1, __ATOMIC_RELAXED);
}

// The session fixture's own counters are plain volatile reads of what the session thread adds to, and its stop flag a plain store:
// ThreadSanitizer reports those (7 reports in a first run, every one in a fixture function, none in host/coop.c). These are the same
// callbacks and loop with atomic accesses, so that a report left is a report about the session layer.
#define LD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)

static void on_soak_message(int from, const uint8_t *bytes, size_t n, void *user) {
    Player *p = user;
    uint32_t seq;
    if (n != 9 || memcmp(bytes, "probe", 4) || !coop_u32_parse(bytes + 5, 4, &seq) || seq >= 512 * 32) return;
    const int want = LD(p->expect_from);
    if (want && from != want) __atomic_add_fetch(&p->from_wrong, 1, __ATOMIC_RELAXED);
    const uint32_t bit = 1u << (seq % 32);
    if (p->seen[seq / 32] & bit) __atomic_add_fetch(&p->dups, 1, __ATOMIC_RELAXED);
    p->seen[seq / 32] |= bit;
    __atomic_add_fetch(&p->got, 1, __ATOMIC_RELAXED);
}

static void on_soak_view(const CoopView *v, void *user) {
    Player *p = user;
    const int last = __atomic_exchange_n(&p->last_state, (int)v->state, __ATOMIC_ACQ_REL);
    if (v->state == COOP_RECONNECTING && last != COOP_RECONNECTING) __atomic_add_fetch(&p->saw_reconnect, 1, __ATOMIC_RELAXED);
}

static void soak_loop(void *arg) {
    Player *p = arg;
    while (!__atomic_load_n(&p->stop, __ATOMIC_ACQUIRE)) coop_sess_step(p->sess);
}

static void soak_end(Player *p) {   // (player_end, with the stop flag stored atomically)
    if (!p->sess) return;
    coop_sess_stop(p->sess);
    coop_sess_wait_off(p->sess, 1000);
    __atomic_store_n(&p->stop, 1, __ATOMIC_RELEASE);
    thread_join(p->thread);
    coop_sess_free(p->sess);
    p->sess = NULL;
}
#define player_end soak_end

static Metrics metrics(void) {
    Metrics m = {count_entries("/proc/self/task"), count_entries("/proc/self/fd"), 0, 0, 0};
    DIR *d = opendir("/proc/self/fd");
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[300], target[64];
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        ssize_t n = readlink(path, target, sizeof target - 1);
        if (n > 0 && !strncmp(target, "socket:", 7)) m.sockets++;
    }
    if (d) closedir(d);
    FILE *f = fopen("/proc/self/status", "r");
    char line[128];
    while (f && fgets(line, sizeof line, f)) if (!strncmp(line, "VmRSS:", 6)) m.rss_kb = atol(line + 6);
    if (f) fclose(f);
    if (__sanitizer_get_current_allocated_bytes) m.heap = __sanitizer_get_current_allocated_bytes();
    else m.heap = (size_t)mallinfo2().uordblks;
    return m;
}

static void print_metrics(const char *tag, int cycle) {
    Metrics m = metrics();
    printf("soak-stat %s cycle=%d threads=%d fds=%d sockets=%d rss_kb=%ld heap=%zu\n", tag, cycle, m.threads, m.fds, m.sockets, m.rss_kb, m.heap);
    fflush(stdout);
}

// The log is the game's own lines, kept in memory by the session fixture: append them to the file and start again, so
// that the fixture's growing buffer is not mistaken for the sessions' memory.
static void log_drain(void) {
    coop_lock(&log_lock);
    if (g_log_file && log_len) fwrite(log_text, 1, log_len, g_log_file);
    log_len = 0;
    if (log_text) log_text[0] = 0;
    coop_unlock(&log_lock);
}

static void soak_start(Soak *s, const char *name, uint64_t cid, const char *server, int retry) {
    CoopParams cp = {.tag = name, .server = server, .name = name, .client_id = cid, .on = 1, .retry = retry};
#ifdef COOP_SOAK_DIRECT
    if (g_direct && g_ports) {   // Alice 1, the persistent Bob 2, every other Bob 3: ports of their own, the relay's own STUN answers
        const unsigned label = !strcmp(name, "Alice") ? 1 : cid == 0xB0B ? 2 : 3;
        cp.path_ops = &coop_path_ops;
        cp.path = (CoopPathParams){.mode = g_direct, .ice = &coop_ice_juice, .loopback = 1, .hello_ms = 100, .cand_ms = 200, .give_up_ms = 4000, .wait_ms = 400,
                                   .silence_ms = g_direct == COOP_DIRECT_ON ? 0 : 2000, .probe_ms = g_direct == COOP_DIRECT_ON ? 0 : 500};
        cp.path.cfg.port_first = (uint16_t)(g_ports + label * 16), cp.path.cfg.port_count = 10;
    }
#endif
    if (!g_real_timing) cp.ping_ms = 200, cp.silence_ms = 1500, cp.burst_gap_ms = 100, cp.backoff_first_ms = 150, cp.backoff_max_ms = 500, cp.recover_ms = 6000;
    if (g_skew_ms) {   // the silence after which a session takes the relay as lost: the maker's own longer (+) or the joiners' (-)
        const uint32_t base = cp.silence_ms ? cp.silence_ms : 8000;
        const int maker = !strcmp(name, "Alice");
        if ((g_skew_ms > 0) == maker) cp.silence_ms = base + (uint32_t)(g_skew_ms > 0 ? g_skew_ms : -g_skew_ms);
    }
    memset(s, 0, sizeof *s);
    s->p.name = name;
    s->p.sess = coop_sess_new(&cp);
    if (!s->p.sess) return;
    coop_sess_on_message(s->p.sess, COOP_K_TEST, on_soak_message, &s->p);
    coop_sess_on_event(s->p.sess, COOP_K_TEST, on_soak_event, s);
    coop_sess_on_view(s->p.sess, on_soak_view, &s->p);
    s->p.thread = thread_new(soak_loop, &s->p);
}

// What a game that is killed does to its session: the thread ends and the socket closes, nothing is said.
static void player_vanish(Player *p) {
    if (!p->sess) return;
    __atomic_store_n(&p->stop, 1, __ATOMIC_RELEASE);
    thread_join(p->thread);
    coop_sess_free(p->sess);
    p->sess = NULL;
}

static int soak_grant(Player *p, Player *q) {   // p accepts q
    for (int tries = 0; tries < 20; tries++) {
        CoopView v = view_of(p);
        const int id = view_of(q).self;
        if (v.state != COOP_JOINED || id < 1) return 0;
        coop_sess_accept_members(p->sess, &v, 1u << id);
        if (coop_sess_member_accepted(p->sess, id)) return 1;
        coop_sleep_ms(50);
    }
    return 0;
}

static void probe_to(Player *from, int to, uint32_t seq) {
    uint8_t m[9];
    memcpy(m, "probe", 5);
    m[4] = 0;
    coop_u32_pack(m + 5, 4, seq);
    coop_sess_send(from->sess, to, COOP_K_TEST, m, sizeof m);
}

// Accepted both ways, four messages each way and one reliable event each way. 1 when everything arrived.
static int soak_round(Soak *a, Soak *b, const char *what) {
    Player *pa = &a->p, *pb = &b->p;
    const int ida = view_of(pa).self, idb = view_of(pb).self;
    int ok = soak_grant(pa, pb) && soak_grant(pb, pa);
    CHECK(ok, "%s: both accepted each other (a%d accepts %d: %d, b%d accepts %d: %d)", what, ida, idb, coop_sess_member_accepted(pa->sess, idb),
          idb, ida, coop_sess_member_accepted(pb->sess, ida));
    if (!ok) return 0;
#ifdef COOP_SOAK_DIRECT
    if (g_direct) {   // the pair is found and proved before the messages go: in mode on they go over it, in probe mode the relay still carries them
        CoopPathInfo ia = {0}, ib = {0};
        const uint64_t t0 = coop_now_ms();
        const int direct = WAIT_FOR((coop_sess_path_info(pa->sess, idb, &ia), coop_sess_path_info(pb->sess, ida, &ib),
                                     ia.state == COOP_PATH_DIRECT && ib.state == COOP_PATH_DIRECT), 15000);
        CHECK(direct, "%s: the direct pair came up (states %d and %d)", what, ia.state, ib.state);
        if (direct) printf("soak-direct %s direct_ms=%u pair=%s\n", what, (unsigned)(coop_now_ms() - t0), ia.pair);
    }
#endif
    __atomic_store_n(&pa->expect_from, idb, __ATOMIC_RELEASE), __atomic_store_n(&pb->expect_from, ida, __ATOMIC_RELEASE);
    const unsigned ga = LD(pa->got), gb = LD(pb->got), ea = LD(a->events), eb = LD(b->events);
    for (int i = 0; i < 4; i++) probe_to(pa, idb, g_first++), probe_to(pb, ida, g_first++), coop_sleep_ms(5);
    CHECK(coop_sess_send_event(pa->sess, idb, COOP_K_TEST, "ev", 2) == COOP_EVENT_QUEUED, "%s: an event is queued towards the accepted member", what);
    CHECK(coop_sess_send_event(pb->sess, ida, COOP_K_TEST, "ev", 2) == COOP_EVENT_QUEUED, "%s: and one the other way", what);
    ok = WAIT_FOR(LD(pb->got) - gb >= 3 && LD(pa->got) - ga >= 3 && LD(b->events) > eb && LD(a->events) > ea, 8000);
    CHECK(ok, "%s: messages %u/4 and %u/4, events %u and %u arrived", what, LD(pb->got) - gb, LD(pa->got) - ga, LD(b->events) - eb, LD(a->events) - ea);
    CHECK(!LD(pa->dups) && !LD(pb->dups) && !LD(pa->from_wrong) && !LD(pb->from_wrong), "%s: no repeat, no wrong sender (%u %u %u %u)", what, LD(pa->dups),
          LD(pb->dups), LD(pa->from_wrong), LD(pb->from_wrong));
    return ok;
}

static unsigned ms_since(uint64_t t0) { return (unsigned)(coop_now_ms() - t0); }

static int too_many_failed(int failed) { return failed >= 5; }

// 1 when p is in a room, 0 when it ended in none (a refusal: the session without retry says why and leaves) or is still trying after ms.
static int wait_made(Player *p, unsigned ms) {
    const uint64_t t0 = coop_now_ms();
    while (coop_now_ms() - t0 < ms) {
        const CoopView v = view_of(p);
        if (v.state == COOP_JOINED) return 1;
        if (v.state == COOP_LEFT && coop_now_ms() - t0 > 1000) return 0;
        coop_sleep_ms(10);
    }
    return 0;
}

// 500 cycles of: Bob joins Alice's room, both accept, messages and events, Bob leaves. Odd cycles are the same Bob (his
// session's Leave and Join commands, as the Co-op tab's buttons make them), even ones a new game (a new client id, socket
// and thread; its end says LEAVE and BYE).
static void scenario_cycle(const char *server, int cycles, int every) {
    Soak alice, bobp, fresh;
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    soak_start(&bobp, "Bob", 0xB0B, server, g_retry);
    if (!alice.p.sess || !bobp.p.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    print_metrics("start", 0);
    int failed = 0;
    for (int i = 1; i <= cycles && !too_many_failed(failed); i++) {
        const int persistent = i % 2;
        Soak *bob = persistent ? &bobp : &fresh;
        const int before = fails;
        if (!persistent) soak_start(bob, "Bob", 0xF0000u + (uint64_t)i, server, g_retry);
        uint64_t t0 = coop_now_ms();
        coop_sess_command(bob->p.sess, COOP_CMD_JOIN, ROOM_SECRET);
        int joined = WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob->p, 2), 30000);
        CHECK(joined, "cycle %d: Bob joined (Alice %d members %s; Bob state %d %s)", i, view_of(&alice.p).n, view_of(&alice.p).status, view_of(&bob->p).state,
              view_of(&bob->p).status);
        unsigned join_ms = ms_since(t0);
        t0 = coop_now_ms();
        if (joined) soak_round(&alice, bob, "round");
        unsigned round_ms = ms_since(t0);
        t0 = coop_now_ms();
        if (persistent) {
            coop_sess_command(bob->p.sess, COOP_CMD_LEAVE, "");
            CHECK(WAIT_FOR(view_of(&bob->p).state == COOP_LEFT, 10000), "cycle %d: Bob left", i);
        } else {
            player_end(&bob->p);
        }
        CHECK(WAIT_FOR(in_room(&alice.p, 1), 30000), "cycle %d: Alice sees the room with only her in it (%d members)", i, view_of(&alice.p).n);
        printf("soak-cycle %d kind=%s join_ms=%u round_ms=%u leave_ms=%u ok=%d\n", i, persistent ? "same-session" : "new-game", join_ms, round_ms,
               ms_since(t0), fails == before);
        failed += fails != before;
        log_drain();
        if (i % every == 0) print_metrics("cycle", i);
    }
    player_end(&bobp.p);
    player_end(&alice.p);
    log_drain();
    print_metrics("end", cycles);
    printf("soak-end cycle failed_cycles=%d\n", failed);
}

// A new room every cycle: Alice makes a room under a new secret, Bob joins it, both leave. The relay keeps each room for ten
// minutes after its last player left. With the script's default of 8 open rooms a network, the ninth is refused.
static void scenario_newroom(const char *server, int cycles, int every) {
    Soak alice, bob;
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    soak_start(&bob, "Bob", 0xB0B, server, g_retry);
    if (!alice.p.sess || !bob.p.sess) FAIL_RET("a session did not start");
    print_metrics("start", 0);
    int failed = 0, refused = 0, made = 0, consecutive = 0;
    for (int i = 1; i <= cycles && consecutive < 3; i++) {
        const int before = fails;
        uint64_t t0 = coop_now_ms();
        coop_sess_command(alice.p.sess, COOP_CMD_CREATE, "");
        int ok = wait_made(&alice.p, g_retry ? 8000 : 20000);
        CoopView v = view_of(&alice.p);
        if (!ok || v.state != COOP_JOINED) {
            refused++, consecutive++;
            printf("soak-cycle %d kind=new-room refused state=%d status=\"%s\"\n", i, v.state, v.status);
            if (g_retry) coop_sess_command(alice.p.sess, COOP_CMD_LEAVE, "");
            WAIT_FOR(view_of(&alice.p).state == COOP_LEFT, 5000);
            continue;
        }
        consecutive = 0, made++;
        char code[COOP_SECRET_TEXT + 1];
        snprintf(code, sizeof code, "%s", v.code);
        coop_sess_command(bob.p.sess, COOP_CMD_JOIN, code);
        int joined = WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob.p, 2), 30000);
        CHECK(joined, "cycle %d: Bob joined room %s (%s)", i, code, view_of(&bob.p).status);
        unsigned join_ms = ms_since(t0);
        if (joined) soak_round(&alice, &bob, "round");
        coop_sess_command(bob.p.sess, COOP_CMD_LEAVE, "");
        coop_sess_command(alice.p.sess, COOP_CMD_LEAVE, "");
        CHECK(WAIT_FOR(view_of(&bob.p).state == COOP_LEFT && view_of(&alice.p).state == COOP_LEFT, 10000), "cycle %d: both left", i);
        printf("soak-cycle %d kind=new-room join_ms=%u ok=%d\n", i, join_ms, fails == before);
        failed += fails != before;
        log_drain();
        if (i % every == 0) print_metrics("cycle", i);
    }
    player_end(&bob.p);
    player_end(&alice.p);
    log_drain();
    print_metrics("end", cycles);
    printf("soak-end newroom rooms_made=%d refused=%d failed_cycles=%d\n", made, refused, failed);
}

// The relay is killed and started again (the driver does, on "restart the relay now") with Alice and Bob in the room, each time
// after a different wait. Every session gets its room back by itself, the Co-op tab's (retry 0: Make and Join) as well as
// HOS_COOP_AUTO's (retry 1): the maker makes the room again under its secret, the other asks for it, before the maker made it or
// after (--skew says which: the sessions take the relay as lost after silences that differ by that much) and joins it; nobody
// presses Make or Join again. --max-back limits the time from the relay's return until both are in the room. What each player
// accepted before is not carried over (a rejoin is a new session at this layer; progress sync binds an accepted key to it again),
// and the next round has them accepting each other and exchanging messages and events.
static void scenario_restart(const char *server, int cycles, int every) {
    Soak alice, bob;
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    soak_start(&bob, "Bob", 0xB0B, server, g_retry);
    if (!alice.p.sess || !bob.p.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    coop_sess_command(bob.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob.p, 2), 30000), "Bob joined");
    soak_round(&alice, &bob, "first round");
    print_metrics("start", 0);
    int failed = 0;
    for (int i = 1; i <= cycles && !too_many_failed(failed); i++) {
        const int before = fails;
        const unsigned ra = LD(alice.p.saw_reconnect), rb = LD(bob.p.saw_reconnect);
        log_drain();   // (the order below is read from this restart's own lines)
        printf("coop-session-test: restart the relay now\n");
        fflush(stdout);
        char line[64] = "";
        if (!fgets(line, sizeof line, stdin) || strncmp(line, "restarted", 9)) {
            CHECK(0, "the driver did not restart the relay (got \"%s\")", line);
            break;
        }
        uint64_t t0 = coop_now_ms();
        const int noticed = WAIT_FOR(LD(alice.p.saw_reconnect) > ra && LD(bob.p.saw_reconnect) > rb, 90000);
        unsigned noticed_ms = ms_since(t0);
        int back = WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob.p, 2), 120000);
        unsigned back_ms = ms_since(t0);
        CHECK(noticed && back, "restart %d: both sessions noticed (%d) and are in the room again by themselves (%d): Alice %d %s, Bob %d %s", i, noticed, back,
              view_of(&alice.p).state, view_of(&alice.p).status, view_of(&bob.p).state, view_of(&bob.p).status);
        if (back) {
            CoopView va = view_of(&alice.p), vb = view_of(&bob.p);
            CHECK(!strcmp(va.code, "H7K3WM-BCDFGH-234567") && va.made && va.self == 1 && vb.maker == 1, "restart %d: the maker made the room again (Alice self %d made %d, Bob sees maker %d)",
                  i, va.self, va.made, vb.maker);
            CHECK(!g_max_back_ms || back_ms <= g_max_back_ms, "restart %d: both are back in the room within %u ms of the relay's return (%u ms)", i, g_max_back_ms, back_ms);
            CHECK(!coop_sess_member_accepted(alice.p.sess, vb.self) && !coop_sess_member_accepted(bob.p.sess, va.self),
                  "restart %d: what each accepted before the restart is not carried over to the new sessions (Alice accepts Bob %d, Bob accepts Alice %d)", i,
                  coop_sess_member_accepted(alice.p.sess, vb.self), coop_sess_member_accepted(bob.p.sess, va.self));
            soak_round(&alice, &bob, "after restart");
        }
        // who asked first: a joiner told "no such room" says the room is gone; one that came after the maker joined at once
        const int bob_first = log_count("coop[Bob]: room H7K\xe2\x80\xa6 is gone from the relay") > 0;
        const int alice_remade = log_count("coop[Alice]: creating room H7K\xe2\x80\xa6 again") > 0;
        CHECK(alice_remade, "restart %d: the maker's log says it made the room again", i);
        CHECK(!g_skew_ms || (g_skew_ms > 0) == bob_first, "restart %d: the order was the one asked for (%s first; Bob was told the room was gone: %d)", i,
              g_skew_ms > 0 ? "the joiner" : "the maker", bob_first);
        printf("soak-cycle %d kind=restart order=%s noticed_ms=%u back_ms=%u ok=%d\n", i, bob_first ? "joiner-first" : "maker-first", noticed_ms, back_ms, fails == before);
        failed += fails != before;
        log_drain();
        if (i % every == 0) print_metrics("cycle", i);
    }
    player_end(&bob.p);
    player_end(&alice.p);
    log_drain();
    print_metrics("end", cycles);
    printf("soak-end restart failed_cycles=%d\n", failed);
}

// What the driver counted at the relay since it was started again: the datagrams it received and the joins it charged (the same
// attempt asked again is free; each new attempt is one of the network's joins).
static int relay_counters(unsigned long *rx, unsigned long *charges) {
    printf("coop-session-test: relay stats now\n");
    fflush(stdout);
    char line[128] = "";
    unsigned long a = 0, b = 0, c = 0;
    if (!fgets(line, sizeof line, stdin) || sscanf(line, "stats rx=%lu join_charges=%lu repeats=%lu", &a, &b, &c) != 3) return 0;
    *rx = a, *charges = b;
    return 1;
}

// The room is really gone: the maker's game ends without a goodbye and the relay is started again, so the other player is told "no
// such room" and nobody makes it again. Its asking must not be a storm: the first asks come soon (the maker may be a moment behind),
// then one every 10 s at most, and what the relay got from it and charged to the network's joins stays a handful. A session of the
// Co-op tab (retry 0) gives up after its recover time and says the room is closed; one that keeps its room (retry 1) goes on for
// the whole --window.
static void scenario_gone(const char *server) {
    Soak alice, bob;
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    soak_start(&bob, "Bob", 0xB0B, server, g_retry);
    if (!alice.p.sess || !bob.p.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    coop_sess_command(bob.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob.p, 2), 30000), "Bob joined");
    soak_round(&alice, &bob, "first round");
    player_vanish(&alice.p);   // (the maker's game ends: no LEAVE, no BYE, and nothing makes the room again)
    const unsigned rb = LD(bob.p.saw_reconnect);
    printf("coop-session-test: restart the relay now\n");
    fflush(stdout);
    char line[64] = "";
    if (!fgets(line, sizeof line, stdin) || strncmp(line, "restarted", 9)) CHECK(0, "the driver did not restart the relay (got \"%s\")", line);
    const uint64_t t0 = coop_now_ms();
    CHECK(WAIT_FOR(LD(bob.p.saw_reconnect) > rb, 30000), "Bob noticed that the relay was gone");
    unsigned gave_up_ms = 0;
    unsigned long rx = 0, charges = 0, rx_later = 0, charges_later = 0;
    if (!g_retry) {
        const int ended = WAIT_FOR(view_of(&bob.p).state == COOP_LEFT, 40000);
        gave_up_ms = ms_since(t0);
        const CoopView v = view_of(&bob.p);
        CHECK(ended && strstr(v.status, "closed"), "Bob, whose room is really gone, ends in no room and says it is closed (state %d: \"%s\")", v.state, v.status);
        CHECK(gave_up_ms >= 5000, "but not at the first answer: he asked for the room again for a while (gave up after %u ms)", gave_up_ms);
        CHECK(relay_counters(&rx, &charges), "the driver told the relay's counters");
        coop_sleep_ms(3000);
        CHECK(relay_counters(&rx_later, &charges_later) && rx_later - rx <= 2, "and then he asks no more (%lu datagrams, then %lu)", rx, rx_later);
    } else {
        coop_sleep_ms(g_window_s * 1000);
        const CoopView v = view_of(&bob.p);
        CHECK(v.state == COOP_CONNECTING && strstr(v.status, "waiting"), "Bob, whose session keeps its room, is still waiting for it after %u s (state %d: \"%s\")", g_window_s, v.state, v.status);
        CHECK(relay_counters(&rx, &charges), "the driver told the relay's counters");
    }
    CHECK(charges <= 3, "the network's joins charged for Bob's asking: %lu (a new attempt is charged, asking again is free)", charges);
    CHECK(rx <= (g_retry ? 50u : 40u), "the datagrams the relay got from Bob: %lu (no storm)", rx);
    printf("soak-gone retry=%d gave_up_ms=%u relay_rx=%lu join_charges=%lu\n", g_retry, gave_up_ms, rx, charges);
    player_end(&bob.p);
    log_drain();
    printf("soak-end gone\n");
}

// A room whose maker's mark is gone: the maker's game ends while another player stays, and a new game of the maker makes the room again
// under its secret. The relay lists it as an ordinary member and no member as the maker, and ignores a KICK from anyone else. A removal
// asked for there must say it was refused (and why) where it is asked, not report that it was taken, and nobody is removed. While the
// maker is the maker (the control first) a removal is taken and the member ends removed. With retry the new game joins the room by
// itself ("open already; joining it"); without (the Co-op tab) it is told so and the player joins.
static void scenario_nomaker(const char *server) {
    Soak alice, alice2, bob, carol;
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    soak_start(&bob, "Bob", 0xB0B, server, 0);
    soak_start(&carol, "Carol", 0xCA201, server, 0);
    if (!alice.p.sess || !bob.p.sess || !carol.p.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    coop_sess_command(bob.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
    coop_sess_command(carol.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice.p, 3) && in_room(&bob.p, 3) && in_room(&carol.p, 3), 30000), "Bob and Carol joined (Alice sees %d)", view_of(&alice.p).n);
    CoopView va = view_of(&alice.p);
    CHECK(va.made && va.maker == va.self, "Alice is the room's maker at the relay (made %d, maker %d, self %d)", va.made, va.maker, va.self);
    const int carol_id = view_of(&carol.p).self;
    CHECK(coop_sess_remove(alice.p.sess, carol_id) == 1, "the maker's removal of Carol is taken");
    CHECK(WAIT_FOR(view_of(&carol.p).state == COOP_LEFT && strstr(view_of(&carol.p).status, "removed"), 20000), "and Carol is removed (state %d: \"%s\")",
          view_of(&carol.p).state, view_of(&carol.p).status);
    player_end(&alice.p);   // (LEAVE and BYE: the room stays, Bob is in it, and the relay has no maker for it)
    CHECK(WAIT_FOR(in_room(&bob.p, 1), 20000), "Bob sees the room with only him in it (%d members, maker %d)", view_of(&bob.p).n, view_of(&bob.p).maker);
    soak_start(&alice2, "Alice", 0xA11CF, server, g_retry);
    coop_sess_command(alice2.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    if (!g_retry) {
        CHECK(WAIT_FOR(view_of(&alice2.p).state == COOP_LEFT && strstr(view_of(&alice2.p).status, "already open"), 20000),
              "the new game's Make is told the room is open (state %d: \"%s\")", view_of(&alice2.p).state, view_of(&alice2.p).status);
        coop_sess_command(alice2.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
    }
    CHECK(WAIT_FOR(in_room(&alice2.p, 2) && in_room(&bob.p, 2), 30000), "the maker's new game is in Bob's room (state %d: \"%s\")", view_of(&alice2.p).state,
          view_of(&alice2.p).status);
    const CoopView v2 = view_of(&alice2.p), vb = view_of(&bob.p);
    CHECK(!v2.made && !v2.maker && !vb.maker, "it joined as an ordinary member and the relay marks no maker (made %d, maker seen %d and %d)", v2.made, v2.maker, vb.maker);
    const int removal = coop_sess_remove(alice2.p.sess, vb.self);
    printf("soak-nomaker retry=%d removal_taken=%d status=\"%s\"\n", g_retry, removal, view_of(&alice2.p).status);
    CHECK(!removal, "the new game's removal of Bob is refused here, not reported as taken (%d)", removal);
    CHECK(WAIT_FOR(strstr(view_of(&alice2.p).status, "maker") && strstr(view_of(&alice2.p).status, "new room"), 3000),
          "and the player is told the relay has no maker and a new room is needed (\"%s\")", view_of(&alice2.p).status);
    CHECK(!coop_sess_remove(bob.p.sess, v2.self), "an ordinary member's removal of the maker's new game is refused too");
    CHECK(WAIT_FOR(strstr(view_of(&bob.p).status, "maker") != NULL, 3000), "and says why (\"%s\")", view_of(&bob.p).status);
    CHECK(!coop_sess_remove(alice2.p.sess, v2.self) && !coop_sess_remove(alice2.p.sess, 7), "a removal of oneself or of a member that is not there is refused");
    coop_sleep_ms(600);
    CHECK(in_room(&bob.p, 2) && in_room(&alice2.p, 2), "nobody was removed (Alice %d members, Bob %d)", view_of(&alice2.p).n, view_of(&bob.p).n);
    if (g_window_s >= 18) {   // (--window: the refusal's words show for 15 s, then the status is what it was before)
        coop_sleep_ms(g_window_s * 1000);
        CHECK(!strstr(view_of(&alice2.p).status, "maker") && !strstr(view_of(&bob.p).status, "maker"), "the refusal's words are gone from the status after %u s (\"%s\", \"%s\")", g_window_s,
              view_of(&alice2.p).status, view_of(&bob.p).status);
    }
    player_end(&carol.p);
    player_end(&bob.p);
    player_end(&alice2.p);
    log_drain();
    printf("soak-end nomaker\n");
}

// Names: the player's own cleaned name (CoopView.name), what the other player's roster shows for it (the relay cleans too: the script
// and the hosted relay's code each their own way) and what the room's roster shows for the player itself. All three must be the same.
static void hex_of(const char *s, char *out, size_t cap) {
    size_t n = 0;
    for (; *s && n + 3 < cap; s++) n += (size_t)snprintf(out + n, cap - n, "%02x", (unsigned char)*s);
    out[n] = 0;
}

static void scenario_names(const char *server) {
    static const char *const names[] = {
        "", "Alice", "ABCDEFGHIJKLMNOPQRSTUVWX", "ABCDEFGHIJKLMNOPQRSTUVWXY", "ABCDEFGHIJKLMNOPQRSTUVW\xc3\xa9",
        "\xc3\x9cn\xc3\xaf" "c\xc3\xb6" "d\xc3\xa9-N\xc3\xa4m\xc3\xa9", "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\xe3\x81\xae\xe5\x90\x8d\xe5\x89\x8d\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e",
        "A\x01" "B\x7f" "C", "evil\xe2\x80\xae" "name", "bad\xff" "byte\xc0\xaf", "   ", "x\xe2\x80\xa8y\xc2\x85z",
        "\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80\xf0\x9f\x98\x80",
        "ABCDEFGHIJKLMNOPQRSTUVW\xf0\x9f\x98\x80", "Bob\xcc\x81" "Bob\xcc\x81" "Bob\xcc\x81" "Bob\xcc\x81" "Bob\xcc\x81" "Bob\xcc\x81"};
    Soak alice, bob;
    soak_start(&alice, "Alice", 0xA11CE, server, 0);
    if (!alice.p.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        char sent[200], own[200], seen[200], self[200];
        hex_of(names[i], sent, sizeof sent);
        soak_start(&bob, names[i], 0xB0B00u + i, server, 0);
        coop_sess_command(bob.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
        const int joined = WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob.p, 2), 20000);
        CHECK(joined, "name %u: Bob joined (%s)", i, view_of(&bob.p).status);
        if (joined) {
            coop_sleep_ms(300);   // (the roster repeats: the name the relay's roster carries has arrived on both)
            const CoopView va = view_of(&alice.p), vb = view_of(&bob.p);
            hex_of(vb.name, own, sizeof own), hex_of(va.member[1].name, seen, sizeof seen), hex_of(vb.member[1].name, self, sizeof self);
            const int same = !strcmp(vb.name, va.member[1].name) && !strcmp(vb.name, vb.member[1].name);
            printf("soak-name %u sent=%s own=%s alice_sees=%s bob_roster=%s %s text=\"%s\"\n", i, sent, own, seen, self, same ? "same" : "DIFFERENT", vb.name);
            // (an empty name is the process layer's to fill with Player-xxxx, coop_configure: at the session layer the relay says "Player" and the
            // session its own empty one; printed, not checked)
            CHECK(same || i == 0, "name %u: the player's own name, the other player's roster and the player's roster line are one name (sent %s, own %s, seen %s, roster %s)", i,
                  sent, own, seen, self);
            CHECK(i == 0 || (strlen(vb.name) <= COOP_NAME_MAX && vb.name[0]), "name %u: between 1 and %d bytes (%zu)", i, COOP_NAME_MAX, strlen(vb.name));
        }
        player_end(&bob.p);
        CHECK(WAIT_FOR(in_room(&alice.p, 1), 20000), "name %u: Alice sees Bob go", i);
    }
    player_end(&alice.p);
    log_drain();
}

// The relay's limit on open rooms for one network (the script's --rooms-per-network): the second room is refused, and the player is
// told that rooms, not joins, are the limit. (A room stays on the relay for 10 minutes after its last player left.)
static void scenario_roomlimit(const char *server) {
    Soak alice, bob;
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    soak_start(&bob, "Bob", 0xB0B, server, 0);
    if (!alice.p.sess || !bob.p.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, "");
    CHECK(wait_made(&alice.p, 20000), "the first room is made (%s)", view_of(&alice.p).status);
    char code[COOP_SECRET_TEXT + 1];
    snprintf(code, sizeof code, "%s", view_of(&alice.p).code);
    coop_sess_command(bob.p.sess, COOP_CMD_JOIN, code);
    CHECK(WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob.p, 2), 20000), "Bob joined it, so the relay keeps it after they leave");
    coop_sess_command(bob.p.sess, COOP_CMD_LEAVE, "");
    coop_sess_command(alice.p.sess, COOP_CMD_LEAVE, "");
    CHECK(WAIT_FOR(view_of(&bob.p).state == COOP_LEFT && view_of(&alice.p).state == COOP_LEFT, 10000), "both left");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, "");
    CHECK(!wait_made(&alice.p, g_retry ? 6000 : 20000), "a second room is refused");
    const CoopView v = view_of(&alice.p);
    printf("soak-roomlimit retry=%d state=%d status=\"%s\"\n", g_retry, v.state, v.status);
    CHECK(strstr(v.status, "rooms") && !strstr(v.status, "joins"),
          "the player is told the limit is on rooms, not on joins, and that a minute does not help (state %d: \"%s\")", v.state, v.status);
    player_end(&bob.p);
    player_end(&alice.p);
    log_drain();
}

// The relay is killed and started again with a full room: the maker and M other sessions, all on one address as eight games behind one
// router are, with the relay's own limits for it (a join budget of 20 and one every 3 s). With retry the maker makes the room again
// and the others wait for it; the time until all are back in it is what a player sees. Counts the sessions the relay refused for the
// network's joins (their wait is a minute).
static void scenario_restartn(const char *server, int cycles, int every, int members) {
    Soak alice, *m = calloc((size_t)members, sizeof *m);
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    if (!alice.p.sess || !m) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    for (int k = 0; k < members; k++) {
        soak_start(&m[k], "Bob", 0xD0000u + (uint64_t)k, server, g_retry);
        coop_sess_command(m[k].p.sess, COOP_CMD_JOIN, ROOM_SECRET);
        coop_sleep_ms(400);   // (a join a time: the budget of 20 is for a start, not for what a restart adds)
    }
    CHECK(WAIT_FOR(in_room(&alice.p, 1 + members), 60000), "%d joiners are in Alice's room (%d members)", members, view_of(&alice.p).n);
    print_metrics("start", 0);
    int failed = 0;
    for (int i = 1; i <= cycles && !too_many_failed(failed); i++) {
        const int before = fails;
        unsigned rb[COOP_MAX_MEMBERS] = {0};
        const unsigned ra = LD(alice.p.saw_reconnect);
        for (int k = 0; k < members; k++) rb[k] = LD(m[k].p.saw_reconnect);
        printf("coop-session-test: restart the relay now\n");
        fflush(stdout);
        char line[64] = "";
        if (!fgets(line, sizeof line, stdin) || strncmp(line, "restarted", 9)) {
            CHECK(0, "the driver did not restart the relay (got \"%s\")", line);
            break;
        }
        const uint64_t t0 = coop_now_ms();
        unsigned first_ms = 0, half_ms = 0, all_ms = 0;
        int back = 0, done = 0;
        while (coop_now_ms() - t0 < 600000) {   // (a session counts once it noticed the restart and is in the room again)
            back = LD(alice.p.saw_reconnect) > ra && in_room(&alice.p, 1 + members);
            int n_back = 0;
            for (int k = 0; k < members; k++) n_back += LD(m[k].p.saw_reconnect) > rb[k] && in_room(&m[k].p, 1 + members);
            if (n_back && !first_ms) first_ms = ms_since(t0);
            if (n_back * 2 >= members && !half_ms) half_ms = ms_since(t0);
            if (back && n_back == members) {
                all_ms = ms_since(t0), done = 1;
                break;
            }
            coop_sleep_ms(50);
        }
        CHECK(done, "restart %d: all %d sessions are back in one room within 10 minutes (Alice %d members, state %d %s)", i, members + 1, view_of(&alice.p).n,
              view_of(&alice.p).state, view_of(&alice.p).status);
        unsigned limited = 0;
        coop_lock(&log_lock);
        for (const char *p = log_text; p && (p = strstr(p, "too many joins from this network")); p += 10) limited++;
        coop_unlock(&log_lock);
        printf("soak-cycle %d kind=restart-%d first_ms=%u half_ms=%u all_ms=%u refused_for_joins=%u ok=%d\n", i, members + 1, first_ms, half_ms, all_ms, limited,
               fails == before);
        failed += fails != before;
        log_drain();
        if (i % every == 0) print_metrics("cycle", i);
    }
    for (int k = 0; k < members; k++) player_end(&m[k].p);
    player_end(&alice.p);
    free(m);
    log_drain();
    print_metrics("end", cycles);
    printf("soak-end restartn failed_cycles=%d\n", failed);
}

// Members that end without a goodbye: batches of M joiners fill the room, then all vanish at once (no LEAVE, no BYE). The relay
// shows them away after 8 s and drops them after 15 s; Alice must see the room empty again, and the next batch must be able to join.
static void scenario_vanish(const char *server, int batches, int every, int members) {
    Soak alice, *m = calloc((size_t)members, sizeof *m);
    soak_start(&alice, "Alice", 0xA11CE, server, g_retry);
    if (!alice.p.sess || !m) FAIL_RET("a session did not start");
    coop_sess_command(alice.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice.p).state == COOP_JOINED, 30000), "Alice made the room (%s)", view_of(&alice.p).status);
    print_metrics("start", 0);
    int failed = 0;
    for (int b = 1; b <= batches && !too_many_failed(failed); b++) {
        const int before = fails;
        uint64_t t0 = coop_now_ms();
        for (int k = 0; k < members; k++) {
            soak_start(&m[k], "Bob", 0xC0000u + (uint64_t)b * 16 + (uint64_t)k, server, 0);
            coop_sess_command(m[k].p.sess, COOP_CMD_JOIN, ROOM_SECRET);
        }
        int all = WAIT_FOR(in_room(&alice.p, 1 + members), 60000);
        CHECK(all, "batch %d: %d joiners are in Alice's roster (%d members; status %s)", b, members, view_of(&alice.p).n, view_of(&alice.p).status);
        unsigned full_ms = ms_since(t0);
        CoopView va = view_of(&alice.p);
        char ids[64] = "";
        for (int k = 0; k < va.n && k < COOP_MAX_MEMBERS; k++) snprintf(ids + strlen(ids), sizeof ids - strlen(ids), "%d%s", va.member[k].id, k + 1 < va.n ? "," : "");
        for (int k = 0; k < members; k++) player_vanish(&m[k].p);
        t0 = coop_now_ms();
        int away = WAIT_FOR((va = view_of(&alice.p), va.member[1].away), 20000);
        unsigned away_ms = ms_since(t0);
        int gone = WAIT_FOR(in_room(&alice.p, 1), 60000);
        unsigned gone_ms = ms_since(t0);
        CHECK(away && gone, "batch %d: the relay showed the vanished away (%d) and then dropped them (%d, Alice sees %d members)", b, away, gone,
              view_of(&alice.p).n);
        printf("soak-cycle %d kind=vanish ids=%s full_ms=%u away_ms=%u gone_ms=%u ok=%d\n", b, ids, full_ms, away_ms, gone_ms, fails == before);
        failed += fails != before;
        log_drain();
        if (b % every == 0) print_metrics("cycle", b);
    }
    // the maker's own game ends without a goodbye while Bob stays: its new game makes the room again under the same secret
    Soak bob2, alice2;
    soak_start(&bob2, "Bob", 0xB0B, server, g_retry);
    coop_sess_command(bob2.p.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice.p, 2) && in_room(&bob2.p, 2), 30000), "the maker case: Bob joined");
    player_vanish(&alice.p);
    CHECK(WAIT_FOR(in_room(&bob2.p, 1), 60000), "the maker case: the relay dropped the vanished maker (Bob sees %d members, maker %d)", view_of(&bob2.p).n, view_of(&bob2.p).maker);
    soak_start(&alice2, "Alice", 0xA11CF, server, g_retry);
    coop_sess_command(alice2.p.sess, COOP_CMD_CREATE, ROOM_SECRET);
    int again = WAIT_FOR(in_room(&alice2.p, 2) && in_room(&bob2.p, 2), 60000);
    CHECK(again, "the maker case: the maker's new game is in Bob's room again (state %d %s)", view_of(&alice2.p).state, view_of(&alice2.p).status);
    CoopView v2 = view_of(&alice2.p), vb = view_of(&bob2.p);
    const int removal_taken = again ? coop_sess_remove(alice2.p.sess, vb.self) : -1;
    printf("soak-maker-case new_game_in_room=%d made=%d relay_maker_seen_by_bob=%d relay_maker_seen_by_new_alice=%d removal_taken=%d\n", again, v2.made,
           vb.maker, v2.maker, removal_taken);
    // The relay marks no maker now (the old one's mark went with its member) and ignores a KICK from anyone else: the removal says so
    // instead of reporting that it was taken, and shows the player why
    CHECK(again && !v2.made && !v2.maker && !vb.maker, "the maker case: the room has no maker at the relay now (new game made %d, maker seen %d and %d)", v2.made, v2.maker, vb.maker);
    CHECK(!removal_taken, "the maker case: the new game's removal of Bob is refused here, not reported as taken (%d)", removal_taken);
    CHECK(WAIT_FOR(strstr(view_of(&alice2.p).status, "maker") && strstr(view_of(&alice2.p).status, "new room"), 3000),
          "the maker case: the status says the relay has no maker and a new room is needed (\"%s\")", view_of(&alice2.p).status);
    coop_sleep_ms(500);
    CHECK(in_room(&bob2.p, 2) && in_room(&alice2.p, 2), "the maker case: and Bob is still in the room (%d members)", view_of(&alice2.p).n);
    player_end(&bob2.p);
    player_end(&alice2.p);
    free(m);
    log_drain();
    print_metrics("end", batches);
    printf("soak-end vanish failed_cycles=%d\n", failed);
}

// ---- host/coop_relay.c as a process: the hosted relay of one room, for the driver to kill, restart and read

static volatile sig_atomic_t g_dump, g_stop;
static void on_usr1(int sig) { (void)sig; g_dump = 1; }
static void on_term(int sig) { (void)sig; g_stop = 1; }

static void relay_dump(CoopRelay *r) {
    static const char *const names[] = {"rx", "malformed", "bad_tag", "no_member", "wrong_addr", "rate_limited", "challenges", "joins", "rejoins",
        "leaves", "drops", "forwarded", "rooms_made", "kicks", "egress_limited", "repeats", "join_charges", "stun", "stun_small", "replies_limited"};
    unsigned used = 0, live = 0, networks = 0, failed = 0;
    for (unsigned i = 1; i <= COOP_MAX_MEMBERS; i++) used += r->members[i].used, live += r->members[i].used && r->members[i].live;
    for (unsigned i = 0; i < RELAY_NET_SLOTS; i++) networks += r->networks[i].state == 1;
    for (unsigned i = 0; i < RELAY_HISTORY; i++) failed += r->failed[i].reason != 0;
    printf("relay-stat {\"rooms\": %d, \"members_total\": %u, \"members_live\": %u, \"networks\": %u, \"failed\": %u, \"banned\": %u, \"sessions\": %u, \"stats\": {",
           r->room != 0, used, live, networks, failed, r->banned_count, r->session_count);
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) printf("%s\"%s\": %llu", i ? ", " : "", names[i], (unsigned long long)r->stats[i]);
    printf("}}\n");
    fflush(stdout);
}

static int serve_soak(unsigned port) {
    CoopRelay *r = calloc(1, sizeof *r);
    if (!r) return 1;
    relay_init(r, (double)coop_now_ns() / 1e9);
    uint8_t key[32];
    coop_room_keys(ROOM_SECRET, r->locator, key);
    r->maker = 0xA11CE;   // (the same maker as the fixture's Alice; its first CREATE names the socket the room's maker uses)
    const char *rate = getenv("SOAK_JOIN_RATE");
    if (rate) r->limits.join_rate = atof(rate), r->limits.join_burst = atof(getenv("SOAK_JOIN_BURST") ? getenv("SOAK_JOIN_BURST") : rate);
    if (!coop_random(r->cookie_key, sizeof r->cookie_key) || !(r->socket = coop_udp_open((uint16_t)port))) {
        free(r);
        return 1;
    }
    r->emit = relay_udp_emit;
    log_echo = 1;
    signal(SIGUSR1, on_usr1);
    signal(SIGTERM, on_term);
    printf("listening %u\n", (unsigned)coop_udp_port(r->socket));
    fflush(stdout);
    while (!g_stop) {
        uint8_t bytes[COOP_MAX_DGRAM];
        CoopAddr addr;
        int n = coop_udp_recv(r->socket, bytes, sizeof bytes, &addr, 20);
        double now = (double)coop_now_ns() / 1e9;
        if (n > 0) {
            CoopHdr h;
            const uint8_t *p;
            CoopConnect c;
            if (!r->maker_addr.port && coop_dgram_parse(bytes, (size_t)n, &h, &p) && h.type == COOP_T_CONNECT && coop_connect_parse(p, h.len, &c) &&
                c.client_id == r->maker && c.intent == COOP_INTENT_CREATE)
                r->maker_addr = addr;
            relay_handle(r, bytes, (size_t)n, &addr, now);
        }
        relay_tick(r, now);
        if (g_dump) g_dump = 0, relay_dump(r);
        log_drain();   // (the fixture keeps every log line in memory: not the relay's growth)
    }
    coop_udp_close(r->socket);   // (SIGTERM: a normal exit, so that LeakSanitizer reads the relay's heap)
    free(r);
    return 0;
}

int main(int argc, char **argv) {
    const char *scenario = NULL, *server = NULL;
    int cycles = 100, every = 25, members = 7;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--serve-soak") && i + 1 < argc) {
            coop_lock_init(&log_lock);
            setvbuf(stdout, NULL, _IOLBF, 0);
            return serve_soak((unsigned)atoi(argv[i + 1]));
        } else if (!strcmp(argv[i], "--soak") && i + 1 < argc) scenario = argv[++i];
        else if (!strcmp(argv[i], "--server") && i + 1 < argc) server = argv[++i];
        else if (!strcmp(argv[i], "--cycles") && i + 1 < argc) cycles = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--every") && i + 1 < argc) every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--members") && i + 1 < argc) members = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--retry") && i + 1 < argc) g_retry = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--skew") && i + 1 < argc) g_skew_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--max-back") && i + 1 < argc) g_max_back_ms = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--window") && i + 1 < argc) g_window_s = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--direct") && i + 1 < argc) g_direct = !strcmp(argv[i + 1], "on") ? 2 : 1, i++;
        else if (!strcmp(argv[i], "--ports") && i + 1 < argc) g_ports = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--real-timing")) g_real_timing = 1;
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) g_log_file = fopen(argv[++i], "w");
        else return session_fixture_main(argc, argv);
    }
    if (!scenario || !server || cycles < 1 || every < 1 || members < 1 || members > COOP_MAX_MEMBERS - 1) {
        fprintf(stderr, "usage: %s --soak cycle|newroom|restart|vanish|gone --server HOST:PORT --cycles N [--every K] [--log FILE] [--real-timing] [--retry 0|1] "
                "[--members M] [--skew MS] [--max-back MS] [--window S] | --serve-soak PORT\n", argv[0]);
        return 2;
    }
    coop_lock_init(&log_lock);
    setvbuf(stdout, NULL, _IOLBF, 0);
    thread_join(thread_new(no_work, NULL));
    print_metrics("baseline", 0);
    const Metrics base = metrics();
    if (!strcmp(scenario, "cycle")) scenario_cycle(server, cycles, every);
    else if (!strcmp(scenario, "newroom")) scenario_newroom(server, cycles, every);
    else if (!strcmp(scenario, "roomlimit")) scenario_roomlimit(server);
    else if (!strcmp(scenario, "names")) scenario_names(server);
    else if (!strcmp(scenario, "restart")) scenario_restart(server, cycles, every);
    else if (!strcmp(scenario, "restartn")) scenario_restartn(server, cycles, every, members);
    else if (!strcmp(scenario, "vanish")) scenario_vanish(server, cycles, every, members);
    else if (!strcmp(scenario, "gone")) scenario_gone(server);
    else if (!strcmp(scenario, "nomaker")) scenario_nomaker(server);
    else {
        fprintf(stderr, "unknown scenario %s\n", scenario);
        return 2;
    }
    Metrics end = metrics();
    CHECK(end.threads == base.threads && end.fds == base.fds && end.sockets == base.sockets,
          "everything ended: threads %d -> %d, files %d -> %d, sockets %d -> %d", base.threads, end.threads, base.fds, end.fds, base.sockets, end.sockets);
    if (g_log_file) fclose(g_log_file);
    printf("coop-session-test: %s\n", fails ? "FAILED" : "passed");
    return fails != 0;
}
