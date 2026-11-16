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
//   coop_direct_test --on --relay HOST:PORT [--drop N]
//       Four sessions with the fake backend, coop_direct=on, Alice and Bob accepting each other: before the pair is
//       direct every message goes through the relay (an ALL message as one datagram); once it is, a message goes over the
//       pair and the relay carries none of it, an ALL message goes one copy to each member by the route of each; the wire
//       from Alice to Bob blocked: Bob goes suspect and sends both ways, the copies that arrive twice are path duplicates and
//       not lost datagrams, then both fall back to the relay, a reliable event is not lost; the wire blocked both ways: the
//       relay again within the silence time, with nothing lost and nothing sent over the pair once it is down, the pair
//       found again when the wire opens; the wire opening and closing every 2 s: no agent is made or closed, nothing is
//       delivered twice; 30 % of the pair's datagrams lost: the pair never goes down; consent withdrawn between two steps: the
//       next message goes through the relay and the agent is closed in that step; a flood of good frames over the pair is cut by
//       the member's budget; the path state of every member is in the periodic stats line.
//   coop_direct_test --cpu --relay HOST:PORT
//       Two sessions with a direct pair: the session thread's CPU time with no pair, with an idle pair and with traffic (printed), none a busy loop.
//   coop_direct_test --hosted --relay HOST:PORT
//       The room's relay runs on the maker's PC (the process's own session, HOS_COOP_HOST) and a second session joins it, both on
//       with coop_direct=on and both accepting: the joiner is told so by the maker's HELLO and makes no pair, the maker makes none,
//       and their messages go through that relay. (--relay is not used: the maker's game hosts its own.)
//   coop_direct_test --settings on|probe|maybe|off|unset|tab --relay HOST:PORT
//       The process's own session with HOS_COOP_DIRECT set to that: the line that says what the setting is (on, probe, or that
//       nobody knows it and direct paths stay off; none for off and unset) and what the session in a room says of it. tab: not set,
//       then changed in the room as the Co-op tab's Direct connections row does (coop_set_direct_mode): probe, on, the same again, off;
//       the room is never left, and the call is refused while the environment sets HOS_COOP_DIRECT.
//   coop_direct_test --real --ports N [--on] --relay HOST:PORT     (built with libjuice)
//       Three sessions with libjuice over loopback and a STUN server of this file: a pair comes up, the STUN server was
//       asked once for each agent, game messages stay on the relay (with --on: go over the pairs, ALL messages included), and
//       leaving closes every agent, thread and socket.
//   coop_direct_test --portmap [--on] [--offer 0|1] [--ext-add N] --relay HOST:PORT     (tests/test_coop_portmap_ice.py; HOS_COOP_PORTMAP and its gateway)
//       Two sessions with the fake backend and the router's gateway played by the driver on loopback, which this process talks to in lines
//       ("PHASE name", then it waits for "go"; "PORTS a b" the local ports its agents are bound to): in a room and accepted by nobody, nothing is
//       asked of the router; with the wire held blocked and both accepting, the agents open and the router is asked for each one's port,
//       and a public answer is offered to the other player as a server-reflexive candidate (the fake never sends to it: it is counted);
//       the mappings are renewed, one is asked removed when its player's last agent closes (a withdrawn acceptance) and the other when
//       its pair is lost, new ports are asked for when the pairs come back, and ending the sessions asks every removal. No address in the log.
//   coop_direct_test --portmap --game --relay HOST:PORT
//       The game's own session (coop_init, its coop thread) in a room with a pair being looked for, with the router mapping on: the thread
//       does not end, when co-op is switched off, before the gateway's answer to the mapping's removal has been read.
//   coop_direct_test --portmap --real [--on] --ports N --relay HOST:PORT     (built with libjuice)
//       Three players on libjuice: each one's agents share one socket, so the router is asked once for each player, for the port of that
//       socket, whatever the number of pairs; leaving asks the removal.
//   coop_direct_test --real [--on] --public --ports N --relay HOST:PORT     (built with libjuice)
//       The --real run with a public STUN server of this file in Alice's and Bob's fallback list (CoopPathParams.public_stun), which names a public address no
//       loopback socket has: it is asked, once for each of the two, from the one ICE socket each player's agents share (the port the other STUN server saw),
//       and both take its answer.
//   coop_direct_test --lab alice|bob|carol --dir DIR --ports N --relay HOST:PORT     (built with libjuice; tests/test_coop_ice_nat.py)
//       One player of the NAT lab, in a network namespace of its own: tests/test_coop_ice_nat.py starts three, behind two
//       port-restricted routers and one that picks a new outside port for every destination, with the relay outside all of
//       them. DIR is where they signal each other (a file each).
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
#ifdef _WIN32
#include <mmsystem.h>
#endif
// A thread's CPU time and the stepping rate (--cpu) are read on Linux (/proc/self/task/<id>/stat) and on Windows (GetThreadTimes).
// The process's threads and open files (the leak checks) are counted on Linux only: on a Windows 11 PC WSAStartup adds 6 handles, the
// first UDP socket 2 more that stay after it is closed, and the first getaddrinfo a thread and 20 handles that stay, so no count of
// the process taken before co-op's first use would be equal after it.
#if defined(__linux__) || defined(_WIN32)
#define TEST_THREAD_CPU 1
#endif

#include "coop.h"
#include "coop_ice.h"
#include "coop_ice_fake.h"
#include "coop_path.h"
#include "coop_proto.h"

#ifdef _WIN32
#define setenv(name, value, overwrite) _putenv_s(name, value)   // (the settings run sets the environment the process's session reads)
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL coop_direct: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); fflush(stderr); } } while (0)
#define FAIL_RET(...) do { CHECK(0, __VA_ARGS__); return; } while (0)
#define WAIT_FOR(cond, ms) ({ uint64_t t_ = coop_now_ms() + (ms); int ok_; while (!(ok_ = (cond)) && coop_now_ms() < t_) coop_sleep_ms(10); ok_; })
#define ROSTER_WAIT_MS 40000
#define DIRECT_WAIT_MS 60000
#define GET(x) __atomic_load_n(&(x), __ATOMIC_RELAXED)   // (what the session's thread and the test's both touch)
#define PUT(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)

static const char ROOM_SECRET[] = "H7K3WMBCDFGH234567";

// ---- how many of n messages a run that throws datagrams away on purpose may be expected to see
//
// Of n messages that each arrive with probability p, independently of the rest (host/coop.c handle_datagram throws each datagram the
// relay hands a session away on a draw of its own: xorshift64*, seeded from the system's random source; the fake wire of
// tests/coop_ice_fake.c does the same for a pair's datagrams, on xorshift32), the number that arrive is X ~ Binomial(n, p):
//     P(X = k) = C(n, k) p^k (1 - p)^(n - k)          P(X < m) = P(X = 0) + ... + P(X = m - 1)
// A check "at least m arrived" fails by chance, with the product right, with probability P(X < m). binom_at_least() is the largest m for
// which that is at most FALSE_FAIL / parts: parts is how many such conditions the one CHECK joins with && (each gets its share, so the
// CHECK as a whole fails by chance less than once in a million runs). The bounds are not tuned to what a run happened to give.
// The terms are taken relative to the largest one, at k = floor((n + 1) p), and walked outwards with P(X = k + 1) / P(X = k) =
// (n - k) / (k + 1) * p / (1 - p): none overflows or underflows however large n is, and P(X < m) is their sum below m over their sum.
#define FALSE_FAIL 1e-6
#define BINOM_MAX_N 1000
static unsigned binom_at_least(unsigned n, unsigned p_pct, unsigned parts) {
    if (!n) return 0;   // (nothing was sent: nothing is expected)
    if (n > BINOM_MAX_N || !p_pct || p_pct >= 100 || !parts) {
        fails++;
        fprintf(stderr, "FAIL coop_direct: binom_at_least(%u, %u %%, %u) is outside what it computes (n <= %d, 0 < p < 100)\n", n, p_pct, parts, BINOM_MAX_N);
        return 0;
    }
    const double p = (double)p_pct / 100.0, odds = p / (1.0 - p), limit = FALSE_FAIL / (double)parts;
    unsigned mode = (unsigned)((double)(n + 1) * p);
    if (mode > n) mode = n;
    double term[BINOM_MAX_N + 1], total = 0.0;
    term[mode] = 1.0;
    for (unsigned k = mode; k < n; k++) term[k + 1] = term[k] * (double)(n - k) / (double)(k + 1) * odds;
    for (unsigned k = mode; k > 0; k--) term[k - 1] = term[k] * (double)k / (double)(n - k + 1) / odds;
    for (unsigned k = 0; k <= n; k++) total += term[k];
    double below = 0.0;   // P(X < m + 1) times total, for the m of the loop
    for (unsigned m = 0; m < n; m++) {
        below += term[m];
        if (below > limit * total) return m;   // P(X < m + 1) is over the limit: m is the largest m with P(X < m) not
    }
    return n;
}
// Messages that went through the relay to a session that throws drop_pct of them away: at least this many of n arrive
static unsigned arrive_at_least(unsigned n, unsigned drop_pct, unsigned parts) { return binom_at_least(n, 100 - drop_pct, parts); }
// What a CHECK of `parts` conditions may insist on of n messages through the relay: all but one when the relay loses none (loopback UDP; one for a
// datagram that is late), and with drop_pct the number arrive_at_least() gives.
static unsigned relay_arrive(unsigned n, unsigned drop_pct, unsigned parts) { return drop_pct ? arrive_at_least(n, drop_pct, parts) : n - 1; }

// ---- the relay-lost rule, and the runs that throw datagrams away
//
// A session that has taken nothing from the relay for silence_ms leaves its room and joins again ("relay lost; rejoining"): a new session,
// accepted by nobody, so every later check of the run would wait for a pair that cannot come. That is the product's rule, and right; but a
// PONG comes every ping_ms, and a run with drop_pct throws PONGs away on purpose: n = (silence_ms - 1) / ping_ms of them in a row, each
// taken datagram starting such a chain, happen with probability (drop_pct / 100)^n. The fixture's silence_ms of 1.5 s is n = 7 for the
// ping_ms of 200: 0.3^7 = 2.2e-4 a datagram, some 700 of them in a run, so about one run in seven rejoined by chance (the "on, 30 % lost" run
// of Integrate17's 8th run: 398 s of waiting for a pair that was gone). relay_silence_ms() makes it at most RELAY_LOST_RATE over the
// RUN_DATAGRAMS taken in the longest run the driver allows (4 sessions, 5 PONGs a second each, 600 s); the runs with no loss keep 1.5 s.
#define RELAY_LOST_RATE (FALSE_FAIL / 1000)
#define RUN_DATAGRAMS (4 * 5 * 600)
static unsigned relay_silence_ms(unsigned drop_pct, unsigned ping_ms) {
    if (!drop_pct) return 1500;
    const double p = (double)(drop_pct > 100 ? 100 : drop_pct) / 100.0;
    unsigned n = 1;
    for (double chance = p; chance * RUN_DATAGRAMS > RELAY_LOST_RATE && n < 1000; chance *= p) n++;
    return ping_ms * (n + 1);   // (PONGs at ping_ms, 2 ping_ms ... n ping_ms all thrown away; the (n + 1)th is not needed: the rule fires at silence_ms)
}

// The arithmetic above against exact values (sums of C(n, k) p^k (1 - p)^(n - k) over k < m in rational numbers, taken to the limit
// FALSE_FAIL / parts): the bounds are only ever compared with counts, so a change of the code that made them wrong would not otherwise be seen.
static void check_bounds(void) {
    static const struct { unsigned n, p, parts, m; } known[] = {{13, 70, 1, 1}, {20, 70, 1, 4}, {20, 70, 3, 3}, {40, 70, 1, 13}, {40, 70, 2, 13}, {50, 70, 1, 19},
                                                               {52, 70, 1, 20}, {290, 70, 2, 164}, {400, 70, 1, 235}, {40, 30, 1, 1}, {600, 30, 1, 128}, {650, 30, 1, 141},
                                                               {10, 70, 1, 0}, {1, 70, 1, 0}};
    int wrong = 0;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        const unsigned m = binom_at_least(known[i].n, known[i].p, known[i].parts);
        if (m != known[i].m) wrong++, fprintf(stderr, "binom_at_least(%u, %u %%, %u) = %u, exactly %u\n", known[i].n, known[i].p, known[i].parts, m, known[i].m);
    }
    CHECK(!wrong && relay_silence_ms(0, 200) == 1500 && relay_silence_ms(30, 200) == 5400, "the binomial bounds and the relay silence time are what exact arithmetic says (%d of %d wrong; silence %u ms at 30 %%)",
          wrong, (int)(sizeof known / sizeof *known), relay_silence_ms(30, 200));
}

// ---- what host/coop.c calls of the game: the log and longshot_options.ini (none here)

static CoopLock log_lock;
static char *log_text;
static size_t log_len, log_cap;
static int log_echo;

void hos_log(const char *fmt, ...) {
    char line[1100];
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
// The number that follows key in the last log line that holds line (0 when there is none).
static unsigned long long log_last_number(const char *line, const char *key) {
    unsigned long long n = 0;
    coop_lock(&log_lock);
    const char *last = NULL;
    for (const char *p = log_text; p && (p = strstr(p, line)); p += strlen(line)) last = p;
    const char *at = last ? strstr(last, key) : NULL, *eol = last ? strchr(last, '\n') : NULL;
    if (at && eol && at < eol) n = strtoull(at + strlen(key), NULL, 10);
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

enum { SEQ_MAX = 8192 };
typedef struct {
    const char *name;
    CoopSess *sess;
    CoopThread thread;
    int stop;
    unsigned got, dups, wrong;
    uint32_t seen[SEQ_MAX / 32];
    unsigned got_from[COOP_MAX_MEMBERS + 1];   // messages by sender
    unsigned pos_got;                          // pose messages (COOP_K_POS)
    unsigned ticks;                            // steps of the session thread (a tick hook counts them)
    uint8_t arrived[SEQ_MAX];                  // by sequence number: 1 once taken (written by the session's thread, read by the test)
    uint64_t rx_ns;                            // when the last message of the test was taken
    uintptr_t tid;                             // the session thread's id (Linux) or a handle of it (Windows, only when want_thread_handle), for its CPU time
    unsigned ev_got, ev_dups, ev_bad;          // reliable events: taken, taken again, wrong in size, content or sender
    uint64_t ev_seen;                          // by number
    int expect_from;
    unsigned label;
    CoopParams cp;   // as the session was made, for setting changes
} Player;

#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif
#ifdef _WIN32
static int want_thread_handle;   // set by --cpu: a duplicate of the stepping thread's handle for GetThreadTimes (closed by that check)
#endif
static void player_loop(void *arg) {
    Player *p = arg;
#ifdef __linux__
    __atomic_store_n(&p->tid, (uintptr_t)syscall(SYS_gettid), __ATOMIC_RELAXED);
#elif defined(_WIN32)
    HANDLE self = NULL;
    if (__atomic_load_n(&want_thread_handle, __ATOMIC_ACQUIRE) &&
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS))
        __atomic_store_n(&p->tid, (uintptr_t)self, __ATOMIC_RELAXED);
#endif
    while (!GET(p->stop)) coop_sess_step(p->sess);
}

static void on_test_message(int from, const uint8_t *bytes, size_t n, void *user) {
    Player *p = user;
    uint32_t seq;
    if (n != 9 || memcmp(bytes, "probe", 4) || !coop_u32_parse(bytes + 5, 4, &seq) || seq >= SEQ_MAX) return;
    const int expect = GET(p->expect_from);
    if (expect && from != expect) __atomic_add_fetch(&p->wrong, 1, __ATOMIC_RELAXED);
    const uint32_t bit = 1u << (seq % 32);
    if (p->seen[seq / 32] & bit) __atomic_add_fetch(&p->dups, 1, __ATOMIC_RELAXED);
    p->seen[seq / 32] |= bit;
    __atomic_store_n(&p->arrived[seq], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&p->rx_ns, coop_now_ns(), __ATOMIC_RELAXED);
    __atomic_add_fetch(&p->got, 1, __ATOMIC_RELAXED);
    if (from >= 1 && from <= COOP_MAX_MEMBERS) __atomic_add_fetch(&p->got_from[from], 1, __ATOMIC_RELAXED);
}

static void on_test_pos(int from, const uint8_t *bytes, size_t n, void *user) {
    Player *p = user;
    (void)from, (void)bytes, (void)n;
    __atomic_add_fetch(&p->pos_got, 1, __ATOMIC_RELAXED);
}

// A reliable event of the test: its number (4 bytes), then bytes that depend on the number and the place: 16 KiB for number 0,
// 3,000 and 37 for each more for the others.
static size_t event_size(unsigned number) { return number ? 3000 + 37u * number : COOP_EVENT_MAX; }
static void event_fill(uint8_t *out, unsigned number) {
    coop_u32_pack(out, 4, number);
    for (size_t i = 4; i < event_size(number); i++) out[i] = (uint8_t)(number * 31 + i);
}
static void on_test_event(int from, uint64_t session, uint64_t id, const uint8_t *bytes, size_t n, void *user) {
    (void)session, (void)id;
    Player *p = user;
    uint32_t number = 0;
    int ok = n >= 4 && coop_u32_parse(bytes, 4, &number) && number < 64 && n == event_size(number) && (!GET(p->expect_from) || from == GET(p->expect_from));
    for (size_t i = 4; ok && i < n; i++) ok = bytes[i] == (uint8_t)(number * 31 + i);
    if (!ok) {
        __atomic_add_fetch(&p->ev_bad, 1, __ATOMIC_RELAXED);
        return;
    }
    const uint64_t bit = 1ull << number;
    if (__atomic_fetch_or(&p->ev_seen, bit, __ATOMIC_RELAXED) & bit) __atomic_add_fetch(&p->ev_dups, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&p->ev_got, 1, __ATOMIC_RELAXED);
}

static const CoopIceOps *g_ice;      // the backend of the mode
static const char *g_stun;           // the STUN server given to the sessions (NULL: the relay's)
static const char *g_public_stun;    // --real --public: "127.0.0.1:port" of the one public STUN server the sessions' fallback lists (NULL: none)
static int g_loopback = 1;
static unsigned g_ports;             // --real: the first local port of the agents' range, 16 apart per player (--ports)

static unsigned g_give_up = 4000, g_wait = 400;   // the path layer's give_up_ms and wait_ms (the lab's are longer)
static unsigned g_healthy;                         // its healthy_ms (0: a minute); check_fake takes 2 s, see there

// mode: COOP_DIRECT_OFF, PROBE or ON. Probe mode shortens the path layer's silence (2 s); on mode runs with its own defaults: a
// pair is suspect after 1.5 s and down after 4 s, a PROBE every 0.5 s.
static void player_start(Player *p, const char *name, uint64_t cid, const char *server, unsigned drop, unsigned label, int mode) {
    CoopParams cp = {.tag = name, .server = server, .name = name, .client_id = cid, .on = 1, .drop_pct = drop, .retry = 1, .ping_ms = 200,
                     .silence_ms = relay_silence_ms(drop, 200), .burst_gap_ms = 100, .backoff_first_ms = 150, .backoff_max_ms = 500, .stats_ms = 3000,
                     .path_ops = &coop_path_ops, .stun = g_stun};
    if (mode) {
        cp.path = (CoopPathParams){.mode = mode, .ice = g_ice, .loopback = g_loopback, .hello_ms = 100, .cand_ms = 200, .give_up_ms = g_give_up,
                                   .silence_ms = mode == COOP_DIRECT_ON ? 0 : 2000, .probe_ms = mode == COOP_DIRECT_ON ? 0 : 500, .wait_ms = g_wait, .healthy_ms = g_healthy};
        cp.path.cfg.port_first = (uint16_t)(g_ports ? g_ports + label * 16 : label);   // the fake's label; libjuice's first port
        cp.path.cfg.port_count = g_ports ? 10 : 0;
        if (g_public_stun) {
            const char *colon = strrchr(g_public_stun, ':');
            snprintf(cp.path.public_stun[0].host, sizeof cp.path.public_stun[0].host, "%.*s", (int)(colon - g_public_stun), g_public_stun);
            cp.path.public_stun[0].port = (uint16_t)atoi(colon + 1);
            snprintf(cp.path.public_stun[0].label, sizeof cp.path.public_stun[0].label, "fixture");
            cp.path.n_public_stun = 1;
        }
    }
    memset(p, 0, sizeof *p);
    p->name = name, p->label = label, p->cp = cp;
    p->sess = coop_sess_new(&cp);
    if (!p->sess) return;
    coop_sess_on_message(p->sess, COOP_K_TEST, on_test_message, p);
    coop_sess_on_message(p->sess, COOP_K_POS, on_test_pos, p);
    coop_sess_on_event(p->sess, COOP_K_TEST, on_test_event, p);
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
// In the room, and the other members' co-op version numbers are here and match (host/coop.c's gate: until then a game sends nothing to a member and takes
// nothing of it, which takes the round trip of the first BUILD, and a few of them at 30 % loss): the moment from which messages are sent and counted.
static int in_room(Player *p, int members) {
    CoopView v = view_of(p);
    if (v.state != COOP_JOINED || v.n != members) return 0;
    for (int i = 0; i < v.n; i++)
        if (v.member[i].id != v.self && v.member[i].compat != COOP_COMPAT_SAME) return 0;
    return 1;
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
    const unsigned min = drop ? arrive_at_least(40, drop, 2) : 37;   // (two directions in the one CHECK; 40 messages through the relay each)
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
    player_start(&alice, "Alice", 0xA11CE, server, 0, 101, COOP_DIRECT_OFF);   // direct off: the default
    g_ice = NULL;
    player_start(&bob, "Bob", 0xB0B, server, 0, 102, COOP_DIRECT_ON);   // on, with no backend in this build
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
    printf("coop-direct-test: three sessions, the fake backend, %u%% of the datagrams from the relay dropped (relay silence time %u ms)\n", drop, relay_silence_ms(drop, 200));
    check_bounds();
    fake_reset();
    // A pair that has failed five attempts in a row is not tried again until the roster changes (tests/coop_path_test.c has that), and this run fails
    // a pair on purpose in three places (the blocked wire: two or three attempts, withdrawn consent, the setting off): one failure more, from a slow
    // machine or a lost HELLO, would end the pair for the rest of the run, which is not what any of them is about. A pair that has been direct for
    // healthy_ms forgets its failures, so here that is 2 s, and the run waits for it between the three places.
    g_healthy = 2000;
    g_ice = &coop_ice_fake;
    Player alice, bob, carol;
    player_start(&alice, "Alice", 0xA11CE, server, drop, 101, COOP_DIRECT_PROBE);
    player_start(&bob, "Bob", 0xB0B, server, drop, 102, COOP_DIRECT_PROBE);
    player_start(&carol, "Carol", 0xCA201, server, drop, 103, COOP_DIRECT_PROBE);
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
    // (Alice's HELLOs go through the relay: by hello_due()'s schedule (at 0, 0.1, 0.2, 0.3, 0.5, 0.7, 1.1, 1.9 s, then every 3 s) at least 13 of them are
    // sent in 20 s, each thrown away on its own, so none reaches Bob with probability 0.3^13 = 1.6e-7 when 30 % are)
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
    CHECK(WAIT_FOR(info(&alice, b).failures == 0 && info(&bob, a).failures == 0, 15000), "after 2 s direct the failed attempts of the blocked wire are forgotten (Alice %u, Bob %u failures)", info(&alice, b).failures, info(&bob, a).failures);

    // consent withdrawn: Alice's agent is closed at once, Bob's goes when Alice is silent
    const unsigned closed = fake_stats().closed;
    give_consent(&alice, 0);
    CHECK(WAIT_FOR(info(&alice, b).state == COOP_PATH_RELAY && fake_stats().closed > closed, 3000), "Alice withdrew her acceptance: her agent is closed at once and the pair is the relay");
    CHECK(WAIT_FOR(fake_stats().live == 0 && info(&bob, a).state != COOP_PATH_DIRECT, 20000), "Bob's goes when Alice has gone silent (%u agents live)", fake_stats().live);
    give_consent(&alice, 1u << b);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "accepted again, the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    CHECK(WAIT_FOR(info(&alice, b).failures == 0 && info(&bob, a).failures == 0, 15000), "and so are the failures of the withdrawn consent (Alice %u, Bob %u)", info(&alice, b).failures, info(&bob, a).failures);

    // coop_direct switched off in a running session closes every agent; on again, the pair comes back
    player_direct(&alice, COOP_DIRECT_OFF);
    CoopPathInfo gone;
    CHECK(WAIT_FOR(!coop_sess_path_info(alice.sess, b, &gone) && !coop_sess_path_info(alice.sess, c, &gone), 3000), "the setting off: Alice has no paths object");
    CHECK(WAIT_FOR(fake_stats().live == 0, 20000), "and no agent is left open on either side (%u)", fake_stats().live);
    player_direct(&alice, COOP_DIRECT_PROBE);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "the setting on again, the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    CHECK(WAIT_FOR(info(&alice, b).failures == 0 && info(&bob, a).failures == 0, 15000), "and of the setting off (Alice %u, Bob %u)", info(&alice, b).failures, info(&bob, a).failures);

    // another pair beside it: Carol accepts Alice and Alice Carol
    give_consent(&carol, 1u << a);
    give_consent(&alice, (1u << b) | (1u << c));
    CHECK(WAIT_FOR(is_direct(&alice, c, &carol, a) && is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "a second pair, with Carol, beside the first");
    CHECK(fake_stats().live == 4, "four agents live (%u)", fake_stats().live);

    // Bob leaves and joins again: a new session, not accepted until he is again
    const unsigned hellos = info(&alice, b).tx_path, made = fake_stats().opened, failed = info(&alice, c).failures;
    coop_sess_command(bob.sess, COOP_CMD_LEAVE, "");
    CHECK(WAIT_FOR(view_of(&bob).state == COOP_LEFT, 5000), "Bob left");
    CHECK(WAIT_FOR(fake_stats().live == 2 || info(&alice, b).state != COOP_PATH_DIRECT, 20000), "Bob's agents are closed");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&bob, 3) && in_room(&alice, 3), ROSTER_WAIT_MS), "Bob is back");
    coop_sleep_ms(2500);
    CHECK(info(&alice, view_of(&bob).self).state == COOP_PATH_RELAY && info(&alice, view_of(&bob).self).tx_path == hellos, "his new session is not accepted: no HELLO, the relay (%u sent, was %u)", info(&alice, view_of(&bob).self).tx_path, hellos);
    CHECK(fake_stats().live == 2, "only the pair with Carol is left (%u)", fake_stats().live);
    // The pair with Carol is not Bob's: his leaving and joining again must neither close nor remake it, and it was never down. A pair that
    // hears nothing from its member for 1.5 s is suspect, which is the product's rule and can happen to a pair that nothing is wrong with
    // (a session thread that was not run for that long), so it is waited for, not looked at in the one moment 2.5 s after Bob came back.
    CHECK(fake_stats().opened == made && info(&alice, c).failures == failed, "and neither made again nor lost by it (%u agents made since, %u more failures)", fake_stats().opened - made, info(&alice, c).failures - failed);
    CHECK(WAIT_FOR(is_direct(&alice, c, &carol, a), 10000), "and it still works (Alice %d, Carol %d)", info(&alice, c).state, info(&carol, a).state);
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
    const int bob_now = view_of(&bob).self;
    const unsigned limited = info(&alice, bob_now).limited, failed_before = info(&alice, bob_now).failures, made_before = fake_stats().opened;
    memset(d, 0x5A, 100);
    // A flood of up to 20000 frames, and for at most FLOOD_MS. The member's budget (480 a second, a burst of 960) is gone after the first
    // thousand, and while it is, the member's own frames are refused with the rest: the pair hears nothing from Bob for as long as the flood
    // lasts, and a flood that the PC is too slow for (ThreadSanitizer on a busy PC took long enough) makes the pair suspect, by the product's
    // rule of 1.5 s without a datagram, or down at 2 s (probe mode). So the flood lasts a fixed time, short of both, however many frames
    // that is, and the pair is waited for rather than looked at in one moment.
    enum { FLOOD_FRAMES = 20000, FLOOD_MS = 300, FLOOD_MIN = 1500 };
    unsigned injected = 0;
    for (const uint64_t flood_start = coop_now_ms(); injected < FLOOD_FRAMES && coop_now_ms() - flood_start < FLOOD_MS; injected++) fake_inject(101, 102, d, 100);
    coop_sleep_ms(300);
    CHECK(injected >= FLOOD_MIN && info(&alice, bob_now).limited > limited, "a flood over the pair is cut by the member's budget (%u frames in %d ms at most, %u thrown away; more than %d were needed)", injected, FLOOD_MS,
          info(&alice, bob_now).limited - limited, FLOOD_MIN);
    CHECK(in_room(&alice, 3) && info(&alice, bob_now).failures == failed_before && fake_stats().opened == made_before && WAIT_FOR(info(&alice, bob_now).state == COOP_PATH_DIRECT, 10000),
          "and changes nothing else: the pair is not lost or made again, and is direct (state %d, %u more failures)", info(&alice, bob_now).state, info(&alice, bob_now).failures - failed_before);
    CHECK(!log_count("(127.0.0.1)"), "no address was logged");
    (void)member_id;

    player_end(&carol);
    player_end(&bob);
    player_end(&alice);
    CHECK(WAIT_FOR(fake_stats().live == 0, 5000), "no agent is left open when the sessions end (%u)", fake_stats().live);
}

// ---- --on

static unsigned tx_of(Player *p) { return view_of(p).tx; }

// number numbered messages from a to b (member 0: everyone), gap ms apart, then what the receivers had of them after a short wait
static void send_burst(Player *a, int to, unsigned n, uint32_t first) {
    for (unsigned i = 0; i < n; i++) {
        uint8_t m[9];
        memcpy(m, "probe", 5);
        coop_u32_pack(m + 5, 4, first + i);
        m[4] = 0;
        coop_sess_send(a->sess, to, COOP_K_TEST, m, sizeof m);
        coop_sleep_ms(15);
    }
    coop_sleep_ms(300);
}

// Messages both ways between a and b while the wire does what tick says (tick returns 1 to stop; NULL: no tick), one each way every
// gap ms for ms. How many each way; and (late: not NULL) how many of those were sent late_ms or more after the start.
static unsigned traffic(Player *a, Player *b, uint32_t *first, unsigned ms, unsigned gap, int (*tick)(unsigned elapsed, void *arg), void *arg,
                        unsigned late_ms, unsigned *late) {
    const int ida = view_of(a).self, idb = view_of(b).self;
    const uint64_t start = coop_now_ms();
    unsigned n = 0, elapsed;
    if (late) *late = 0;
    while ((elapsed = (unsigned)(coop_now_ms() - start)) < ms) {
        uint8_t m[9];
        memcpy(m, "probe", 5);
        m[4] = 0;
        coop_u32_pack(m + 5, 4, (*first)++);
        coop_sess_send(a->sess, idb, COOP_K_TEST, m, sizeof m);
        coop_u32_pack(m + 5, 4, (*first)++);
        coop_sess_send(b->sess, ida, COOP_K_TEST, m, sizeof m);
        n++;
        if (late && elapsed >= late_ms) ++*late;
        if (tick && tick(elapsed, arg)) break;
        coop_sleep_ms(gap);
    }
    return n;
}

// Reliable events a to b and b to a, numbers first to first + count - 1; 1 when every one arrived once, by timeout ms
static int events_both(Player *a, Player *b, unsigned first, unsigned count, unsigned timeout, const char *what) {
    const int ida = view_of(a).self, idb = view_of(b).self;
    PUT(a->expect_from, idb), PUT(b->expect_from, ida);
    const unsigned ga = GET(a->ev_got), gb = GET(b->ev_got);
    static uint8_t buf[COOP_EVENT_MAX];
    for (unsigned k = 0; k < count; k++) {
        event_fill(buf, first + k);
        const uint64_t until = coop_now_ms() + 10000;
        while (coop_sess_send_event(a->sess, idb, COOP_K_TEST, buf, event_size(first + k)) != COOP_EVENT_QUEUED && coop_now_ms() < until) coop_sleep_ms(20);
        while (coop_sess_send_event(b->sess, ida, COOP_K_TEST, buf, event_size(first + k)) != COOP_EVENT_QUEUED && coop_now_ms() < until) coop_sleep_ms(20);
    }
    const int ok = WAIT_FOR(GET(a->ev_got) - ga >= count && GET(b->ev_got) - gb >= count, timeout);
    CHECK(ok, "%s: every reliable event arrived (%u and %u of %u)", what, GET(a->ev_got) - ga, GET(b->ev_got) - gb, count);
    coop_sleep_ms(300);
    CHECK(GET(a->ev_got) - ga == count && GET(b->ev_got) - gb == count && !GET(a->ev_dups) && !GET(b->ev_dups) && !GET(a->ev_bad) && !GET(b->ev_bad),
          "%s: and each of them once, whole (%u and %u; twice %u and %u, wrong %u and %u)", what, GET(a->ev_got) - ga, GET(b->ev_got) - gb, GET(a->ev_dups), GET(b->ev_dups),
          GET(a->ev_bad), GET(b->ev_bad));
    return ok;
}

// Forty messages each way on a pair that is direct: nothing of them through the relay (view.tx rises by the PINGs only) and all over the pair
static void exchange_direct(Player *a, Player *b, unsigned drop, const char *what, uint32_t *first) {
    const int ida = view_of(a).self, idb = view_of(b).self;
    PUT(a->expect_from, idb), PUT(b->expect_from, ida);
    const CoopPathInfo a0 = info(a, idb), b0 = info(b, ida);
    const unsigned txa = tx_of(a), txb = tx_of(b), min = drop ? 20 : 39;
    const unsigned ab = send_messages(a, b, idb, 40, *first);
    *first += 40;
    const unsigned ba = send_messages(b, a, ida, 40, *first);
    *first += 40;
    CHECK(ab >= min && ba >= min, "%s: messages arrived: %u and %u of 40 (at least %u)", what, ab, ba, min);
    CHECK(!GET(a->dups) && !GET(b->dups) && !GET(a->wrong) && !GET(b->wrong), "%s: none twice, none from the wrong member", what);
    const CoopPathInfo a1 = info(a, idb), b1 = info(b, ida);
    CHECK(a1.tx_direct - a0.tx_direct >= 40 && b1.tx_direct - b0.tx_direct >= 40 && b1.rx_direct - b0.rx_direct >= min && a1.rx_direct - a0.rx_direct >= min,
          "%s: they went over the pair (sent %u and %u, taken %u and %u)", what, a1.tx_direct - a0.tx_direct, b1.tx_direct - b0.tx_direct, b1.rx_direct - b0.rx_direct, a1.rx_direct - a0.rx_direct);
    CHECK(tx_of(a) - txa < 30 && tx_of(b) - txb < 30, "%s: the relay carried none of them (datagrams to it rose by %u and %u: the PINGs)", what, tx_of(a) - txa, tx_of(b) - txb);
    // pose messages are sent with the session's lock held, after the last check of the acceptance: over the pair as well
    const unsigned pa = GET(a->pos_got), pb = GET(b->pos_got), txa2 = tx_of(a), txb2 = tx_of(b), da = info(a, idb).tx_direct, db = info(b, ida).tx_direct;
    for (unsigned k = 0; k < 20; k++) {
        uint8_t pose[9] = {'p', 'o', 's', 'e', 0, 0, 0, 0, 0};
        coop_u32_pack(pose + 5, 4, k);
        coop_sess_send(a->sess, idb, COOP_K_POS, pose, sizeof pose);
        coop_sess_send(b->sess, ida, COOP_K_POS, pose, sizeof pose);
        coop_sleep_ms(15);
    }
    coop_sleep_ms(300);
    CHECK(GET(a->pos_got) - pa >= min / 2 && GET(b->pos_got) - pb >= min / 2, "%s: poses arrived (%u and %u of 20)", what, GET(a->pos_got) - pa, GET(b->pos_got) - pb);
    CHECK(info(a, idb).tx_direct - da >= 20 && info(b, ida).tx_direct - db >= 20 && tx_of(a) - txa2 < 15 && tx_of(b) - txb2 < 15, "%s: over the pair, none through the relay (%u and %u over the pair; %u and %u to the relay: the PINGs)",
          what, info(a, idb).tx_direct - da, info(b, ida).tx_direct - db, tx_of(a) - txa2, tx_of(b) - txb2);
}

typedef struct { Player *a, *b; int ia, ib, saw_suspect, saw_wait, wire_blocked; unsigned wait_at; } Watch;
static void watch_states(Watch *w, unsigned elapsed) {
    const int sa = info(w->a, w->ib).state, sb = info(w->b, w->ia).state;
    if (sa == COOP_PATH_SUSPECT || sb == COOP_PATH_SUSPECT) w->saw_suspect = 1;
    if ((sa == COOP_PATH_WAIT || sb == COOP_PATH_WAIT) && !w->saw_wait) w->saw_wait = 1, w->wait_at = elapsed;
}
static int tick_until_wait(unsigned elapsed, void *arg) {
    Watch *w = arg;
    watch_states(w, elapsed);
    return is_wait(w->a, w->ib, w->b, w->ia);
}
// the wire between labels 101 and 102 blocked for 2 s, open for 2 s, from the start
static int tick_flap(unsigned elapsed, void *arg) {
    Watch *w = arg;
    watch_states(w, elapsed);
    const int blocked = (elapsed / 2000) % 2 == 0;
    if (blocked != w->wire_blocked) fake_wire_both(101, 102, blocked ? FAKE_WIRE_BLOCK : FAKE_WIRE_OPEN, 0), w->wire_blocked = blocked;
    return 0;
}
static int tick_watch(unsigned elapsed, void *arg) {
    watch_states(arg, elapsed);
    return 0;
}

static void player_pause(Player *p) {   // the session stepped by the test, in its own order, until player_resume
    PUT(p->stop, 1);
    coop_thread_join(&p->thread, 5000);
    PUT(p->stop, 0);
}
static void player_resume(Player *p) { coop_thread_start(&p->thread, player_loop, p); }

static void one_way(Player *tx, Player *rx, unsigned label_tx, unsigned label_rx, unsigned event, uint32_t *first, unsigned drop, const char *what) {
    // 90 rounds 30 ms apart, each BURST messages both ways; the rounds from LATE_MS after the block on are the late ones, and must not be lost
    // (BURST of them, 13 rounds or so: about 50 late probes; a round of one made 13, which a bound of one in a million per check cannot use)
    enum { COUNT = 90, BURST = 4, BLOCKED_MS = 2700, LATE_MS = 2300, LATE_MIN = 24 };
    const int itx = view_of(tx).self, irx = view_of(rx).self;
    PUT(rx->expect_from, itx), PUT(tx->expect_from, irx);
    const FakeStats before = fake_stats();
    const unsigned lost_rx = view_of(rx).lost, lost_tx = view_of(tx).lost, dups_tx = info(tx, irx).path_dups, ev0 = GET(rx->ev_got), dup_msgs = GET(rx->dups) + GET(tx->dups);
    static uint8_t buf[COOP_EVENT_MAX];
    event_fill(buf, event);
    Watch w = {.a = tx, .b = rx, .ia = irx, .ib = itx};
    uint64_t at[COUNT];   // (when each round was sent, ms after the block)
    const uint32_t seq0 = *first;
    fake_wire(label_tx, label_rx, FAKE_WIRE_BLOCK, 0);
    const uint64_t t0 = coop_now_ms();
    CHECK(coop_sess_send_event(tx->sess, irx, COOP_K_TEST, buf, event_size(event)) == COOP_EVENT_QUEUED, "%s: a reliable event is queued", what);
    int tx_suspect = 0, rx_suspect = 0;
    unsigned nsent = 0;
    for (unsigned k = 0; k < COUNT && coop_now_ms() - t0 < BLOCKED_MS; k++) {
        for (unsigned j = 0; j < BURST; j++) {
            uint8_t m[9];
            memcpy(m, "probe", 5);
            m[4] = 0;
            coop_u32_pack(m + 5, 4, seq0 + k * BURST + j);
            coop_sess_send(tx->sess, irx, COOP_K_TEST, m, sizeof m);
            coop_u32_pack(m + 5, 4, seq0 + COUNT * BURST + k * BURST + j);   // and the other way: the receiver, suspect too, sends on both routes
            coop_sess_send(rx->sess, itx, COOP_K_TEST, m, sizeof m);
        }
        at[k] = coop_now_ms() - t0;
        tx_suspect |= info(tx, irx).state == COOP_PATH_SUSPECT, rx_suspect |= info(rx, itx).state == COOP_PATH_SUSPECT;
        watch_states(&w, (unsigned)at[k]);
        nsent++;
        coop_sleep_ms(30);
    }
    fake_wire(label_tx, label_rx, FAKE_WIRE_OPEN, 0);
    *first += 2 * COUNT * BURST;
    coop_sleep_ms(400);
    CHECK(tx_suspect && rx_suspect, "%s: the sender is suspect (%d) as well as the receiver (%d), both sent on both routes", what, tx_suspect, rx_suspect);
    unsigned lost_early = 0, lost_late = 0, late = 0;
    for (unsigned k = 0; k < nsent; k++)
        for (unsigned j = 0; j < BURST; j++) {
            const int got = __atomic_load_n(&rx->arrived[seq0 + k * BURST + j], __ATOMIC_RELAXED);
            if (at[k] >= LATE_MS) late++, lost_late += !got;
            else lost_early += !got;
        }
    // The wire is blocked one way, so a late probe (the sender is suspect by now: both routes) gets through by the relay or not at all, and the
    // relay's copy is thrown away on a draw of its own: of the `late` probes at least arrive_at_least(late) arrive, a bound that this check
    // fails by chance less than once in a million runs. (The bound this check had, "not more than three quarters lost", was Binomial(13, 0.3)
    // >= 10: 0.07 % a check, the one before it 6 %.) A sender that did not use the relay at all gets none through. Without loss, none is lost.
    const unsigned need = drop ? arrive_at_least(late, drop, 1) : late;
    CHECK(late >= LATE_MIN && late - lost_late >= need, "%s: from %u ms after the block none was lost (%u of %u late probes lost, at least %u must arrive, and %u or more probes were needed); %u were lost before the sender went suspect",
          what, LATE_MS, lost_late, late, need, LATE_MIN, lost_early);
    CHECK(lost_early >= 8, "%s: and the block did lose some before that (%u), so the wire was blocked", what, lost_early);
    CHECK(GET(rx->dups) + GET(tx->dups) == dup_msgs && !GET(rx->wrong) && !GET(tx->wrong), "%s: none twice, none from the wrong member", what);
    CHECK(!w.saw_wait, "%s: the pair was never down", what);
    CHECK(WAIT_FOR(is_direct(tx, irx, rx, itx), 8000), "%s: direct again when the wire opens (%d, %d)", what, info(tx, irx).state, info(rx, itx).state);
    const FakeStats after = fake_stats();
    CHECK(after.opened == before.opened && after.closed == before.closed, "%s: no agent was made or closed (%u made, %u closed)", what, after.opened - before.opened, after.closed - before.closed);
    CHECK(WAIT_FOR(GET(rx->ev_got) == ev0 + 1, 15000), "%s: the reliable event arrived", what);
    coop_sleep_ms(300);
    CHECK(GET(rx->ev_got) == ev0 + 1 && !GET(rx->ev_dups) && !GET(rx->ev_bad), "%s: once, whole", what);
    // (the receiver's late messages came by both routes too: each one whose relay copy was not thrown away is a duplicate for the sender, and arrive_at_least() of them)
    CHECK(info(tx, irx).path_dups - dups_tx >= (drop ? arrive_at_least(late, drop, 1) : 10u), "%s: the receiver's copies that came by both routes are path duplicates for the sender (%u)", what, info(tx, irx).path_dups - dups_tx);
    CHECK(view_of(rx).lost == lost_rx && view_of(tx).lost == lost_tx, "%s: and not lost datagrams (%u and %u more)", what, view_of(rx).lost - lost_rx, view_of(tx).lost - lost_tx);
}

static void check_on(const char *server, unsigned drop) {
    printf("coop-direct-test: four sessions, the fake backend, coop_direct=on, %u%% of the datagrams from the relay dropped (relay silence time %u ms)\n", drop, relay_silence_ms(drop, 200));
    check_bounds();
    fake_reset();
    g_ice = &coop_ice_fake;
    Player alice, bob, carol, dave;
    player_start(&alice, "Alice", 0xA11CE, server, drop, 101, COOP_DIRECT_ON);
    player_start(&bob, "Bob", 0xB0B, server, drop, 102, COOP_DIRECT_ON);
    player_start(&carol, "Carol", 0xCA201, server, drop, 103, COOP_DIRECT_ON);
    player_start(&dave, "Dave", 0xDA7E, server, drop, 104, COOP_DIRECT_ON);
    if (!alice.sess || !bob.sess || !carol.sess || !dave.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "Bob is in the room");
    coop_sess_command(carol.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 3) && in_room(&carol, 3), ROSTER_WAIT_MS), "Carol is in the room");
    coop_sess_command(dave.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 4) && in_room(&bob, 4) && in_room(&carol, 4) && in_room(&dave, 4), ROSTER_WAIT_MS), "all four are in the room");
    const int a = view_of(&alice).self, b = view_of(&bob).self, c = view_of(&carol).self, d = view_of(&dave).self;
    CHECK(a == 1 && b == 2 && c == 3 && d == 4, "as members 1 to 4");
    uint32_t first = 0;

    // nobody accepted anyone: no pair, every message goes through the relay, an ALL message is one datagram
    PUT(bob.expect_from, a), PUT(carol.expect_from, a), PUT(dave.expect_from, a);
    {
        const unsigned tx = tx_of(&alice), gb = GET(bob.got), gc = GET(carol.got), gd = GET(dave.got);
        send_burst(&alice, 0, 20, first);
        first += 20;
        const unsigned tx_used = tx_of(&alice) - tx;
        CHECK(GET(bob.got) - gb >= relay_arrive(20, drop, 3) && GET(carol.got) - gc >= relay_arrive(20, drop, 3) && GET(dave.got) - gd >= relay_arrive(20, drop, 3),
              "before any pair an ALL message reaches all three (%u, %u, %u of 20)", GET(bob.got) - gb, GET(carol.got) - gc, GET(dave.got) - gd);
        CHECK(tx_used >= 19 && tx_used <= 32, "and costs one datagram to the relay (%u for 20 messages and the PINGs)", tx_used);
    }

    // Alice and Bob accept each other: the pair comes up and is proven by a PROBE before a message uses it
    give_consent(&alice, 1u << b);
    give_consent(&bob, 1u << a);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "the pair between Alice and Bob came up (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    CHECK(fake_stats().opened == 2, "with one agent each (%u)", fake_stats().opened);
    CHECK(info(&alice, c).state == COOP_PATH_RELAY && info(&alice, d).state == COOP_PATH_RELAY && info(&carol, a).state == COOP_PATH_RELAY, "Carol and Dave have no pair");
    exchange_direct(&alice, &bob, drop, "with the pair up", &first);
    events_both(&alice, &bob, 0, 3, 20000, "over the pair, a 16 KiB event among them");
    // the third and fourth players still use the relay
    {
        const unsigned tx = tx_of(&alice), tx_direct = info(&alice, c).tx_direct;
        CHECK(send_messages(&alice, &carol, c, 40, first) >= relay_arrive(40, drop, 1), "messages to Carol arrive");
        first += 40;
        CHECK(tx_of(&alice) - tx >= 40 && info(&alice, c).tx_direct == tx_direct, "through the relay, nothing over a pair (%u datagrams to the relay)", tx_of(&alice) - tx);
    }

    // an ALL message: over the pair to Bob, one copy for each of the other two through the relay
    {
        PUT(bob.expect_from, a), PUT(carol.expect_from, a), PUT(dave.expect_from, a);
        const unsigned tx = tx_of(&alice), gb = GET(bob.got), gc = GET(carol.got), gd = GET(dave.got), rx = info(&bob, a).rx_direct;
        const unsigned dups = GET(bob.dups) + GET(carol.dups) + GET(dave.dups);
        send_burst(&alice, 0, 20, first);
        first += 20;
        const unsigned tx_used = tx_of(&alice) - tx;
        CHECK(GET(bob.got) - gb >= 19 && GET(carol.got) - gc >= relay_arrive(20, drop, 2) && GET(dave.got) - gd >= relay_arrive(20, drop, 2),
              "an ALL message with one pair direct reaches everyone (%u, %u, %u of 20)", GET(bob.got) - gb, GET(carol.got) - gc, GET(dave.got) - gd);
        CHECK(GET(bob.dups) + GET(carol.dups) + GET(dave.dups) == dups, "and arrives once everywhere");
        CHECK(info(&bob, a).rx_direct - rx >= 19, "Bob's came over the pair (%u of 20)", info(&bob, a).rx_direct - rx);
        CHECK(tx_used >= 38 && tx_used <= 55, "and cost one copy to the relay for each member without a pair, not one for all three (%u for 20 messages and the PINGs)", tx_used);
    }

    // the pair refuses a datagram (its library could not send it): it goes through the relay, and arrives once
    {
        PUT(bob.expect_from, a);
        fake_refuse_sends(101, 1);
        const unsigned tx = tx_of(&alice), txd = info(&alice, b).tx_direct, gb = GET(bob.got), dups = GET(bob.dups);
        send_burst(&alice, b, 20, first);
        first += 20;
        fake_refuse_sends(101, 0);
        CHECK(GET(bob.got) - gb >= relay_arrive(20, drop, 1) && GET(bob.dups) == dups, "when the pair refuses a datagram it goes through the relay instead: Bob got %u of 20, none twice", GET(bob.got) - gb);
        CHECK(tx_of(&alice) - tx >= 19 && info(&alice, b).tx_direct == txd, "the relay carried them (%u datagrams), the pair none (%u)", tx_of(&alice) - tx, info(&alice, b).tx_direct - txd);
        CHECK(info(&alice, b).state != COOP_PATH_WAIT, "and the pair is still there");
    }

    // the stats line has the path state of every member
    CHECK(WAIT_FOR(log_count("coop[Alice]: stats: ") >= 1 && log_count("member 2 direct (sent ") >= 1, 15000), "the periodic stats line has Alice's pair with Bob (direct, what it sent and took)");
    CHECK(log_count("member 3 relay") >= 1 && log_count("member 4 relay") >= 1, "and the members without a pair");
    {   // the line also counts bytes: what went to and came from the relay, and what went over pairs (a datagram of a pair is 54 bytes at least)
        const char *line = "coop[Alice]: stats: ";
        const unsigned long long relay_tx = log_last_number(line, ", bytes sent "), relay_rx = log_last_number(line, ", bytes accepted ");
        const unsigned long long pair_tx = log_last_number(line, ", direct bytes sent "), pair_rx = log_last_number(line, ", direct bytes taken ");
        const unsigned long long sent = log_last_number(line, "member 2 direct (sent "), taken = log_last_number(line, ", taken ");
        CHECK(relay_tx > 0 && relay_rx > 0, "the stats line counts the bytes to and from the relay (%llu, %llu)", relay_tx, relay_rx);
        CHECK(sent > 0 && taken > 0 && pair_tx >= 54 * sent && pair_rx >= 54 * taken,
              "and the bytes over pairs: %llu sent in at least %llu datagrams, %llu taken in at least %llu", pair_tx, sent, pair_rx, taken);
    }

    // the wire blocked one way, the other way open, each way in turn: what the blocked way's sender sends stops being lost within about
    // the suspect time (the receiver hears nothing and the sender hears no answer: both go suspect), nothing is delivered twice, a
    // reliable event arrives once, the copies that came by both routes are path duplicates and not lost, nothing goes down, no agent
    // is made or closed, and the pair is direct again when the wire opens
    one_way(&alice, &bob, 101, 102, 5, &first, drop, "Alice to Bob blocked");
    one_way(&bob, &alice, 102, 101, 6, &first, drop, "Bob to Alice blocked");

    // the wire blocked both ways: both sides use both routes, then the relay alone within the silence time; nothing is lost
    {
        const unsigned lost_at_wire = fake_stats().data_lost;
        Watch w = {.a = &alice, .b = &bob, .ia = a, .ib = b};
        fake_wire_both(101, 102, FAKE_WIRE_BLOCK, 0);
        const uint64_t t0 = coop_now_ms();
        static uint8_t buf[COOP_EVENT_MAX];
        const unsigned ga = GET(alice.ev_got), gb = GET(bob.ev_got);
        for (unsigned k = 0; k < 4; k++) {
            event_fill(buf, 10 + k);
            coop_sess_send_event(alice.sess, b, COOP_K_TEST, buf, event_size(10 + k));
            coop_sess_send_event(bob.sess, a, COOP_K_TEST, buf, event_size(10 + k));
        }
        PUT(alice.expect_from, b), PUT(bob.expect_from, a);
        const unsigned got_a = GET(alice.got), got_b = GET(bob.got);
        unsigned late;   // (the messages sent from 2 s after the block on: both sides are suspect by then, 1.5 s after the last datagram they heard)
        const unsigned sent = traffic(&alice, &bob, &first, 9000, 40, tick_until_wait, &w, 2000, &late);
        const unsigned took = (unsigned)(coop_now_ms() - t0);
        CHECK(w.saw_suspect, "both routes were used on the way (suspect was seen)");
        CHECK(is_wait(&alice, b, &bob, a) && took <= 5500, "both sides are on the relay alone after %u ms (within the 4 s of silence and a probe interval)", took);
        CHECK(took >= 1500, "and not before the 1.5 s of silence");
        CHECK(fake_stats().data_lost >= lost_at_wire + 10, "datagrams were sent over the pair and lost on the way (%u)", fake_stats().data_lost - lost_at_wire);
        coop_sleep_ms(300);
        const unsigned rx_a = GET(alice.got) - got_a, rx_b = GET(bob.got) - got_b;
        // (from 2 s on the copy through the relay is the only one that can arrive, and the relay throws its share of them away on a draw of its own)
        const unsigned need = drop ? arrive_at_least(late, drop, 2) : sent / 3;
        CHECK(rx_a >= need && rx_b >= need && rx_a <= sent && rx_b <= sent, "messages sent on the way mostly arrived, none twice (%u and %u of %u, at least %u: %u were sent from 2 s on)", rx_a, rx_b, sent, need, late);
        CHECK(!GET(alice.dups) && !GET(bob.dups), "none twice");
        CHECK(WAIT_FOR(GET(alice.ev_got) - ga >= 4 && GET(bob.ev_got) - gb >= 4, 20000), "no reliable event was lost (%u and %u of 4)", GET(alice.ev_got) - ga, GET(bob.ev_got) - gb);
        coop_sleep_ms(500);
        CHECK(GET(alice.ev_got) - ga == 4 && GET(bob.ev_got) - gb == 4 && !GET(alice.ev_dups) && !GET(bob.ev_dups) && !GET(alice.ev_bad) && !GET(bob.ev_bad), "each once, whole");
        // down: nothing more over the pair
        const unsigned sent_on_pair = fake_stats().data_sent, tx_direct = info(&alice, b).tx_direct;
        CHECK(send_messages(&alice, &bob, b, 40, first) >= relay_arrive(40, drop, 2) && send_messages(&bob, &alice, a, 40, first + 40) >= relay_arrive(40, drop, 2), "on the relay alone messages arrive");
        first += 80;
        CHECK(fake_stats().data_sent == sent_on_pair && info(&alice, b).tx_direct == tx_direct, "and none goes over the pair (%u datagrams)", fake_stats().data_sent - sent_on_pair);
        // the wire opens: found again
        fake_wire_both(101, 102, FAKE_WIRE_OPEN, 0);
        CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "with the wire open again a new agent finds the pair (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
        exchange_direct(&alice, &bob, drop, "after the recovery", &first);
    }

    // the wire opening and closing every 2 s: the pair goes suspect and direct again, never down; no agent is made or closed
    {
        const FakeStats before = fake_stats();
        const unsigned lost_a = view_of(&alice).lost, lost_b = view_of(&bob).lost;
        Watch w = {.a = &alice, .b = &bob, .ia = a, .ib = b, .wire_blocked = 0};
        PUT(alice.expect_from, b), PUT(bob.expect_from, a);
        static uint8_t buf[COOP_EVENT_MAX];
        const unsigned ga = GET(alice.ev_got), gb = GET(bob.ev_got), ma = GET(alice.got), mb = GET(bob.got);
        for (unsigned k = 0; k < 3; k++) {
            event_fill(buf, 20 + k);
            coop_sess_send_event(alice.sess, b, COOP_K_TEST, buf, event_size(20 + k));
            coop_sess_send_event(bob.sess, a, COOP_K_TEST, buf, event_size(20 + k));
        }
        const unsigned sent = traffic(&alice, &bob, &first, 12000, 60, tick_flap, &w, 0, NULL);
        fake_wire_both(101, 102, FAKE_WIRE_OPEN, 0);
        CHECK(w.saw_suspect && !w.saw_wait, "the pair was suspect and was not down (suspect %d, down %d)", w.saw_suspect, w.saw_wait);
        CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), 15000), "and is direct again when the wire stays open (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
        const FakeStats after = fake_stats();
        CHECK(after.opened == before.opened && after.closed == before.closed, "no agent was made or closed (%u made, %u closed)", after.opened - before.opened, after.closed - before.closed);
        CHECK(WAIT_FOR(GET(alice.ev_got) - ga >= 3 && GET(bob.ev_got) - gb >= 3, 20000), "no reliable event was lost (%u and %u of 3)", GET(alice.ev_got) - ga, GET(bob.ev_got) - gb);
        coop_sleep_ms(500);
        CHECK(GET(alice.ev_got) - ga == 3 && GET(bob.ev_got) - gb == 3 && !GET(alice.ev_dups) && !GET(bob.ev_dups), "each once");
        CHECK(!GET(alice.dups) && !GET(bob.dups) && !GET(alice.wrong) && !GET(bob.wrong), "no message twice, none from the wrong member");
        CHECK(GET(alice.got) - ma > sent / 4 && GET(bob.got) - mb > sent / 4, "a good share of the messages arrived (%u and %u of %u)", GET(alice.got) - ma, GET(bob.got) - mb, sent);
        CHECK(view_of(&alice).lost == lost_a && view_of(&bob).lost == lost_b, "the copies that came twice were not counted as lost (%u and %u more)", view_of(&alice).lost - lost_a, view_of(&bob).lost - lost_b);
    }

    // 30 % of the pair's datagrams lost both ways: the pair never goes down
    {
        const FakeStats before = fake_stats();
        Watch w = {.a = &alice, .b = &bob, .ia = a, .ib = b};
        fake_wire_both(101, 102, FAKE_WIRE_LOSS, 30);
        PUT(alice.expect_from, b), PUT(bob.expect_from, a);
        const unsigned ma = GET(alice.got), mb = GET(bob.got);
        const unsigned sent = traffic(&alice, &bob, &first, 9000, 30, tick_watch, &w, 0, NULL);
        coop_sleep_ms(300);
        CHECK(!w.saw_wait, "with 30 %% lost the pair was never down");
        const unsigned ra = GET(alice.got) - ma, rb = GET(bob.got) - mb;
        // (the fake wire throws 30 % of the pair's datagrams away, each on its own draw: of `sent` messages each way at least binom_at_least(sent, 70) arrive,
        // more when the pair is suspect for a while and the relay's copy comes too)
        const unsigned need = binom_at_least(sent, 70, 2);
        CHECK(ra >= need && rb >= need && ra <= sent && rb <= sent, "about 70 %% of the messages arrived, none twice (%u and %u of %u, at least %u)", ra, rb, sent, need);
        CHECK(!GET(alice.dups) && !GET(bob.dups) && !GET(alice.wrong) && !GET(bob.wrong), "none twice, none from the wrong member");
        CHECK(fake_stats().opened == before.opened && fake_stats().closed == before.closed, "no agent was made or closed");
        const unsigned wire_sent = fake_stats().data_sent - before.data_sent, wire_lost = fake_stats().data_lost - before.data_lost;
        CHECK(wire_lost >= binom_at_least(wire_sent, 30, 1), "and the wire lost 30 %% of its datagrams (%u of %u lost, at least %u)", wire_lost, wire_sent, binom_at_least(wire_sent, 30, 1));
        events_both(&alice, &bob, 30, 3, 30000, "with 30 % lost");
        fake_wire_both(101, 102, FAKE_WIRE_OPEN, 0);
        CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), 15000), "the pair is direct");
    }

    // consent withdrawn between two steps of Alice: her next message goes through the relay and her agent closes in that step
    {
        PUT(bob.expect_from, a);
        player_pause(&alice);
        give_consent(&alice, 0);
        enum { QUEUED = 20 };   // (at drop: 20 messages through the relay, so that the bound below is more than none: of 10 the chance that none arrives is 6e-6)
        for (unsigned k = 0; k < QUEUED; k++) {
            uint8_t m[9];
            memcpy(m, "probe", 5);
            coop_u32_pack(m + 5, 4, first + k);
            m[4] = 0;
            coop_sess_send(alice.sess, b, COOP_K_TEST, m, sizeof m);
        }
        const unsigned txd = info(&alice, b).tx_direct, tx = tx_of(&alice), closed = fake_stats().closed, got = GET(bob.got);
        coop_sess_step(alice.sess);
        CHECK(info(&alice, b).tx_direct == txd, "the %d messages queued after the acceptance was withdrawn did not go over the pair (%u more)", QUEUED, info(&alice, b).tx_direct - txd);
        CHECK(tx_of(&alice) - tx >= QUEUED, "they went through the relay (%u datagrams)", tx_of(&alice) - tx);
        CHECK(fake_stats().closed > closed && info(&alice, b).state == COOP_PATH_RELAY, "and her agent was closed in that step: the pair is the relay");
        player_resume(&alice);
        CHECK(WAIT_FOR(GET(bob.got) >= got + relay_arrive(QUEUED, drop, 1), 5000), "Bob got them (%u of %d)", GET(bob.got) - got, QUEUED);
        first += QUEUED;
        give_consent(&alice, 1u << b);
        CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "accepted again, the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    }

    // a flood of good frames over Bob's pair, past the budget of a member
    {
        Frame base;
        CHECK(last_frame(102, &base) && base.h.src == b && base.h.dst == a, "Bob's last datagram over the pair is a message from member 2 to member 1");
        uint8_t frame[COOP_MAX_DGRAM];
        PUT(alice.expect_from, 0);
        const unsigned got = GET(alice.got), limited = info(&alice, b).limited;
        const uint32_t ahead = base.counter + 100000;
        const unsigned flood = 3000;
        // The flood is paced by the clock, not by the sleep: Windows sleeps 5 ms for about 15.6 ms when the process has not raised its
        // timer resolution (this fixture does not; the game does), which made 100 sleeps last 1.6 s and the bucket take 1,700 frames.
        // A sleep that was too long is made up for by the next batches, and the bound follows the time the flood really took.
        const uint64_t flood_start = coop_now_ms();
        for (unsigned k = 0; k < flood; k++) {
            const size_t n = make_frame(frame, &base, COOP_T_DATA, 0, b, a, ahead + k, 6000 + k % 2000, 0);
            fake_inject(101, 102, frame, n);
            if (k % 30 == 29) {
                const uint64_t due = flood_start + 5u * ((k + 1) / 30), now = coop_now_ms();
                if (now < due) coop_sleep_ms((uint32_t)(due - now));
            }
        }
        const unsigned flood_ms = (unsigned)(coop_now_ms() - flood_start);
        coop_sleep_ms(500);
        const unsigned taken = GET(alice.got) - got, refused = info(&alice, b).limited - limited;
        const unsigned most = 960 + 480 * flood_ms / 1000 + 300;   // the burst, what the bucket refills in that time, and 300 of slack
        CHECK(taken >= 800 && taken <= most, "a member's budget of 480 a second (and a burst of twice that) took %u of %u good frames sent in %u ms (at most %u)", taken, flood, flood_ms, most);
        CHECK(refused >= 1000 && taken + refused >= flood - 100, "and the pair counted the %u it refused (the %u more it took, and the ring's)", refused, taken);
        CHECK(in_room(&alice, 4) && info(&alice, b).state != COOP_PATH_WAIT, "Alice is in the room, and the pair is not down");
    }

    player_end(&dave);
    player_end(&carol);
    player_end(&bob);
    player_end(&alice);
    CHECK(WAIT_FOR(fake_stats().live == 0, 5000), "no agent is left open when the sessions end (%u)", fake_stats().live);
    CHECK(!log_count("(127.0.0.1)") && !log_count("127.0.0.1:"), "no address was logged");
}


// ---- --cpu

#ifdef TEST_THREAD_CPU
static void count_tick(uint64_t now_ms, void *user) {
    (void)now_ms;
    __atomic_add_fetch(&((Player *)user)->ticks, 1, __ATOMIC_RELAXED);
}

// CPU time (user and kernel) of a thread in ms, -1 when it cannot be read: Linux reads /proc/self/task/<id>/stat (tid is the thread's
// id), Windows GetThreadTimes (tid is a handle of it; the clock of that call ticks about every 15.6 ms, fine over 4 s).
static double thread_cpu_ms(uintptr_t tid) {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!tid || !GetThreadTimes((HANDLE)tid, &created, &exited, &kernel, &user)) return -1;
    const uint64_t k = ((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime, u = ((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime;
    return (double)(k + u) / 10000.0;   // (100 ns units)
#else
    char path[64], line[1024];
    unsigned long ut = 0, st = 0;
    snprintf(path, sizeof path, "/proc/self/task/%lu/stat", (unsigned long)tid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    const char *got = fgets(line, sizeof line, f);
    fclose(f);
    const char *p = got ? strrchr(line, ')') : NULL;
    if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) != 2) return -1;
    return (double)(ut + st) * 1000.0 / (double)sysconf(_SC_CLK_TCK);
#endif
}
#endif

// What the session thread costs: Alice's thread CPU in 4 s with no pair (the 8 ms step), with a direct pair idle, and with a direct pair
// and 60 messages a second each way (the 2 ms step): printed, and none may be a busy loop (under 20 % of a core)
static void check_cpu(const char *server) {
    printf("coop-direct-test: the session thread's CPU with and without a direct pair\n");
#ifdef TEST_THREAD_CPU
#ifdef _WIN32
    __atomic_store_n(&want_thread_handle, 1, __ATOMIC_RELEASE);
#endif
    fake_reset();
    g_ice = &coop_ice_fake;
    Player alice, bob;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 101, COOP_DIRECT_ON);
    player_start(&bob, "Bob", 0xB0B, server, 0, 102, COOP_DIRECT_ON);
    if (!alice.sess || !bob.sess) FAIL_RET("a session did not start");
    coop_sess_on_tick(alice.sess, count_tick, &alice);
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "Bob is in the room");
    coop_sleep_ms(500);
    uintptr_t tid = GET(alice.tid);
    double c0 = thread_cpu_ms(tid);
    unsigned t0 = GET(alice.ticks);
    coop_sleep_ms(4000);
    const double relay_only = thread_cpu_ms(tid) - c0;
    const unsigned steps_relay = (GET(alice.ticks) - t0) / 4;
    give_consent(&alice, 1u << 2);
    give_consent(&bob, 1u << 1);
    CHECK(WAIT_FOR(is_direct(&alice, 2, &bob, 1), DIRECT_WAIT_MS), "the pair came up");
    coop_sleep_ms(500);
    c0 = thread_cpu_ms(tid);
    t0 = GET(alice.ticks);
    coop_sleep_ms(4000);
    const double idle = thread_cpu_ms(tid) - c0;
    const unsigned steps_pair = (GET(alice.ticks) - t0) / 4;
    uint32_t first = 0;
    c0 = thread_cpu_ms(tid);
    traffic(&alice, &bob, &first, 4000, 16, NULL, NULL, 0, NULL);
    const double busy = thread_cpu_ms(tid) - c0;
    printf("coop-direct-test: steps: Alice's session thread takes %u steps a second with no pair (the 8 ms wait) and %u with a direct pair\n", steps_relay, steps_pair);
    CHECK(steps_relay <= 140 && steps_pair >= 300 && steps_pair <= 700, "the step is 8 ms with no pair and 2 ms with a direct pair (%u and %u steps a second)", steps_relay, steps_pair);
    printf("coop-direct-test: cpu: Alice's session thread, 4 s each: no pair %.0f ms, a direct pair idle %.0f ms, a direct pair and about 60 messages a second each way %.0f ms\n", relay_only, idle, busy);
    CHECK(relay_only >= 0 && idle >= 0 && busy >= 0 && relay_only < 800 && idle < 800 && busy < 800, "no busy loop: each under 800 ms in 4 s");
    player_end(&bob);
    player_end(&alice);
#ifdef _WIN32
    if (tid) CloseHandle((HANDLE)tid);
    __atomic_store_n(&want_thread_handle, 0, __ATOMIC_RELEASE);
#endif
#else
    (void)server;
#endif
}

// ---- --settings

// The Co-op tab's Direct connections row (coop_set_direct_mode): the process's session, in the room it is in, follows at once and
// never leaves it; the path layer exists exactly while the mode is not off. The environment's HOS_COOP_DIRECT holds the setting for
// the run, so the call is refused then.
static void check_tab_mode(void) {
    const char *probe_line = "coop: coop_direct=probe (from the Co-op tab): a direct path is looked for to each member you accept, from local UDP ports 24690 to 24699, with the relay's own address as the STUN server; every message of the game still goes through the relay";
    const char *on_line = "coop: coop_direct=on (from the Co-op tab): a direct path is looked for to each member you accept, from local UDP ports 24690 to 24699, with the relay's own address as the STUN server; a message goes over a direct path to a member once one is proven, and through the relay otherwise";
    const char *off_line = "coop: coop_direct=off (from the Co-op tab): direct paths are closed; every message of the game goes through the relay";
    CoopPathInfo info;
    CHECK(!coop_set_direct_mode(-1) && !coop_set_direct_mode(3), "a number that is no mode is refused");
    CHECK(!coop_path_info(1, &info), "no path layer while coop_direct is off");
    CHECK(coop_set_direct_mode(COOP_DIRECT_PROBE), "probe is taken");
    CHECK(WAIT_FOR(coop_path_info(1, &info) == 1, 10000), "the session in the room makes its path layer, with no restart");
    CHECK(log_count(probe_line) == 1 && log_count("direct paths: probing; every message of the game still goes through the relay") == 1, "and says what it does");
    CHECK(coop_set_direct_mode(COOP_DIRECT_PROBE), "the same mode again is taken");
    coop_sleep_ms(300);
    CHECK(log_count(probe_line) == 1 && log_count("direct paths: probing") == 1, "and changes nothing");
    CHECK(coop_set_direct_mode(COOP_DIRECT_ON), "on is taken");
    CHECK(WAIT_FOR(log_count("direct paths: on; a message goes over a direct path to a member once one is proven, and through the relay otherwise") == 1, 10000),
          "the paths are made again for on");
    CHECK(log_count(on_line) == 1 && coop_path_info(1, &info) == 1, "the line for on, and the layer is there");
    CHECK(coop_set_direct_mode(COOP_DIRECT_OFF), "off is taken");
    CHECK(WAIT_FOR(coop_path_info(1, &info) == 0, 10000), "no path layer once it is off");
    CHECK(log_count(off_line) == 1, "the line for off");
    setenv("HOS_COOP_DIRECT", "probe", 1);
    CHECK(!coop_set_direct_mode(COOP_DIRECT_ON), "the environment's setting holds for the run: the tab cannot change it");
    coop_sleep_ms(500);
    CHECK(!coop_path_info(1, &info) && log_count("(from the Co-op tab)") == 3, "and nothing changed");
    CHECK(log_count("created (member 1)") == 1 && log_count("left room") == 0, "the room was never left");
}

// The process's own session reads coop_direct from the environment (the options file is the same lines through hos_ini_text, which
// this fixture has none of): value is on, probe, something else, or off/unset. The line that says what it is, and what the
// session says when it is in a room.
static void check_settings(const char *relay, const char *value) {
    printf("coop-direct-test: coop_direct=%s from the environment\n", value);
    fake_reset();
    setenv("HOS_COOP", "1", 1);
    setenv("HOS_COOP_SERVER", relay, 1);
    setenv("HOS_COOP_NAME", "Settings", 1);
    if (strcmp(value, "unset") && strcmp(value, "tab")) setenv("HOS_COOP_DIRECT", value, 1);
    coop_set_direct(&coop_path_ops, &coop_ice_fake);
    if (!strcmp(value, "tab"))   // (before co-op was ever switched on there is no session to change: the first start reads the file, which the tab saves first)
        CHECK(coop_set_direct_mode(COOP_DIRECT_PROBE) && log_count("(from the Co-op tab)") == 0, "the tab's choice before co-op started changes nothing");
    coop_init();
    coop_command(COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(log_count("created (member 1)") == 1, 30000), "the process's session made a room");
    const int on = !strcmp(value, "on"), probe = !strcmp(value, "probe"), bogus = !strcmp(value, "maybe");
    if (on || probe) CHECK(WAIT_FOR(log_count("direct paths: ") == 1, 10000), "the session says what it does with direct paths, once");
    else coop_sleep_ms(1500);
    CHECK(log_count("coop: coop_direct=on (from HOS_COOP_DIRECT): a direct path is looked for to each member you accept, from local UDP ports 24690 to 24699, with the relay's own address as the STUN server; a message goes over a direct path to a member once one is proven, and through the relay otherwise") == on,
          "the line for coop_direct=on is there only for on");
    CHECK(log_count("coop: coop_direct=probe (from HOS_COOP_DIRECT): a direct path is looked for to each member you accept, from local UDP ports 24690 to 24699, with the relay's own address as the STUN server; every message of the game still goes through the relay") == probe,
          "the line for probe is there only for probe");
    CHECK(log_count("coop: coop_direct=maybe is not off, probe or on: direct paths stay off") == bogus, "and the one for a value nobody knows only for that");
    CHECK(log_count("direct paths: on; a message goes over a direct path to a member once one is proven, and through the relay otherwise") == on &&
              log_count("direct paths: probing; every message of the game still goes through the relay") == probe,
          "the session in the room says on or probing, as the setting says");
    if (!on && !probe && !bogus) CHECK(log_count("coop_direct") == 0, "off, and not set: no line about it");
    if (!strcmp(value, "tab")) check_tab_mode();
    coop_shutdown();
}

// ---- --stun-public

// coop_stun_public / HOS_COOP_STUN_PUBLIC as the process's own session reads it with coop_direct=probe: unset (the built-in two), off, a list with entries
// that can and cannot be used (one that is not host or host:port, an IPv6 address, one after the fourth: counted, never echoed, and no address is logged
// whatever the list says), and a list with none that can be used. Nothing is asked of anyone here: only what the session says it will do.
static void check_stun_public(const char *relay, const char *value) {
    printf("coop-direct-test: coop_stun_public=%s from the environment\n", value);
    fake_reset();
    setenv("HOS_COOP", "1", 1);
    setenv("HOS_COOP_SERVER", relay, 1);
    setenv("HOS_COOP_NAME", "Settings", 1);
    setenv("HOS_COOP_DIRECT", "probe", 1);
    const int unset = !strcmp(value, "unset"), off = !strcmp(value, "off"), list = !strcmp(value, "list"), none = !strcmp(value, "none");
    if (list) setenv("HOS_COOP_STUN_PUBLIC", "my.stun.test:3479, 192.0.2.7 ,[::1]:3478,x:y,a.test,b.test,c.test", 1);
    else if (none) setenv("HOS_COOP_STUN_PUBLIC", "x:y ::1", 1);
    else if (off) setenv("HOS_COOP_STUN_PUBLIC", "off", 1);
    coop_set_direct(&coop_path_ops, &coop_ice_fake);
    coop_init();
    CHECK(WAIT_FOR(log_count("coop: coop_direct=probe (from HOS_COOP_DIRECT)") == 1, 10000), "the session read coop_direct");
    coop_sleep_ms(300);
    CHECK(log_count("coop: when the STUN server of the direct paths reports a private address, a public STUN server is asked (stun.l.google.com, then stun.cloudflare.com); coop_stun_public=off turns that off") == unset,
          "the built-in two are named only when the setting is empty");
    CHECK(log_count("coop: coop_stun_public is off: no public STUN server is asked, whatever the STUN server of the direct paths reports") == off, "off is said only for off");
    CHECK(log_count("coop: coop_stun_public: when the STUN server of the direct paths reports a private address, the 4 public STUN servers of coop_stun_public are asked, in order, until one answers") == list,
          "a list says how many of its entries are used (four of seven)");
    CHECK(log_count("coop: coop_stun_public: 3 entries are not a host or host:port of an IPv4 server, or come after the fourth, and are not used") == list,
          "and how many are not (an IPv6 address, one that is no host:port, the fifth)");
    CHECK(log_count("coop: coop_stun_public: 2 entries are not a host or host:port of an IPv4 server, or come after the fourth, and are not used") == none &&
              log_count("coop: coop_stun_public: no usable server: no public STUN server is asked") == none,
          "a list of nothing usable says so");
    CHECK(log_count("192.0.2.7") == 0 && log_count("my.stun.test") == 0 && log_count("a.test") == 0 && log_count("3479") == 0,
          "no entry of a list of the player's own, and no address, is in the log");
    coop_shutdown();
}

// ---- --hosted

// The room's relay runs on the maker's PC: the process's own session makes the room (HOS_COOP_HOST), another session joins it. The
// maker's relay is one hop from the joiner, and its agents would learn 127.0.0.1 from it as their public address: neither makes an
// agent for the other, whatever they accepted, and their messages go through that relay.
static void check_hosted(void) {
    printf("coop-direct-test: the room's relay runs on the maker's PC, coop_direct=on\n");
    fake_reset();
    CoopUdp *probe = coop_udp_open(0);
    const unsigned port = probe ? coop_udp_port(probe) : 0;
    if (probe) coop_udp_close(probe);
    char server[64];
    snprintf(server, sizeof server, "127.0.0.1:%u", port);
    printf("coop-direct-test: relay port %u\n", port);   // (the driver compares it with what a router mapping was asked for)
    setenv("HOS_COOP", "1", 1);
    setenv("HOS_COOP_HOST", "1", 1);
    setenv("HOS_COOP_SERVER", server, 1);
    setenv("HOS_COOP_NAME", "Maker", 1);
    setenv("HOS_COOP_DIRECT", "on", 1);
    g_ice = &coop_ice_fake;
    coop_set_direct(&coop_path_ops, &coop_ice_fake);
    Player maker;
    memset(&maker, 0, sizeof maker);
    coop_on_message(COOP_K_TEST, on_test_message, &maker);
    coop_init();
    coop_command(COOP_CMD_CREATE, ROOM_SECRET);
    CoopView mv;
    CHECK(WAIT_FOR((coop_view_get(&mv), mv.state == COOP_JOINED), 30000), "the maker's game made the room");
    CHECK(log_count("hosting on this PC, UDP port") == 1, "and hosts its relay");
    Player bob;
    player_start(&bob, "Bob", 0xB0B, server, 0, 102, COOP_DIRECT_ON);
    if (!bob.sess) FAIL_RET("Bob's session did not start");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&bob, 2) && (coop_view_get(&mv), mv.n == 2), ROSTER_WAIT_MS), "Bob joined it");
    coop_view_get(&mv);
    coop_accept_members(&mv, 1u << 2);
    give_consent(&bob, 1u << 1);
    CHECK(WAIT_FOR(log_count("coop[Bob]: path to member 1: its relay runs on its PC; no direct path is needed") == 1, 20000), "Bob is told the relay runs on the maker's PC and makes no pair");
    coop_sleep_ms(3000);
    const CoopPathInfo i = info(&bob, 1);
    CHECK(i.skip && i.state == COOP_PATH_RELAY && fake_stats().opened == 0, "no agent was made by either (Bob's pair: skip %d, state %d; %u agents)", i.skip, i.state, fake_stats().opened);
    PUT(bob.expect_from, 1);
    const unsigned maker_got = GET(maker.got);
    CHECK(send_messages(&bob, &maker, 1, 40, 0) >= 38, "Bob's messages reach the maker");
    uint32_t first = 100;
    const unsigned bob_got = GET(bob.got);
    for (unsigned k = 0; k < 40; k++) {
        uint8_t m[9];
        memcpy(m, "probe", 5);
        coop_u32_pack(m + 5, 4, first + k);
        m[4] = 0;
        coop_send_to(2, COOP_K_TEST, m, sizeof m);
        coop_sleep_ms(15);
    }
    coop_sleep_ms(300);
    CHECK(GET(bob.got) - bob_got >= 38 && GET(maker.got) - maker_got >= 38 && !GET(bob.dups) && !GET(maker.dups), "and the maker's reach Bob: %u and %u of 40, none twice", GET(maker.got) - maker_got, GET(bob.got) - bob_got);
    CHECK(info(&bob, 1).tx_direct == 0 && info(&bob, 1).rx_direct == 0, "none of them over a pair");
    player_end(&bob);
    coop_shutdown();
}

// ---- --portmap

// The router mapping of the direct paths' port (HOS_COOP_PORTMAP with HOS_COOP_PORTMAP_TEST_GATEWAY, which tests/test_coop_portmap_ice.py
// sets for this process and answers as a gateway on loopback). The driver reads the gateway's side and this process tells it where the
// run is: "PHASE name" and then a wait for its "go", "PORTS ..." for the local ports the agents are bound to.
static void phase(const char *name) {
    printf("PHASE %s\n", name);
    fflush(stdout);
    char line[32];
    CHECK(fgets(line, sizeof line, stdin) && !strncmp(line, "go", 2), "the driver did not say go after phase %s", name);
}

static const uint8_t MAPPED_IP[4] = {8, 8, 4, 4};   // (the address the driver's gateway answers when it has one to offer)

// Two players with the fake backend, whose agents each have a port of their own. The gateway answers 8.8.4.4 and the internal port plus
// ext_add (offered: the address is public, so it is offered to the other player as one more candidate; the fake refuses to send to it).
static void check_portmap(const char *server, int mode, int offered, unsigned ext_add) {
    printf("coop-direct-test: the router mapping of the direct paths' port, the fake backend, coop_direct=%s%s\n", mode == COOP_DIRECT_ON ? "on" : "probe",
           offered ? "" : ", no address to offer");
    fake_reset();
    g_ice = &coop_ice_fake;
    g_give_up = 30000;   // (the pairs are held up below until the address has been offered: no give-up before that)
    Player alice, bob;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 101, mode);
    player_start(&bob, "Bob", 0xB0B, server, 0, 102, mode);
    if (!alice.sess || !bob.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "both are in it");
    const int a = view_of(&alice).self, b = view_of(&bob).self;

    // in a room and nobody accepted anyone: no agent, so no port the router could be asked about
    coop_sleep_ms(1500);
    CHECK(fake_stats().opened == 0, "no agent was made (%u)", fake_stats().opened);
    phase("room");

    // accepted both ways, with the wire between them blocked: the agents open and gather; the router is asked for each one's port
    // and, answering a public address, it is offered to the other player in the next CANDIDATES message
    fake_wire_both(101, 102, FAKE_WIRE_BLOCK, 0);
    give_consent(&alice, 1u << b);
    give_consent(&bob, 1u << a);
    CHECK(WAIT_FOR(fake_port(101) && fake_port(102), 20000), "both agents are open");
    const uint16_t pa = fake_port(101), pb = fake_port(102);
    printf("PORTS %u %u\n", pa, pb);
    if (offered) {
        CHECK(WAIT_FOR(fake_has_remote(102, COOP_CAND_SRFLX, MAPPED_IP, (uint16_t)(pa + ext_add)) && fake_has_remote(101, COOP_CAND_SRFLX, MAPPED_IP, (uint16_t)(pb + ext_add)), 20000),
              "each was offered the other's mapped address, as a server-reflexive candidate with the router's own port");
    } else {
        coop_sleep_ms(2000);
        CHECK(!fake_has_remote(102, COOP_CAND_SRFLX, MAPPED_IP, (uint16_t)(pa + ext_add)) && !fake_has_remote(101, COOP_CAND_SRFLX, MAPPED_IP, (uint16_t)(pb + ext_add)),
              "no mapped address was offered");
    }
    phase("mapped");
    fake_wire_both(101, 102, FAKE_WIRE_OPEN, 0);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "with the wire open the pair comes up (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    const unsigned refused = fake_stats().external_refused;
    CHECK(offered ? refused > 0 : refused == 0, "the agents %s the mapped address, which the fake never sends to (%u attempts)", offered ? "checked" : "had none to check", refused);
    CHECK(fake_port(101) == pa && fake_port(102) == pb, "and the agents are the ones the router was asked about");
    phase("direct");   // (the driver waits for each mapping's renewal: the gateway grants 8 s)

    // Alice withdraws her acceptance: her agent closes at once, her mapping is asked removed; Bob's pair goes when she is silent
    give_consent(&alice, 0);
    CHECK(WAIT_FOR(fake_port(101) == 0, 5000), "Alice's agent is closed at once");
    CHECK(fake_port(102) == pb, "Bob's is not (he finds out when she has gone silent)");
    phase("withdrawn");
    CHECK(WAIT_FOR(fake_stats().live == 0, 30000), "Bob's agent goes when she has (%u live)", fake_stats().live);
    phase("released");

    // accepted again: new agents, and the router is asked about their ports
    give_consent(&alice, 1u << b);
    CHECK(WAIT_FOR(is_direct(&alice, b, &bob, a), DIRECT_WAIT_MS), "accepted again, the pair comes back (Alice %d, Bob %d)", info(&alice, b).state, info(&bob, a).state);
    printf("PORTS %u %u\n", fake_port(101), fake_port(102));
    phase("again");

    // the sessions end: every mapping is asked removed before they are gone
    player_end(&bob);
    player_end(&alice);
    CHECK(WAIT_FOR(fake_stats().live == 0, 5000), "no agent is left open (%u)", fake_stats().live);
    phase("ended");
    CHECK(!log_count("8.8.4.4"), "the router's address is in no log line");
}

// The game's own session, which runs on the coop thread of host/coop.c (coop_init) and not on a thread of this file: a player in a room
// with a pair being looked for, whose router mapping is asked removed when co-op is switched off, and the coop thread does not end
// before the gateway's answer has been read (or 100 ms are over). The game accepts no loopback address, so its pair never comes up:
// its agent is open and has its port, which is all the mapping needs.
static void check_portmap_game(const char *server) {
    printf("coop-direct-test: the router mapping of the direct paths' port, in the game's own session, switched off in a room\n");
    fake_reset();
    setenv("HOS_COOP", "1", 1);
    setenv("HOS_COOP_SERVER", server, 1);
    setenv("HOS_COOP_NAME", "Game", 1);
    setenv("HOS_COOP_DIRECT", "probe", 1);
    g_ice = &coop_ice_fake;
    g_give_up = 30000;
    coop_set_direct(&coop_path_ops, &coop_ice_fake);
    Player alice;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 101, COOP_DIRECT_PROBE);
    if (!alice.sess) FAIL_RET("Alice's session did not start");
    coop_init();
    coop_command(COOP_CMD_CREATE, ROOM_SECRET);   // (the game makes the room: member 1, so its agent is the controlling one and opens first)
    CoopView gv;
    CHECK(WAIT_FOR((coop_view_get(&gv), gv.state == COOP_JOINED), 30000), "the game's session made the room");
    coop_sess_command(alice.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && (coop_view_get(&gv), gv.n == 2), ROSTER_WAIT_MS), "Alice joined it");
    coop_view_get(&gv);
    coop_accept_members(&gv, 1u << 2);
    give_consent(&alice, 1u << 1);
    CHECK(WAIT_FOR(fake_port(24690) && fake_port(101), 20000), "both agents are open (the game's is labelled with the first port of its range)");
    printf("PORTS %u %u\n", fake_port(101), fake_port(24690));
    phase("up");
    coop_configure(0, "Game", NULL);   // (the settings page's switch: the thread is asked to end and waited for, at most 400 ms)
    CHECK(WAIT_FOR(log_count("direct paths: UDP mapping removal confirmed by the gateway") == 1, 1000),
          "the game's mapping was asked removed and the answer read before its thread ended (Alice's, still held, is not what was counted)");
    phase("off");
    coop_shutdown();
    player_end(&alice);
    phase("ended");
    CHECK(!log_count("8.8.4.4"), "the router's address is in no log line");
}

// ---- --real

#ifdef COOP_TEST_JUICE
typedef struct {
    CoopUdp *sock;
    CoopThread thread;
    volatile int stop;
    unsigned requests;
    uint8_t fake_ip[4];                 // not all zero: the address every answer names (a public one that the loopback server cannot see), with the real source port
    uint16_t ports[8];                  // the distinct source ports it was asked from (read once the thread has ended)
    unsigned nports;
} Stun;

static void stun_main(void *arg) {
    Stun *s = arg;
    uint8_t buf[256];
    while (!GET(s->stop)) {
        CoopAddr from;
        const int n = coop_udp_recv(s->sock, buf, sizeof buf, &from, 20);
        if (n < 20 || (buf[0] & 0xC0) || buf[4] != 0x21 || buf[5] != 0x12 || buf[6] != 0xA4 || buf[7] != 0x42 || buf[0] != 0 || buf[1] != 1) continue;
        __atomic_add_fetch(&s->requests, 1, __ATOMIC_RELAXED);
        unsigned seen = 0;
        for (unsigned k = 0; k < s->nports; k++) seen |= s->ports[k] == from.port;
        if (!seen && s->nports < 8) s->ports[s->nports++] = from.port;
        uint8_t r[32];
        memset(r, 0, sizeof r);
        r[0] = 0x01, r[1] = 0x01, r[2] = 0, r[3] = 12;            // Binding success response (0x0101: the fixture's first answers were 0x0001, a request, which no agent takes), 12 bytes of attributes
        memcpy(r + 4, buf + 4, 16);                               // the cookie and the transaction id
        r[20] = 0x00, r[21] = 0x20, r[22] = 0, r[23] = 8;         // XOR-MAPPED-ADDRESS
        r[25] = 0x01;                                             // IPv4
        const uint16_t xport = (uint16_t)(from.port ^ 0x2112u);
        r[26] = (uint8_t)(xport >> 8), r[27] = (uint8_t)xport;
        const uint8_t cookie[4] = {0x21, 0x12, 0xA4, 0x42};
        const uint8_t *named = s->fake_ip[0] ? s->fake_ip : from.ip + 12;
        for (int i = 0; i < 4; i++) r[28 + i] = named[i] ^ cookie[i];
        coop_udp_send(s->sock, &from, r, sizeof r);
    }
}

static void check_real(const char *server, int mode, int with_public) {
    printf("coop-direct-test: three sessions, libjuice over loopback, coop_direct=%s; Alice and Bob use a STUN server of this file, Carol the relay's own%s\n", mode == COOP_DIRECT_ON ? "on" : "probe",
           with_public ? "; Alice and Bob list a public STUN server of this file too, which names a public address" : "");
    Stun stun, pub;
    memset(&stun, 0, sizeof stun);
    memset(&pub, 0, sizeof pub);
    stun.sock = coop_udp_open(0);
    if (!stun.sock || !coop_thread_start(&stun.thread, stun_main, &stun)) FAIL_RET("the STUN server did not start");
    char stun_text[64], pub_text[64];
    snprintf(stun_text, sizeof stun_text, "127.0.0.1:%u", coop_udp_port(stun.sock));
    g_stun = stun_text;
    if (with_public) {
        pub.fake_ip[0] = 203, pub.fake_ip[1] = 0, pub.fake_ip[2] = 113, pub.fake_ip[3] = 55;
        pub.sock = coop_udp_open(0);
        if (!pub.sock || !coop_thread_start(&pub.thread, stun_main, &pub)) FAIL_RET("the public STUN server did not start");
        snprintf(pub_text, sizeof pub_text, "127.0.0.1:%u", coop_udp_port(pub.sock));
        g_public_stun = pub_text;
    }
    g_ice = &coop_ice_juice;
    if (!g_ports) FAIL_RET("--real needs --ports N (16 UDP ports a player from N)");
    Player alice, bob, carol;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 1, mode);
    player_start(&bob, "Bob", 0xB0B, server, 0, 2, mode);
    g_stun = NULL;   // (Carol: no coop_stun, so the relay the harness runs answers her agents' STUN requests)
    g_public_stun = NULL;
    player_start(&carol, "Carol", 0xCA201, server, 0, 3, mode);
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
    if (with_public) {
        CHECK(WAIT_FOR(GET(pub.requests) >= 2 && log_count("direct paths: public STUN server fixture answered") == 2, 10000),
              "the public STUN server was asked, and both Alice and Bob took its answer (%u requests, %d answers)", GET(pub.requests),
              log_count("direct paths: public STUN server fixture answered"));
        CHECK(log_count("asking a public STUN server") == 2 && log_count("no public STUN server answered") == 0, "each asked once (%d), and none failed", log_count("asking a public STUN server"));
    }
    uint32_t first = 0;
    if (mode == COOP_DIRECT_ON) {
        exchange_direct(&alice, &bob, 0, "over libjuice (mode on)", &first);
        exchange_direct(&alice, &carol, 0, "with the third player (mode on)", &first);
        PUT(bob.expect_from, 1), PUT(carol.expect_from, 1);
        const unsigned tx = tx_of(&alice), gb = GET(bob.got), gc = GET(carol.got);
        send_burst(&alice, 0, 20, first);
        first += 20;
        CHECK(GET(bob.got) - gb == 20 && GET(carol.got) - gc == 20 && !GET(bob.dups) && !GET(carol.dups), "an ALL message reaches both once (%u, %u of 20)", GET(bob.got) - gb, GET(carol.got) - gc);
        CHECK(tx_of(&alice) - tx < 15, "over the two pairs, none through the relay (%u datagrams to it: the PINGs)", tx_of(&alice) - tx);
    } else {
        exchange(&alice, &bob, 0, "over libjuice (probe mode)", &first, 25);
        exchange(&alice, &carol, 0, "with the third player", &first, 25);
    }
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
    if (with_public) {   // the question came from each player's one ICE socket: the port the relay-side server saw is the port the public one did
        PUT(pub.stop, 1);
        coop_thread_join(&pub.thread, 2000);
        coop_udp_close(pub.sock);
        unsigned shared = 0;
        for (unsigned i = 0; i < pub.nports; i++)
            for (unsigned k = 0; k < stun.nports; k++) shared += pub.ports[i] == stun.ports[k];
        CHECK(pub.nports == 2 && shared == 2, "the public STUN server was asked from the two ICE sockets that the first server saw, one for each of Alice and Bob (%u ports, %u of them shared)", pub.nports, shared);
    }
}

// ---- --portmap --real

#ifdef __linux__
// The inodes of the sockets this process has open (a link of /proc/self/fd reads "socket:[inode]"), at most cap of them.
static unsigned own_sockets(unsigned long *out, unsigned cap) {
    DIR *d = opendir("/proc/self/fd");
    unsigned n = 0;
    struct dirent *e;
    while (d && n < cap && (e = readdir(d))) {
        char path[300], link[64];
        unsigned long inode;
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        const ssize_t len = readlink(path, link, sizeof link - 1);
        if (len <= 0) continue;
        link[len] = 0;
        if (sscanf(link, "socket:[%lu]", &inode) == 1) out[n++] = inode;
    }
    if (d) closedir(d);
    return n;
}

// The distinct local ports of this process's UDP sockets bound in [first, first + 9], from /proc/net/udp and udp6: the socket of libjuice's
// one registry for a player. Those files list every process's sockets, and the ranges of other runs and tests are not reserved: another
// run's libjuice or relay, or the 64 ports in a row that another test's free-port search binds for a moment, can be in a range of this one,
// so only the sockets this process holds are counted. The driver gives ranges below the one the kernel picks from for a socket that names
// no port (quiet_ports in tests/test_coop_portmap_ice.py): this process's own sockets to the relay and the router take their ports there.
static unsigned bound_ports(unsigned first, uint16_t out[10]) {
    static const char *const files[] = {"/proc/net/udp", "/proc/net/udp6"};
    unsigned long mine[1024];
    const unsigned owned = own_sockets(mine, 1024);
    unsigned n = 0;
    for (int f = 0; f < 2; f++) {
        FILE *fp = fopen(files[f], "r");
        char line[512];
        while (fp && fgets(line, sizeof line, fp)) {
            unsigned port;
            unsigned long inode;
            if (sscanf(line, "%*s %*[0-9A-Fa-f]:%x %*s %*s %*s %*s %*s %*s %*s %lu", &port, &inode) != 2 || port < first || port >= first + 10) continue;
            unsigned j = 0;
            while (j < owned && mine[j] != inode) j++;
            if (j == owned) continue;
            unsigned k = 0;
            while (k < n && out[k] != port) k++;
            if (k == n && n < 10) out[n++] = (uint16_t)port;
        }
        if (fp) fclose(fp);
    }
    return n;
}
#endif

// Three players on libjuice: each one's agents share one socket (one port), so the router is asked once for each player, for that
// socket's port, whatever the number of pairs; the mapping goes when the player leaves. The gateway of the driver answers a shared-
// range address (not offered), so no check is ever addressed to a mapped address in this run.
static void check_portmap_real(const char *server, int mode) {
    printf("coop-direct-test: the router mapping of the direct paths' port, libjuice over loopback, three players, coop_direct=%s\n", mode == COOP_DIRECT_ON ? "on" : "probe");
    if (!g_ports) FAIL_RET("--portmap --real needs --ports N (16 UDP ports a player from N)");
    g_ice = &coop_ice_juice;
    Player alice, bob, carol;
    player_start(&alice, "Alice", 0xA11CE, server, 0, 1, mode);
    player_start(&bob, "Bob", 0xB0B, server, 0, 2, mode);
    player_start(&carol, "Carol", 0xCA201, server, 0, 3, mode);
    if (!alice.sess || !bob.sess || !carol.sess) FAIL_RET("a session did not start");
    coop_sess_command(alice.sess, COOP_CMD_CREATE, ROOM_SECRET);
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_JOINED, 30000), "Alice made the room");
    coop_sess_command(bob.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 2) && in_room(&bob, 2), ROSTER_WAIT_MS), "Bob is in the room (member 2)");
    coop_sess_command(carol.sess, COOP_CMD_JOIN, ROOM_SECRET);
    CHECK(WAIT_FOR(in_room(&alice, 3) && in_room(&bob, 3) && in_room(&carol, 3), ROSTER_WAIT_MS), "all three are in it");
    coop_sleep_ms(1500);
    phase("room");   // nobody accepted anyone: no agent, no socket, nothing asked of the router
    give_consent(&alice, (1u << 2) | (1u << 3));
    give_consent(&bob, (1u << 1) | (1u << 3));
    give_consent(&carol, (1u << 1) | (1u << 2));
    CHECK(WAIT_FOR(is_direct(&alice, 2, &bob, 1) && is_direct(&alice, 3, &carol, 1) && is_direct(&bob, 3, &carol, 2), DIRECT_WAIT_MS), "all three pairs came up over libjuice");
#ifdef __linux__
    uint16_t pa[10], pb[10], pc[10];
    const unsigned na = bound_ports(g_ports + 16, pa), nb = bound_ports(g_ports + 32, pb), nc = bound_ports(g_ports + 48, pc);
    CHECK(na == 1 && nb == 1 && nc == 1, "each player's two agents share one UDP socket (%u, %u, %u ports bound)", na, nb, nc);
    printf("PORTS %u %u %u\n", na ? pa[0] : 0, nb ? pb[0] : 0, nc ? pc[0] : 0);
#endif
    phase("direct");
    coop_sess_command(alice.sess, COOP_CMD_LEAVE, "");
    coop_sess_command(bob.sess, COOP_CMD_LEAVE, "");
    coop_sess_command(carol.sess, COOP_CMD_LEAVE, "");
    CHECK(WAIT_FOR(view_of(&alice).state == COOP_LEFT && view_of(&bob).state == COOP_LEFT && view_of(&carol).state == COOP_LEFT, 5000), "all left");
    phase("left");   // every mapping is asked removed, in the steps that follow the leaving, with the sessions still there
    player_end(&carol);
    player_end(&bob);
    player_end(&alice);
    CHECK(!log_count("100.64"), "the router's address is in no log line");
}

// ---- --lab

// The files the three players of the lab signal each other with: dir/NAME.ROLE
static void lab_touch(const char *dir, const char *name, const char *role) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.%s", dir, name, role);
    FILE *f = fopen(path, "w");
    if (f) fclose(f);
}
static int lab_has(const char *dir, const char *name, const char *role) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.%s", dir, name, role);
    FILE *f = fopen(path, "r");
    if (f) fclose(f);
    return f != NULL;
}
static int lab_all(const char *dir, const char *name) { return lab_has(dir, name, "alice") && lab_has(dir, name, "bob") && lab_has(dir, name, "carol"); }

static void check_lab(const char *server, const char *role, const char *dir) {
    const int me = !strcmp(role, "alice") ? 1 : !strcmp(role, "bob") ? 2 : 3;
    printf("coop-direct-test: lab, %s (member %d)\n", role, me);
    if (!g_ports) FAIL_RET("--lab needs --ports N");
    g_ice = &coop_ice_juice;
    g_give_up = 8000, g_wait = 60000;
    g_loopback = 0;
    Player p;
    player_start(&p, role, 0x1AB00u + (uint64_t)me, server, 0, (unsigned)me, COOP_DIRECT_ON);
    if (!p.sess) FAIL_RET("the session did not start");
    if (me == 1) {
        coop_sess_command(p.sess, COOP_CMD_CREATE, ROOM_SECRET);
        CHECK(WAIT_FOR(view_of(&p).state == COOP_JOINED, 30000), "the room was made");
        lab_touch(dir, "in", "alice");
    } else {
        CHECK(WAIT_FOR(lab_has(dir, "in", me == 2 ? "alice" : "bob"), 60000), "the member before this one is in the room");
        coop_sess_command(p.sess, COOP_CMD_JOIN, ROOM_SECRET);
        CHECK(WAIT_FOR(view_of(&p).state == COOP_JOINED && view_of(&p).self == me, 30000), "joined as member %d", me);
        lab_touch(dir, "in", role);
    }
    CHECK(WAIT_FOR(lab_all(dir, "in") && in_room(&p, 3), 60000), "all three are in the room");
    CHECK(view_of(&p).self == me, "as member %d", me);
    give_consent(&p, 0xEu & ~(1u << me));
    // alice and bob are behind routers that keep a mapping per local port; carol's picks a new outside port for every destination
    const int easy1 = me == 1 ? 2 : me == 2 ? 1 : 0, hard = 3;
    int saw_hard_direct = 0;
    const uint64_t until = coop_now_ms() + 90000;
    for (;;) {
        for (int m = 1; m <= 3; m++) {
            if (m == me) continue;
            const int st = info(&p, m).state;
            if (m == hard || me == hard) saw_hard_direct |= st == COOP_PATH_DIRECT || st == COOP_PATH_SUSPECT;
        }
        const int easy_done = !easy1 || info(&p, easy1).state == COOP_PATH_DIRECT;
        int hard_done = 1;
        for (int m = 1; m <= 3; m++)
            if (m != me && (m == hard || me == hard)) hard_done &= info(&p, m).state == COOP_PATH_WAIT;
        if ((easy_done && hard_done) || coop_now_ms() > until) break;
        coop_sleep_ms(50);
    }
    if (easy1) {
        const CoopPathInfo i = info(&p, easy1);
        CHECK(i.state == COOP_PATH_DIRECT, "the pair with member %d, behind a router like this one's, is direct (state %d)", easy1, i.state);
        CHECK(!strcmp(i.pair, "srflx/srflx"), "and it is the pair of the two public addresses the relay's STUN answers made, srflx/srflx (%s)", i.pair);
        printf("lab %s: direct with member %d: %s in %u ms\n", role, easy1, i.pair, i.direct_ms);
    }
    for (int m = 1; m <= 3; m++) {
        if (m == me || !(m == hard || me == hard)) continue;
        const CoopPathInfo i = info(&p, m);
        CHECK(i.state == COOP_PATH_WAIT && i.failures >= 1, "the pair with member %d, one side behind a router that picks a new port for every destination, found no path and stays on the relay (state %d, %u failures)", m, i.state, i.failures);
        printf("lab %s: relay with member %d (state %d)\n", role, m, i.state);
    }
    CHECK(!saw_hard_direct, "a pair with the member behind the port-randomizing router was never direct");
    lab_touch(dir, "paired", role);
    CHECK(WAIT_FOR(lab_all(dir, "paired"), 60000), "everyone has its pairs");

    // messages to everyone, both ways, in mode on: direct where there is a pair, the relay elsewhere, nothing lost
    for (int round = 0; round < 3; round++) {
        for (int m = 1; m <= 3; m++) {
            if (m == me) continue;
            for (unsigned k = 0; k < 10; k++) {
                uint8_t msg[9];
                memcpy(msg, "probe", 5);
                coop_u32_pack(msg + 5, 4, (uint32_t)((me * 4 + m) * 100 + round * 10 + (int)k));   // (below SEQ_MAX, and not the same for two senders to one member)
                msg[4] = 0;
                coop_sess_send(p.sess, m, COOP_K_TEST, msg, sizeof msg);
                coop_sleep_ms(15);
            }
        }
    }
    coop_sleep_ms(1500);
    for (int m = 1; m <= 3; m++) {
        if (m == me) continue;
        const CoopPathInfo i = info(&p, m);
        const int direct = m == easy1;
        CHECK(GET(p.got_from[m]) >= 29, "%u of the 30 messages of member %d arrived", GET(p.got_from[m]), m);
        if (direct) {
            CHECK(i.tx_direct >= 30 && i.rx_direct >= 29, "with member %d they went over the pair (sent %u, taken %u)", m, i.tx_direct, i.rx_direct);
        } else {
            CHECK(i.tx_direct == 0 && i.rx_direct == 0, "with member %d through the relay: nothing over a pair (sent %u, taken %u)", m, i.tx_direct, i.rx_direct);
        }
    }
    CHECK(!GET(p.dups), "none twice");
    lab_touch(dir, "done", role);
    CHECK(WAIT_FOR(lab_all(dir, "done"), 60000), "everyone is done");
    player_end(&p);
}

#endif

int main(int argc, char **argv) {
    coop_lock_init(&log_lock);
    log_echo = getenv("COOP_TEST_VERBOSE") != NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
#ifdef _WIN32
    // As the game, which asks for a 1 ms timer at its start (host/hos_main.c, timeBeginPeriod(1)): a console process that has not asked gets the
    // system's 15.6 ms, and then every Sleep and the session thread's 2 and 8 ms waits last 16 ms, which the timings these runs check were not
    // made for (a one-way block of 2.7 s, the flood's pace). COOP_TEST_NO_TIMER_RAISE=1 leaves it out, to see what that does.
    const int raise_timer = !getenv("COOP_TEST_NO_TIMER_RAISE");
    if (raise_timer) timeBeginPeriod(1);
#endif
    const char *relay = NULL, *lab = NULL, *dir = NULL, *settings = NULL, *stun_public = NULL;
    unsigned drop = 0, ext_add = 1000;
    int off = 0, fake = 0, real = 0, on = 0, hosted = 0, cpu = 0, portmap = 0, offer = 1, game = 0, with_public = 0;
    const char *usage = "usage: %s --off | --fake [--drop N] | --on [--drop N] | --hosted | --cpu | --settings on|probe|maybe|off|unset|tab | --stun-public unset|off|list|none | --real [--on] [--public] --ports N | --portmap [--game] [--on] [--offer 0|1] [--ext-add N] | --portmap --real [--on] --ports N | --lab alice|bob|carol --dir DIR --ports N  --relay HOST:PORT\n";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--off")) off = 1;
        else if (!strcmp(argv[i], "--fake")) fake = 1;
        else if (!strcmp(argv[i], "--real")) real = 1;
        else if (!strcmp(argv[i], "--on")) on = 1;
        else if (!strcmp(argv[i], "--portmap")) portmap = 1;
        else if (!strcmp(argv[i], "--game")) game = 1;
        else if (!strcmp(argv[i], "--public")) with_public = 1;
        else if (!strcmp(argv[i], "--offer") && i + 1 < argc) offer = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ext-add") && i + 1 < argc) ext_add = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--hosted")) hosted = 1;
        else if (!strcmp(argv[i], "--cpu")) cpu = 1;
        else if (!strcmp(argv[i], "--relay") && i + 1 < argc) relay = argv[++i];
        else if (!strcmp(argv[i], "--drop") && i + 1 < argc) drop = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--ports") && i + 1 < argc) g_ports = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--lab") && i + 1 < argc) lab = argv[++i];
        else if (!strcmp(argv[i], "--settings") && i + 1 < argc) settings = argv[++i];
        else if (!strcmp(argv[i], "--stun-public") && i + 1 < argc) stun_public = argv[++i];
        else if (!strcmp(argv[i], "--dir") && i + 1 < argc) dir = argv[++i];
        else {
            fprintf(stderr, usage, argv[0]);
            return 2;
        }
    }
    if (!relay || (!off && !fake && !real && !on && !lab && !settings && !stun_public && !hosted && !cpu && !portmap) || (lab && (!dir || (strcmp(lab, "alice") && strcmp(lab, "bob") && strcmp(lab, "carol"))))) {
        fprintf(stderr, usage, argv[0]);
        return 2;
    }
    if (off) check_off(relay);
    if (fake) check_fake(relay, drop);
    if (on && !real && !portmap) check_on(relay, drop);
    if (portmap && game) check_portmap_game(relay);
    else if (portmap && !real) check_portmap(relay, on ? COOP_DIRECT_ON : COOP_DIRECT_PROBE, offer, ext_add);
    if (settings) check_settings(relay, settings);
    if (stun_public) check_stun_public(relay, stun_public);
    if (hosted) check_hosted();
    if (cpu) check_cpu(relay);
#ifdef COOP_TEST_JUICE
    if (real && portmap) check_portmap_real(relay, on ? COOP_DIRECT_ON : COOP_DIRECT_PROBE);
    else if (real) check_real(relay, on ? COOP_DIRECT_ON : COOP_DIRECT_PROBE, with_public);
    if (lab) check_lab(relay, lab, dir);
#else
    (void)with_public;
    if (real || lab) {
        fprintf(stderr, "this build has no libjuice\n");
        return 2;
    }
#endif
    if (fails && !log_echo) {
        coop_lock(&log_lock);
        printf("--- the sessions' log ---\n%s--- end of the log ---\n", log_text ? log_text : "");
        coop_unlock(&log_lock);
    }
#ifdef _WIN32
    if (raise_timer) timeEndPeriod(1);
#endif
    printf("coop-direct-test: %s\n", fails ? "FAILED" : "passed");
    return fails != 0;
}
