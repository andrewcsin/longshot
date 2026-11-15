// co-op's direct paths in sessions: host/coop.c with the path layer (host/coop_path.c) and an ICE backend, through
// scripts/coop_relay.py, without the game: compiled by tests/test_coop_direct.py with host/coop_proto.c, Monocypher and
// tests/coop_ice_fake.c (and, for --real, host/coop_ice_juice.c and third_party/libjuice), one mode per process.
//
//   coop_direct_test --off --relay HOST:PORT
//       The setting off, or on with no backend: no agent is made, no PATH message sent, no thread added, whoever accepts
//       whom; messages go through the relay as before.
//   coop_direct_test --fake --relay HOST:PORT [--drop N]
//       Three sessions with the fake backend (tests/coop_ice_fake.h) whose wire the test controls: nothing before anyone is
//       accepted; a HELLO to a player that did not accept is refused; both accepted: a pair comes up, found with real
//       datagrams and the STUN server the session passes (the relay's address), proved by a PROBE and its ECHO, and the log
//       says so; game messages stay on the relay in probe mode; the wire blocked: the pair is lost within the silence time,
//       tried again with growing waits and found again when the wire opens; consent withdrawn closes the agent; a member
//       that joins again is a new session and is not accepted until it is; hostile datagrams on a pair (a message in another
//       member's name, a changed one, another room's, a repeat, a flood) are refused and counted. --drop N: each session
//       throws away N % of the datagrams it receives from the relay (the PATH messages are among them).
//   coop_direct_test --real --ports N --relay HOST:PORT            (built with libjuice)
//       Two sessions with libjuice over loopback and a STUN server of this file: a pair comes up, the STUN server was
//       asked once for each agent, game messages stay on the relay, and leaving closes every agent, thread and socket.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "coop_net.h"   // (first: winsock2.h before windows.h)

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <dirent.h>
#endif

#include "coop.h"
#include "coop_ice.h"
#include "coop_ice_fake.h"
#include "coop_path.h"
#include "coop_proto.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL coop_direct: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); fflush(stderr); } } while (0)
#define FAIL_RET(...) do { CHECK(0, __VA_ARGS__); return; } while (0)
#define WAIT_FOR(cond, ms) ({ uint64_t t_ = coop_now_ms() + (ms); int ok_; while (!(ok_ = (cond)) && coop_now_ms() < t_) coop_sleep_ms(10); ok_; })
#define ROSTER_WAIT_MS 40000
#define DIRECT_WAIT_MS 60000
#define GET(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)   // (what the session's thread and the test's both touch)
#define PUT(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)

static const char ROOM_SECRET[] = "H7K3WMBCDFGH234567";

// ---- what host/coop.c calls of the game: the log and longshot_options.ini (none here)

static CoopLock log_lock;
static char *log_text;
static size_t log_len, log_cap;
static int log_echo;

void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof line) n = (int)sizeof line - 1;
    coop_lock(&log_lock);
    if (log_len + (size_t)n + 2 > log_cap) {
        size_t cap = log_cap ? log_cap * 2 : 1 << 16;
        while (cap < log_len + (size_t)n + 2) cap *= 2;
        char *grown = realloc(log_text, cap);
        if (!grown) abort();
        log_text = grown, log_cap = cap;
    }
    memcpy(log_text + log_len, line, (size_t)n);
    log_len += (size_t)n;
    log_text[log_len++] = '\n';
    log_text[log_len] = 0;
    if (log_echo) printf("%s\n", line), fflush(stdout);
    coop_unlock(&log_lock);
}
void hos_log_flush(void) { fflush(stdout); }
static int log_count(const char *text) {
    int n = 0;
    coop_lock(&log_lock);
    for (const char *p = log_text; p && (p = strstr(p, text)); p += strlen(text)) n++;
    coop_unlock(&log_lock);
    return n;
}
int hos_ini_text(const char *key, char *out, size_t size) {
    (void)key, (void)out, (void)size;
    return 0;
}
int hos_ini_option(const char *key, int otherwise) {
    (void)key;
    return otherwise;
}

// ---- players

typedef struct {
    const char *name;
    CoopSess *sess;
    CoopThread thread;
    int stop;
    unsigned got, dups, wrong;
    uint32_t seen[2048 / 32];
    int expect_from;
    unsigned label;
    CoopParams cp;   // as the session was made, for setting changes
} Player;

static void player_loop(void *arg) {
    Player *p = arg;
    while (!GET(p->stop)) coop_sess_step(p->sess);
}

static void on_test_message(int from, const uint8_t *bytes, size_t n, void *user) {
    Player *p = user;
    uint32_t seq;
    if (n != 9 || memcmp(bytes, "probe", 4) || !coop_u32_parse(bytes + 5, 4, &seq) || seq >= 2048) return;
    const int expect = GET(p->expect_from);
    if (expect && from != expect) __atomic_add_fetch(&p->wrong, 1, __ATOMIC_RELAXED);
    const uint32_t bit = 1u << (seq % 32);
    if (p->seen[seq / 32] & bit) __atomic_add_fetch(&p->dups, 1, __ATOMIC_RELAXED);
    p->seen[seq / 32] |= bit;
    __atomic_add_fetch(&p->got, 1, __ATOMIC_RELAXED);
}

static const CoopIceOps *g_ice;      // the backend of the mode
static const char *g_stun;           // the STUN server given to the sessions (NULL: the relay's)
static int g_loopback = 1;
static unsigned g_ports;             // --real: the first local port of the agents' range, 16 apart per player (--ports)

static void player_start(Player *p, const char *name, uint64_t cid, const char *server, unsigned drop, unsigned label, int direct) {
    CoopParams cp = {.tag = name, .server = server, .name = name, .client_id = cid, .on = 1, .drop_pct = drop, .retry = 1, .ping_ms = 200,
                     .silence_ms = 1500, .burst_gap_ms = 100, .backoff_first_ms = 150, .backoff_max_ms = 500, .path_ops = &coop_path_ops, .stun = g_stun};
    if (direct) {
        cp.path = (CoopPathParams){.mode = COOP_DIRECT_PROBE, .ice = g_ice, .loopback = g_loopback, .hello_ms = 100, .cand_ms = 200, .give_up_ms = 4000,
                                   .silence_ms = 2000, .probe_ms = 500, .wait_ms = 400};
        cp.path.cfg.port_first = (uint16_t)(g_ports ? g_ports + label * 16 : label);   // the fake's label; libjuice's first port
        cp.path.cfg.port_count = g_ports ? 10 : 0;
    }
    memset(p, 0, sizeof *p);
    p->name = name, p->label = label, p->cp = cp;
    p->sess = coop_sess_new(&cp);
    if (!p->sess) return;
    coop_sess_on_message(p->sess, COOP_K_TEST, on_test_message, p);
    if (!coop_thread_start(&p->thread, player_loop, p)) p->sess = NULL;
}

static void player_end(Player *p) {
    if (!p->sess) return;
    coop_sess_stop(p->sess);
    coop_sess_wait_off(p->sess, 1000);
    PUT(p->stop, 1);
    coop_thread_join(&p->thread, 5000);
    coop_sess_free(p->sess);
    p->sess = NULL;
}

// coop_direct switched on (probe) or off in a running session, as the settings page would
static void player_direct(Player *p, int mode) {
    p->cp.path.mode = mode;
    coop_sess_configure(p->sess, &p->cp);
}

static CoopView view_of(Player *p) {
    CoopView v;
    coop_sess_view(p->sess, &v);
    return v;
}
static int in_room(Player *p, int members) {
    CoopView v = view_of(p);
    return v.state == COOP_JOINED && v.n == members;
}
static int member_id(Player *of, Player *who) { return view_of(who).self; (void)of; }
static void give_consent(Player *p, unsigned mask) {
    CoopView v = view_of(p);
    coop_sess_accept_members(p->sess, &v, mask);
}
static CoopPathInfo info(Player *p, int member) {
    CoopPathInfo i;
    memset(&i, 0, sizeof i);
    coop_sess_path_info(p->sess, member, &i);
    return i;
}
static int is_direct(Player *a, int ma, Player *b, int mb) { return info(a, ma).state == COOP_PATH_DIRECT && info(b, mb).state == COOP_PATH_DIRECT; }
static int is_wait(Player *a, int ma, Player *b, int mb) { return info(a, ma).state == COOP_PATH_WAIT && info(b, mb).state == COOP_PATH_WAIT; }

// n numbered messages a to b, 15 ms apart, then what b got of them
static unsigned send_messages(Player *a, Player *b, int to, int n, uint32_t first) {
    const unsigned before = GET(b->got);
    for (int i = 0; i < n; i++) {
        uint8_t m[9];
        memcpy(m, "probe", 5);
        coop_u32_pack(m + 5, 4, first + (uint32_t)i);
        m[4] = 0;
        coop_sess_send(a->sess, to, COOP_K_TEST, m, sizeof m);
        coop_sleep_ms(15);
    }
    coop_sleep_ms(300);
    return GET(b->got) - before;
}
// messages both ways, and what the pair carried while they went: in probe mode nothing of them
static void exchange(Player *a, Player *b, unsigned drop, const char *what, uint32_t *first, unsigned max_direct) {
    const int ida = view_of(a).self, idb = view_of(b).self;
    PUT(a->expect_from, idb), PUT(b->expect_from, ida);
    const unsigned rx_a = info(a, idb).rx_direct, rx_b = info(b, ida).rx_direct;
    const unsigned min = drop ? 20 : 37;
    const unsigned ab = send_messages(a, b, 0, 40, *first);
    *first += 40;
    const unsigned ba = send_messages(b, a, ida, 40, *first);
    *first += 40;
    CHECK(ab >= min && ba >= min, "%s: messages reached the other side: %u and %u of 40 (at least %u)", what, ab, ba, min);
    CHECK(!GET(a->dups) && !GET(b->dups) && !GET(a->wrong) && !GET(b->wrong), "%s: none twice, none from the wrong member", what);
    const unsigned da = info(a, idb).rx_direct - rx_a, db = info(b, ida).rx_direct - rx_b;
    CHECK(da <= max_direct && db <= max_direct, "%s: game messages stayed on the relay (the pair carried %u and %u datagrams, at most %u: probes)", what, da, db, max_direct);
}

static uint16_t relay_port(const char *server) {
    const char *colon = strrchr(server, ':');
    return colon ? (uint16_t)atoi(colon + 1) : 0;
}

#ifdef __linux__
static int count_entries(const char *path) {
    DIR *d = opendir(path);
    int n = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) n += e->d_name[0] != '.';
    if (d) closedir(d);
    return n;
}
#endif

// ---- --off

static void check_off(const char *server) {
    printf("coop-direct-test: the setting off, and on with no backend\n");
    fake_reset();
    Player alice, bob;
    g_ice = &coop_ice_fake;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 101, 0);   // direct off: the default
    g_ice = NULL;
    player_start(&bob, "Bob", 0xB0B, server, 0, 102, 1);        // on, with no backend in this build
    if (!alice.sess || !bob.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "both are in it");
#ifdef __linux__
    const int threads = count_entries("/proc/self/task");
#endif
    give_consent(&alice, 1u << view_of(&bob).self);
    give_consent(&bob, 1u << view_of(&alice).self);
    coop_sleep_ms(3000);
    CHECK(!coop_sess_on_message(alice.sess, COOP_K_PATH, on_test_message, &alice) && !coop_sess_send(alice.sess, 0, COOP_K_PATH, "x", 1),
          "no game handler can take the PATH kind, and no game can send one");
    CoopPathInfo i = info(&alice, 2);
    CHECK(!coop_sess_path_info(alice.sess, 2, &i) && !coop_sess_path_info(bob.sess, 1, &i), "no paths object exists when the setting is off, or there is no backend");
    CHECK(fake_stats().opened == 0, "no agent was made");
#ifdef __linux__
    CHECK(count_entries("/proc/self/task") == threads, "and no thread was added (%d, was %d)", count_entries("/proc/self/task"), threads);
#endif
    CHECK(log_count("coop[Bob]: direct paths are not available in this build") == 1, "a session that is on with no backend says so once");
    uint32_t first = 0;
    PUT(bob.expect_from, 1), PUT(alice.expect_from, 2);
    CHECK(send_messages(&alice, &bob, 0, 40, first) >= 37 && send_messages(&bob, &alice, 1, 40, first + 40) >= 37, "messages go through the relay as before");
    player_end(&bob);
    player_end(&alice);
}

// ---- --fake

// a frame of the pair as the session sent it: the header's room, the sender's session and counter, to make others like it
typedef struct { uint8_t bytes[COOP_MAX_DGRAM]; size_t n; CoopHdr h; uint64_t session; uint32_t counter; } Frame;

static int last_frame(unsigned from, Frame *f) {
    f->n = fake_last_frame(from, f->bytes, sizeof f->bytes);
    const uint8_t *payload;
    return f->n && coop_dgram_parse(f->bytes, f->n, &f->h, &payload) && coop_envelope_peek(payload, f->h.len, &f->session, &f->counter);
}

static size_t make_frame(uint8_t *out, const Frame *base, int type, int room_off, int src, int dst, uint32_t counter, uint32_t seq, int flip) {
    uint8_t locator[COOP_KEY_LEN], key[COOP_MSG_KEY_LEN], payload[COOP_MAX_PAYLOAD], m[9] = {'p', 'r', 'o', 'b', 'e', 0};
    coop_room_keys(ROOM_SECRET, locator, key);
    coop_u32_pack(m + 5, 4, seq);
    const size_t k = coop_seal(payload, sizeof payload, key, (uint8_t)src, (uint8_t)dst, base->session, counter, COOP_K_TEST, m, sizeof m);
    if (flip) payload[k - 1] ^= 1;
    CoopHdr h = {.ver = COOP_PROTO, .type = (uint8_t)type, .room = base->h.room + (uint32_t)room_off, .src = (uint8_t)src, .dst = (uint8_t)dst, .seq = 99};
    return coop_dgram_pack(out, COOP_MAX_DGRAM, &h, payload, k, locator);
}

static void check_fake(const char *server, unsigned drop) {
    printf("coop-direct-test: three sessions, the fake backend, %u%% of the datagrams from the relay dropped\n", drop);
    fake_reset();
    g_ice = &coop_ice_fake;
    Player alice, bob, carol;
    player_start(&alice, "Alice", 0xA11CE, server, drop, 101, 1);
    player_start(&bob, "Bob", 0xB0B, server, drop, 102, 1);
    player_start(&carol, "Carol", 0xCA201, server, drop, 103, 1);
    if (!alice.sess || !bob.sess || !carol.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "Bob is in the room (member 2)");
    coop_sess_command(carol.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 3) && in_room(&bob, 3) && in_room(&carol, 3), ROSTER_WAIT_MS), "all three are in the room");
    const int a = view_of(&alice).self, b = view_of(&bob).self, c = view_of(&carol).self;
    CHECK(a == 1 && b == 2 && c == 3, "as members 1, 2 and 3 (%d %d %d)", a, b, c);
    uint32_t first = 0;

    // nobody accepted anyone: nothing is sent, nothing opened
    coop_sleep_ms(2500);
    FakeStats fs = fake_stats();
    CHECK(fs.opened == 0 && info(&alice, b).tx_path == 0 && info(&bob, a).tx_path == 0 && info(&carol, a).tx_path == 0 && info(&alice, b).state == COOP_PATH_RELAY,
          "before anyone accepted anyone no PATH message was sent and no agent opened (%u agents, %u sent)", fs.opened, info(&alice, b).tx_path);

    // Alice accepts Bob; Bob has not accepted Alice: Alice says HELLO, Bob refuses it, nothing is opened
    give_consent(&alice, 1u << b);
    CHECK(WAIT_FOR(info(&alice, b).tx_path >= 1, 5000), "Alice, who accepted Bob, says HELLO to him");
    CHECK(WAIT_FOR(info(&bob, a).dropped >= 1, drop ? 20000 : 5000), "Bob refuses the HELLO of a player he did not accept (%u refused)", info(&bob, a).dropped);
    coop_sleep_ms(500);
    CHECK(fake_stats().opened == 0 && info(&alice, c).tx_path == 0 && info(&carol, a).rx_path == 0, "nothing opened; Carol, accepted by nobody, was told nothing");

    // Bob accepts Alice: a pair comes up
    give_consent(&bob, 1u << a);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "the pair between Alice and Bob came up (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    CoopPathInfo ia = info(&alice, b), ib = info(&bob, a);
    fs = fake_stats();
    CHECK(fs.opened == 2 && fs.live == 2, "one agent each, no more (%u opened)", fs.opened);
    CHECK(!strcmp(fs.last_cfg.stun_host, "127.0.0.1") && fs.last_cfg.stun_port == relay_port(server), "given the relay's address as the STUN server (%s:%u)", fs.last_cfg.stun_host, fs.last_cfg.stun_port);
    CHECK(!strcmp(ia.pair, "host/host") && !strcmp(ib.pair, "host/host") && ia.direct_ms > 0 && ib.direct_ms > 0, "the pair is host/host, with the time it took (%u ms, %u ms)", ia.direct_ms, ib.direct_ms);
    CHECK(log_count("coop[Alice]: path to member 2: direct (host/host)") == 1 && log_count("coop[Bob]: path to member 1: direct (host/host)") == 1, "the log says so on both sides");
    CHECK(info(&alice, c).state == COOP_PATH_RELAY && info(&carol, a).state == COOP_PATH_RELAY, "Carol's pairs are still the relay");
    CHECK(!log_count("127.0.0.1"), "no address is in the log");
    exchange(&alice, &bob, drop, "with a pair up (probe mode)", &first, 25);

    // the wire is blocked: both sides lose the pair within the silence time and fall back; the relay carries on
    fake_wire_both(101, 102, FAKE_WIRE_BLOCK, 0);
    CHECK(WAIT_FOR(is_wait(&alice, b, &bob, a), 20000), "with the wire blocked both sides lose the pair (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    // (one side's silence timer runs out first and its CLOSE tells the other, which logs that instead)
    CHECK(info(&alice, b).failures >= 1 && info(&bob, a).failures >= 1 && log_count("(the direct path went silent)") >= 1 &&
              log_count("coop[Alice]: path to member 2: no direct path (") >= 1 && log_count("coop[Bob]: path to member 1: no direct path (") >= 1,
          "and say why");
    exchange(&alice, &bob, drop, "with the pair lost", &first, 25);
    CHECK(WAIT_FOR(info(&alice, b).failures >= 2 && info(&bob, a).failures >= 2, 60000), "they try again, and fail again: nothing gets through (%u, %u)", info(&alice, b).failures, info(&bob, a).failures);
    fake_wire_both(101, 102, FAKE_WIRE_OPEN, 0);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "with the wire open again the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);

    // consent withdrawn: Alice's agent is closed at once, Bob's goes when Alice is silent
    const unsigned closed = fake_stats().closed;
    give_consent(&alice, 0);
    CHECK(WAIT_FOR(info(&alice, b).state == COOP_PATH_RELAY && fake_stats().closed > closed, 3000), "Alice withdrew her acceptance: her agent is closed at once and the pair is the relay");
    CHECK(WAIT_FOR(fake_stats().live == 0 && info(&bob, a).state != COOP_PATH_DIRECT, 20000), "Bob's goes when Alice has gone silent (%u agents live)", fake_stats().live);
    give_consent(&alice, 1u << b);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "accepted again, the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);

    // coop_direct switched off in a running session closes every agent; on again, the pair comes back
    player_direct(&alice, COOP_DIRECT_OFF);
    CoopPathInfo gone;
    CHECK(WAIT_FOR(!coop_sess_path_info(alice.sess, b, &gone) && !coop_sess_path_info(alice.sess, c, &gone), 3000), "the setting off: Alice has no paths object");
    CHECK(WAIT_FOR(fake_stats().live == 0, 20000), "and no agent is left open on either side (%u)", fake_stats().live);
    player_direct(&alice, COOP_DIRECT_PROBE);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "the setting on again, the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);

    // another pair beside it: Carol accepts Alice and Alice Carol
    give_consent(&carol, 1u << a);
    give_consent(&alice, (1u << b) | (1u << c));
    CHECK(WAIT_FOR(is_direct(&alice, c, &carol, a) && is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "a second pair, with Carol, beside the first");
    CHECK(fake_stats().live == 4, "four agents live (%u)", fake_stats().live);

    // Bob leaves and joins again: a new session, not accepted until he is again
    const unsigned hellos = info(&alice, b).tx_path;
    coop_sess_command(bob.sess, COOP_CMD_LEAVE, "");
    CHECK(WAIT_FOR(view_of(&bob).state == COOP_LEFT, 5000), "Bob left");
    CHECK(WAIT_FOR(fake_stats().live == 2 || info(&alice, b).state != COOP_PATH_DIRECT, 20000), "Bob's agents are closed");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&bob, 3) && in_room(&alice, 3), ROSTER_WAIT_MS), "Bob is back");
    coop_sleep_ms(2500);
    CHECK(info(&alice, view_of(&bob).self).state == COOP_PATH_RELAY && info(&alice, view_of(&bob).self).tx_path == hellos, "his new session is not accepted: no HELLO, the relay (%u sent, was %u)", info(&alice, view_of(&bob).self).tx_path, hellos);
    CHECK(fake_stats().live == 2, "only the pair with Carol is left (%u)", fake_stats().live);
    CHECK(is_direct(&alice, c, &carol, a), "and it still works");
    give_consent(&alice, (1u << view_of(&bob).self) | (1u << c));
    give_consent(&bob, 1u << a);
    CHECK(WAIT_FOR(is_direct(&alice, view_of(&bob).self, &bob, a), DIRECT_WAIT_MS), "accepted again by both, a pair with the new session comes up");

    // hostile datagrams on the pair between Alice and Bob: what a member of the room can send over a pair
    Frame base;
    CHECK(last_frame(102, &base) && base.h.src == b && base.h.dst == a, "Bob's last datagram over the pair is a message from member 2 to member 1");
    uint8_t d[COOP_MAX_DGRAM];
    const uint32_t ahead = base.counter + 100000;
    PUT(alice.expect_from, 0);
    unsigned got = GET(alice.got);
    size_t n = make_frame(d, &base, COOP_T_DATA, 0, b, a, ahead, 1500, 0);
    CHECK(fake_inject(101, 102, d, n) && WAIT_FOR(GET(alice.got) == got + 1, 3000), "a message of Bob's over his pair, sealed right, is delivered");
    CoopView av = view_of(&alice);
    fake_inject(101, 102, d, n);
    coop_sleep_ms(300);
    CHECK(GET(alice.got) == got + 1 && view_of(&alice).lost > av.lost, "the same datagram again is not: it counts as thrown away");
    av = view_of(&alice);
    got = GET(alice.got);
    Frame as_carol = base;   // sealed right, with Carol's own session from the roster: only that it came over Bob's pair is wrong
    for (int k = 0; k < av.n; k++)
        if (av.member[k].id == c) as_carol.session = av.member[k].session;
    n = make_frame(d, &as_carol, COOP_T_DATA, 0, c, a, ahead + 1, 1501, 0);   // in Carol's name, over Bob's pair
    fake_inject(101, 102, d, n);
    n = make_frame(d, &base, COOP_T_DATA, 0, b, a, ahead + 2, 1502, 1);   // a changed byte
    fake_inject(101, 102, d, n);
    n = make_frame(d, &base, COOP_T_DATA, 1, b, a, ahead + 3, 1503, 0);   // another room's
    fake_inject(101, 102, d, n);
    n = make_frame(d, &base, COOP_T_PING, 0, b, a, ahead + 4, 1504, 0);   // a relay message over a pair
    fake_inject(101, 102, d, n);
    memset(d, 0x5A, 50);
    fake_inject(101, 102, d, 50);                                          // not a co-op datagram
    coop_sleep_ms(500);
    CHECK(GET(alice.got) == got && view_of(&alice).lost >= av.lost + 4, "a message in another member's name, a changed one, another room's, a relay message and garbage over the pair are all refused (%u more thrown away)", view_of(&alice).lost - av.lost);
    CHECK(in_room(&alice, 3), "Alice is still in the room");
    const unsigned limited = info(&alice, view_of(&bob).self).limited;
    memset(d, 0x5A, 100);
    for (int k = 0; k < 20000; k++) fake_inject(101, 102, d, 100);
    coop_sleep_ms(300);
    CHECK(info(&alice, view_of(&bob).self).limited > limited, "a flood over the pair is cut by the member's budget (%u thrown away)", info(&alice, view_of(&bob).self).limited - limited);
    CHECK(in_room(&alice, 3) && info(&alice, view_of(&bob).self).state == COOP_PATH_DIRECT, "and changes nothing else");
    CHECK(!log_count("(127.0.0.1)"), "no address was logged");
    (void)member_id;

    player_end(&carol);
    player_end(&bob);
    player_end(&alice);
    CHECK(WAIT_FOR(fake_stats().live == 0, 5000), "no agent is left open when the sessions end (%u)", fake_stats().live);
}

// ---- --real

#ifdef COOP_TEST_JUICE
typedef struct { CoopUdp *sock; CoopThread thread; volatile int stop; unsigned requests; } Stun;

static void stun_main(void *arg) {
    Stun *s = arg;
    uint8_t buf[256];
    while (!GET(s->stop)) {
        CoopAddr from;
        const int n = coop_udp_recv(s->sock, buf, sizeof buf, &from, 20);
        if (n < 20 || (buf[0] & 0xC0) || buf[4] != 0x21 || buf[5] != 0x12 || buf[6] != 0xA4 || buf[7] != 0x42 || buf[0] != 0 || buf[1] != 1) continue;
        __atomic_add_fetch(&s->requests, 1, __ATOMIC_RELAXED);
        uint8_t r[32];
        memset(r, 0, sizeof r);
        r[1] = 0x01, r[2] = 0, r[3] = 12;                         // Binding success, 12 bytes of attributes
        memcpy(r + 4, buf + 4, 16);                               // the cookie and the transaction id
        r[20] = 0x00, r[21] = 0x20, r[22] = 0, r[23] = 8;         // XOR-MAPPED-ADDRESS
        r[25] = 0x01;                                             // IPv4
        const uint16_t xport = (uint16_t)(from.port ^ 0x2112u);
        r[26] = (uint8_t)(xport >> 8), r[27] = (uint8_t)xport;
        const uint8_t cookie[4] = {0x21, 0x12, 0xA4, 0x42};
        for (int i = 0; i < 4; i++) r[28 + i] = from.ip[12 + i] ^ cookie[i];
        coop_udp_send(s->sock, &from, r, sizeof r);
    }
}

static void check_real(const char *server) {
    printf("coop-direct-test: three sessions, libjuice over loopback; Alice and Bob use a STUN server of this file, Carol the relay's own\n");
    Stun stun;
    memset(&stun, 0, sizeof stun);
    stun.sock = coop_udp_open(0);
    if (!stun.sock || !coop_thread_start(&stun.thread, stun_main, &stun)) FAIL_RET("the STUN server did not start");
    char stun_text[64];
    snprintf(stun_text, sizeof stun_text, "127.0.0.1:%u", coop_udp_port(stun.sock));
    g_stun = stun_text;
    g_ice = &coop_ice_juice;
    if (!g_ports) FAIL_RET("--real needs --ports N (16 UDP ports a player from N)");
    Player alice, bob, carol;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 1, 1);
    player_start(&bob, "Bob", 0xB0B, server, 0, 2, 1);
    g_stun = NULL;   // (Carol: no coop_stun, so the relay the harness runs answers her agents' STUN requests)
    player_start(&carol, "Carol", 0xCA201, server, 0, 3, 1);
    if (!alice.sess || !bob.sess || !carol.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "Bob is in the room (member 2)");
    coop_sess_command(carol.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 3) && in_room(&bob, 3) && in_room(&carol, 3), ROSTER_WAIT_MS), "all three are in it");
#ifdef __linux__
    const int threads = count_entries("/proc/self/task"), files = count_entries("/proc/self/fd");
#endif
    give_consent(&alice, (1u << 2) | (1u << 3));
    give_consent(&bob, (1u << 1) | (1u << 3));
    give_consent(&carol, (1u << 1) | (1u << 2));
    CHECK(WAIT_FOR(is_direct(&alice, 2, &bob, 1) && is_direct(&alice, 3, &carol, 1) && is_direct(&bob, 3, &carol, 2), DIRECT_WAIT_MS),
          "all three pairs came up over libjuice, two agents of a player on one socket (Alice-Bob %d %d, Alice-Carol %d %d, Bob-Carol %d %d)",
          info(&alice, 2).state, info(&bob, 1).state, info(&alice, 3).state, info(&carol, 1).state, info(&bob, 3).state, info(&carol, 2).state);
    CoopPathInfo ia = info(&alice, 2), ib = info(&bob, 1);
    CHECK(!strncmp(ia.pair, "host/", 5) && !strncmp(ib.pair, "host/", 5), "a host pair (%s, %s)", ia.pair, ib.pair);
    CHECK(ia.direct_ms > 0 && ia.direct_ms < 10000 && ib.direct_ms < 10000, "in %u ms and %u ms", ia.direct_ms, ib.direct_ms);
    CHECK(WAIT_FOR(GET(stun.requests) >= 4, 5000), "the STUN server of the setting was asked by the four agents of Alice and Bob (%u requests)", GET(stun.requests));
    uint32_t first = 0;
    exchange(&alice, &bob, 0, "over libjuice (probe mode)", &first, 25);
    exchange(&alice, &carol, 0, "with the third player", &first, 25);
#ifdef __linux__
    CHECK(count_entries("/proc/self/task") > threads && count_entries("/proc/self/fd") > files, "the agents added threads and sockets (%d threads, was %d; %d files, was %d)",
          count_entries("/proc/self/task"), threads, count_entries("/proc/self/fd"), files);
#endif
    coop_sess_command(alice.sess, COOP_CMD_LEAVE, "");
    coop_sess_command(bob.sess, COOP_CMD_LEAVE, "");
    coop_sess_command(carol.sess, COOP_CMD_LEAVE, "");
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_LEFT && view_of(&bob).state == COOP_LEFT && view_of(&carol).state == COOP_LEFT, 5000), "all left");
#ifdef __linux__
    CHECK(WAIT_FOR(count_entries("/proc/self/task") == threads && count_entries("/proc/self/fd") <= files, 5000),
          "leaving closed every agent: no thread or socket is left (%d threads, was %d; %d files, was %d)", count_entries("/proc/self/task"), threads,
          count_entries("/proc/self/fd"), files);
#endif
    player_end(&carol);
    player_end(&bob);
    player_end(&alice);
    PUT(stun.stop, 1);
    coop_thread_join(&stun.thread, 2000);
    coop_udp_close(stun.sock);
}
#endif

int main(int argc, char **argv) {
    coop_lock_init(&log_lock);
    log_echo = getenv("COOP_TEST_VERBOSE") != NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *relay = NULL;
    unsigned drop = 0;
    int off = 0, fake = 0, real = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--off")) off = 1;
        else if (!strcmp(argv[i], "--fake")) fake = 1;
        else if (!strcmp(argv[i], "--real")) real = 1;
        else if (!strcmp(argv[i], "--relay") && i + 1 < argc) relay = argv[++i];
        else if (!strcmp(argv[i], "--drop") && i + 1 < argc) drop = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ports") && i + 1 < argc) g_ports = (unsigned)atoi(argv[++i]);
        else {
            fprintf(stderr, "usage: %s --off | --fake [--drop N] | --real --ports N  --relay HOST:PORT\n", argv[0]);
            return 2;
        }
    }
    if (!relay || (!off && !fake && !real)) {
        fprintf(stderr, "usage: %s --off | --fake [--drop N] | --real --ports N  --relay HOST:PORT\n", argv[0]);
        return 2;
    }
    if (off) check_off(relay);
    if (fake) check_fake(relay, drop);
#ifdef COOP_TEST_JUICE
    if (real) check_real(relay);
#else
    if (real) {
        fprintf(stderr, "this build has no libjuice\n");
        return 2;
    }
#endif
    if (fails && !log_echo) {
        coop_lock(&log_lock);
        printf("--- the sessions' log ---\n%s--- end of the log ---\n", log_text ? log_text : "");
        coop_unlock(&log_lock);
    }
    printf("coop-direct-test: %s\n", fails ? "FAILED" : "passed");
    return fails != 0;
}
