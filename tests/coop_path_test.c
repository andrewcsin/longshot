// host/coop_path.c, co-op's path layer, without the session, the relay or any socket: compiled by tests/test_coop_path.py with
// host/coop_proto.c, host/coop_net.c (its lock) and Monocypher. The layer runs against a scripted ICE backend (what a real one
//  10. The socket's port (coop_paths_local_port): the first host candidate of the first agent, taken before any filter, none while no
//     agent is open and again none after the last one closes (the next may be bound to another port); a router's mapping offered
//     (coop_paths_offer) is one more server-reflexive candidate for the pairs on that port only, once, in place of the last host
//     candidate of a full list, taken back when withdrawn or replaced, never a loopback address; none with a relay on this PC.
//  11. The public STUN fallback (CoopPathParams.public_stun): an agent whose STUN server named a private address of this PC (10/8,
//     172.16/12, 192.168/16, 100.64/10, link-local, loopback, this network) makes the layer open one more agent on the same ports
//     with the first public server (found by a lookup that never blocks a step) as its STUN server; the public IPv4 address that
//     agent learns is one more server-reflexive candidate for every pair on that socket, the private one stays; a server that
//     says nothing or gives no public IPv4 address, or whose name is not found, is followed by the next, the last by nothing
//     (once for a socket); a public address from the first server, an empty list or nothing private asks nobody; the socket gone,
//     the answer is forgotten and asked again; the log says which server answered and never an address.
// reports, when the test says so) and a host that records every PATH message it is asked to send, on a clock the test moves.
//
//  1. Off, or no backend: no paths object.
//  2. HELLO: nothing before consent, one at once with it, again 1, 1, 1, 2, 2, 4, 8 steps later and then every 30, never once
//     the member's has been heard; every message names both sessions and the attempt.
//  3. The lower member's side is controlling: it opens its agent when both HELLOs are through, gives it the STUN server and
//     the ports, sends its credentials and the candidates that are fit to send (never loopback, link-local, unspecified,
//     and not host candidates when the player shares none), again every cand_ms; it takes the other's credentials and
//     candidates once each; ICE up starts the PROBEs; the ECHO makes the pair direct and says so in the log.
//  4. The higher member's side waits for the other's credentials and opens its agent with them.
//  5. What is refused: no consent, another session, another receiver, an older attempt, the wrong route, a candidate no
//     peer should send (loopback and the like), a change of credentials within an attempt, bad bytes, a member that is not
//     there; a newer attempt is adopted.
//  6. A pair ends and starts again by the rules: consent withdrawn (attempt + 1 when it comes back), a new session of the
//     member (attempt 1), nothing in give_up_ms, ICE failed, silence once direct, the other's CLOSE; the waits grow and the
//     fifth failure is the last until the roster changes.
//  7. A member whose relay runs on the player's PC, and a player whose relay runs on its PC, make no agents.
//  8. A closed agent's late calls are ignored; datagrams of a pair are delivered, counted, budgeted per member and thrown
//     away by the test's drop; PROBEs are answered and keep a direct pair alive.
//  9. Mode on: where a message to a member goes (coop_paths_route): the relay until a pair is direct, which a sealed PROBE
//     that came back proves and ICE being up does not; the pair only once it is, both the pair and the relay once the member
//     has been silent for suspect_ms (SUSPECT), the relay alone once it has been for silence_ms or the pair ends; anything that
//     arrives over the pair takes a suspect one back; the defaults (1,500 ms, 4,000 ms, a PROBE every 500 ms); probe mode
//     never leaves the relay; a copy that came by both routes counts as a path duplicate while the pair is not relay-only.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_net.h"
#include "coop_path.h"
#include "coop_proto.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL coop_path: "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

enum { SELF = 2, UP_MEMBER = 3, DOWN_MEMBER = 1 };   // the member id of this player; one above it (this player is controlling), one below
#define SELF_SESSION 0x5E1F5E1Full
static uint64_t session_of(int member) { return 0x1000u + (uint64_t)member; }

// ---- the host the layer is given

static uint64_t T;   // the clock, ms
static int g_consent[COOP_MAX_MEMBERS + 1];
static uint64_t g_session[COOP_MAX_MEMBERS + 1];
static CoopPaths *P;

typedef struct { int member, direct; uint64_t at; CoopPathMsg m; } Out;
static Out outs[1024];
static int nout;
static char logs[128][200];
static int nlogs;
static struct { int member; size_t n; uint8_t first; } delivered[2048];
static int ndelivered, deliver_result = 1;

static int h_consent(void *user, int member, uint64_t *session) {
    (void)user;
    if (member < 1 || member > COOP_MAX_MEMBERS || !g_consent[member]) return 0;
    *session = g_session[member];
    return 1;
}
static int h_send(void *user, int member, int direct, const uint8_t *msg, size_t n) {
    (void)user;
    CHECK(nout < 1024, "too many messages");
    if (nout >= 1024) return 0;
    CoopPathMsg m;
    const int ok = coop_path_parse(msg, n, &m);
    CHECK(ok, "the layer sent a message its own codec refuses");
    if (!ok) return 0;
    outs[nout++] = (Out){member, direct, T, m};
    return direct ? coop_paths_send_direct(P, member, msg, n) : 1;
}
// A message of the pair that h_deliver hands to coop_paths_message, as the session's path_deliver does inside the layer's drain, with the time
// of a clock read again there: deliver_clock, which the test makes later than the step's own now
static const uint8_t *deliver_inject;
static size_t deliver_inject_n;
static uint64_t deliver_clock;
static int h_deliver(void *user, int member, const uint8_t *d, size_t n) {
    (void)user;
    if (ndelivered < 2048) delivered[ndelivered++] = (typeof(delivered[0])){member, n, n ? d[0] : 0};
    if (deliver_inject) {
        const uint8_t *msg = deliver_inject;
        deliver_inject = NULL;
        coop_paths_message(P, member, 1, msg, deliver_inject_n, deliver_clock);
    }
    return deliver_result;
}
static void h_log(void *user, const char *line) {
    (void)user;
    if (nlogs < 128) snprintf(logs[nlogs++], sizeof logs[0], "%s", line);
}
static const CoopPathHost HOST = {NULL, h_consent, h_send, h_deliver, h_log};

static int log_has(const char *text) {
    for (int i = 0; i < nlogs; i++)
        if (strstr(logs[i], text)) return 1;
    return 0;
}

// ---- the scripted ICE backend

typedef struct {
    uint32_t tag;
    int controlling, gathered, closed, remote_set, selected_ok;
    char ru[8], rp[32], su[8], sp[32], ufrag[8], pwd[32];
    CoopCand remote[64];
    int nremote;
    size_t sent_n[64];
    int nsent;
    CoopIceSink sink;
    CoopIceCfg cfg;
} Fake;
static Fake fk[64];
static int nfk, fail_open;
static CoopIceCfg last_cfg;

static CoopIce *f_open(const CoopIceCfg *cfg, const CoopIceSink *sink, uint32_t tag, int controlling, const char *ru, const char *rp,
                       char ufrag[8], char pwd[32]) {
    if (fail_open || nfk >= 64) return NULL;
    Fake *f = &fk[nfk++];
    memset(f, 0, sizeof *f);
    f->tag = tag, f->controlling = controlling, f->sink = *sink, f->selected_ok = 1;
    if (ru) snprintf(f->ru, sizeof f->ru, "%s", ru);
    if (rp) snprintf(f->rp, sizeof f->rp, "%s", rp);
    snprintf(f->ufrag, sizeof f->ufrag, "F%02dx", nfk);
    snprintf(f->pwd, sizeof f->pwd, "fakefakefakefakefake%02d", nfk);
    memcpy(ufrag, f->ufrag, 8), memcpy(pwd, f->pwd, 32);
    last_cfg = *cfg;
    f->cfg = *cfg;
    return (CoopIce *)f;
}
static int f_gather(CoopIce *i) { ((Fake *)i)->gathered = 1; return 1; }
static int f_set_remote(CoopIce *i, const char *u, const char *p) {
    Fake *f = (Fake *)i;
    f->remote_set++;
    snprintf(f->su, sizeof f->su, "%s", u), snprintf(f->sp, sizeof f->sp, "%s", p);
    return 1;
}
static int f_add_remote(CoopIce *i, const CoopCand *c) {
    Fake *f = (Fake *)i;
    if (f->nremote < 64) f->remote[f->nremote++] = *c;
    return 1;
}
static int f_send(CoopIce *i, const void *b, size_t n) {
    (void)b;
    Fake *f = (Fake *)i;
    if (f->nsent < 64) f->sent_n[f->nsent++] = n;
    return !f->closed;
}
static int f_selected(CoopIce *i, char *out, size_t cap) {
    if (!((Fake *)i)->selected_ok) return 0;
    snprintf(out, cap, "host/host");
    return 1;
}
static void f_close(CoopIce *i) { ((Fake *)i)->closed = 1; }
static const CoopIceOps FAKE = {"scripted", f_open, f_gather, f_set_remote, f_add_remote, f_send, f_selected, f_close};

static Fake *last_fake(void) { return nfk ? &fk[nfk - 1] : NULL; }
static CoopCand cand4(int type, int a, int b, int c, int d, int port) {
    CoopCand x = {.type = (uint8_t)type, .family = 4, .ip = {(uint8_t)a, (uint8_t)b, (uint8_t)c, (uint8_t)d}, .port = (uint16_t)port, .priority = 1000u + (unsigned)port};
    return x;
}
static void ice_cand(Fake *f, CoopCand c) { f->sink.candidate(f->sink.user, f->tag, &c); }
static void ice_state(Fake *f, int s) { f->sink.state(f->sink.user, f->tag, s); }
static void ice_done(Fake *f) { f->sink.gathering_done(f->sink.user, f->tag); }

// ---- running it

static CoopPathParams params(void) {
    CoopPathParams p = {.mode = COOP_DIRECT_PROBE, .ice = &FAKE, .hello_ms = 100, .cand_ms = 200, .give_up_ms = 3000, .silence_ms = 600,
                        .probe_ms = 200, .wait_ms = 500};
    snprintf(p.cfg.stun_host, sizeof p.cfg.stun_host, "203.0.113.9");
    p.cfg.stun_port = 24680, p.cfg.port_first = 24690, p.cfg.port_count = 10;
    return p;
}

static void setup_with(CoopPathParams p, int hosts_relay) {
    nout = nlogs = ndelivered = nfk = fail_open = 0;
    deliver_result = 1;
    memset(g_consent, 0, sizeof g_consent);
    for (int m = 1; m <= COOP_MAX_MEMBERS; m++) g_session[m] = session_of(m);
    T = 100000;
    P = coop_paths_new(&p, &HOST);
    if (P) coop_paths_start(P, SELF, SELF_SESSION, hosts_relay);
}
static void setup(void) { setup_with(params(), 0); }
static void finish(void) {
    coop_paths_free(P);
    P = NULL;
}
static void run(unsigned ms) {
    for (unsigned i = 0; i < ms / 10; i++) {
        T += 10;
        coop_paths_step(P, T);
    }
}

static CoopPathMsg msg_from(int from, int op, int attempt) {
    CoopPathMsg m;
    memset(&m, 0, sizeof m);
    m.op = (uint8_t)op, m.sender = g_session[from], m.receiver = SELF_SESSION, m.attempt = (uint8_t)attempt;
    return m;
}
static int inject_via(int from, CoopPathMsg m, int via_direct) {
    uint8_t b[300];
    const size_t n = coop_path_pack(b, sizeof b, &m);
    CHECK(n > 0, "the test's own message packs");
    return n ? coop_paths_message(P, from, via_direct, b, n, T) : 0;
}
static int inject(int from, CoopPathMsg m) { return inject_via(from, m, 0); }
static int hello_from(int from, int attempt, int flags) {
    CoopPathMsg m = msg_from(from, COOP_PATH_HELLO, attempt);
    m.flags = (uint8_t)flags;
    return inject(from, m);
}
static CoopPathMsg cands_from(int from, int attempt, const char *ufrag, const char *pwd, const CoopCand *c, int n) {
    CoopPathMsg m = msg_from(from, COOP_PATH_CANDIDATES, attempt);
    memcpy(m.ufrag, ufrag, 5), memcpy(m.pwd, pwd, 23);
    m.n = (uint8_t)n;
    for (int i = 0; i < n; i++) m.cand[i] = c[i];
    return m;
}
static const char *PU = "Pe01", *PP = "peerpeerpeerpeerpeer01";

static CoopPathInfo info(int member) {
    CoopPathInfo i;
    memset(&i, 0, sizeof i);
    CHECK(coop_paths_info(P, member, &i), "info for member %d", member);
    return i;
}
static int count_out(int member, int op, int direct) {
    int n = 0;
    for (int i = 0; i < nout; i++) n += outs[i].member == member && outs[i].m.op == op && (direct < 0 || outs[i].direct == direct);
    return n;
}
static const Out *nth_out(int member, int op, int k) {
    for (int i = 0; i < nout; i++)
        if (outs[i].member == member && outs[i].m.op == op && k-- == 0) return &outs[i];
    return NULL;
}

// both HELLOs through, the agent open (controlling toward UP_MEMBER)
static Fake *handshake_up(void) {
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(20);
    return last_fake();
}
// the credentials and a candidate of the member through: checks possible
static void remote_known(int member) {
    CoopCand c[2] = {cand4(COOP_CAND_HOST, 10, 0, 0, member, 5000), cand4(COOP_CAND_SRFLX, 203, 0, 113, 50, 6000)};
    inject(member, cands_from(member, 1, PU, PP, c, 2));
}
// ICE up, the PROBE answered: direct
static void make_direct(int member) {
    Fake *f = last_fake();
    ice_state(f, COOP_ICE_UP);
    run(20);
    const Out *probe = nth_out(member, COOP_PATH_PROBE, 0);
    CHECK(probe != NULL, "a PROBE went out once ICE was up");
    if (!probe) return;
    CoopPathMsg echo = msg_from(member, COOP_PATH_ECHO, 1);
    echo.token = probe->m.token;
    CHECK(inject_via(member, echo, 1), "the ECHO is taken");
    run(10);
}

// ---- 1. off, or no backend

static void check_off(void) {
    CoopPathParams p = params();
    p.mode = COOP_DIRECT_OFF;
    CHECK(!coop_paths_new(&p, &HOST), "off makes no paths object");
    p = params();
    p.ice = NULL;
    CHECK(!coop_paths_new(&p, &HOST), "no backend makes no paths object");
    p = params();
    p.mode = 7;
    CHECK(!coop_paths_new(&p, &HOST), "a mode nobody knows makes none");
}

// ---- 2. HELLO

static void check_hello(void) {
    setup();
    run(1000);
    CHECK(nout == 0 && nfk == 0, "nothing is sent or opened before a member is accepted (%d sent, %d agents)", nout, nfk);
    g_consent[UP_MEMBER] = 1;
    run(20);
    const Out *h = nth_out(UP_MEMBER, COOP_PATH_HELLO, 0);
    CHECK(h && !h->direct && h->m.attempt == 1 && h->m.flags == COOP_PATH_F_DIRECT && h->m.sender == SELF_SESSION && h->m.receiver == session_of(UP_MEMBER),
          "a HELLO goes through the relay at once with the attempt, the flags and both sessions");
    run(3500);
    const int total = count_out(UP_MEMBER, COOP_PATH_HELLO, 0);
    CHECK(total == 8, "HELLOs by the schedule 1, 1, 1, 2, 2, 4, 8 steps of 100 ms (%d in 3.5 s, 8 expected)", total);
    static const int gaps[] = {100, 100, 100, 200, 200, 400, 800};
    for (int k = 1; k < total && k <= 7; k++) {
        const int gap = (int)(nth_out(UP_MEMBER, COOP_PATH_HELLO, k)->at - nth_out(UP_MEMBER, COOP_PATH_HELLO, k - 1)->at);
        CHECK(gap >= gaps[k - 1] && gap <= gaps[k - 1] + 20, "the gap before HELLO %d is %d ms (%d expected)", k + 1, gap, gaps[k - 1]);
    }
    run(1200);
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) == 8, "then one every 30 steps: none up to 4.7 s");
    run(300);
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) == 9, "and the ninth 3 s after the eighth");
    // the member's HELLO ends it
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    const int before = count_out(UP_MEMBER, COOP_PATH_HELLO, 0);
    run(2500);   // (within give_up_ms: a second attempt would say HELLO again)
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) == before, "no HELLO once the member's has been heard");
    finish();

    // heard first: the answer goes out at once, and a repeat of the member's (it did not get ours) is answered again
    setup();
    g_consent[UP_MEMBER] = 1;
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);   // before any step
    run(20);
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) == 1, "a member heard first is answered by one HELLO (%d)", count_out(UP_MEMBER, COOP_PATH_HELLO, 0));
    run(300);
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(20);
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) == 2, "a repeated HELLO is answered again (%d)", count_out(UP_MEMBER, COOP_PATH_HELLO, 0));
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(20);
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) == 2, "but not twice within a step of the interval (%d)", count_out(UP_MEMBER, COOP_PATH_HELLO, 0));
    finish();
}

// ---- 3. the controlling side

static void check_controlling(void) {
    setup();
    Fake *f = handshake_up();
    CHECK(f && nfk == 1 && f->controlling && f->gathered && !f->ru[0], "the lower member's side opens one controlling agent when both HELLOs are through");
    CHECK(f && !strcmp(last_cfg.stun_host, "203.0.113.9") && last_cfg.stun_port == 24680 && last_cfg.port_first == 24690 && last_cfg.port_count == 10,
          "and gives it the STUN server and the ports");
    CHECK(info(UP_MEMBER).state == COOP_PATH_GATHER, "gathering (state %d)", info(UP_MEMBER).state);
    const Out *c = nth_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0);
    CHECK(c && c->m.n == 0 && !strcmp(c->m.ufrag, f->ufrag) && !strcmp(c->m.pwd, f->pwd) && !c->direct && c->m.attempt == 1,
          "its credentials go out at once, through the relay, with no candidates yet");
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, 10, 24690));
    ice_cand(f, cand4(COOP_CAND_SRFLX, 198, 51, 100, 7, 51000));
    ice_cand(f, cand4(COOP_CAND_HOST, 127, 0, 0, 1, 24690));     // loopback
    ice_cand(f, cand4(COOP_CAND_HOST, 169, 254, 3, 4, 24690));   // link-local
    ice_cand(f, cand4(COOP_CAND_HOST, 0, 0, 0, 0, 24690));       // unspecified
    ice_cand(f, cand4(COOP_CAND_HOST, 224, 0, 0, 5, 24690));     // multicast
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, 10, 24690));  // twice
    run(30);
    const int sent = count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0);
    const Out *l = nth_out(UP_MEMBER, COOP_PATH_CANDIDATES, sent - 1);
    CHECK(l && l->m.n == 2 && l->m.cand[0].type == COOP_CAND_HOST && l->m.cand[0].ip[3] == 10 && l->m.cand[1].type == COOP_CAND_SRFLX && l->m.cand[1].port == 51000,
          "the candidates fit to send go out: the host and the server-reflexive one (%d, n %d), not loopback, link-local, unspecified, multicast or a twin",
          sent, l ? l->m.n : -1);
    run(450);
    CHECK(count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0) >= sent + 2, "and again every cand_ms while the pair is not direct (%d, was %d)", count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0), sent);
    // the member's credentials and candidates
    CoopCand bad[2] = {cand4(COOP_CAND_HOST, 10, 0, 0, 3, 5000), cand4(COOP_CAND_HOST, 127, 0, 0, 1, 5001)};
    CHECK(!inject(UP_MEMBER, cands_from(UP_MEMBER, 1, PU, PP, bad, 2)) && !f->remote_set && !f->nremote, "a message with a loopback candidate is refused whole");
    CHECK(info(UP_MEMBER).dropped == 1, "and counted (%u)", info(UP_MEMBER).dropped);
    CoopCand good[2] = {cand4(COOP_CAND_HOST, 10, 0, 0, 3, 5000), cand4(COOP_CAND_SRFLX, 203, 0, 113, 50, 6000)};
    CHECK(inject(UP_MEMBER, cands_from(UP_MEMBER, 1, PU, PP, good, 2)), "a good one is taken");
    run(20);
    CHECK(f->remote_set == 1 && !strcmp(f->su, PU) && !strcmp(f->sp, PP) && f->nremote == 2, "the credentials are set once and both candidates added (%d, %d)", f->remote_set, f->nremote);
    CHECK(info(UP_MEMBER).state == COOP_PATH_CHECK, "checking (state %d)", info(UP_MEMBER).state);
    inject(UP_MEMBER, cands_from(UP_MEMBER, 1, PU, PP, good, 2));
    CoopCand three[3] = {good[0], good[1], cand4(COOP_CAND_HOST, 10, 0, 0, 3, 5002)};
    inject(UP_MEMBER, cands_from(UP_MEMBER, 1, PU, PP, three, 3));
    CHECK(f->remote_set == 1 && f->nremote == 3, "the same message again adds nothing, a new candidate in it is added (%d, %d)", f->remote_set, f->nremote);
    CoopCand again[1] = {cand4(COOP_CAND_HOST, 10, 0, 0, 3, 5000)};
    CHECK(!inject(UP_MEMBER, cands_from(UP_MEMBER, 1, "Pe02", PP, again, 1)) && f->remote_set == 1, "other credentials within the attempt are refused");
    // ICE up: PROBEs until the ECHO
    CHECK(count_out(UP_MEMBER, COOP_PATH_PROBE, -1) == 0, "no PROBE before ICE says a pair works");
    ice_state(f, COOP_ICE_UP);
    run(300);
    const int probes = count_out(UP_MEMBER, COOP_PATH_PROBE, 1);
    CHECK(probes >= 8 && probes <= 14 && count_out(UP_MEMBER, COOP_PATH_PROBE, 0) == 0 && f->nsent == probes,
          "PROBEs go over the pair, one every probe_ms / 8 (%d in 300 ms, %d reached the agent)", probes, f->nsent);
    CHECK(info(UP_MEMBER).state == COOP_PATH_CHECK, "still checking until the ECHO");
    CoopPathMsg echo = msg_from(UP_MEMBER, COOP_PATH_ECHO, 1);
    echo.token = nth_out(UP_MEMBER, COOP_PATH_PROBE, probes - 1)->m.token + 100;   // a token of nobody's
    CHECK(!inject_via(UP_MEMBER, echo, 1) && info(UP_MEMBER).state == COOP_PATH_CHECK, "an ECHO of a token never sent does not make a pair direct");
    echo.token = nth_out(UP_MEMBER, COOP_PATH_PROBE, probes - 1)->m.token;
    CHECK(!inject_via(UP_MEMBER, echo, 0), "an ECHO that came through the relay is refused");
    CHECK(inject_via(UP_MEMBER, echo, 1) && info(UP_MEMBER).state == COOP_PATH_DIRECT, "an ECHO of a recent token over the pair makes it direct");
    CoopPathInfo i = info(UP_MEMBER);
    CHECK(i.direct_ms >= 400 && i.direct_ms < 1500 && !strcmp(i.pair, "host/host"), "the time to direct and the pair are kept (%u ms, %s)", i.direct_ms, i.pair);
    CHECK(log_has("path to member 3: direct (host/host)"), "the log says so");
    for (int k = 0; k < nlogs; k++) CHECK(!strstr(logs[k], "10.0.") && !strstr(logs[k], "203.0.") && !strstr(logs[k], "192.168."), "no address in the log: %s", logs[k]);
    const int cands = count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0);
    run(1000);
    CHECK(count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0) == cands, "no candidates are sent once the pair is direct");
    finish();

    // share no LAN addresses; and loopback allowed for tests
    CoopPathParams p = params();
    p.no_lan = 1;
    setup_with(p, 0);
    f = handshake_up();
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, 10, 24690));
    ice_cand(f, cand4(COOP_CAND_SRFLX, 198, 51, 100, 7, 51000));
    run(30);
    const Out *s = nth_out(UP_MEMBER, COOP_PATH_CANDIDATES, count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0) - 1);
    CHECK(s && s->m.n == 1 && s->m.cand[0].type == COOP_CAND_SRFLX, "no_lan offers only the server-reflexive candidate");
    CoopCand lan[1] = {cand4(COOP_CAND_HOST, 10, 0, 0, 3, 5000)};
    CHECK(inject(UP_MEMBER, cands_from(UP_MEMBER, 1, PU, PP, lan, 1)), "but the member's host candidates are taken");
    finish();
    p = params();
    p.loopback = 1;
    setup_with(p, 0);
    f = handshake_up();
    ice_cand(f, cand4(COOP_CAND_HOST, 127, 0, 0, 1, 24690));
    run(30);
    s = nth_out(UP_MEMBER, COOP_PATH_CANDIDATES, count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0) - 1);
    CoopCand lo[1] = {cand4(COOP_CAND_HOST, 127, 0, 0, 1, 5000)};
    CHECK(s && s->m.n == 1 && inject(UP_MEMBER, cands_from(UP_MEMBER, 1, PU, PP, lo, 1)), "a test that allows loopback offers and takes it");
    finish();
}

// ---- 4. the higher member's side

static void check_controlled(void) {
    setup();
    g_consent[DOWN_MEMBER] = 1;
    run(20);
    hello_from(DOWN_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(500);
    CHECK(nfk == 0 && info(DOWN_MEMBER).state == COOP_PATH_GATHER && count_out(DOWN_MEMBER, COOP_PATH_CANDIDATES, -1) == 0,
          "the higher member waits for the other's credentials: no agent, no candidates (%d agents)", nfk);
    CoopCand c[1] = {cand4(COOP_CAND_HOST, 10, 0, 0, 1, 5000)};
    CHECK(inject(DOWN_MEMBER, cands_from(DOWN_MEMBER, 1, PU, PP, c, 1)), "their credentials arrive");
    run(20);
    Fake *f = last_fake();
    CHECK(nfk == 1 && !f->controlling && !strcmp(f->ru, PU) && !strcmp(f->rp, PP) && f->gathered && f->nremote == 1 && !f->remote_set,
          "one agent, controlled, opened with them, the candidate added (%d agents)", nfk);
    const Out *o = nth_out(DOWN_MEMBER, COOP_PATH_CANDIDATES, 0);
    CHECK(o && !strcmp(o->m.ufrag, f->ufrag) && o->m.n == 0 && info(DOWN_MEMBER).state == COOP_PATH_CHECK, "and its credentials go back, checking (state %d)", info(DOWN_MEMBER).state);
    // candidates before any HELLO of theirs: they say the member can do direct
    finish();
    setup();
    g_consent[DOWN_MEMBER] = 1;
    run(20);
    inject(DOWN_MEMBER, cands_from(DOWN_MEMBER, 1, PU, PP, c, 1));
    run(20);
    CHECK(nfk == 1, "credentials heard before a HELLO count as one");
    finish();
}

// ---- 5. what is refused

static void check_refused(void) {
    setup();
    g_consent[UP_MEMBER] = 1;
    run(20);
    CHECK(!hello_from(5, 1, COOP_PATH_F_DIRECT), "a HELLO from a member nobody accepted is refused");
    CHECK(info(5).dropped == 1 && info(5).state == COOP_PATH_RELAY, "and counted, the pair stays the relay");
    CoopPathMsg m = msg_from(UP_MEMBER, COOP_PATH_HELLO, 1);
    m.flags = COOP_PATH_F_DIRECT;
    m.sender = 0xBAD;
    CHECK(!inject(UP_MEMBER, m), "a HELLO in another session than the roster's is refused");
    m = msg_from(UP_MEMBER, COOP_PATH_HELLO, 1);
    m.flags = COOP_PATH_F_DIRECT, m.receiver = SELF_SESSION + 1;
    CHECK(!inject(UP_MEMBER, m), "a HELLO to another session than this player's is refused");
    m = msg_from(UP_MEMBER, COOP_PATH_HELLO, 1);
    m.flags = COOP_PATH_F_DIRECT;
    CHECK(!inject_via(UP_MEMBER, m, 1), "a HELLO over a pair is refused");
    CHECK(!coop_paths_message(P, UP_MEMBER, 0, (const uint8_t *)"\x01\x01garbage", 9, T) && !coop_paths_message(P, SELF, 0, (const uint8_t *)"x", 1, T) &&
              !coop_paths_message(P, 0, 0, (const uint8_t *)"x", 1, T) && !coop_paths_message(P, 9, 0, (const uint8_t *)"x", 1, T),
          "bad bytes, this player's own id, and members that are not there are refused");
    CHECK(info(UP_MEMBER).dropped == 4 && nfk == 0, "four counted for the member, no agent (%u dropped, %d agents)", info(UP_MEMBER).dropped, nfk);
    CHECK(!inject(UP_MEMBER, msg_from(UP_MEMBER, COOP_PATH_PROBE, 1)) && !inject(UP_MEMBER, msg_from(UP_MEMBER, COOP_PATH_ECHO, 1)),
          "a PROBE or ECHO through the relay, or with no pair, is refused");
    CHECK(hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT), "a good HELLO is taken");
    run(20);
    // an older attempt is ignored, a newer one adopted
    {
        uint8_t raw[300];
        CoopPathMsg odd = msg_from(UP_MEMBER, COOP_PATH_HELLO, 1);
        odd.flags = COOP_PATH_F_DIRECT;
        const size_t on = coop_path_pack(raw, sizeof raw, &odd);
        raw[18] = 0x80;   // a flag this version does not know
        CHECK(on == 20 && !coop_paths_message(P, UP_MEMBER, 0, raw, on, T), "a HELLO with a flag this version does not know is refused");
    }
    Fake *f = last_fake();
    CHECK(f && nfk == 1 && info(UP_MEMBER).attempt == 1, "one agent of attempt 1");
    CHECK(hello_from(UP_MEMBER, 5, COOP_PATH_F_DIRECT), "a HELLO of a newer attempt is taken");
    run(20);
    CHECK(f->closed && info(UP_MEMBER).attempt == 5 && nfk == 2 && !fk[1].closed && count_out(UP_MEMBER, COOP_PATH_HELLO, -1) >= 1 &&
              nth_out(UP_MEMBER, COOP_PATH_HELLO, count_out(UP_MEMBER, COOP_PATH_HELLO, -1) - 1)->m.attempt == 5,
          "it closes the old agent, adopts the attempt, answers with it and opens a new agent (%d agents)", nfk);
    CHECK(log_has("path to member 3: the other player began attempt 5"), "and the log says so");
    CHECK(!hello_from(UP_MEMBER, 4, COOP_PATH_F_DIRECT) && info(UP_MEMBER).attempt == 5 && !fk[1].closed, "an older attempt is ignored");
    CoopCand c[1] = {cand4(COOP_CAND_HOST, 10, 0, 0, 3, 5000)};
    CHECK(!inject(UP_MEMBER, cands_from(UP_MEMBER, 3, PU, PP, c, 1)), "candidates of an older attempt are ignored");
    finish();
}

// ---- 6. a pair ends and starts again

static void check_ends(void) {
    // consent withdrawn: the agent is closed within a step; attempt + 1 when it comes back
    setup();
    Fake *f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT, "direct");
    g_consent[UP_MEMBER] = 0;
    run(10);
    CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_RELAY, "consent withdrawn closes the agent within a step and the pair is the relay");
    const int before = nout;
    run(2000);
    CHECK(nout == before && nfk == 1, "and nothing more is sent or opened");
    g_consent[UP_MEMBER] = 1;
    run(20);
    const Out *h = nth_out(UP_MEMBER, COOP_PATH_HELLO, count_out(UP_MEMBER, COOP_PATH_HELLO, -1) - 1);
    CHECK(h && h->m.attempt == 2, "consent given again starts attempt 2 (%d)", h ? h->m.attempt : -1);
    hello_from(UP_MEMBER, 2, COOP_PATH_F_DIRECT);
    run(20);
    CHECK(nfk == 2 && !fk[1].closed, "with a new agent");
    // a new session of the member: attempt 1 again, the old agent closed
    g_session[UP_MEMBER] = 0x7777;
    run(10);
    CHECK(fk[1].closed && info(UP_MEMBER).state == COOP_PATH_RELAY, "a new session of the member closes the agent");
    run(20);
    h = nth_out(UP_MEMBER, COOP_PATH_HELLO, count_out(UP_MEMBER, COOP_PATH_HELLO, -1) - 1);
    CHECK(h && h->m.attempt == 1 && h->m.receiver == 0x7777, "and starts again at attempt 1 for the new session");
    finish();

    // nothing in give_up_ms; the waits grow; the fifth failure is the last
    setup();
    handshake_up();
    f = last_fake();
    static const unsigned waits[] = {500, 1500, 3000, 6000, 6000};
    for (int attempt = 1; attempt <= 5; attempt++) {
        const uint64_t began = T;
        run(3100);
        CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_WAIT && info(UP_MEMBER).failures == (unsigned)attempt,
              "attempt %d: no pair in give_up_ms closes the agent and the pair waits (failures %u)", attempt, info(UP_MEMBER).failures);
        const Out *c = nth_out(UP_MEMBER, COOP_PATH_CLOSE, attempt - 1);
        CHECK(c && !c->direct && c->m.attempt == attempt, "attempt %d: a CLOSE goes through the relay", attempt);
        CHECK(attempt > 1 || log_has("no direct path (nothing found in 3 s); the relay carries it"), "the log says why: %s", nlogs ? logs[nlogs - 1] : "");
        if (attempt == 5) break;
        const int hellos = count_out(UP_MEMBER, COOP_PATH_HELLO, -1);
        run(waits[attempt - 1] - (unsigned)(T - began - 3000) - 150);
        CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, -1) == hellos, "attempt %d: no HELLO before its wait (%u ms) is over", attempt, waits[attempt - 1]);
        run(250);
        CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, -1) > hellos, "attempt %d is followed by HELLO of attempt %d after the wait", attempt, attempt + 1);
        const Out *hh = nth_out(UP_MEMBER, COOP_PATH_HELLO, count_out(UP_MEMBER, COOP_PATH_HELLO, -1) - 1);
        CHECK(hh && hh->m.attempt == attempt + 1, "with attempt %d", attempt + 1);
        hello_from(UP_MEMBER, attempt + 1, COOP_PATH_F_DIRECT);
        run(20);
        f = last_fake();
        CHECK(!f->closed, "and a new agent");
    }
    const int sent = nout;
    run(60000);
    CHECK(nout == sent && info(UP_MEMBER).state == COOP_PATH_WAIT, "after the fifth failure nothing more is tried (%d more messages)", nout - sent);
    coop_paths_start(P, SELF, SELF_SESSION, 0);
    CHECK(info(UP_MEMBER).state == COOP_PATH_RELAY && info(UP_MEMBER).failures == 0, "a new join starts everything again");
    finish();

    // ICE failed
    setup();
    f = handshake_up();
    remote_known(UP_MEMBER);
    ice_state(f, COOP_ICE_FAILED);
    run(20);
    CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_WAIT && log_has("no direct path (ICE failed)"), "ICE failing closes the agent: %s", nlogs ? logs[nlogs - 1] : "");
    finish();

    // the other side gives up
    setup();
    f = handshake_up();
    remote_known(UP_MEMBER);
    CoopPathMsg close = msg_from(UP_MEMBER, COOP_PATH_CLOSE, 1);
    CHECK(inject(UP_MEMBER, close), "a CLOSE of the attempt is taken");
    run(20);
    CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_WAIT && count_out(UP_MEMBER, COOP_PATH_CLOSE, -1) == 0, "it closes the agent and answers nothing");
    finish();

    // an agent that will not open
    setup();
    fail_open = 1;
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(20);
    CHECK(info(UP_MEMBER).state == COOP_PATH_WAIT && log_has("no direct path (cannot start ICE)"), "an agent that cannot open is a failed attempt");
    finish();

    // silence once direct; a datagram of the member keeps it alive
    setup();
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    const int probes = count_out(UP_MEMBER, COOP_PATH_PROBE, 1);
    for (int i = 0; i < 20; i++) {   // a datagram every 100 ms for 2 s: well within the 600 ms, and an ECHO of the last PROBE: the member answers
        f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3);
        CoopPathMsg e2 = msg_from(UP_MEMBER, COOP_PATH_ECHO, 1);
        e2.token = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - 1)->m.token;
        inject_via(UP_MEMBER, e2, 1);
        run(100);
    }
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT && !f->closed, "datagrams of the member keep a direct pair alive");
    CHECK(count_out(UP_MEMBER, COOP_PATH_PROBE, 1) >= probes + 8, "a PROBE every probe_ms keeps the mapping open (%d more in 2 s)", count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - probes);
    deliver_result = 0;
    for (int i = 0; i < 20; i++) f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3), run(50);   // datagrams the session does not take
    CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_WAIT && log_has("(the direct path went silent)"), "a pair with nothing the session takes for silence_ms is lost: %s", nlogs ? logs[nlogs - 1] : "");
    CHECK(count_out(UP_MEMBER, COOP_PATH_CLOSE, 0) == 1, "and the member is told");
    finish();
}

// ---- 7. relay on a PC

static void check_hosts_relay(void) {
    // the member's relay runs on its PC
    setup();
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT | COOP_PATH_F_HOSTS_RELAY);
    run(2000);
    CHECK(nfk == 0 && info(UP_MEMBER).skip && info(UP_MEMBER).state == COOP_PATH_RELAY && count_out(UP_MEMBER, COOP_PATH_CANDIDATES, -1) == 0,
          "a member whose relay runs on its PC gets no agent and no candidates");
    CHECK(log_has("path to member 3: its relay runs on its PC"), "and the log says why");
    finish();
    // this player's own
    setup_with(params(), 1);
    g_consent[UP_MEMBER] = g_consent[DOWN_MEMBER] = 1;
    run(20);
    const Out *h = nth_out(UP_MEMBER, COOP_PATH_HELLO, 0);
    CHECK(h && h->m.flags == (COOP_PATH_F_DIRECT | COOP_PATH_F_HOSTS_RELAY), "a player whose relay runs on its PC says so in its HELLO");
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    hello_from(DOWN_MEMBER, 1, COOP_PATH_F_DIRECT);
    CoopCand c[1] = {cand4(COOP_CAND_HOST, 10, 0, 0, 1, 5000)};
    inject(DOWN_MEMBER, cands_from(DOWN_MEMBER, 1, PU, PP, c, 1));
    run(2000);
    CHECK(nfk == 0, "and makes no agent for anyone (%d)", nfk);
    finish();
}

// ---- 8. late calls, datagrams, budgets

static void check_data(void) {
    setup();
    Fake *f = handshake_up();
    remote_known(UP_MEMBER);
    CHECK(!coop_paths_send_direct(P, 5, "x", 1), "nothing goes over a pair that is not there");
    uint8_t d[200];
    memset(d, 0x42, sizeof d);
    f->sink.data(f->sink.user, f->tag, d, 100);
    run(20);
    CHECK(ndelivered == 1 && delivered[0].member == UP_MEMBER && delivered[0].n == 100 && delivered[0].first == 0x42 && info(UP_MEMBER).rx_direct == 1,
          "a datagram of the pair is delivered once, with its member, and counted");
    CHECK(coop_paths_route(P, UP_MEMBER) == COOP_ROUTE_RELAY && coop_paths_route(P, 5) == COOP_ROUTE_RELAY && coop_paths_route(P, 0) == COOP_ROUTE_RELAY &&
              coop_paths_route(P, 9) == COOP_ROUTE_RELAY,
          "with an agent that is not proven, and for members that have no pair or are not there, a message goes through the relay");
    make_direct(UP_MEMBER);
    // a flood: the member's budget, not the session's CPU
    const int before_flood = ndelivered;
    for (int k = 0; k < 3000; k++) {   // 3000 datagrams in no time at all, each taken by a step
        f->sink.data(f->sink.user, f->tag, d, 200);
        coop_paths_step(P, T);
    }
    CoopPathInfo i = info(UP_MEMBER);
    const int taken = ndelivered - before_flood;
    CHECK(taken >= 900 && taken <= 1000 && i.limited >= 2000, "a flood is cut by the member's budget at the relay's own burst, 960 datagrams (%d delivered, %u limited)", taken, i.limited);
    finish();
    // the byte budget alone: 1,100-byte datagrams are cut by the 256 KiB a second (and a burst of twice that), at 476, before the 960 datagrams of the packet budget
    setup();
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    uint8_t big[1100];
    memset(big, 0x42, sizeof big);
    const int before_big = ndelivered;
    for (int k = 0; k < 1000; k++) {
        f->sink.data(f->sink.user, f->tag, big, sizeof big);
        coop_paths_step(P, T);
    }
    i = info(UP_MEMBER);
    CHECK(ndelivered - before_big >= 440 && ndelivered - before_big <= 500 && i.limited >= 500, "1,100-byte datagrams are cut by the byte budget, at the relay's burst of 512 KiB (%d delivered, %u limited)", ndelivered - before_big, i.limited);
    // stale calls of a closed agent
    g_consent[UP_MEMBER] = 0;
    run(20);
    CHECK(f->closed, "closed");
    const int delivered_before = ndelivered, out_before = nout;
    f->sink.data(f->sink.user, f->tag, d, 100);
    f->sink.state(f->sink.user, f->tag, COOP_ICE_UP);
    f->sink.candidate(f->sink.user, f->tag, &(CoopCand){.type = COOP_CAND_HOST, .family = 4, .ip = {10, 0, 0, 9}, .port = 99});
    f->sink.gathering_done(f->sink.user, f->tag);
    f->sink.data(f->sink.user, 0xDEAD0003u, d, 100);   // a tag nobody was given
    run(50);
    CHECK(ndelivered == delivered_before && nout == out_before && info(UP_MEMBER).state == COOP_PATH_RELAY, "a closed agent's late calls, and a tag nobody has, change nothing");
    finish();

    // the test's drop, and a ring that overflows
    CoopPathParams p = params();
    p.drop_pct = 100;
    setup_with(p, 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    for (int k = 0; k < 20; k++) f->sink.data(f->sink.user, f->tag, d, 100);
    run(20);
    CHECK(ndelivered == 0 && info(UP_MEMBER).limited == 20, "drop 100 throws every datagram away and counts them (%d, %u)", ndelivered, info(UP_MEMBER).limited);
    for (int k = 0; k < 100000; k++) f->sink.data(f->sink.user, f->tag, d, 100);
    run(20);
    CHECK(ndelivered == 0, "100,000 calls between two steps do not break the queue");
    finish();
    // PROBEs are answered
    setup();
    f = handshake_up();
    remote_known(UP_MEMBER);
    CoopPathMsg probe = msg_from(UP_MEMBER, COOP_PATH_PROBE, 1);
    probe.token = 0xABCD1234u;
    CHECK(inject_via(UP_MEMBER, probe, 1), "a PROBE over the pair is taken");
    const Out *e = nth_out(UP_MEMBER, COOP_PATH_ECHO, 0);
    CHECK(e && e->direct && e->m.token == 0xABCD1234u && e->m.attempt == 1, "and answered over the pair with its token");
    finish();
}

// ---- 9. mode on

static CoopPathParams on_params(void) {
    CoopPathParams p = params();
    p.mode = COOP_DIRECT_ON, p.suspect_ms = 400, p.silence_ms = 1000, p.probe_ms = 200;
    return p;
}

static int route(int member) { return coop_paths_route(P, member); }

// ---- failed attempts, and forgetting them (healthy_ms)

// This attempt's pair, direct: the member's HELLO and candidates of the layer's attempt number, ICE up, the PROBE answered
static Fake *attempt_direct(void) {
    const int attempt = info(UP_MEMBER).attempt;
    hello_from(UP_MEMBER, attempt, COOP_PATH_F_DIRECT);
    run(20);
    Fake *f = last_fake();
    CoopCand c[2] = {cand4(COOP_CAND_HOST, 10, 0, 0, UP_MEMBER, 5000), cand4(COOP_CAND_SRFLX, 203, 0, 113, 50, 6000)};
    inject(UP_MEMBER, cands_from(UP_MEMBER, attempt, PU, PP, c, 2));
    ice_state(f, COOP_ICE_UP);
    run(20);
    CoopPathMsg echo = msg_from(UP_MEMBER, COOP_PATH_ECHO, attempt);
    echo.token = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, -1) - 1)->m.token;
    inject_via(UP_MEMBER, echo, 1);
    run(10);
    return f;
}
// The pair heard and answered for ms: a datagram of the member and the ECHO of the latest PROBE every 100 ms
static void healthy_for(Fake *f, unsigned ms) {
    const int attempt = info(UP_MEMBER).attempt;
    for (unsigned t = 0; t < ms; t += 100) {
        CoopPathMsg echo = msg_from(UP_MEMBER, COOP_PATH_ECHO, attempt);
        echo.token = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, -1) - 1)->m.token;
        inject_via(UP_MEMBER, echo, 1);
        f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3);
        run(100);
    }
}
// Runs until the layer tries again (the state leaves WAIT); 0 when it has not in 30 s
static int wait_restart(void) {
    for (int i = 0; i < 3000 && info(UP_MEMBER).state == COOP_PATH_WAIT; i++) run(10);
    return info(UP_MEMBER).state != COOP_PATH_WAIT;
}

static void check_on(void) {
    CoopPathParams bad = params();
    bad.mode = COOP_DIRECT_ON;
    CoopPaths *made = coop_paths_new(&bad, &HOST);
    CHECK(made != NULL, "mode on makes a paths object");
    coop_paths_free(made);

    // the route: the relay until a PROBE has come back, whatever ICE says
    setup_with(on_params(), 0);
    Fake *f = handshake_up();
    CHECK(route(UP_MEMBER) == COOP_ROUTE_RELAY, "gathering: the relay");
    CHECK(log_has("path to member 3: looking for a direct path"), "a line in the log for the change to gathering");
    remote_known(UP_MEMBER);
    run(20);
    CHECK(log_has("path to member 3: checking addresses"), "and one for the change to checking");
    CHECK(info(UP_MEMBER).state == COOP_PATH_CHECK && route(UP_MEMBER) == COOP_ROUTE_RELAY, "checking: the relay");
    ice_state(f, COOP_ICE_UP);
    run(300);
    CHECK(info(UP_MEMBER).state == COOP_PATH_CHECK && route(UP_MEMBER) == COOP_ROUTE_RELAY, "ICE up and PROBEs sent but no ECHO yet: still the relay (state %d)", info(UP_MEMBER).state);
    const Out *probe = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - 1);
    CoopPathMsg echo = msg_from(UP_MEMBER, COOP_PATH_ECHO, 1);
    echo.token = probe ? probe->m.token : 0;
    CHECK(probe && inject_via(UP_MEMBER, echo, 1), "the ECHO of the last PROBE comes");
    run(10);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT && route(UP_MEMBER) == COOP_ROUTE_DIRECT, "a sealed PROBE that came back makes the pair the route (state %d, route %d)",
          info(UP_MEMBER).state, route(UP_MEMBER));
    CHECK(route(DOWN_MEMBER) == COOP_ROUTE_RELAY, "another member, with no pair: the relay");

    // silence: SUSPECT after suspect_ms, both routes; anything from the member takes it back
    run(350);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT && route(UP_MEMBER) == COOP_ROUTE_DIRECT, "350 ms of silence (400 allowed): still direct");
    run(100);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && route(UP_MEMBER) == COOP_ROUTE_BOTH, "450 ms of silence: suspect, both routes (state %d, route %d)",
          info(UP_MEMBER).state, route(UP_MEMBER));
    CHECK(log_has("path to member 3: nothing over the direct path for 0.4 s; messages go both ways"), "the log says so: %s", nlogs ? logs[nlogs - 1] : "");
    CHECK(f->closed == 0 && info(UP_MEMBER).failures == 0, "the agent stays and nothing failed");
    f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3);
    run(10);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && route(UP_MEMBER) == COOP_ROUTE_BOTH, "a datagram of the member alone does not take it back: the member must answer ours too");
    CHECK(!log_has("path to member 3: direct again"), "and it was not direct again for a moment (the log would say so)");
    CoopPathMsg probe_in = msg_from(UP_MEMBER, COOP_PATH_PROBE, 1);
    probe_in.token = 0x1234;
    const int echoes = count_out(UP_MEMBER, COOP_PATH_ECHO, 1);
    CHECK(inject_via(UP_MEMBER, probe_in, 1) && count_out(UP_MEMBER, COOP_PATH_ECHO, 1) == echoes + 1, "a PROBE of the member is answered in SUSPECT");
    run(10);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT, "but it does not take it back either: nothing says the member hears this player");
    const Out *last = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - 1);
    echo.token = last->m.token;
    CHECK(inject_via(UP_MEMBER, echo, 1), "an ECHO of a recent PROBE is taken in SUSPECT");
    run(10);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT && route(UP_MEMBER) == COOP_ROUTE_DIRECT, "and takes it back to direct: the member hears this player and this player hears it");
    CHECK(log_has("path to member 3: direct again"), "and the log says so: %s", nlogs ? logs[nlogs - 1] : "");
    run(450);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT, "silent again: suspect again");

    // DOWN after silence_ms: the relay alone, the agent closed, the member told, a new agent after the wait
    run(600);
    CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_WAIT && route(UP_MEMBER) == COOP_ROUTE_RELAY, "1.06 s of silence (1 s allowed): down, the relay alone (state %d)", info(UP_MEMBER).state);
    CHECK(log_has("(the direct path went silent)") && count_out(UP_MEMBER, COOP_PATH_CLOSE, 0) == 1, "with the reason in the log and the member told");
    const int hellos = count_out(UP_MEMBER, COOP_PATH_HELLO, 0);
    run(700);
    CHECK(count_out(UP_MEMBER, COOP_PATH_HELLO, 0) > hellos && info(UP_MEMBER).attempt == 2 && log_has("path to member 3: trying again (attempt 2)"), "a new attempt after the wait, and the log says so");
    hello_from(UP_MEMBER, 2, COOP_PATH_F_DIRECT);
    run(20);
    CHECK(nfk == 2 && !last_fake()->closed && route(UP_MEMBER) == COOP_ROUTE_RELAY, "with a new agent, and still the relay until it is proven");
    finish();

    // the CLOSE of the member in SUSPECT ends the pair at once
    setup_with(on_params(), 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    run(450);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT, "suspect");
    CoopPathMsg close = msg_from(UP_MEMBER, COOP_PATH_CLOSE, 1);
    CHECK(inject(UP_MEMBER, close), "a CLOSE is taken in SUSPECT");
    run(10);
    CHECK(f->closed && info(UP_MEMBER).state == COOP_PATH_WAIT && route(UP_MEMBER) == COOP_ROUTE_RELAY, "and the pair is down at once, the relay alone");
    finish();

    // the member is heard all the time and never answers this player's PROBEs (this player's way to it is broken, the other way works):
    // suspect at once, not down (what is heard says the pair lives), and an ECHO takes it back
    setup_with(on_params(), 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    for (int k = 0; k < 5; k++) {
        f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3);
        run(100);
    }
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && route(UP_MEMBER) == COOP_ROUTE_BOTH, "heard but never answering for 0.5 s (0.4 allowed): suspect, both routes (state %d)", info(UP_MEMBER).state);
    CHECK(log_has("path to member 3: the member has not answered over the direct path for 0.4 s; messages go both ways"), "and the log says why: %s", nlogs ? logs[nlogs - 1] : "");
    for (int k = 0; k < 15; k++) {
        f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3);
        run(100);
    }
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && !f->closed && info(UP_MEMBER).failures == 0, "1.5 s more of hearing it (1 s allowed to hear nothing): still suspect, not down (state %d)", info(UP_MEMBER).state);
    last = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - 1);
    echo.token = last->m.token;
    CHECK(inject_via(UP_MEMBER, echo, 1), "an ECHO comes");
    run(10);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT, "and takes it back to direct");
    finish();

    // an ECHO taken inside a step, by a clock read again for it (the session's path_deliver reads its own), is a time later than the step's now:
    // the pair that has just been answered is not silent for 584 million years, in a pair that does hear its member and is answered every time
    setup_with(on_params(), 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    int spurious = 0;
    for (int k = 0; k < 30; k++) {
        const Out *probe = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - 1);
        CoopPathMsg answer = msg_from(UP_MEMBER, COOP_PATH_ECHO, 1);
        answer.token = probe->m.token;
        uint8_t bytes[300];
        deliver_inject_n = coop_path_pack(bytes, sizeof bytes, &answer);
        deliver_inject = bytes, deliver_clock = T + 11;   // (the step that run(10) makes is at T + 10: the message is 1 ms later)
        f->sink.data(f->sink.user, f->tag, (const uint8_t *)"abc", 3);
        run(10);
        spurious += info(UP_MEMBER).state != COOP_PATH_DIRECT || route(UP_MEMBER) != COOP_ROUTE_DIRECT;
    }
    CHECK(!spurious && !log_has("has not answered"), "an ECHO taken 1 ms after its step's now: the pair stays direct, in all 30 steps (%d were not; the log: %s)", spurious, nlogs ? logs[nlogs - 1] : "");
    finish();

    // The limit of five failed attempts is of failures in a row: a pair that stays direct for healthy_ms (2 s here, a minute by default) forgets
    // them. Eight attempts over a session, each healthy for 2.3 s before the next failure, all retry, and never count more than one failure.
    CoopPathParams hp = on_params();
    hp.healthy_ms = 2000;
    setup_with(hp, 0);
    g_consent[UP_MEMBER] = 1;
    run(20);
    int retried = 0;
    unsigned most_failures = 0;
    for (int k = 0; k < 8; k++) {
        Fake *g = attempt_direct();
        healthy_for(g, 2300);
        run(1100);   // (nothing from the member: down after 1 s)
        if (info(UP_MEMBER).state != COOP_PATH_WAIT) break;
        if (info(UP_MEMBER).failures > most_failures) most_failures = info(UP_MEMBER).failures;
        if (!wait_restart()) break;
        retried++;
    }
    CHECK(retried == 8 && most_failures == 1 && log_has("the failed attempts before are forgotten"),
          "eight failures, each after 2.3 s of a healthy pair: all eight retry, and the count never passes %u (retried %d)", most_failures, retried);
    finish();

    // five failures in a row (each before the pair has been healthy for healthy_ms) stop the attempts until the roster changes, as before
    setup_with(hp, 0);
    g_consent[UP_MEMBER] = 1;
    run(20);
    int tried_again = 0;
    for (int k = 0; k < 5; k++) {
        attempt_direct();
        run(1100);
        if (k < 4) tried_again += wait_restart();
    }
    const int agents_then = nfk;
    run(30000);
    CHECK(tried_again == 4 && info(UP_MEMBER).state == COOP_PATH_WAIT && info(UP_MEMBER).failures == 5 && nfk == agents_then,
          "five failures in a row: no sixth attempt in 30 s (state %d, %u failures, %d retries)", info(UP_MEMBER).state, info(UP_MEMBER).failures, tried_again);
    g_consent[UP_MEMBER] = 0;   // the member leaves and joins again: a new session, a new count
    run(10);
    g_session[UP_MEMBER] += 1000;
    g_consent[UP_MEMBER] = 1;
    run(20);
    CHECK(info(UP_MEMBER).failures == 0 && info(UP_MEMBER).state == COOP_PATH_RELAY && info(UP_MEMBER).attempt >= 1, "and a new session of the member starts again (state %d, %u failures)", info(UP_MEMBER).state, info(UP_MEMBER).failures);
    finish();

    // consent withdrawn closes the pair, whichever state it is in
    setup_with(on_params(), 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    g_consent[UP_MEMBER] = 0;
    run(10);
    CHECK(f->closed && route(UP_MEMBER) == COOP_ROUTE_RELAY, "consent withdrawn: the relay within a step");
    CHECK(log_has("path to member 3: closed, the member is no longer accepted"), "and the log says so");
    finish();

    // a pair that keeps going quiet and coming back does not fill the log: six lines of it in a minute, then one that says so
    setup_with(on_params(), 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    for (int k = 0; k < 12; k++) {
        run(450);
        CoopPathMsg e3 = msg_from(UP_MEMBER, COOP_PATH_ECHO, 1);
        e3.token = nth_out(UP_MEMBER, COOP_PATH_PROBE, count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - 1)->m.token;
        inject_via(UP_MEMBER, e3, 1);
        run(10);
    }
    int quiet = 0, again = 0, said = 0;
    for (int k = 0; k < nlogs; k++)
        quiet += strstr(logs[k], "nothing over the direct path") != NULL, again += strstr(logs[k], "direct again") != NULL,
            said += strstr(logs[k], "it keeps going quiet and coming back") != NULL;
    CHECK(quiet + again == 6 && said == 1 && info(UP_MEMBER).state == COOP_PATH_DIRECT && !f->closed, "12 times suspect and back: %d lines of it, then %d that says the rest are not logged (it works all the same: state %d)", quiet + again, said, info(UP_MEMBER).state);
    finish();

    // a copy that came by both routes: a path duplicate while the pair is not relay-only
    setup_with(on_params(), 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    CHECK(!coop_paths_duplicate(P, UP_MEMBER) && !coop_paths_duplicate(P, 5) && !coop_paths_duplicate(P, 0), "no pair proven: a duplicate is not the pair's");
    make_direct(UP_MEMBER);
    CHECK(coop_paths_duplicate(P, UP_MEMBER) && coop_paths_duplicate(P, UP_MEMBER), "direct: a duplicate is counted for the pair");
    run(450);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && coop_paths_duplicate(P, UP_MEMBER), "suspect: and counted again");
    run(10);
    CHECK(info(UP_MEMBER).path_dups == 3, "the pair shows 3 path duplicates (%u)", info(UP_MEMBER).path_dups);
    run(700);
    CHECK(info(UP_MEMBER).state == COOP_PATH_WAIT && !coop_paths_duplicate(P, UP_MEMBER), "relay-only: a duplicate is not the pair's, the session counts it as any replay");
    finish();

    // probe mode never leaves the relay, whatever the pair does
    CoopPathParams q = on_params();
    q.mode = COOP_DIRECT_PROBE;
    setup_with(q, 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT && route(UP_MEMBER) == COOP_ROUTE_RELAY, "probe mode: direct, and still the relay");
    run(450);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && route(UP_MEMBER) == COOP_ROUTE_RELAY, "probe mode: suspect, and still the relay");
    finish();

    // the defaults: suspect after 1.5 s, down after 4 s, a PROBE every 500 ms
    CoopPathParams d = on_params();
    d.suspect_ms = d.silence_ms = d.probe_ms = 0;
    setup_with(d, 0);
    f = handshake_up();
    remote_known(UP_MEMBER);
    make_direct(UP_MEMBER);
    const int probes = count_out(UP_MEMBER, COOP_PATH_PROBE, 1);
    run(1000);
    const int in_second = count_out(UP_MEMBER, COOP_PATH_PROBE, 1) - probes;
    CHECK(in_second >= 1 && in_second <= 3, "an idle direct pair sends a PROBE every 500 ms (%d in 1 s)", in_second);
    run(400);
    CHECK(info(UP_MEMBER).state == COOP_PATH_DIRECT, "1.4 s of silence: direct");
    run(200);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT && route(UP_MEMBER) == COOP_ROUTE_BOTH, "1.6 s: suspect, both routes");
    run(2200);
    CHECK(info(UP_MEMBER).state == COOP_PATH_SUSPECT, "3.8 s: still suspect");
    run(400);
    CHECK(info(UP_MEMBER).state == COOP_PATH_WAIT && route(UP_MEMBER) == COOP_ROUTE_RELAY, "4.2 s: down, the relay alone");
    finish();
}

// ---- 10. the socket's port, and the router's mapping as one more candidate

static const CoopPathMsg *last_cands(int member) {
    const int n = count_out(member, COOP_PATH_CANDIDATES, 0);
    const Out *o = n ? nth_out(member, COOP_PATH_CANDIDATES, n - 1) : NULL;
    return o ? &o->m : NULL;
}
static int cands_have(const CoopPathMsg *m, int type, int a, int b, int c, int d, int port) {
    int found = 0;
    for (int i = 0; m && i < m->n; i++)
        found += m->cand[i].type == type && m->cand[i].family == 4 && m->cand[i].port == port && m->cand[i].ip[0] == a && m->cand[i].ip[1] == b &&
                 m->cand[i].ip[2] == c && m->cand[i].ip[3] == d;
    return found;
}

static void check_port_and_offer(void) {
    static const uint8_t ext[4] = {8, 8, 4, 4}, loop[4] = {127, 0, 0, 1};
    setup();
    CHECK(coop_paths_local_port(P) == 0, "no agent, no port");
    Fake *f = handshake_up();
    CHECK(f && coop_paths_local_port(P) == 0, "an agent that has told of no candidate has no port yet");
    ice_cand(f, cand4(COOP_CAND_SRFLX, 203, 0, 113, 7, 51000));
    run(10);
    CHECK(coop_paths_local_port(P) == 0, "a server-reflexive candidate's port is the router's, never the socket's");
    ice_cand(f, cand4(COOP_CAND_HOST, 127, 0, 0, 1, 24693));      // (never offered: and still where the socket is bound)
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, 10, 24693));
    ice_cand(f, cand4(COOP_CAND_HOST, 10, 0, 0, 10, 24697));      // (the agents of a game share one socket: another port is not taken)
    run(10);
    CHECK(coop_paths_local_port(P) == 24693, "the first host candidate's port is the socket's, offered or not (%u)", coop_paths_local_port(P));
    run(250);
    CHECK(!cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 8, 8, 4, 4, 41000), "before an offer nothing of the router's is among the candidates");

    coop_paths_offer(P, 24693, ext, 41000);
    run(30);
    const CoopPathMsg *m = last_cands(UP_MEMBER);
    CHECK(m && m->n == 4 && cands_have(m, COOP_CAND_SRFLX, 8, 8, 4, 4, 41000) == 1,
          "the router's address is one more server-reflexive candidate, with the port it returned, as soon as it is offered (n %d)", m ? m->n : -1);
    ice_cand(f, cand4(COOP_CAND_SRFLX, 8, 8, 4, 4, 41000));   // the STUN server says the same
    run(250);
    m = last_cands(UP_MEMBER);
    CHECK(m && m->n == 4 && cands_have(m, COOP_CAND_SRFLX, 8, 8, 4, 4, 41000) == 1, "the STUN server saying the same makes no second candidate (n %d)", m ? m->n : -1);

    coop_paths_offer(P, 0, NULL, 0);   // the mapping is gone
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(m && !cands_have(m, COOP_CAND_SRFLX, 8, 8, 4, 4, 41000), "withdrawn, it is no longer in what is sent (the STUN server's twin of it with it)");
    coop_paths_offer(P, 24999, ext, 41001);   // a mapping of some other port than this socket's
    coop_paths_offer(P, 24693, loop, 41001);  // and an address no player should be sent
    run(250);
    CHECK(!cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 8, 8, 4, 4, 41001) && !cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 127, 0, 0, 1, 41001),
          "a mapping of another port, and a loopback address, are not offered");
    coop_paths_offer(P, 24693, ext, 41002);
    run(30);
    CHECK(cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 8, 8, 4, 4, 41002) == 1, "offered again for this port: it is in");

    // the last agent closes: the socket is gone, and the next agent may be bound to another port of the range
    g_consent[UP_MEMBER] = 0;
    run(20);
    CHECK(f->closed && coop_paths_local_port(P) == 0, "with the last agent closed there is no port (%u)", coop_paths_local_port(P));
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 2, COOP_PATH_F_DIRECT);
    run(20);
    Fake *g = last_fake();
    CHECK(g && g != f && !g->closed && coop_paths_local_port(P) == 0, "the agent that comes back has no port until it tells one (%u)", coop_paths_local_port(P));
    ice_cand(g, cand4(COOP_CAND_HOST, 192, 168, 1, 10, 24695));
    run(250);
    CHECK(coop_paths_local_port(P) == 24695, "its first host candidate's port is the new socket's (%u)", coop_paths_local_port(P));
    CHECK(!cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 8, 8, 4, 4, 41002), "the mapping of the old port is not offered for the new one");
    coop_paths_offer(P, 24695, ext, 41003);
    run(30);
    CHECK(cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 8, 8, 4, 4, 41003) == 1, "the mapping of the new port is");
    coop_paths_offer(P, 24695, ext, 41004);   // (another address, with the same port: it replaces the one before it)
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(m && cands_have(m, COOP_CAND_SRFLX, 8, 8, 4, 4, 41004) == 1 && !cands_have(m, COOP_CAND_SRFLX, 8, 8, 4, 4, 41003), "and the first is taken back");
    finish();

    // a full list gives up its last host candidate for the router's address
    setup();
    f = handshake_up();
    for (int k = 1; f && k <= 8; k++) ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, k, 24690));
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(m && m->n == 8 && cands_have(m, COOP_CAND_HOST, 192, 168, 1, 8, 24690), "eight host candidates fill the list");
    coop_paths_offer(P, 24690, ext, 41000);
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(m && m->n == 8 && cands_have(m, COOP_CAND_SRFLX, 8, 8, 4, 4, 41000) == 1 && !cands_have(m, COOP_CAND_HOST, 192, 168, 1, 8, 24690) &&
              cands_have(m, COOP_CAND_HOST, 192, 168, 1, 1, 24690) == 1,
          "the router's address takes the last host candidate's place in a full list (n %d)", m ? m->n : -1);
    finish();

    // no LAN candidates offered: the socket is bound all the same
    CoopPathParams p = params();
    p.no_lan = 1;
    setup_with(p, 0);
    f = handshake_up();
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, 10, 24691));
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(coop_paths_local_port(P) == 24691 && m && m->n == 0, "coop_direct_lan=0: no host candidate is offered and the port is still known (%u)", coop_paths_local_port(P));
    coop_paths_offer(P, 24691, ext, 41000);
    run(30);
    CHECK(cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 8, 8, 4, 4, 41000) == 1, "and the router's address is the one candidate offered");
    finish();

    // a game that hosts the relay opens no agent: no port to map
    setup_with(params(), 1);
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(100);
    CHECK(nfk == 0 && coop_paths_local_port(P) == 0, "a game that hosts the relay has no agent, so no port");
    finish();
}

// ---- 11. the public STUN fallback

// The fallback's name lookup as a test makes it, with no network: the names of the table are found at once, "late.test" after late_left
// answers of 0 (still asking; -1: never), any other name never (the default lookup also finds no IPv6-only name: it is no server of this layer).
static int late_left;
static int t_resolve(const char *host, uint16_t port, uint8_t ip[4]) {
    static const struct { const char *name; uint8_t ip[4]; } known[] = {{"stun-a.test", {198, 51, 100, 1}}, {"stun-b.test", {198, 51, 100, 2}},
                                                                          {"stun-c.test", {198, 51, 100, 3}}, {"late.test", {198, 51, 100, 4}}};
    (void)port;
    if (!strcmp(host, "late.test") && late_left != 0) {
        if (late_left > 0) late_left--;
        return 0;
    }
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!strcmp(host, known[i].name)) {
            memcpy(ip, known[i].ip, 4);
            return 1;
        }
    return -1;
}

// p with up to three public servers, the first on port 19302, the others on the default (0), found by t_resolve
static CoopPathParams with_fallback(CoopPathParams p, const char *a, const char *b, const char *c) {
    const char *names[3] = {a, b, c};
    p.resolve = t_resolve, p.stun_ms = 1000, p.n_public_stun = 0;
    for (unsigned i = 0; i < 3 && names[i]; i++) {
        snprintf(p.public_stun[i].host, sizeof p.public_stun[i].host, "%s", names[i]);
        snprintf(p.public_stun[i].label, sizeof p.public_stun[i].label, "%s", names[i]);
        p.public_stun[i].port = i ? 0 : 19302;
        p.n_public_stun++;
    }
    late_left = 0;
    return p;
}
static CoopPathParams fallback_params(void) { return with_fallback(params(), "stun-a.test", "stun-b.test", NULL); }

// the relay is on this player's own network: its STUN answer names the LAN address, as the host candidate does
static void report_private(Fake *f) {
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 50, 230, 24690));
    ice_cand(f, cand4(COOP_CAND_SRFLX, 192, 168, 50, 230, 24690));
}
static void no_addresses_in_logs(const char *when) {
    for (int k = 0; k < nlogs; k++)
        CHECK(!strstr(logs[k], "198.51.") && !strstr(logs[k], "203.0.") && !strstr(logs[k], "192.168.") && !strstr(logs[k], "10.0.") &&
                  !strstr(logs[k], "100.64.") && !strstr(logs[k], "24690"),
              "no address or port in the log (%s): %s", when, logs[k]);
}
static int log_count(const char *text) {
    int n = 0;
    for (int k = 0; k < nlogs; k++) n += strstr(logs[k], text) != NULL;
    return n;
}

static void check_public_stun(void) {
    setup_with(fallback_params(), 0);
    Fake *f = handshake_up();
    CHECK(f && nfk == 1 && !strcmp(f->cfg.stun_host, "203.0.113.9"), "the pair's agent has the relay as its STUN server, and nothing else is open (%d agents)", nfk);
    report_private(f);
    run(30);
    Fake *x = last_fake();
    CHECK(nfk == 2 && x != f && x->gathered && x->controlling, "a private reflexive address opens one more agent (%d agents)", nfk);
    CHECK(x && !strcmp(x->cfg.stun_host, "198.51.100.1") && x->cfg.stun_port == 19302 && x->cfg.port_first == 24690 && x->cfg.port_count == 10,
          "with the first public server, found by name, as its STUN server, on the game's ports (%s:%u)", x ? x->cfg.stun_host : "", x ? x->cfg.stun_port : 0);
    CHECK(log_has("asking a public STUN server"), "the log says a public server is asked");
    CHECK(count_out(UP_MEMBER, COOP_PATH_CANDIDATES, 0) >= 1 && cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 192, 168, 50, 230, 24690),
          "the pair's candidates go out with the private address, without waiting for the server");
    ice_cand(x, cand4(COOP_CAND_HOST, 192, 168, 50, 230, 24690));   // (what the extra agent reports besides its answer is nobody's business)
    ice_cand(x, cand4(COOP_CAND_SRFLX, 203, 0, 113, 77, 24690));
    run(30);
    const CoopPathMsg *m = last_cands(UP_MEMBER);
    CHECK(x->closed, "the extra agent is closed once it has answered");
    CHECK(m && m->n == 3 && cands_have(m, COOP_CAND_SRFLX, 203, 0, 113, 77, 24690) == 1 && cands_have(m, COOP_CAND_SRFLX, 192, 168, 50, 230, 24690) == 1 &&
              cands_have(m, COOP_CAND_HOST, 192, 168, 50, 230, 24690) == 1,
          "the public address is one more server-reflexive candidate and the private ones stay (n %d)", m ? m->n : -1);
    CHECK(log_has("public STUN server stun-a.test answered"), "the log says which server answered");
    CHECK(coop_paths_local_port(P) == 24690 && info(UP_MEMBER).state == COOP_PATH_GATHER, "the socket's port and the pair are as they were");
    no_addresses_in_logs("answered");
    report_private(f);   // (the agent says it again)
    run(300);
    CHECK(nfk == 2 && log_count("asking a public STUN server") == 1, "asked once for this socket (%d agents, %d lines)", nfk, log_count("asking a public STUN server"));

    // a second pair on the same socket gets the answer without a question
    g_consent[4] = 1;
    run(20);
    hello_from(4, 1, COOP_PATH_F_DIRECT);
    run(20);
    Fake *g = last_fake();
    CHECK(nfk == 3 && g != f && g != x, "a second member's agent opens (%d agents)", nfk);
    report_private(g);
    run(30);
    CHECK(nfk == 3 && cands_have(last_cands(4), COOP_CAND_SRFLX, 203, 0, 113, 77, 24690) == 1, "it is offered the answer with no new question (%d agents)", nfk);

    // the last agent closes: the socket is gone, the answer with it, and the next socket asks again
    g_consent[UP_MEMBER] = g_consent[4] = 0;
    run(20);
    CHECK(f->closed && g->closed && coop_paths_local_port(P) == 0, "both pairs closed: no socket");
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 2, COOP_PATH_F_DIRECT);
    run(20);
    Fake *h = last_fake();
    CHECK(nfk == 4 && h != g, "the pair comes back with an agent of its own (%d agents)", nfk);
    report_private(h);
    run(250);
    CHECK(!cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 203, 0, 113, 77, 24690), "the old answer is not offered for the new socket until the server answers it again");
    Fake *x2 = last_fake();
    CHECK(nfk == 5 && x2 != h && !strcmp(x2->cfg.stun_host, "198.51.100.1"), "and the first server is asked again (%d agents)", nfk);
    finish();
    CHECK(x2->closed && h->closed, "the layer freed: every agent closed, the extra one too");

    // a public answer from the configured STUN server, an empty list, or nothing private: nobody is asked
    setup_with(fallback_params(), 0);
    f = handshake_up();
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 50, 230, 24690));
    ice_cand(f, cand4(COOP_CAND_SRFLX, 203, 0, 113, 7, 51000));
    run(500);
    CHECK(nfk == 1 && !log_has("public STUN server"), "a public reflexive address from the configured server asks nobody (%d agents)", nfk);
    finish();
    CoopPathParams off = fallback_params();
    off.n_public_stun = 0;
    setup_with(off, 0);
    f = handshake_up();
    report_private(f);
    run(500);
    m = last_cands(UP_MEMBER);
    CHECK(nfk == 1 && !log_has("public STUN server") && m && m->n == 2 && cands_have(m, COOP_CAND_SRFLX, 192, 168, 50, 230, 24690) == 1,
          "with no public server listed the private address is offered as before and nobody is asked (%d agents)", nfk);
    finish();
    setup();
    f = handshake_up();
    report_private(f);
    run(500);
    CHECK(nfk == 1, "the default parameters list none: nobody is asked (%d agents)", nfk);
    finish();

    // which addresses are private
    static const uint8_t asks[][4] = {{10, 0, 0, 5}, {10, 255, 255, 254}, {172, 16, 0, 1}, {172, 31, 255, 254}, {192, 168, 0, 1}, {192, 168, 255, 254},
                                      {100, 64, 0, 1}, {100, 127, 255, 254}, {169, 254, 10, 10}, {127, 0, 0, 1}, {0, 0, 0, 1}};
    static const uint8_t quiet[][4] = {{172, 15, 255, 254}, {172, 32, 0, 1}, {100, 63, 255, 254}, {100, 128, 0, 1}, {192, 167, 255, 254}, {192, 169, 0, 1},
                                       {11, 0, 0, 1}, {9, 255, 255, 254}, {8, 8, 4, 4}, {203, 0, 113, 50}, {198, 51, 100, 7}};
    for (size_t i = 0; i < sizeof asks / sizeof *asks; i++) {
        setup_with(fallback_params(), 0);
        f = handshake_up();
        ice_cand(f, cand4(COOP_CAND_SRFLX, asks[i][0], asks[i][1], asks[i][2], asks[i][3], 51000));
        run(30);
        CHECK(nfk == 2, "%u.%u.%u.%u is not an address the internet can reach: a public server is asked (%d agents)", asks[i][0], asks[i][1], asks[i][2], asks[i][3], nfk);
        finish();
    }
    for (size_t i = 0; i < sizeof quiet / sizeof *quiet; i++) {
        setup_with(fallback_params(), 0);
        f = handshake_up();
        ice_cand(f, cand4(COOP_CAND_SRFLX, quiet[i][0], quiet[i][1], quiet[i][2], quiet[i][3], 51000));
        run(300);
        CHECK(nfk == 1, "%u.%u.%u.%u is a public address: nobody is asked (%d agents)", quiet[i][0], quiet[i][1], quiet[i][2], quiet[i][3], nfk);
        finish();
    }
    setup_with(fallback_params(), 0);   // a host candidate with a private address is the usual case, not a reason
    f = handshake_up();
    ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 50, 230, 24690));
    run(300);
    CHECK(nfk == 1, "a host candidate asks nobody (%d agents)", nfk);
    finish();

    // a server that says nothing is followed by the next, and the last by nothing
    setup_with(fallback_params(), 0);
    f = handshake_up();
    report_private(f);
    run(30);
    x = last_fake();
    ice_done(x);   // (gathering ended with no server-reflexive address: no answer, an unreachable server)
    run(30);
    Fake *y = last_fake();
    CHECK(nfk == 3 && x->closed && y != x && !strcmp(y->cfg.stun_host, "198.51.100.2") && y->cfg.stun_port == 3478,
          "no answer: the first extra agent is closed and the next server is asked, on its default port (%d agents, %s:%u)", nfk, y->cfg.stun_host, y->cfg.stun_port);
    ice_cand(y, cand4(COOP_CAND_SRFLX, 10, 9, 8, 7, 24690));   // an address that is not public is no answer
    ice_cand(y, cand4(COOP_CAND_SRFLX, 203, 0, 113, 99, 24690));
    run(30);
    CHECK(y->closed && cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 203, 0, 113, 99, 24690) == 1 && !cands_have(last_cands(UP_MEMBER), COOP_CAND_SRFLX, 10, 9, 8, 7, 24690),
          "the second answers, and only its public address is offered");
    CHECK(log_has("public STUN server stun-b.test answered") && !log_has("stun-a.test answered"), "the log names the second server");
    finish();

    setup_with(fallback_params(), 0);   // silence for stun_ms is an answer of none too
    f = handshake_up();
    report_private(f);
    run(30);
    x = last_fake();
    run(900);
    CHECK(nfk == 2 && !x->closed, "within stun_ms the first server is waited for (%d agents)", nfk);
    run(200);
    CHECK(nfk == 3 && x->closed, "past it the next is asked (%d agents)", nfk);
    finish();

    // every server failing, in every way, ends the asking for this socket with one line, and the pair goes on
    setup_with(fallback_params(), 0);
    f = handshake_up();
    report_private(f);
    run(30);
    x = last_fake();
    ice_cand(x, cand4(COOP_CAND_HOST, 192, 168, 50, 230, 24690));   // (a host candidate, then the end: nothing server-reflexive)
    ice_done(x);
    run(30);
    y = last_fake();
    CoopCand v6 = {.type = COOP_CAND_SRFLX, .family = 6, .port = 24690, .priority = 1000};
    v6.ip[0] = 0x20, v6.ip[1] = 0x01, v6.ip[2] = 0x0d, v6.ip[3] = 0xb8, v6.ip[15] = 1;
    ice_cand(y, v6);   // (IPv4 only)
    ice_done(y);
    run(30);
    CHECK(nfk == 3 && x->closed && y->closed && log_count("no public STUN server answered") == 1, "both silent: nothing more is asked, and the log says so once (%d agents, %d lines)", nfk,
          log_count("no public STUN server answered"));
    m = last_cands(UP_MEMBER);
    CHECK(info(UP_MEMBER).state == COOP_PATH_GATHER && m && cands_have(m, COOP_CAND_SRFLX, 192, 168, 50, 230, 24690) == 1, "the pair goes on with its private address (state %d)", info(UP_MEMBER).state);
    run(1000);
    CHECK(nfk == 3 && log_count("no public STUN server answered") == 1 && info(UP_MEMBER).state == COOP_PATH_GATHER, "and nobody is asked again (%d agents)", nfk);
    no_addresses_in_logs("no answer");
    finish();

    // names that are not found are passed over without an agent; one that is late is waited for, up to stun_ms
    setup_with(with_fallback(params(), "gone.test", "unknown.test", "stun-b.test"), 0);
    f = handshake_up();
    report_private(f);
    run(30);
    CHECK(nfk == 2 && !strcmp(last_fake()->cfg.stun_host, "198.51.100.2"), "a name not found and an IPv6 only name are passed over (%d agents)", nfk);
    finish();
    setup_with(with_fallback(params(), "late.test", "stun-b.test", NULL), 0);
    late_left = 5;
    f = handshake_up();
    report_private(f);
    run(30);
    CHECK(nfk == 1, "a lookup that is still asking does not open an agent, and does not hold the step up (%d agents)", nfk);
    run(100);
    CHECK(nfk == 2 && !strcmp(last_fake()->cfg.stun_host, "198.51.100.4"), "found within stun_ms, it is asked (%d agents)", nfk);
    finish();
    setup_with(with_fallback(params(), "late.test", "stun-b.test", NULL), 0);
    late_left = -1;
    f = handshake_up();
    report_private(f);
    run(900);
    CHECK(nfk == 1, "a name that is never found waits stun_ms (%d agents)", nfk);
    run(200);
    CHECK(nfk == 2 && !strcmp(last_fake()->cfg.stun_host, "198.51.100.2"), "and is then given up for the next (%d agents)", nfk);
    finish();

    // the pair that asked closes while the server is being asked: the extra agent keeps the socket until it answers, and the answer of a socket
    // that is gone is of no use
    setup_with(fallback_params(), 0);
    f = handshake_up();
    report_private(f);
    run(30);
    x = last_fake();
    g_consent[UP_MEMBER] = 0;
    run(20);
    CHECK(f->closed && !x->closed && coop_paths_local_port(P) == 24690, "the pair gone, the extra agent is still asking and the socket is still there (%u)", coop_paths_local_port(P));
    ice_cand(x, cand4(COOP_CAND_SRFLX, 203, 0, 113, 77, 24690));
    run(20);
    CHECK(x->closed && coop_paths_local_port(P) == 0 && !log_has("answered"), "the answer closes the last agent: the socket is gone, the answer is not used and not said");
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 2, COOP_PATH_F_DIRECT);
    run(20);
    report_private(last_fake());
    run(30);
    CHECK(nfk == 4 && !strcmp(last_fake()->cfg.stun_host, "198.51.100.1"), "and the next pair asks again (%d agents)", nfk);
    finish();

    // no LAN candidates (coop_direct_lan=0): the private reflexive address is still the STUN server's answer, and the public one comes with it
    CoopPathParams nl = fallback_params();
    nl.no_lan = 1;
    setup_with(nl, 0);
    f = handshake_up();
    report_private(f);
    run(30);
    x = last_fake();
    ice_cand(x, cand4(COOP_CAND_SRFLX, 203, 0, 113, 77, 24690));
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(m && m->n == 2 && cands_have(m, COOP_CAND_SRFLX, 203, 0, 113, 77, 24690) == 1 && cands_have(m, COOP_CAND_SRFLX, 192, 168, 50, 230, 24690) == 1,
          "coop_direct_lan=0: no host candidate, the reflexive ones are offered (n %d)", m ? m->n : -1);
    finish();

    // the router's mapping and the server's answer being one address make one candidate
    setup_with(fallback_params(), 0);
    f = handshake_up();
    report_private(f);
    run(30);
    x = last_fake();
    static const uint8_t ext[4] = {203, 0, 113, 77};
    coop_paths_offer(P, 24690, ext, 24690);
    ice_cand(x, cand4(COOP_CAND_SRFLX, 203, 0, 113, 77, 24690));
    run(300);
    m = last_cands(UP_MEMBER);
    CHECK(m && cands_have(m, COOP_CAND_SRFLX, 203, 0, 113, 77, 24690) == 1, "the router's mapping and the server's answer are one candidate when they are one address (n %d)", m ? m->n : -1);
    finish();

    // mode on asks as probe does; a full list gives up its last host candidate for the answer
    setup_with(with_fallback(on_params(), "stun-a.test", NULL, NULL), 0);
    f = handshake_up();
    for (int k = 1; k <= 7; k++) ice_cand(f, cand4(COOP_CAND_HOST, 192, 168, 1, k, 24690));
    ice_cand(f, cand4(COOP_CAND_SRFLX, 192, 168, 1, 7, 24690));
    run(30);
    x = last_fake();
    ice_cand(x, cand4(COOP_CAND_SRFLX, 203, 0, 113, 77, 24690));
    run(30);
    m = last_cands(UP_MEMBER);
    CHECK(nfk == 2 && m && m->n == 8 && cands_have(m, COOP_CAND_SRFLX, 203, 0, 113, 77, 24690) == 1 && !cands_have(m, COOP_CAND_HOST, 192, 168, 1, 7, 24690),
          "mode on asks too; the answer takes the last host candidate's place in a full list (%d agents, n %d)", nfk, m ? m->n : -1);
    finish();

    // a game that hosts the relay opens no agent, so asks nobody
    setup_with(fallback_params(), 1);
    g_consent[UP_MEMBER] = 1;
    run(20);
    hello_from(UP_MEMBER, 1, COOP_PATH_F_DIRECT);
    run(100);
    CHECK(nfk == 0, "a game that hosts the relay asks nobody (%d agents)", nfk);
    finish();

    // the default lookup (coop_net_resolve_later, a thread of coop_net.c's): a numeric host is found, in real time
    CoopPathParams real = params();
    snprintf(real.public_stun[0].host, sizeof real.public_stun[0].host, "127.0.0.1");
    snprintf(real.public_stun[0].label, sizeof real.public_stun[0].label, "localhost");
    real.public_stun[0].port = 19302, real.n_public_stun = 1, real.stun_ms = 60000;
    setup_with(real, 0);
    f = handshake_up();
    report_private(f);
    for (int i = 0; i < 400 && nfk < 2; i++) run(10), coop_sleep_ms(5);
    CHECK(nfk == 2 && !strcmp(last_fake()->cfg.stun_host, "127.0.0.1") && last_fake()->cfg.stun_port == 19302, "the default lookup finds a numeric address (%d agents)", nfk);
    finish();
    CoopAddr found;
    int r = 0;
    for (int i = 0; i < 400 && (r = coop_net_resolve_later("127.0.0.1", 3478, &found)) == 0; i++) coop_sleep_ms(5);
    CHECK(r == 1 && found.port == 3478 && found.ip[12] == 127 && coop_net_resolve_later("127.0.0.1", 3478, &found) == 1, "coop_net_resolve_later answers 0 until a worker has the answer, then 1, kept");
    const uint64_t t0 = coop_now_ms();
    r = coop_net_resolve_later("no-such-host.invalid", 3478, &found);
    CHECK(r != 1 && coop_now_ms() - t0 < 200, "a name that is not there does not make the caller wait (%d after %llu ms)", r, (unsigned long long)(coop_now_ms() - t0));
    // the default lookup finds no server that has no IPv4 address: an IPv6 address is passed over like a name not found
    CoopPathParams six = params();
    snprintf(six.public_stun[0].host, sizeof six.public_stun[0].host, "::1");
    snprintf(six.public_stun[0].label, sizeof six.public_stun[0].label, "six");
    six.public_stun[0].port = 19302, six.n_public_stun = 1, six.stun_ms = 60000;
    setup_with(six, 0);
    f = handshake_up();
    report_private(f);
    for (int i = 0; i < 400 && !log_has("no public STUN server answered"); i++) run(10), coop_sleep_ms(5);
    CHECK(nfk == 1 && log_has("no public STUN server answered"), "an IPv6 address is no server of the fallback: none is asked and the log says none answered (%d agents)", nfk);
    finish();
}

int main(void) {
    check_port_and_offer();
    check_public_stun();
    check_off();
    check_hello();
    check_controlling();
    check_controlled();
    check_refused();
    check_ends();
    check_hosts_relay();
    check_data();
    check_on();
    if (fails) {
        fprintf(stderr, "coop_path: %d checks failed\n", fails);
        return 1;
    }
    printf("coop_path: passed\n");
    return 0;
}
