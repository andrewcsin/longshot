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
//
// The mods digest BUILD carries (docs/coop.md, "Mods"): two games of one version with the same RomFS mods talk; with other mods (two Clawshot seeds, the same
// seed with other files, a mod one has and the other has not) both refuse the pair, in words that say who has which mods, and nothing crosses either way; a game that
// is still hashing its mods (its BUILD says the version and no digest) is not refused, not taken for a build before the gate, and nothing crosses until it is known;
// a digest that changes while the room is open (the process's, set by the mods layer) opens or closes the pair at once, with a line in the log; another co-op version
// is said as a version and not as mods; of three in a room the two that play with the same mods go on.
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
static const CoopMods *plan_mods[SIDES];   // a side's own digest for the session about to start (NULL: the process's)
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
    if (plan_mods[i]) s->mods = *plan_mods[i], s->mods_set = 1;
    if (version) {
        s->build_version = version;
        snprintf(s->build_label, sizeof s->build_label, "%s", label);
    }
    for (unsigned k = 0; k < KINDS; k++)
        if (k == COOP_K_TEST || k == COOP_K_DIGEST || k == COOP_K_SECTION || k == COOP_K_BYE || k == COOP_K_CLOCK || k == COOP_K_DOWNED) coop_sess_on_message(s, (uint8_t)k, on_message, (void *)(uintptr_t)((unsigned)i << 8 | k));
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
    memset(plan_mods, 0, sizeof plan_mods);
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
static int count_of(const char *text) {
    int n = 0;
    for (const char *p = logged; (p = strstr(p, text)) != NULL; p += strlen(text)) n++;
    return n;
}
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
    const char *const l[] = {"r18", "r18"};
    room(2, v, l);
    // what a layer says before the other game's number is here is not sent, and what comes before ours is here is not taken
    CHECK(coop_sess_send(side[0].s, 0, COOP_K_TEST, "hi", 2) && coop_sess_send(side[1].s, 0, COOP_K_DIGEST, "hi", 2), "could not queue");
    tick(10);   // (both messages are flushed before either game has the other's number, which this step delivers)
    CHECK(got(1, 1, COOP_K_TEST) == 0 && got(0, 2, COOP_K_DIGEST) == 0, "a message crossed before the numbers did (%u, %u)", got(1, 1, COOP_K_TEST), got(0, 2, COOP_K_DIGEST));
    run(3000);
    for (int i = 0; i < 2; i++) {
        CoopView view = view_of(i);
        CoopPeer *p = peer(&view, 2 - i);
        CHECK(p && p->compat == COOP_COMPAT_SAME && p->build_version == 1 && !strcmp(p->build, "r18"), "%s: the other game is not seen as the same (%d)", names[i], p ? p->compat : -1);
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
    const char *const l[] = {maker_newer ? "r19" : "r18", maker_newer ? "r18" : "r19"};
    room(2, v, l);
    run(1000);
    // before the verdict is known nothing is lost either way (BUILD comes within a tick or two): here, afterwards
    run(2500);
    const int newer = maker_newer ? 0 : 1, older = 1 - newer;
    CoopView vn = view_of(newer), vo = view_of(older);
    CoopPeer *on_n = peer(&vn, older + 1), *on_o = peer(&vo, newer + 1);
    CHECK(on_n && on_n->compat == COOP_COMPAT_OLDER && on_n->build_version == 1 && !strcmp(on_n->build, "r18"), "the newer game did not find the other older (%d)", on_n ? on_n->compat : -1);
    CHECK(on_o && on_o->compat == COOP_COMPAT_NEWER && on_o->build_version == 2 && !strcmp(on_o->build, "r19"), "the older game did not find the other newer (%d)", on_o ? on_o->compat : -1);
    char want_n[96], want_o[96];
    snprintf(want_n, sizeof want_n, "%s uses an older co-op version (r18).", names[older]);
    snprintf(want_o, sizeof want_o, "%s uses a newer co-op version (r19).", names[newer]);
    CHECK(!strcmp(vn.status, want_n), "the newer game's status: %s", vn.status);
    CHECK(!strcmp(vo.status, want_o), "the older game's status: %s", vo.status);
    char full_n[256], full_o[256];
    snprintf(full_n, sizeof full_n, "%s uses an older co-op version (r18). Both players need the same Longshot test build: ask %s to update to the newest one.", names[older], names[older]);
    snprintf(full_o, sizeof full_o, "%s uses a newer co-op version (r19). Both players need the same Longshot test build: update your game to the newest one.", names[newer]);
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
    const char *const l[] = {"r18", "r18"};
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
    snprintf(want, sizeof want, "%s uses an older co-op version (r17 or earlier).", names[old]);
    CHECK(!strcmp(view.status, want), "status: %s", view.status);
    char full[256];
    snprintf(full, sizeof full, "%s uses an older co-op version (r17 or earlier). Both players need the same Longshot test build: ask %s to update to the newest one.", names[old], names[old]);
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
    snprintf(late.label, sizeof late.label, "r18");
    late.mods = side[fresh].s->mods;   // (the digest a game of this build says with its number: the same mods as this game's)
    uint8_t bytes[COOP_BUILD_BYTES];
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
    static const uint8_t junk[][8] = {{1, 1}, {1, 0, 0, 0}, {0, 1, 0, 0}};
    CoopBuild odd_build = {.version = 1};   // (the last one is a good number with the mods of this game and a label that cannot be shown)
    snprintf(odd_build.label, sizeof odd_build.label, "abc");
    odd_build.mods = side[0].s->mods;
    uint8_t odd[COOP_BUILD_BYTES];
    const size_t odd_n = coop_build_pack(odd, sizeof odd, &odd_build);
    CHECK(odd_n > 7, "no BUILD to make a junk label of");
    odd[4] = '\n', odd[5] = '%', odd[6] = 's';
    const uint8_t *const sent[] = {junk[0], junk[1], junk[2], odd};
    const size_t sizes[] = {2, 4, 4, odd_n};
    say_all(1, COOP_K_DIGEST);
    for (unsigned i = 0; i < 4; i++) {
        send_sealed(side[1].s, COOP_DST_ALL, COOP_K_BUILD, sent[i], sizes[i]);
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
    const char *const l[] = {"r19", "r18"};
    room(2, v, l);
    run(3000);
    CoopView view = view_of(0);
    CoopPeer *p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_OLDER && view.status[0], "no refusal before the rejoin");
    // Bob's game is replaced by one of the maker's version, in a new session
    coop_sess_free(side[1].s);
    side[1].s = NULL;
    start(1, 2, "r19", 0);
    side[1].s->session = 909;
    CoopRoster r = roster_of(2, NULL);
    r.m[1].session = 909;
    joined(1, &r);
    roster_to(0, &r);
    run(3000);
    view = view_of(0);
    p = peer(&view, 2);
    CHECK(p && p->compat == COOP_COMPAT_SAME && !strcmp(p->build, "r19") && !view.status[0], "the member that came back in another session is still refused (%d, %s)", p ? p->compat : -1, view.status);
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
    CHECK(p && p->compat == COOP_COMPAT_NONE && !strcmp(view.status, "Bob uses an older co-op version (r17 or earlier)."), "the build before the gate that came back was not told (%d, %s)", p ? p->compat : -1, view.status);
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
    CHECK(!strcmp(a.status, "Cy uses an older co-op version (r17 or earlier).") && !strcmp(b.status, a.status), "the status names the one that is refused: %s | %s", a.status, b.status);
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


// ---- the mods digest

// The digest of the mods a game plays with: names, each with a hash made of one byte.
static CoopMods mods_of(const char *const *names, const uint8_t *hashes, unsigned n) {
    CoopModSum sums[8];
    memset(sums, 0, sizeof sums);
    for (unsigned i = 0; i < n; i++) snprintf(sums[i].name, sizeof sums[i].name, "%s", names[i]), memset(sums[i].hash, hashes[i], sizeof sums[i].hash);
    CoopMods m;
    coop_mods_finish(&m, sums, n);
    return m;
}
static CoopMods seed_mods(int seed, uint8_t files) {
    char name[32];
    snprintf(name, sizeof name, "Clawshot-seed-%d", seed);
    const char *names[] = {name};
    return mods_of(names, &files, 1);
}
#define VERSION_SAME_MODS {2, 2, 2}
static void mods_room(int n, const CoopMods *const *digests) {
    for (int i = 0; i < n; i++) plan_mods[i] = digests ? digests[i] : NULL;
    const uint16_t v[] = VERSION_SAME_MODS;
    const char *const l[] = {"r19", "r19", "r19"};
    room(n, v, l);
}
static const char *const MODS_NOTE = "Both players need exactly the same mods, files included.";

// Two games of one version with the same mods (Clawshot seed 16 on both) talk, whether or not the digests are the process's.
static void mods_same(void) {
    const CoopMods d = seed_mods(16, 7), e = seed_mods(16, 7);
    const CoopMods *const digests[] = {&d, &e};
    mods_room(2, digests);
    run(3000);
    for (int i = 0; i < 2; i++) {
        CoopView view = view_of(i);
        CoopPeer *p = peer(&view, 2 - i);
        CHECK(p && p->compat == COOP_COMPAT_SAME && !view.status[0] && !p->mods_line1[0], "%s: the other game, with the same mods, is not seen as the same (%d, %s)", names[i], p ? p->compat : -1, view.status);
    }
    say_all(0, COOP_K_TEST), say_all(1, COOP_K_DIGEST);
    CHECK(got(1, 1, COOP_K_TEST) == 1 && got(0, 2, COOP_K_DIGEST) == 1, "messages did not cross between two games with the same mods");
    CHECK(!has("other mods") && !has("refused"), "a pair with the same mods was talked about in the log: %s", logged);
    puts("PASS mods: two games with the same mods join, show no word and talk");
    room_end();
}

// Other mods, as the maker and as the joiner: both refuse, in words that say who has which, and nothing crosses.
static void mods_differ(int seeds) {
    // seeds: two Clawshot seeds; else the same seed with other files
    const CoopMods a = seed_mods(16, 7), b = seeds ? seed_mods(17, 9) : seed_mods(16, 8);
    const CoopMods *const digests[] = {&a, &b};
    mods_room(2, digests);
    say_all(0, COOP_K_DIGEST), say_all(1, COOP_K_DIGEST);   // (what each says in the first round trip is held back)
    run(3500);
    CoopView va = view_of(0), vb = view_of(1);
    CoopPeer *pa = peer(&va, 2), *pb = peer(&vb, 1);
    CHECK(pa && pa->compat == COOP_COMPAT_MODS && pb && pb->compat == COOP_COMPAT_MODS, "a pair with other mods is not refused (%d, %d)", pa ? pa->compat : -1, pb ? pb->compat : -1);
    const char *want_a = seeds ? "Bob has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\"." : "Bob has other files in \"Clawshot-seed-16\".";
    const char *want_b = seeds ? "Alice has \"Clawshot-seed-16\"; you have \"Clawshot-seed-17\"." : "Alice has other files in \"Clawshot-seed-16\".";
    CHECK(!strcmp(va.status, want_a) && !strcmp(vb.status, want_b), "the status of a pair with other mods: '%s' | '%s'", va.status, vb.status);
    CHECK(pa && !strcmp(pa->mods_line1, want_a) && !strcmp(pa->mods_line2, MODS_NOTE) && pb && !strcmp(pb->mods_line1, want_b) && !strcmp(pb->mods_line2, MODS_NOTE),
          "the view's words for a pair with other mods");
    CoopVersionWords w;
    CHECK(pa && coop_peer_words(pa, &w) && !strcmp(w.line1, want_a) && !strcmp(w.line2, MODS_NOTE), "coop_peer_words of a pair with other mods");
    char full_a[320], full_b[320];
    snprintf(full_a, sizeof full_a, "member 2 (Bob) has other mods than this game: the pair is refused, nothing crosses it. %s %s", want_a, MODS_NOTE);
    snprintf(full_b, sizeof full_b, "member 1 (Alice) has other mods than this game: the pair is refused, nothing crosses it. %s %s", want_b, MODS_NOTE);
    CHECK(has(full_a) && has(full_b), "the log lacks the words: %s", logged);
    CHECK(!path_to(0, 2) && !path_to(1, 1), "a path to a member refused for its mods");
    const unsigned kinds[] = {COOP_K_TEST, COOP_K_DIGEST, COOP_K_SECTION};
    for (unsigned k = 0; k < 3; k++) {
        say_all(0, (uint8_t)kinds[k]), say_all(1, (uint8_t)kinds[k]);
        CHECK(got(1, 1, kinds[k]) == 0 && got(0, 2, kinds[k]) == 0, "a message of kind %u crossed a pair with other mods", kinds[k]);
    }
    run(9000);   // (the BUILD messages go on every few seconds: the refusal holds, and is said once)
    va = view_of(0), vb = view_of(1);
    CHECK(!strcmp(va.status, want_a) && !strcmp(vb.status, want_b), "the status changed with time: %s | %s", va.status, vb.status);
    say_all(0, COOP_K_TEST);
    CHECK(got(1, 1, COOP_K_TEST) == 0, "a message crossed after nine seconds");
    CHECK(count_of(full_a) == 1 && count_of(full_b) == 1, "the refusal was said %d and %d times, not once each", count_of(full_a), count_of(full_b));
    puts(seeds ? "PASS mods: two Clawshot seeds: both games refuse the pair, saying who has which seed, and nothing crosses"
               : "PASS mods: the same seed with other files: both games refuse the pair, saying so, and nothing crosses");
    room_end();
}

// A game still hashing its mods says its version and no digest: nothing crosses, nobody is refused or called an older build, and the digest settles it.
static void mods_pending(int then_same) {
    const CoopMods a = seed_mods(16, 7), b = then_same ? seed_mods(16, 7) : seed_mods(17, 9), hashing = {0};
    const CoopMods *const digests[] = {&a, &hashing};
    mods_room(2, digests);
    say_all(1, COOP_K_DIGEST), say_all(0, COOP_K_DIGEST);
    run(15000);   // (three times what a game that sends no number is waited for)
    CoopView va = view_of(0), vb = view_of(1);
    CoopPeer *pa = peer(&va, 2), *pb = peer(&vb, 1);
    CHECK(pa && pa->compat == COOP_COMPAT_PENDING && pa->build_version == 2 && !va.status[0] && pb && pb->compat == COOP_COMPAT_PENDING && !vb.status[0],
          "a game that is hashing its mods is judged (%d, %d, '%s', '%s')", pa ? pa->compat : -1, pb ? pb->compat : -1, va.status, vb.status);
    CHECK(!has("refused") && !has("sends no co-op version"), "a game that is hashing its mods was refused: %s", logged);
    say_all(0, COOP_K_TEST), say_all(1, COOP_K_TEST);
    CHECK(got(1, 1, COOP_K_TEST) == 0 && got(0, 2, COOP_K_TEST) == 0, "a message crossed while a game was hashing its mods");
    for (unsigned k = 0; k < KINDS; k++) CHECK(got(1, 1, k) == 0 || k == COOP_K_BUILD, "the game that is hashing was sent a message of kind %u", k);
    side[1].s->mods = b;   // (its thread has finished: the digest is here)
    side[1].s->build_at = 0, side[1].s->build_sent = 0;
    run(1500);
    va = view_of(0), vb = view_of(1);
    pa = peer(&va, 2), pb = peer(&vb, 1);
    if (then_same) {
        CHECK(pa && pa->compat == COOP_COMPAT_SAME && pb && pb->compat == COOP_COMPAT_SAME && !va.status[0] && !vb.status[0], "the digest that came did not open the pair (%d, %d)", pa ? pa->compat : -1, pb ? pb->compat : -1);
        say_all(0, COOP_K_TEST), say_all(1, COOP_K_TEST);
        CHECK(got(1, 1, COOP_K_TEST) == 1 && got(0, 2, COOP_K_TEST) == 1, "messages did not cross once the digest was here");
        CHECK(!has("other mods"), "a pair with the same mods was refused: %s", logged);
    } else {
        CHECK(pa && pa->compat == COOP_COMPAT_MODS && pb && pb->compat == COOP_COMPAT_MODS && !strcmp(va.status, "Bob has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\"."),
              "the digest that came did not close the pair (%d, %d, '%s')", pa ? pa->compat : -1, pb ? pb->compat : -1, va.status);
        say_all(0, COOP_K_TEST), say_all(1, COOP_K_TEST);
        CHECK(got(1, 1, COOP_K_TEST) == 0 && got(0, 2, COOP_K_TEST) == 0, "a message crossed a pair with other mods");
    }
    puts(then_same ? "PASS mods: a game that is hashing its mods is held, never refused, and the same digest opens the pair"
                   : "PASS mods: a game that is hashing its mods is held, never refused, and another digest refuses the pair");
    room_end();
}

// The process's digest (coop_set_mods, from the mods layer) changes while the room is open: the pair follows at once, with a line in the log each way.
static void mods_follow_process(void) {
    g_mods = NULL;   // (no mods layer: a game with no mods)
    const CoopMods b = seed_mods(16, 7);
    const CoopMods *const digests[] = {NULL, &b};
    mods_room(2, digests);
    run(3500);
    CoopView va = view_of(0), vb = view_of(1);
    CHECK(!strcmp(va.status, "Bob has \"Clawshot-seed-16\", which you do not have.") && !strcmp(vb.status, "Alice does not have your mod \"Clawshot-seed-16\"."),
          "a game with no mods and one with a seed: '%s' | '%s'", va.status, vb.status);
    CHECK(has("member 2 (Bob) has other mods than this game: the pair is refused, nothing crosses it. Bob has \"Clawshot-seed-16\", which you do not have."), "the log lacks the refusal: %s", logged);
    say_all(1, COOP_K_TEST);
    CHECK(got(0, 2, COOP_K_TEST) == 0, "a message crossed while the mods differ");
    coop_set_mods(&b);   // (the first game's mods layer has the seed too now)
    run(300);   // (BUILD goes at once, not at the next two seconds)
    va = view_of(0), vb = view_of(1);
    CHECK(peer(&va, 2)->compat == COOP_COMPAT_SAME && peer(&vb, 1)->compat == COOP_COMPAT_SAME && !va.status[0] && !vb.status[0], "the process's digest did not open the pair (%d, %d)", peer(&va, 2)->compat, peer(&vb, 1)->compat);
    CHECK(has("member 2 (Bob) has the same mods as this game now: the pair is no longer refused") && has("member 1 (Alice) has the same mods as this game now: the pair is no longer refused"), "the log lacks the end of the refusal: %s", logged);
    say_all(1, COOP_K_TEST), say_all(0, COOP_K_TEST);
    CHECK(got(0, 2, COOP_K_TEST) == 1 && got(1, 1, COOP_K_TEST) == 1, "messages did not cross after the mods matched");
    coop_set_mods_pending();   // (a mods layer that hashes again: this game's mods are not known for a while)
    run(300);
    va = view_of(0), vb = view_of(1);
    CHECK(peer(&va, 2)->compat == COOP_COMPAT_PENDING && peer(&vb, 1)->compat == COOP_COMPAT_PENDING && !va.status[0], "a digest that is pending did not close the pair (%d, %d)", peer(&va, 2)->compat, peer(&vb, 1)->compat);
    say_all(0, COOP_K_SECTION);
    CHECK(got(1, 1, COOP_K_SECTION) == 0, "a message crossed while this game's mods were not known");
    g_mods = NULL;
    puts("PASS mods: the process's digest, set while the room is open, opens and closes the pair at once, with a line each way");
    room_end();
}

// Another co-op version is told as a version (the older words), not as other mods, whatever the mods say.
static void mods_vs_version(void) {
    const CoopMods a = seed_mods(16, 7), b = seed_mods(17, 9);
    plan_mods[0] = &a, plan_mods[1] = &b;
    const uint16_t v[] = {2, 1};
    const char *const l[] = {"r19", "r18"};
    room(2, v, l);
    run(3500);
    CoopView va = view_of(0), vb = view_of(1);
    CHECK(peer(&va, 2)->compat == COOP_COMPAT_OLDER && peer(&vb, 1)->compat == COOP_COMPAT_NEWER &&
          !strcmp(va.status, "Bob uses an older co-op version (r18).") && !strcmp(vb.status, "Alice uses a newer co-op version (r19)."),
          "another version with other mods is not said as a version: '%s' | '%s'", va.status, vb.status);
    CHECK(!has("other mods"), "a version refusal was said as other mods: %s", logged);
    puts("PASS mods: another co-op version is told as a version, not as other mods");
    room_end();
}

// Of three in a room two play with the same seed: they go on; the third is refused by both, with its own seed named.
static void mods_three(void) {
    const CoopMods a = seed_mods(16, 7), b = seed_mods(16, 7), c = seed_mods(17, 9);
    const CoopMods *const digests[] = {&a, &b, &c};
    mods_room(3, digests);
    run(4000);
    CoopView va = view_of(0), vb = view_of(1), vc = view_of(2);
    CHECK(peer(&va, 2)->compat == COOP_COMPAT_SAME && peer(&va, 3)->compat == COOP_COMPAT_MODS && peer(&vb, 1)->compat == COOP_COMPAT_SAME && peer(&vb, 3)->compat == COOP_COMPAT_MODS &&
          peer(&vc, 1)->compat == COOP_COMPAT_MODS && peer(&vc, 2)->compat == COOP_COMPAT_MODS, "the verdicts of three: %d %d %d %d", peer(&va, 2)->compat, peer(&va, 3)->compat, peer(&vb, 3)->compat, peer(&vc, 1)->compat);
    CHECK(!strcmp(va.status, "Cy has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\".") && !strcmp(vb.status, va.status) &&
          !strcmp(vc.status, "Alice has \"Clawshot-seed-16\"; you have \"Clawshot-seed-17\"."), "the status names the one that is refused: '%s' | '%s' | '%s'", va.status, vb.status, vc.status);
    unsigned c_seen[KINDS] = {0};
    for (unsigned k = 0; k < KINDS; k++) c_seen[k] = got(2, 1, k) + got(2, 2, k);
    say_all(0, COOP_K_TEST), say_all(1, COOP_K_DIGEST);
    CHECK(got(1, 1, COOP_K_TEST) == 1 && got(0, 2, COOP_K_DIGEST) == 1, "the two with the same seed did not talk");
    for (unsigned k = 0; k < KINDS; k++) CHECK(got(2, 1, k) + got(2, 2, k) == c_seen[k], "the third was sent kind %u by a game it is refused by", k);
    say_all(2, COOP_K_TEST);
    CHECK(got(0, 3, COOP_K_TEST) == 0 && got(1, 3, COOP_K_TEST) == 0, "a message of the refused member was taken");
    puts("PASS mods: of three in a room the two with the same seed go on and the third is refused by both, with its seed named");
    room_end();
}

// The shared clock's message (kind 13, room rule 57) is version 3's (docs/coop.md, "Co-op version"): a build before it (version 2, r19) does not know the kind, so
// a game of version 3 refuses the pair instead of telling it a clock, and neither game takes a CLOCK message of the other; two games of version 3 talk.
static void clock_needs_its_version(void) {
    CHECK(COOP_K_CLOCK == 13 && COOP_VERSION >= 3, "the clock's kind is %d and this build's co-op version is %d: kind 13 needs version 3", (int)COOP_K_CLOCK, (int)COOP_VERSION);
    {
        const uint16_t v[] = {3, 3};
        const char *const l[] = {"r20", "r20"};
        room(2, v, l);
        run(3000);
        say_all(0, COOP_K_CLOCK), say_all(1, COOP_K_CLOCK);
        CHECK(got(1, 1, COOP_K_CLOCK) == 1 && got(0, 2, COOP_K_CLOCK) == 1, "two games of version 3 did not exchange the clock (%u, %u)", got(1, 1, COOP_K_CLOCK), got(0, 2, COOP_K_CLOCK));
        room_end();
    }
    for (int maker_newer = 1; maker_newer >= 0; maker_newer--) {
        const uint16_t v[] = {maker_newer ? 3 : 2, maker_newer ? 2 : 3};
        const char *const l[] = {maker_newer ? "r20" : "r19", maker_newer ? "r19" : "r20"};
        room(2, v, l);
        run(3500);
        const int newer = maker_newer ? 0 : 1, older = 1 - newer;
        CoopView vn = view_of(newer), vo = view_of(older);
        CHECK(peer(&vn, older + 1)->compat == COOP_COMPAT_OLDER && peer(&vo, newer + 1)->compat == COOP_COMPAT_NEWER, "version 3 and version 2 are not refused (%d, %d)", peer(&vn, older + 1)->compat, peer(&vo, newer + 1)->compat);
        char want_n[96], want_o[96];
        snprintf(want_n, sizeof want_n, "%s uses an older co-op version (r19).", names[older]);
        snprintf(want_o, sizeof want_o, "%s uses a newer co-op version (r20).", names[newer]);
        CHECK(!strcmp(vn.status, want_n) && !strcmp(vo.status, want_o), "the words of version 3 against version 2: '%s' | '%s'", vn.status, vo.status);
        say_all(newer, COOP_K_CLOCK), say_all(older, COOP_K_CLOCK);
        CHECK(got(older, newer + 1, COOP_K_CLOCK) == 0 && got(newer, older + 1, COOP_K_CLOCK) == 0, "a CLOCK message crossed between version 3 and version 2 (%u, %u)", got(older, newer + 1, COOP_K_CLOCK), got(newer, older + 1, COOP_K_CLOCK));
        room_end();
    }
    puts("PASS version: the clock's kind crosses between two games of version 3 and not between version 3 and version 2");
}

// The flag table the room shares changed after version 3 (60 more flags and the bosses' fight flags kept by each game, the bosses' end sets given whole): two builds with another
// table drop each other's progress digests without a word, so this build's version is 4 (r21) and a game of version 4 refuses a game of version 3 in words, as the older and the
// newer, and no DIGEST crosses between them; two games of version 4 talk. (docs/coop.md, "Co-op version")
static void flags_need_their_version(void) {
    CHECK(COOP_VERSION >= 4, "this build's co-op version is %d: the flag table of this build needs version 4", (int)COOP_VERSION);
    {
        const uint16_t v[] = {4, 4};
        const char *const l[] = {"r21", "r21"};
        room(2, v, l);
        run(3000);
        say_all(0, COOP_K_DIGEST), say_all(1, COOP_K_DIGEST);
        CHECK(got(1, 1, COOP_K_DIGEST) == 1 && got(0, 2, COOP_K_DIGEST) == 1, "two games of version 4 did not exchange the digest (%u, %u)", got(1, 1, COOP_K_DIGEST), got(0, 2, COOP_K_DIGEST));
        room_end();
    }
    for (int maker_newer = 1; maker_newer >= 0; maker_newer--) {
        const uint16_t v[] = {maker_newer ? 4 : 3, maker_newer ? 3 : 4};
        const char *const l[] = {maker_newer ? "r21" : "r20", maker_newer ? "r20" : "r21"};
        room(2, v, l);
        run(3500);
        const int newer = maker_newer ? 0 : 1, older = 1 - newer;
        CoopView vn = view_of(newer), vo = view_of(older);
        CHECK(peer(&vn, older + 1)->compat == COOP_COMPAT_OLDER && peer(&vo, newer + 1)->compat == COOP_COMPAT_NEWER, "version 4 and version 3 are not refused (%d, %d)", peer(&vn, older + 1)->compat, peer(&vo, newer + 1)->compat);
        char want_n[96], want_o[96];
        snprintf(want_n, sizeof want_n, "%s uses an older co-op version (r20).", names[older]);
        snprintf(want_o, sizeof want_o, "%s uses a newer co-op version (r21).", names[newer]);
        CHECK(!strcmp(vn.status, want_n) && !strcmp(vo.status, want_o), "the words of version 4 against version 3: '%s' | '%s'", vn.status, vo.status);
        say_all(newer, COOP_K_DIGEST), say_all(older, COOP_K_DIGEST);
        CHECK(got(older, newer + 1, COOP_K_DIGEST) == 0 && got(newer, older + 1, COOP_K_DIGEST) == 0, "a DIGEST message crossed between version 4 and version 3 (%u, %u)", got(older, newer + 1, COOP_K_DIGEST), got(newer, older + 1, COOP_K_DIGEST));
        room_end();
    }
    puts("PASS version: the progress digest crosses between two games of version 4 and not between version 4 and version 3");
}

// Down but not out (message kind 23, room rules 56, 58, 59, 61 and 62) is version 9's (docs/coop.md, "Co-op version"): a build before it (version 8, r25) does not know the
// kind, so a game of version 9 refuses the pair instead of telling it that a player is down, and neither game takes a DOWNED message of the other; two games of version 9 talk.
static void downed_needs_its_version(void) {
    CHECK(COOP_K_DOWNED == 23 && COOP_VERSION >= 9, "the downed kind is %d and this build's co-op version is %d: kind 23 needs version 9", (int)COOP_K_DOWNED, (int)COOP_VERSION);
    {
        const uint16_t v[] = {9, 9};
        const char *const l[] = {"r26", "r26"};
        room(2, v, l);
        run(3000);
        say_all(0, COOP_K_DOWNED), say_all(1, COOP_K_DOWNED);
        CHECK(got(1, 1, COOP_K_DOWNED) == 1 && got(0, 2, COOP_K_DOWNED) == 1, "two games of version 9 did not exchange a DOWNED message (%u, %u)", got(1, 1, COOP_K_DOWNED), got(0, 2, COOP_K_DOWNED));
        room_end();
    }
    for (int maker_newer = 1; maker_newer >= 0; maker_newer--) {
        const uint16_t v[] = {maker_newer ? 9 : 8, maker_newer ? 8 : 9};
        const char *const l[] = {maker_newer ? "r26" : "r25", maker_newer ? "r25" : "r26"};
        room(2, v, l);
        run(3500);
        const int newer = maker_newer ? 0 : 1, older = 1 - newer;
        CoopView vn = view_of(newer), vo = view_of(older);
        CHECK(peer(&vn, older + 1)->compat == COOP_COMPAT_OLDER && peer(&vo, newer + 1)->compat == COOP_COMPAT_NEWER, "version 9 and version 8 are not refused (%d, %d)", peer(&vn, older + 1)->compat, peer(&vo, newer + 1)->compat);
        char want_n[96], want_o[96];
        snprintf(want_n, sizeof want_n, "%s uses an older co-op version (r25).", names[older]);
        snprintf(want_o, sizeof want_o, "%s uses a newer co-op version (r26).", names[newer]);
        CHECK(!strcmp(vn.status, want_n) && !strcmp(vo.status, want_o), "the words of version 9 against version 8: '%s' | '%s'", vn.status, vo.status);
        say_all(newer, COOP_K_DOWNED), say_all(older, COOP_K_DOWNED);
        CHECK(got(older, newer + 1, COOP_K_DOWNED) == 0 && got(newer, older + 1, COOP_K_DOWNED) == 0, "a DOWNED message crossed between version 9 and version 8 (%u, %u)", got(older, newer + 1, COOP_K_DOWNED), got(newer, older + 1, COOP_K_DOWNED));
        room_end();
    }
    puts("PASS version: the downed kind crosses between two games of version 9 and not between version 9 and version 8");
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
    mods_same();
    mods_differ(1);
    mods_differ(0);
    mods_pending(1);
    mods_pending(0);
    mods_follow_process();
    mods_vs_version();
    mods_three();
    clock_needs_its_version();
    flags_need_their_version();
    downed_needs_its_version();
    if (fails) {
        fprintf(stderr, "coop_version: %d checks failed\n", fails);
        return 1;
    }
    puts("coop_version: passed");
    return 0;
}
