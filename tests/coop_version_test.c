// The co-op version gate of host/coop.c (docs/coop.md, "Co-op version"), with real sessions and no game: two or three sessions in one
// process, a relay that only copies datagrams between them (a UDP socket on the loopback), and a clock the test moves, so that five
// seconds of play take no time. Every session is the production one: it seals BUILD (the co-op version) as it would, and a session
// that plays a build from before the gate (gate_off) says nothing of the kind, as r14 to r17-pre3 do.
//
// What it pins: two games of the same version join and talk, once each has the other's number (nothing crosses before: what a layer says
// in the first round trip is held back, so that a game that cannot say its version is not shown a word of this one's); a newer game and
// an older one refuse each other in both directions, in words (the view's status), and not one message crosses between them either way,
// so that the older one, which cannot say why, simply sees a player that never identifies itself; a game that sends no number is told from
// one whose number was lost, after a wait and never before, and only a member the game has heard; a malformed BUILD decides nothing; a
// member who comes back in another session is judged again; the other players in a room go on while one is refused.
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "coop_net.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint64_t clock_ms = 1000;
#define coop_now_ms() clock_ms
#include "coop.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL coop_version:%d: ", __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

// ---- what coop.c asks of the game
static char logged[1 << 16];
static size_t logged_n;
void hos_log(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    char line[1024];
    vsnprintf(line, sizeof line, format, ap);
    va_end(ap);
    const size_t n = strlen(line);
    if (logged_n + n + 2 < sizeof logged) memcpy(logged + logged_n, line, n), logged[logged_n += n] = '\n', logged[logged_n] = 0;
    if (getenv("COOP_TEST_VERBOSE")) fprintf(stderr, "%s\n", line);
}
int hos_ini_option(const char *key, int otherwise) { (void)key; return otherwise; }
int hos_ini_text(const char *key, char *out, size_t cap) { (void)key; (void)out; (void)cap; return 0; }

// ---- the players
enum { SIDES = 3, KINDS = 256, SECRET_LEN = 18 };
static const char SECRET[] = "H7K3WMBCDFGH234567";
typedef struct {
    CoopSess *s;
    unsigned got[SIDES + 1][KINDS];   // messages handed to this game's layers: from member, of kind
} Side;
static Side side[SIDES];
static CoopUdp *relay;
static const char *const names[SIDES] = {"Alice", "Bob", "Cy"};

static void on_message(int from, const uint8_t *bytes, size_t n, void *user) {
    (void)bytes, (void)n;
    uintptr_t u = (uintptr_t)user;
    if (from >= 1 && from <= SIDES) side[u >> 8].got[from][u & 0xFF]++;
}

// A session: member i + 1, its roster session 101 * (i + 1). version 0 and gate_off: a build from before the gate.
static void start(int i, uint16_t version, const char *label, int gate_off) {
    const CoopParams params = {.tag = names[i], .name = names[i], .client_id = (uint64_t)(1001 + i)};
    CoopSess *s = coop_sess_new(&params);
    side[i].s = s;
    memset(side[i].got, 0, sizeof side[i].got);
    s->sock = coop_udp_open(0);
    CHECK(s->sock != NULL, "no UDP socket");
    CHECK(coop_net_resolve("127.0.0.1", coop_udp_port(relay), &s->relay), "no loopback address");
    s->relay_known = 1, s->state = COOP_CONNECTING;
    s->session = 101u * (uint64_t)(i + 1), s->nonce = 700u + (unsigned)i;
    s->intent = i ? COOP_INTENT_JOIN : COOP_INTENT_CREATE;
    memcpy(s->want, SECRET, SECRET_LEN + 1);
    coop_room_keys(s->want, s->locator, s->msg_key);
    s->gate_off = gate_off;
    if (version) {
        s->build_version = version;
        snprintf(s->build_label, sizeof s->build_label, "%s", label);
    }
    for (unsigned k = 0; k < KINDS; k++)
        if (k == COOP_K_TEST || k == COOP_K_DIGEST || k == COOP_K_SECTION || k == COOP_K_BYE) coop_sess_on_message(s, (uint8_t)k, on_message, (void *)(uintptr_t)((unsigned)i << 8 | k));
}

static void relay_packet(int i, uint8_t type, const void *payload, size_t n, uint32_t seq) {
    CoopSess *s = side[i].s;
    const CoopHdr h = {.ver = COOP_PROTO, .type = type, .room = 17, .dst = (uint8_t)(i + 1), .seq = seq};
    const size_t k = coop_dgram_pack(s->rx, sizeof s->rx, &h, payload, n, s->locator);
    handle_datagram(s, k, &s->relay, clock_ms);
    publish(s);
}
static CoopRoster roster_of(int n, const int *gone) {
    CoopRoster r = {.n = 0};
    for (int i = 0; i < n; i++) {
        if (gone && gone[i]) continue;
        CoopMemberInfo *m = &r.m[r.n++];
        m->id = (uint8_t)(i + 1), m->session = 101u * (uint64_t)(i + 1), m->flags = i == 0 ? COOP_FLAG_MAKER : 0;
        snprintf(m->name, sizeof m->name, "%s", names[i]);
    }
    return r;
}
static void joined(int i, const CoopRoster *r) {
    CoopJoined j = {.member = (uint8_t)(i + 1), .nonce = side[i].s->nonce, .roster = *r};
    uint8_t payload[512];
    const size_t n = coop_joined_pack(payload, sizeof payload, &j);
    relay_packet(i, COOP_T_JOINED, payload, n, 1);
    CHECK(side[i].s->state == COOP_JOINED && side[i].s->self == i + 1, "%s did not join", names[i]);
}
static void roster_to(int i, const CoopRoster *r) {
    uint8_t payload[512];
    const size_t n = coop_roster_pack(payload, sizeof payload, r);
    relay_packet(i, COOP_T_ROSTER, payload, n, side[i].s->roster_seq + 1);
}

// The relay: every DATA datagram a session sent goes to the members it names.
static void transport(void) {
    uint8_t bytes[COOP_MAX_DGRAM];
    CoopAddr from;
    int size;
    while ((size = coop_udp_recv(relay, bytes, sizeof bytes, &from, 0)) > 0) {
        CoopHdr h;
        const uint8_t *payload;
        if (!coop_dgram_parse(bytes, (size_t)size, &h, &payload) || h.type != COOP_T_DATA) continue;
        for (int i = 0; i < SIDES; i++) {
            if (!side[i].s || h.src == i + 1 || (h.dst != COOP_DST_ALL && h.dst != i + 1)) continue;
            memcpy(side[i].s->rx, bytes, (size_t)size);
            handle_datagram(side[i].s, (size_t)size, &side[i].s->relay, clock_ms);
            publish(side[i].s);
        }
    }
}
static void tick(unsigned ms) {
    clock_ms += ms;
    for (int i = 0; i < SIDES; i++) {
        CoopSess *s = side[i].s;
        if (!s || s->state != COOP_JOINED) continue;
        s->last_rx = clock_ms;   // (the relay's keep-alive: this relay says nothing)
        timers(s, clock_ms);
        flush_outbox(s);
        publish(s);
    }
    transport();
}
static void run(unsigned ms) {
    for (unsigned t = 0; t < ms; t += 100) tick(100);
}
static void stop_all(void) {
    for (int i = 0; i < SIDES; i++) {
        if (!side[i].s) continue;
        coop_sess_free(side[i].s);
        side[i].s = NULL;
    }
    logged_n = 0, logged[0] = 0;
}

// n sessions in one room, the maker first. versions: each one's co-op version, 0 for a build from before the gate.
static void room(int n, const uint16_t *versions, const char *const *labels) {
    relay = coop_udp_open(0);
    CHECK(relay != NULL, "no relay socket");
    for (int i = 0; i < n; i++) start(i, versions[i], labels ? labels[i] : "", versions[i] == 0);
    CoopRoster r = roster_of(1, NULL);
    joined(0, &r);
    for (int i = 1; i < n; i++) {
        r = roster_of(i + 1, NULL);
        joined(i, &r);
        for (int j = 0; j < i; j++) roster_to(j, &r);
    }
}
static void room_end(void) {
    stop_all();
    coop_udp_close(relay);
    relay = NULL;
}

static CoopPeer *peer(CoopView *v, int id) {
    for (int i = 0; i < v->n; i++)
        if (v->member[i].id == id) return &v->member[i];
    return NULL;
}
static CoopView view_of(int i) {
    CoopView v;
    coop_sess_view(side[i].s, &v);
    return v;
}
static unsigned got(int to, int from, unsigned kind) { return side[to].got[from][kind]; }
static void say_all(int from, uint8_t kind) {
    CHECK(coop_sess_send(side[from].s, 0, kind, "hi", 2), "%s could not queue a message", names[from]);
    tick(10);
}
static int has(const char *text) { return strstr(logged, text) != NULL; }
// Whether the session offers a direct path to (or takes path messages of) member id this player accepted: it accepted it, and the gate has it open.
static int path_to(int i, int id) {
    CoopView v = view_of(i);
    uint64_t session = 0;
    coop_sess_accept_members(side[i].s, &v, 1u << id);
    return path_accepted(side[i].s, id, &session, 0);
}

// ---- the cases

static void same_version(void) {
    const uint16_t v[] = {1, 1};
    const char *const l[] = {"r17", "r17"};
    room(2, v, l);
    // what a layer says before the other game's number is here is not sent, and what comes before ours is here is not taken
    CHECK(coop_sess_send(side[0].s, 0, COOP_K_TEST, "hi", 2) && coop_sess_send(side[1].s, 0, COOP_K_DIGEST, "hi", 2), "could not queue");
    tick(10);   // (both messages are flushed before either game has the other's number, which this step delivers)
    CHECK(got(1, 1, COOP_K_TEST) == 0 && got(0, 2, COOP_K_DIGEST) == 0, "a message crossed before the numbers did (%u, %u)", got(1, 1, COOP_K_TEST), got(0, 2, COOP_K_DIGEST));
    run(3000);
    for (int i = 0; i < 2; i++) {
        CoopView view = view_of(i);
        CoopPeer *p = peer(&view, 2 - i);
        CHECK(p && p->compat == COOP_COMPAT_SAME && p->build_version == 1 && !strcmp(p->build, "r17"), "%s: the other game is not seen as the same (%d)", names[i], p ? p->compat : -1);
        CHECK(!view.status[0], "%s: a status for a pair that matches: %s", names[i], view.status);
    }
    say_all(0, COOP_K_TEST), say_all(1, COOP_K_TEST), say_all(0, COOP_K_DIGEST), say_all(1, COOP_K_SECTION);
    CHECK(got(1, 1, COOP_K_TEST) == 1 && got(0, 2, COOP_K_TEST) == 1 && got(1, 1, COOP_K_DIGEST) == 1 && got(0, 2, COOP_K_SECTION) == 1,
          "messages of two games of the same version did not cross: %u %u %u %u", got(1, 1, COOP_K_TEST), got(0, 2, COOP_K_TEST), got(1, 1, COOP_K_DIGEST), got(0, 2, COOP_K_SECTION));
    CHECK(!has("co-op version"), "a pair that matches was talked about in the log");
    // BUILD is the session's: no layer can send or take it
    CHECK(!coop_sess_send(side[0].s, 0, COOP_K_BUILD, "x", 1) && !coop_sess_on_message(side[0].s, COOP_K_BUILD, on_message, NULL), "a layer took BUILD");
    // a member this player accepted has a path to it (the control of the same question in a pair that does not match)
    CHECK(path_to(0, 2) && path_to(1, 1), "no path to an accepted member of the same version");
    puts("PASS version: two games of the same version join, show no word and talk");
    room_end();
}

// The older game of a pair that does not match, as the newer one and as the older one see it; nothing crosses, either way.
static void newer_and_older(int maker_newer) {
    const uint16_t v[] = {maker_newer ? 2 : 1, maker_newer ? 1 : 2};
    const char *const l[] = {maker_newer ? "r18" : "r17", maker_newer ? "r17" : "r18"};
    room(2, v, l);
    run(1000);
    // before the verdict is known nothing is lost either way (BUILD comes within a tick or two): here, afterwards
    run(2500);
    const int newer = maker_newer ? 0 : 1, older = 1 - newer;
    CoopView vn = view_of(newer), vo = view_of(older);
    CoopPeer *on_n = peer(&vn, older + 1), *on_o = peer(&vo, newer + 1);
    CHECK(on_n && on_n->compat == COOP_COMPAT_OLDER && on_n->build_version == 1 && !strcmp(on_n->build, "r17"), "the newer game did not find the other older (%d)", on_n ? on_n->compat : -1);
    CHECK(on_o && on_o->compat == COOP_COMPAT_NEWER && on_o->build_version == 2 && !strcmp(on_o->build, "r18"), "the older game did not find the other newer (%d)", on_o ? on_o->compat : -1);
    char want_n[96], want_o[96];
    snprintf(want_n, sizeof want_n, "%s uses an older co-op version (r17).", names[older]);
    snprintf(want_o, sizeof want_o, "%s uses a newer co-op version (r18).", names[newer]);
    CHECK(!strcmp(vn.status, want_n), "the newer game's status: %s", vn.status);
    CHECK(!strcmp(vo.status, want_o), "the older game's status: %s", vo.status);
    char full_n[256], full_o[256];
    snprintf(full_n, sizeof full_n, "%s uses an older co-op version (r17). Both players need the same Longshot test build: ask %s to update to the newest one.", names[older], names[older]);
    snprintf(full_o, sizeof full_o, "%s uses a newer co-op version (r18). Both players need the same Longshot test build: update your game to the newest one.", names[newer]);
    CHECK(has(full_n) && has(full_o), "the log lacks the words: %s", logged);
    // not even a member this player accepted has a path (or a path message taken): the gate is asked there too
    CHECK(!path_to(newer, older + 1) && !path_to(older, newer + 1), "a path to a member refused for its co-op version");
    // nothing crosses, either way, of any layer's kinds
    const unsigned kinds[] = {COOP_K_TEST, COOP_K_DIGEST, COOP_K_SECTION};
    for (unsigned k = 0; k < 3; k++) {
        say_all(newer, (uint8_t)kinds[k]), say_all(older, (uint8_t)kinds[k]);
        CHECK(got(older, newer + 1, kinds[k]) == 0 && got(newer, older + 1, kinds[k]) == 0, "a message of kind %u crossed a pair that does not match", kinds[k]);
    }
    // the refusal holds as time goes on (the BUILD messages go on, every few seconds), and the words stay
    run(9000);
    vn = view_of(newer), vo = view_of(older);
    CHECK(!strcmp(vn.status, want_n) && !strcmp(vo.status, want_o), "the status changed with time: %s | %s", vn.status, vo.status);
    say_all(newer, COOP_K_TEST);
    CHECK(got(older, newer + 1, COOP_K_TEST) == 0, "a message crossed after nine seconds");
    puts(maker_newer ? "PASS version: the maker's game is newer: both refuse the pair, in words, and nothing crosses"
                     : "PASS version: the joiner's game is newer: both refuse the pair, in words, and nothing crosses");
    room_end();
}

// A game that sends no number (every build before the gate): after the wait, and only when it was heard.
static void sends_none(int maker_old) {
    const uint16_t v[] = {maker_old ? 0 : 1, maker_old ? 1 : 0};
    const char *const l[] = {"r17", "r17"};
    room(2, v, l);
    const int old = maker_old ? 0 : 1, fresh = 1 - old;
    // the old game talks as soon as it is there (a digest, a pose): a game of this build waits for a number before it takes a word of it, and
    // says nothing of its own to a game it has no number of, so that the old one sees no one it could accept
    say_all(old, COOP_K_DIGEST);
    CHECK(got(fresh, old + 1, COOP_K_DIGEST) == 0, "while it waits for a number, a message of the other game was taken");
    run(3900);
    CoopView view = view_of(fresh);
    CoopPeer *p = peer(&view, old + 1);
    CHECK(p && p->compat == COOP_COMPAT_PENDING && !view.status[0], "4 s in, the game that sends no number is judged (%d, %s)", p ? p->compat : -1, view.status);
    say_all(old, COOP_K_TEST), say_all(fresh, COOP_K_TEST), say_all(fresh, COOP_K_DIGEST);
    CHECK(got(fresh, old + 1, COOP_K_TEST) == 0, "a message was taken while the verdict waits");
    for (unsigned k = 0; k < KINDS; k++) CHECK(got(old, fresh + 1, k) == 0, "the game that sends no number was sent a message of kind %u while the verdict waits", k);
    run(2500);
    view = view_of(fresh);
    p = peer(&view, old + 1);
    CHECK(p && p->compat == COOP_COMPAT_NONE && p->build_version == 0 && !p->build[0], "6 s in, the game that sends no number is not told (%d)", p ? p->compat : -1);
    char want[96];
    snprintf(want, sizeof want, "%s uses an older co-op version (r16 or earlier).", names[old]);
    CHECK(!strcmp(view.status, want), "status: %s", view.status);
    char full[256];
    snprintf(full, sizeof full, "%s uses an older co-op version (r16 or earlier). Both players need the same Longshot test build: ask %s to update to the newest one.", names[old], names[old]);
    CHECK(has(full), "the log lacks the words: %s", logged);
    // from here nothing crosses: the old game's messages are not taken, and none of this game's reach it: what it sees is a member that
    // never says who it is, and a room it cannot accept
    const unsigned before_old = got(fresh, old + 1, COOP_K_TEST), before_digest = got(fresh, old + 1, COOP_K_DIGEST);
    unsigned seen_by_old[KINDS] = {0};
    for (unsigned k = 0; k < KINDS; k++) seen_by_old[k] = got(old, fresh + 1, k);
    for (int i = 0; i < 5; i++) {
        say_all(old, COOP_K_TEST), say_all(old, COOP_K_DIGEST), say_all(old, COOP_K_SECTION);
        say_all(fresh, COOP_K_TEST), say_all(fresh, COOP_K_DIGEST), say_all(fresh, COOP_K_SECTION);
        run(500);
    }
    CHECK(got(fresh, old + 1, COOP_K_TEST) == before_old && got(fresh, old + 1, COOP_K_DIGEST) == before_digest && got(fresh, old + 1, COOP_K_SECTION) == 0,
          "this game took a message of the game that sends no number after the verdict");
    for (unsigned k = 0; k < KINDS; k++)
        CHECK(got(old, fresh + 1, k) == seen_by_old[k], "the game that sends no number was sent a message of kind %u after the verdict", k);
    // a number that arrives late (the old game was not old: its BUILD was held up) replaces the verdict
    CoopBuild late = {.version = 1};
    snprintf(late.label, sizeof late.label, "r17");
    uint8_t bytes[16];
    const size_t n = coop_build_pack(bytes, sizeof bytes, &late);
    side[old].s->gate_off = 0;
    send_sealed(side[old].s, COOP_DST_ALL, COOP_K_BUILD, bytes, n);
    side[old].s->gate_off = 1;
    tick(10);
    view = view_of(fresh);
    p = peer(&view, old + 1);
    CHECK(p && p->compat == COOP_COMPAT_SAME && !view.status[0], "a number that arrives late does not replace the verdict (%d)", p ? p->compat : -1);
    puts(maker_old ? "PASS version: a maker whose game sends no number is told after the wait, held off both ways, and judged again when its number comes"
                   : "PASS version: a joiner whose game sends no number is told after the wait, held off both ways, and judged again when its number comes");
    room_end();
}

// A member that is listed and never heard is not judged; BUILD that is not a BUILD decides nothing.
static void nothing_to_judge(void) {
    const uint16_t v[] = {1, 0};
    room(2, v, NULL);
    side[1].s->state = COOP_LEFT;   // (listed by the relay, silent: it never says a word)
    run(20000);
    CoopView view = view_of(0);
    CoopPeer *p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_PENDING && !view.status[0], "a member that was never heard was judged after 20 s (%d)", p ? p->compat : -1);
    room_end();

    const uint16_t w[] = {1, 0};
    room(2, w, NULL);
    // the other game talks and its BUILD is junk: a cut one, one with no number, one with a label of control characters
    static const uint8_t junk[][8] = {{1, 1}, {1, 0, 0, 0}, {0, 1, 0, 0}, {1, 1, 0, 3, '\n', '%', 's'}};
    static const size_t sizes[] = {2, 4, 4, 7};
    say_all(1, COOP_K_DIGEST);
    for (unsigned i = 0; i < 4; i++) {
        send_sealed(side[1].s, COOP_DST_ALL, COOP_K_BUILD, junk[i], sizes[i]);
        run(100);
        view = view_of(0);
        p = peer(&view, 2);
        CHECK(p && (p->compat == COOP_COMPAT_PENDING || (i == 3 && p->compat == COOP_COMPAT_SAME && !p->build[0])), "junk BUILD %u decided something (%d)", i, p ? p->compat : -1);
    }
    run(7000);
    view = view_of(0);
    p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_SAME && !p->build[0] && p->build_version == 1, "a BUILD with a label that cannot be shown keeps its number (%d)", p ? p->compat : -1);
    puts("PASS version: a member never heard is not judged, and a BUILD that is junk decides nothing");
    room_end();
}

// A member that comes back in another session is judged again: the game it comes back with may be another build.
static void rejoin(void) {
    const uint16_t v[] = {2, 1};
    const char *const l[] = {"r18", "r17"};
    room(2, v, l);
    run(3000);
    CoopView view = view_of(0);
    CoopPeer *p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_OLDER && view.status[0], "no refusal before the rejoin");
    // Bob's game is replaced by one of the maker's version, in a new session
    coop_sess_free(side[1].s);
    side[1].s = NULL;
    start(1, 2, "r18", 0);
    side[1].s->session = 909;
    CoopRoster r = roster_of(2, NULL);
    r.m[1].session = 909;
    joined(1, &r);
    roster_to(0, &r);
    run(3000);
    view = view_of(0);
    p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_SAME && !strcmp(p->build, "r18") && !view.status[0], "the member that came back in another session is still refused (%d, %s)", p ? p->compat : -1, view.status);
    say_all(0, COOP_K_TEST), say_all(1, COOP_K_TEST);
    CHECK(got(1, 1, COOP_K_TEST) == 1 && got(0, 2, COOP_K_TEST) == 1, "messages did not cross after the rejoin");
    // and a game of the same member number that is a build from before the gate takes nothing from the one it replaced: not the number, not the verdict
    coop_sess_free(side[1].s);
    side[1].s = NULL;
    start(1, 0, "", 1);
    side[1].s->session = 910;
    r = roster_of(2, NULL);
    r.m[1].session = 910;
    joined(1, &r);
    roster_to(0, &r);
    view = view_of(0);
    p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_PENDING && !p->build[0] && p->build_version == 0, "a build from before the gate was taken for the game it replaced (%d, %s)", p ? p->compat : -1, p ? p->build : "");
    say_all(1, COOP_K_DIGEST);
    run(6500);
    view = view_of(0);
    p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_NONE && !strcmp(view.status, "Bob uses an older co-op version (r16 or earlier)."), "the build before the gate that came back was not told (%d, %s)", p ? p->compat : -1, view.status);
    say_all(0, COOP_K_TEST);
    CHECK(got(1, 1, COOP_K_TEST) == 0 && got(0, 2, COOP_K_DIGEST) == 0, "a message crossed to or from the build before the gate that came back");
    puts("PASS version: a member who comes back in another session is judged again, and one that comes back as a build before the gate is not taken for the one it replaced");
    room_end();
}

// Three in a room, one of them old: the other two go on; what is sent to all reaches them and not the one that is refused.
static void three(void) {
    const uint16_t v[] = {1, 1, 0};
    room(3, v, NULL);
    say_all(2, COOP_K_DIGEST);   // (it must be heard to be judged)
    run(7000);
    CoopView a = view_of(0), b = view_of(1);
    CHECK(peer(&a, 2)->compat == COOP_COMPAT_SAME && peer(&a, 3)->compat == COOP_COMPAT_NONE &&
          peer(&b, 1)->compat == COOP_COMPAT_SAME && peer(&b, 3)->compat == COOP_COMPAT_NONE, "the verdicts of three: %d %d %d %d", peer(&a, 2)->compat, peer(&a, 3)->compat, peer(&b, 1)->compat, peer(&b, 3)->compat);
    CHECK(!strcmp(a.status, "Cy uses an older co-op version (r16 or earlier).") && !strcmp(b.status, a.status), "the status names the one that is refused: %s | %s", a.status, b.status);
    unsigned c_seen[KINDS] = {0};
    for (unsigned k = 0; k < KINDS; k++) c_seen[k] = got(2, 1, k) + got(2, 2, k);
    say_all(0, COOP_K_TEST), say_all(1, COOP_K_DIGEST), say_all(0, COOP_K_SECTION);
    CHECK(got(1, 1, COOP_K_TEST) == 1 && got(0, 2, COOP_K_DIGEST) == 1 && got(1, 1, COOP_K_SECTION) == 1, "the two that match did not talk while the third is refused");
    for (unsigned k = 0; k < KINDS; k++) CHECK(got(2, 1, k) + got(2, 2, k) == c_seen[k], "the refused member was sent kind %u by a game it is refused by", k);
    say_all(2, COOP_K_TEST);
    CHECK(got(0, 3, COOP_K_TEST) == 0 && got(1, 3, COOP_K_TEST) == 0, "a message of the refused member was taken");
    // a message to one member that is refused goes nowhere; one to the other goes
    CHECK(coop_sess_send(side[0].s, 3, COOP_K_TEST, "hi", 2) && coop_sess_send(side[0].s, 2, COOP_K_TEST, "hi", 2), "could not queue");
    tick(10);
    CHECK(got(2, 1, COOP_K_TEST) == c_seen[COOP_K_TEST] && got(1, 1, COOP_K_TEST) == 2, "a message to one member was not kept from the refused one");
    puts("PASS version: of three in a room, the two that match go on and the one that sends no number is refused by both");
    room_end();
}

int main(void) {
    same_version();
    newer_and_older(1);
    newer_and_older(0);
    sends_none(1);
    sends_none(0);
    nothing_to_judge();
    rejoin();
    three();
    if (fails) {
        fprintf(stderr, "coop_version: %d checks failed\n", fails);
        return 1;
    }
    puts("coop_version: passed");
    return 0;
}
