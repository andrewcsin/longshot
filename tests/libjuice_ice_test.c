/* (longshot) Two libjuice agents in one process do an ICE exchange over the loopback addresses, then pass datagrams of 1,200
   bytes (co-op's largest, host/coop_proto.h COOP_MAX_DGRAM) both ways. The game does not link libjuice yet: this is the
   check that the vendored copy (third_party/libjuice) does what co-op's optional direct connections will ask of it, in the
   shapes they will use it:

     standard      the standard offer and answer descriptions, candidates trickled across, on 127.0.0.1; and once with every
                   address the PC has, whichever pair ICE chooses
     own ids       the ICE credentials set by us (juice_set_local_ice_attributes) and the remote description made from them,
                   every candidate and the description delivered twice (a lost message sent again is harmless)
     multiplexed   one player with two peers on one UDP socket (JUICE_CONCURRENCY_MODE_MUX), the peers on sockets of their own
     ipv6          the same over ::1 alone; skipped, and said so, when the PC lists no ::1 address
     control       no candidate crosses: the agents must not connect, so that the other cases cannot pass by themselves

   Each connected case checks that ICE chose a host pair (its far end may be peer-reflexive) on the address asked for, that 40 distinct frames of 1,200 bytes each
   way carry the bytes they were sent with (at least 20 of them arrive: UDP may lose some), and that the lower member's side
   (the one that asks for its description first) is the controlling one, so that no role conflict has to be resolved.
   The library is built with JUICE_ENABLE_LOCALHOST_ADDRESS (loopback addresses are candidates) so that no case needs a
   network. Exit 0 when nothing failed. Portable to Windows (Winsock is the library's own business; this file uses only the
   C11 library, Sleep and GetTickCount64). */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "juice/juice.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
static uint64_t now_ms(void) { return (uint64_t)GetTickCount64(); }
static void sleep_ms(unsigned ms) { Sleep(ms); }
#else
#include <time.h>
static uint64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static void sleep_ms(unsigned ms) {
    struct timespec t = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};
    nanosleep(&t, NULL);
}
#endif

enum { FRAME = 1200, FRAMES = 40, NEED = 20, MAXC = 32, CONNECT_MS = 10000, DATA_MS = 5000, CONTROL_MS = 1500, LOG_LINES = 24 };
enum { PASS = 0, FAIL = 1, SKIP = 2 };

static void lock(atomic_flag *f) {
    while (atomic_flag_test_and_set_explicit(f, memory_order_acquire)) {}
}
static void unlock(atomic_flag *f) { atomic_flag_clear_explicit(f, memory_order_release); }

/* ---- what the library says (any thread), kept for the failure message and the role-conflict check */
static atomic_flag log_lock = ATOMIC_FLAG_INIT;
static char log_text[LOG_LINES][160];
static unsigned log_count;
static void on_log(juice_log_level_t level, const char *message) {
    (void)level;
    lock(&log_lock);
    snprintf(log_text[log_count++ % LOG_LINES], sizeof log_text[0], "%s", message);
    unlock(&log_lock);
}
static void log_clear(void) {
    lock(&log_lock);
    log_count = 0;
    memset(log_text, 0, sizeof log_text);
    unlock(&log_lock);
}
static int log_has(const char *needle) {
    int found = 0;
    lock(&log_lock);
    for (unsigned i = 0; i < LOG_LINES; i++) found |= strstr(log_text[i], needle) != NULL;
    unlock(&log_lock);
    return found;
}
static void log_print(void) {
    lock(&log_lock);
    for (unsigned i = log_count > LOG_LINES ? log_count - LOG_LINES : 0; i < log_count; i++) printf("      library: %s\n", log_text[i % LOG_LINES]);
    unlock(&log_lock);
}

/* ---- one side: an agent and what its callbacks (the library's thread) saw */
typedef struct {
    const char *name;
    int id;   /* 0: the lower member, 1: the higher */
    juice_agent_t *agent;
    atomic_flag lock;   /* cand, ncand */
    char cand[MAXC][JUICE_MAX_CANDIDATE_SDP_STRING_LEN];
    int ncand, sent, done_told;   /* sent: candidates passed on; done_told: the end of them passed on */
    atomic_int done, state, got, bad, v6loop;
    uint8_t seen[FRAMES];   /* the recv callback only */
} Side;

static void make_frame(uint8_t *out, int from, unsigned seq) {
    out[0] = (uint8_t)seq, out[1] = (uint8_t)(seq >> 8), out[2] = (uint8_t)from;
    for (unsigned i = 3; i < FRAME; i++) out[i] = (uint8_t)(i * 7u + seq * 13u + (unsigned)from * 101u);
}

static void on_state(juice_agent_t *a, juice_state_t s, void *u) {
    (void)a;
    atomic_store(&((Side *)u)->state, (int)s);
}
static void on_candidate(juice_agent_t *a, const char *sdp, void *u) {
    (void)a;
    Side *me = u;
    if (strstr(sdp, " ::1 ")) atomic_store(&me->v6loop, 1);
    lock(&me->lock);
    if (me->ncand < MAXC) snprintf(me->cand[me->ncand++], sizeof me->cand[0], "%s", sdp);
    unlock(&me->lock);
}
static void on_done(juice_agent_t *a, void *u) {
    (void)a;
    atomic_store(&((Side *)u)->done, 1);
}
static void on_recv(juice_agent_t *a, const char *data, size_t size, void *u) {
    (void)a;
    Side *me = u;
    uint8_t want[FRAME];
    if (size != FRAME) {
        atomic_fetch_add(&me->bad, 1);
        return;
    }
    const unsigned seq = (uint8_t)data[0] | (unsigned)(uint8_t)data[1] << 8;
    if (seq >= FRAMES || (uint8_t)data[2] != (uint8_t)(1 - me->id)) {
        atomic_fetch_add(&me->bad, 1);
        return;
    }
    make_frame(want, 1 - me->id, seq);
    if (memcmp(want, data, FRAME)) {
        atomic_fetch_add(&me->bad, 1);
        return;
    }
    if (!me->seen[seq]) {
        me->seen[seq] = 1;
        atomic_fetch_add(&me->got, 1);
    }
}

static uint16_t next_port = 0;
static uint16_t port_range(void) {   /* the first port of 16 no other range of this run shares */
    if (!next_port) next_port = (uint16_t)(24000u + (unsigned)(now_ms() % 1000u) * 16u);
    uint16_t p = next_port;
    next_port = (uint16_t)(next_port + 16u);
    return p;
}

/* mux: all agents asking for the same range share one socket; a range of 16 ports each; 0: an agent of its own */
static int side_open(Side *s, int id, const char *name, juice_concurrency_mode_t mode, uint16_t first) {
    memset(s, 0, sizeof *s);
    s->name = name, s->id = id;
    atomic_flag_clear(&s->lock);
    juice_config_t c;
    memset(&c, 0, sizeof c);
    c.concurrency_mode = mode;
    c.local_port_range_begin = first;
    c.local_port_range_end = first ? (uint16_t)(first + 15u) : 0;
    c.cb_state_changed = on_state;
    c.cb_candidate = on_candidate;
    c.cb_gathering_done = on_done;
    c.cb_recv = on_recv;
    c.user_ptr = s;
    s->agent = juice_create(&c);
    return s->agent != NULL;
}
static void side_close(Side *s) {
    if (s->agent) juice_destroy(s->agent);
    s->agent = NULL;
}

/* the fifth word of a candidate line is its address */
static int candidate_on(const char *line, const char *address) {
    const char *p = line;
    for (int i = 0; i < 4; i++) {
        p = strchr(p, ' ');
        if (!p) return 0;
        p++;
    }
    const size_t n = strlen(address);
    return !strncmp(p, address, n) && p[n] == ' ';
}

/* what the sealed messages through the relay do in the game: pass candidates across, those on address only (NULL: all, ""
   none), each `copies` times; and the end of them once they are all across */
static void pump(Side *from, Side *to, const char *address, int copies) {
    for (;;) {
        char line[JUICE_MAX_CANDIDATE_SDP_STRING_LEN];
        int more;
        lock(&from->lock);
        more = from->sent < from->ncand;
        if (more) snprintf(line, sizeof line, "%s", from->cand[from->sent++]);
        unlock(&from->lock);
        if (!more) break;
        if (address && !candidate_on(line, address)) continue;
        for (int i = 0; i < copies; i++) juice_add_remote_candidate(to->agent, line);
    }
    int all;
    lock(&from->lock);
    all = from->sent >= from->ncand;
    unlock(&from->lock);
    if (all && atomic_load(&from->done) && !from->done_told && (!address || address[0])) {
        from->done_told = 1;
        juice_set_remote_gathering_done(to->agent);
    }
}

static int is_up(int state) { return state == JUICE_STATE_CONNECTED || state == JUICE_STATE_COMPLETED; }

static int connect_wait(Side *a, Side *b, const char *address, int copies, unsigned ms) {
    const uint64_t end = now_ms() + ms;
    while (now_ms() < end) {
        pump(a, b, address, copies);
        pump(b, a, address, copies);
        if (is_up(atomic_load(&a->state)) && is_up(atomic_load(&b->state))) return 1;
        if (atomic_load(&a->state) == JUICE_STATE_FAILED || atomic_load(&b->state) == JUICE_STATE_FAILED) return 0;
        sleep_ms(5);
    }
    return 0;
}

static char why[1024];

/* ICE chose a host pair (on address, when given), and the roles did not clash: the lower member's side asked for its description first */
static int check_pair(Side *a, const char *address, int expect_role_clean) {
    char local[JUICE_MAX_CANDIDATE_SDP_STRING_LEN], remote[JUICE_MAX_CANDIDATE_SDP_STRING_LEN];
    if (juice_get_selected_candidates(a->agent, local, sizeof local, remote, sizeof remote)) {
        snprintf(why, sizeof why, "%s: no selected candidates", a->name);
        return 0;
    }
    /* the remote side may be a peer-reflexive candidate: the check of the other side arrived before its trickled candidate did */
    if (!strstr(local, " typ host") || (!strstr(remote, " typ host") && !strstr(remote, " typ prflx"))) {
        snprintf(why, sizeof why, "%s: the pair is not a host pair: %s / %s", a->name, local, remote);
        return 0;
    }
    if (address && (!candidate_on(local, address) || !candidate_on(remote, address))) {
        snprintf(why, sizeof why, "%s: the pair is not on %s: %s / %s", a->name, address, local, remote);
        return 0;
    }
    if (expect_role_clean && log_has("role conflict")) {
        snprintf(why, sizeof why, "the roles clashed: the lower member's side must ask for its description first");
        return 0;
    }
    return 1;
}

/* 40 distinct frames each way, at least NEED of them arrive intact, none arrives damaged or of another size */
static int exchange(Side *a, Side *b, const char *label) {
    uint8_t frame[FRAME];
    for (unsigned seq = 0; seq < FRAMES; seq++) {
        make_frame(frame, 0, seq);
        juice_send(a->agent, (const char *)frame, FRAME);
        make_frame(frame, 1, seq);
        juice_send(b->agent, (const char *)frame, FRAME);
        sleep_ms(3);
    }
    const uint64_t end = now_ms() + DATA_MS;
    while (now_ms() < end && (atomic_load(&a->got) < NEED || atomic_load(&b->got) < NEED)) sleep_ms(5);
    const int ga = atomic_load(&a->got), gb = atomic_load(&b->got), bad = atomic_load(&a->bad) + atomic_load(&b->bad);
    snprintf(why, sizeof why, "%s: of %d frames of %d bytes each way, A got %d, B got %d, %d damaged or of another size", label, FRAMES, FRAME, ga, gb, bad);
    return ga >= NEED && gb >= NEED && !bad;
}

static const char *SDP_A = "a=ice-ufrag:Aa17\r\na=ice-pwd:pwAxpwAxpwAxpwAxpwAxpwAx0123\r\n";
static const char *SDP_B = "a=ice-ufrag:Bb42\r\na=ice-pwd:pwBxpwBxpwBxpwBxpwBxpwBx4567\r\n";

/* standard descriptions: the lower member asks for its description first (and so is controlling), the other sets the
   remote description first; candidates trickle across; address NULL: every candidate crosses */
static int case_standard(const char *address) {
    Side a, b;
    char da[JUICE_MAX_SDP_STRING_LEN], db[JUICE_MAX_SDP_STRING_LEN];
    log_clear();
    if (!side_open(&a, 0, "A", JUICE_CONCURRENCY_MODE_POLL, 0) || !side_open(&b, 1, "B", JUICE_CONCURRENCY_MODE_POLL, 0)) {
        snprintf(why, sizeof why, "juice_create failed");
        return FAIL;
    }
    juice_get_local_description(a.agent, da, sizeof da);
    juice_set_remote_description(b.agent, da);
    juice_get_local_description(b.agent, db, sizeof db);
    juice_set_remote_description(a.agent, db);
    juice_gather_candidates(a.agent);
    juice_gather_candidates(b.agent);
    int ok = connect_wait(&a, &b, address, 1, CONNECT_MS);
    if (!ok) snprintf(why, sizeof why, "no connection in %d ms (states %d and %d)", CONNECT_MS, atomic_load(&a.state), atomic_load(&b.state));
    ok = ok && check_pair(&a, address, 1) && check_pair(&b, address, 1) && exchange(&a, &b, "standard");
    side_close(&a);
    side_close(&b);
    return ok ? PASS : FAIL;
}

/* credentials made by us, as the game will (the messages carry candidates only): same words on both sides, each candidate
   and each description twice */
static int case_own_ids(void) {
    Side a, b;
    log_clear();
    if (!side_open(&a, 0, "A", JUICE_CONCURRENCY_MODE_POLL, 0) || !side_open(&b, 1, "B", JUICE_CONCURRENCY_MODE_POLL, 0)) {
        snprintf(why, sizeof why, "juice_create failed");
        return FAIL;
    }
    int ok = !juice_set_local_ice_attributes(a.agent, "Aa17", "pwAxpwAxpwAxpwAxpwAxpwAx0123") &&
             !juice_set_local_ice_attributes(b.agent, "Bb42", "pwBxpwBxpwBxpwBxpwBxpwBx4567");
    if (!ok) snprintf(why, sizeof why, "the library refused credentials it should take");
    char da[JUICE_MAX_SDP_STRING_LEN];
    if (ok) {
        juice_get_local_description(a.agent, da, sizeof da);   /* the lower member: controlling */
        ok = !juice_set_remote_description(a.agent, SDP_B) && !juice_set_remote_description(a.agent, SDP_B) &&
             !juice_set_remote_description(b.agent, SDP_A) && !juice_set_remote_description(b.agent, SDP_A);
        if (!ok) snprintf(why, sizeof why, "a remote description sent twice was refused");
    }
    if (ok) {
        juice_gather_candidates(a.agent);
        juice_gather_candidates(b.agent);
        ok = connect_wait(&a, &b, "127.0.0.1", 2, CONNECT_MS);
        if (!ok) snprintf(why, sizeof why, "no connection in %d ms (states %d and %d)", CONNECT_MS, atomic_load(&a.state), atomic_load(&b.state));
    }
    ok = ok && check_pair(&a, "127.0.0.1", 1) && check_pair(&b, "127.0.0.1", 1) && exchange(&a, &b, "own ids");
    side_close(&a);
    side_close(&b);
    return ok ? PASS : FAIL;
}

/* what the library takes and refuses as credentials: at least 4 and 22 characters of letters, digits, + and / */
static int case_ids_accepted(void) {
    Side a;
    if (!side_open(&a, 0, "A", JUICE_CONCURRENCY_MODE_POLL, 0)) {
        snprintf(why, sizeof why, "juice_create failed");
        return FAIL;
    }
    const struct { const char *ufrag, *pwd; int ok; } t[] = {
        {"Aa17", "pwAxpwAxpwAxpwAxpwAxpwAx0123", 1}, {"A/+z", "0123456789012345678901+/", 1},
        {"Aa1", "pwAxpwAxpwAxpwAxpwAxpwAx0123", 0},  {"Aa17", "pwAxpwAxpwAxpwAxpwAx", 0},
        {"Aa-7", "pwAxpwAxpwAxpwAxpwAxpwAx0123", 0}, {"Aa17", "pwAxpwAxpwAx-pwAxpwAxpwAx0123", 0},
    };
    int ok = 1;
    for (unsigned i = 0; i < sizeof t / sizeof *t && ok; i++) {
        const int r = juice_set_local_ice_attributes(a.agent, t[i].ufrag, t[i].pwd);
        if ((r == JUICE_ERR_SUCCESS) != t[i].ok) {
            snprintf(why, sizeof why, "credentials \"%s\" \"%s\": the library answered %d, expected %s", t[i].ufrag, t[i].pwd, r, t[i].ok ? "success" : "a refusal");
            ok = 0;
        }
    }
    side_close(&a);
    return ok ? PASS : FAIL;
}

/* one player with two peers on one UDP socket (the hub's two agents ask for the same port range), each peer on a socket of
   its own: both pairs connect, and the hub's two agents use one local address */
static int case_multiplexed(void) {
    Side h1, h2, p1, p2;
    const uint16_t hub = port_range(), first = port_range(), second = port_range();
    log_clear();
    if (!side_open(&h1, 0, "H1", JUICE_CONCURRENCY_MODE_MUX, hub) || !side_open(&h2, 0, "H2", JUICE_CONCURRENCY_MODE_MUX, hub) ||
        !side_open(&p1, 1, "P1", JUICE_CONCURRENCY_MODE_MUX, first) || !side_open(&p2, 1, "P2", JUICE_CONCURRENCY_MODE_MUX, second)) {
        snprintf(why, sizeof why, "juice_create failed");
        return FAIL;
    }
    char d1[JUICE_MAX_SDP_STRING_LEN], d2[JUICE_MAX_SDP_STRING_LEN], e1[JUICE_MAX_SDP_STRING_LEN], e2[JUICE_MAX_SDP_STRING_LEN];
    juice_get_local_description(h1.agent, d1, sizeof d1);
    juice_set_remote_description(p1.agent, d1);
    juice_get_local_description(p1.agent, e1, sizeof e1);
    juice_set_remote_description(h1.agent, e1);
    juice_get_local_description(h2.agent, d2, sizeof d2);
    juice_set_remote_description(p2.agent, d2);
    juice_get_local_description(p2.agent, e2, sizeof e2);
    juice_set_remote_description(h2.agent, e2);
    juice_gather_candidates(h1.agent);
    juice_gather_candidates(h2.agent);
    juice_gather_candidates(p1.agent);
    juice_gather_candidates(p2.agent);
    int ok = 1, up1 = 0, up2 = 0;
    const uint64_t end = now_ms() + CONNECT_MS;
    while (now_ms() < end && !(up1 && up2)) {
        pump(&h1, &p1, "127.0.0.1", 1), pump(&p1, &h1, "127.0.0.1", 1);
        pump(&h2, &p2, "127.0.0.1", 1), pump(&p2, &h2, "127.0.0.1", 1);
        up1 = is_up(atomic_load(&h1.state)) && is_up(atomic_load(&p1.state));
        up2 = is_up(atomic_load(&h2.state)) && is_up(atomic_load(&p2.state));
        sleep_ms(5);
    }
    if (!(up1 && up2)) {
        snprintf(why, sizeof why, "multiplexed: pair 1 %s, pair 2 %s", up1 ? "up" : "not up", up2 ? "up" : "not up");
        ok = 0;
    }
    char l1[JUICE_MAX_ADDRESS_STRING_LEN], r1[JUICE_MAX_ADDRESS_STRING_LEN], l2[JUICE_MAX_ADDRESS_STRING_LEN], r2[JUICE_MAX_ADDRESS_STRING_LEN];
    if (ok && (juice_get_selected_addresses(h1.agent, l1, sizeof l1, r1, sizeof r1) || juice_get_selected_addresses(h2.agent, l2, sizeof l2, r2, sizeof r2))) {
        snprintf(why, sizeof why, "multiplexed: no selected addresses");
        ok = 0;
    }
    if (ok && strcmp(l1, l2)) {
        snprintf(why, sizeof why, "multiplexed: the hub's two agents use two sockets (%s and %s), not one", l1, l2);
        ok = 0;
    }
    if (ok && !strcmp(r1, r2)) {
        snprintf(why, sizeof why, "multiplexed: the two peers answer from the same address (%s)", r1);
        ok = 0;
    }
    ok = ok && check_pair(&h1, "127.0.0.1", 1) && check_pair(&h2, "127.0.0.1", 1) && exchange(&h1, &p1, "multiplexed pair 1");
    ok = ok && exchange(&h2, &p2, "multiplexed pair 2");
    side_close(&h1);
    side_close(&h2);
    side_close(&p1);
    side_close(&p2);
    return ok ? PASS : FAIL;
}

/* the same over ::1 alone: skipped when an agent lists no ::1 candidate (the PC has no IPv6 loopback) */
static int case_ipv6(void) {
    Side a, b;
    char da[JUICE_MAX_SDP_STRING_LEN], db[JUICE_MAX_SDP_STRING_LEN];
    log_clear();
    if (!side_open(&a, 0, "A", JUICE_CONCURRENCY_MODE_POLL, 0) || !side_open(&b, 1, "B", JUICE_CONCURRENCY_MODE_POLL, 0)) {
        snprintf(why, sizeof why, "juice_create failed");
        return FAIL;
    }
    juice_get_local_description(a.agent, da, sizeof da);
    juice_set_remote_description(b.agent, da);
    juice_get_local_description(b.agent, db, sizeof db);
    juice_set_remote_description(a.agent, db);
    juice_gather_candidates(a.agent);
    juice_gather_candidates(b.agent);
    const uint64_t end = now_ms() + 1000;
    while (now_ms() < end && !(atomic_load(&a.v6loop) && atomic_load(&b.v6loop))) sleep_ms(5);
    if (!atomic_load(&a.v6loop) || !atomic_load(&b.v6loop)) {
        snprintf(why, sizeof why, "no ::1 candidate on this PC");
        side_close(&a);
        side_close(&b);
        return SKIP;
    }
    int ok = connect_wait(&a, &b, "::1", 1, CONNECT_MS);
    if (!ok) snprintf(why, sizeof why, "no connection over ::1 in %d ms (states %d and %d)", CONNECT_MS, atomic_load(&a.state), atomic_load(&b.state));
    ok = ok && check_pair(&a, "::1", 1) && check_pair(&b, "::1", 1) && exchange(&a, &b, "ipv6");
    side_close(&a);
    side_close(&b);
    return ok ? PASS : FAIL;
}

/* no candidate crosses: nothing may connect, or the cases above prove nothing */
static int case_control(void) {
    Side a, b;
    char da[JUICE_MAX_SDP_STRING_LEN], db[JUICE_MAX_SDP_STRING_LEN];
    log_clear();
    if (!side_open(&a, 0, "A", JUICE_CONCURRENCY_MODE_POLL, 0) || !side_open(&b, 1, "B", JUICE_CONCURRENCY_MODE_POLL, 0)) {
        snprintf(why, sizeof why, "juice_create failed");
        return FAIL;
    }
    juice_get_local_description(a.agent, da, sizeof da);
    juice_set_remote_description(b.agent, da);
    juice_get_local_description(b.agent, db, sizeof db);
    juice_set_remote_description(a.agent, db);
    juice_gather_candidates(a.agent);
    juice_gather_candidates(b.agent);
    const int up = connect_wait(&a, &b, "", 1, CONTROL_MS);
    int ok = !up && !is_up(atomic_load(&a.state)) && !is_up(atomic_load(&b.state));
    if (!ok) snprintf(why, sizeof why, "the agents connected with no candidate across (states %d and %d)", atomic_load(&a.state), atomic_load(&b.state));
    side_close(&a);
    side_close(&b);
    return ok ? PASS : FAIL;
}

int main(void) {
    juice_set_log_level(JUICE_LOG_LEVEL_WARN);
    juice_set_log_handler(on_log);
    const struct { const char *name; int (*run)(void); } cases[] = {
        {"ids accepted and refused", case_ids_accepted},
        {"standard, on 127.0.0.1", NULL},
        {"standard, every address", NULL},
        {"own credentials, everything sent twice", case_own_ids},
        {"multiplexed, two pairs on one socket", case_multiplexed},
        {"ipv6, on ::1", case_ipv6},
        {"control, no candidate across", case_control},
    };
    int passed = 0, failed = 0, skipped = 0;
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        why[0] = 0;
        const uint64_t t0 = now_ms();
        int r;
        if (i == 1) r = case_standard("127.0.0.1");
        else if (i == 2) r = case_standard(NULL);
        else r = cases[i].run();
        printf("%s: %s (%u ms)%s%s\n", r == PASS ? "pass" : r == SKIP ? "SKIP" : "FAIL", cases[i].name, (unsigned)(now_ms() - t0), why[0] ? ": " : "", why);
        if (r == FAIL) log_print();
        fflush(stdout);
        passed += r == PASS, failed += r == FAIL, skipped += r == SKIP;
    }
    printf("libjuice-ice-test: %d passed, %d skipped, %d failed\n", passed, skipped, failed);
    if (!failed) puts("libjuice-ice-test: passed");
    return failed != 0;
}
