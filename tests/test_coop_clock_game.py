"""Co-op's shared day and night, the game side (host/oot_coop_clock.c, compiled as it is) against a synthetic guest memory: a world
manager, a clock with a time of day and a day, a stand-in for the game's own setter that applies the request at the next step of
the game, the real engine (host/coop_clock.c), the real capability owner (host/coop_gameplay.h) and stand-ins for the session.

What it shows: the layer registers the CLOCK writer (durable, one payload size) only on the build whose addresses it knows; it does
nothing and reads nothing while co-op is off or no save is played; it is on only when the maker's signed rule 57 says 1, the room is
accepted in full and the owner grants the durable capability (never on a temporary copy), and the player's own switch does not say
no (read again every few seconds, the environment first); it sends only to members the player accepted; it takes a member's message
only through that member's current ticket; it sets the game's clock once, through the owner, with the world manager and the seconds
asked for, never in an event, never when the clock does not read, and never for a session that is not the member's accepted one;
a refusal by the owner while it is busy is not a refusal; the registers the setter may clobber are put back.
--mutations compiles deliberately broken copies; each must fail. With the wire-up committed it also reads the hooks:
Link's update calls the layer under the debug tools' lock, and co-op's start registers it.

    python -I -B tests/test_coop_clock_game.py [--cc gcc] [--mutations]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if os.name != "nt":
    import resource

    def no_cores():
        # One byte, not zero (as tests/test_coop_fuzz.py and hs-nocore.sh do): with a limit of one the kernel does not hand a crash to
        # systemd-coredump at all; with zero it does, and every deliberate abort leaves a journal entry and a desktop notification.
        hard = resource.getrlimit(resource.RLIMIT_CORE)[1]
        resource.setrlimit(resource.RLIMIT_CORE, (1 if hard == resource.RLIM_INFINITY or hard >= 1 else 0, hard))
else:
    no_cores = None

RUN_ALL_ARGS = ["--cc", "gcc", "--mutations"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32   /* (the CRT has no setenv or unsetenv; an empty value removes the variable there) */
static int setenv(const char *name, const char *value, int overwrite) { return !overwrite && getenv(name) ? 0 : _putenv_s(name, value); }
static int unsetenv(const char *name) { return _putenv_s(name, ""); }
#endif
#include "coop.h"
#include "coop_state.h"
#include "coop_gameplay.h"
#include "coop_clock.h"
#include "oot_coop.h"
#include "oot_coop_warp.h"
#include "../gpu/vk/compat/longshot_env.h"

typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int lock_fail;
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
static int TryAcquireSRWLockExclusive(SRWLOCK *l) { (void)l; return !lock_fail; }

/* ---- synthetic guest memory: the holder, the singleton it points to, the world manager and its clock */
enum { HOLDER = 0x84c9e898, SINGLETON = 0x90200000, WORLD = 0x90000000, CLOCK = 0x90100000 };
static uint8_t holder_mem[8], single_mem[8], world_mem[0x1000], clock_mem[0x100];
static int readable = 1, reads;
static void *raw_region(uint64_t a, uint64_t n) {
    if (a >= HOLDER && a + n <= HOLDER + 8) return holder_mem + (a - HOLDER);
    if (a >= SINGLETON && a + n <= SINGLETON + 8) return single_mem + (a - SINGLETON);
    if (a >= WORLD && a + n <= WORLD + sizeof world_mem) return world_mem + (a - WORLD);
    if (a >= CLOCK && a + n <= CLOCK + sizeof clock_mem) return clock_mem + (a - CLOCK);
    return NULL;
}
static void *region(uint64_t a, uint64_t n) { return readable ? raw_region(a, n) : NULL; }
static void *hos_guest_range(uint64_t a, uint64_t n) { return region(a, n); }
static void put(uint64_t a, uint64_t v, int n) { uint8_t *p = raw_region(a, (uint64_t)n); assert(p); memcpy(p, &v, (size_t)n); }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; uint32_t v; uint8_t *p = region(a, 4); assert(p); reads++; memcpy(&v, p, 4); return v; }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; uint64_t v; uint8_t *p = region(a, 8); assert(p); reads++; memcpy(&v, p, 8); return v; }

/* the game's clock: 120 game seconds a real second, a request taken at the next step */
static uint32_t sec_now, day_now;
static uint64_t acc;
static int requested = -1, set_calls, standing;
static uint64_t set_world, set_x1;
static Ctx seen_regs;
static void game_step(unsigned ms) {
    if (requested >= 0) {
        if ((uint32_t)requested < sec_now) day_now = (day_now + 1) % 8;
        sec_now = (uint32_t)requested, requested = -1;
    }
    if (!standing) {
        acc += (uint64_t)ms * 120;
        for (; acc >= 1000; acc -= 1000)
            if (++sec_now == 86400) sec_now = 0, day_now = (day_now + 1) % 8;
    }
    put(CLOCK + 0x28, sec_now, 4), put(CLOCK + 0x2c, day_now, 4);
}
static void fake_set(Ctx *c) {
    set_calls++, set_world = c->x[0], set_x1 = c->x[1];
    requested = (int)c->x[1];
    for (int i = 0; i < 32; i++) c->x[i] = 0xdead0000u + (unsigned)i;   /* the callee clobbers every register */
}
static int lookup_ok = 1;
static A64Fn a64_lookup(uint64_t a) { return a == 0x834722d0ULL && lookup_ok ? fake_set : NULL; }

/* ---- the session and the rest of the game, as stand-ins */
static uint64_t now_ms = 1000000;
static uint64_t coop_now_ms(void) { return now_ms; }
static char log_text[65536];
static void hos_log(const char *fmt, ...) {
    const size_t n = strlen(log_text);
    va_list ap; va_start(ap, fmt);
    vsnprintf(log_text + n, sizeof log_text - n - 2, fmt, ap);
    va_end(ap);
    strcat(log_text, "\n");
}
static const char good_id[] = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
static const char *build_id = good_id;
#define hos_main_build_id build_id
static int ini_follow = 1;
int hos_ini_option(const char *key, int otherwise) { return !strcmp(key, "coop_clock_follow") ? ini_follow : otherwise; }
static char map_name[64] = "Field";
int hos_oot_current_map(char *out, size_t cap) { snprintf(out, cap, "%s", map_name); return 1; }
static int playing, warp_event, offers_read;
int hos_oot_coop_playing(void) { return playing; }
int hos_oot_coop_warp_event(Ctx *c) { (void)c; return warp_event; }
static uint32_t shown;
uint32_t hos_oot_coop_shown(void) { return shown; }
static CoopView view;
void coop_view_get(CoopView *out) { *out = view; }
static CoopOffer offer;
int hos_oot_coop_offer(CoopOffer *out) { offers_read++; *out = offer; return offer.token != 0; }
static CoopGameplay owner;
static CoopGameplayContext context;
static int owner_busy, ticket_fails, dispatches, tickets_asked;
int hos_oot_coop_gameplay_register(const CoopGameplayWriter *w) { return coop_gameplay_register(&owner, w); }
int hos_oot_coop_gameplay_ticket(unsigned slot, unsigned member, CoopGameplayTicket *t) {
    tickets_asked++;
    if (ticket_fails || owner_busy) return 0;
    return coop_gameplay_ticket(&owner, slot, member, member ? context.accepted_session[member] : context.room_session, t);
}
int hos_oot_coop_gameplay_dispatch(const CoopGameplayTicket *t, const void *p, size_t n, void *g) {
    dispatches++;
    return owner_busy ? -1 : coop_gameplay_dispatch(&owner, t, p, n, g);
}
typedef struct { int to; uint8_t kind; uint8_t bytes[COOP_MAX_MESSAGE]; size_t n; } Sent;
static Sent sent[256];
static int n_sent;
int coop_send_to(int member, uint8_t kind, const void *bytes, size_t n) {
    if (n_sent < 256) { Sent *s = &sent[n_sent++]; s->to = member, s->kind = kind, s->n = n; memcpy(s->bytes, bytes, n); }
    return 1;
}
static CoopMsgFn handler;
static uint8_t handler_kind;
int coop_on_message(uint8_t kind, CoopMsgFn fn, void *user) { (void)user; handler = fn, handler_kind = kind; return 1; }

@@CLOCK@@

/* ---- the harness */
static void publish(void) { coop_gameplay_publish(&owner, &context); }
static void reset(void) {
    memset(&K, 0, sizeof K);
    memset(&owner, 0, sizeof owner); memset(&context, 0, sizeof context); memset(&view, 0, sizeof view); memset(&offer, 0, sizeof offer);
    memset(sent, 0, sizeof sent); memset(log_text, 0, sizeof log_text);
    n_sent = 0; handler = NULL; handler_kind = 0;
    readable = lookup_ok = 1; build_id = good_id; ini_follow = 1; unsetenv("HOS_COOP_CLOCK_FOLLOW");
    owner_busy = ticket_fails = lock_fail = dispatches = warp_event = offers_read = 0;
    requested = -1, set_calls = 0, standing = 0, acc = 0, reads = 0;
    snprintf(map_name, sizeof map_name, "Field");
    put(HOLDER, SINGLETON, 8), put(SINGLETON, WORLD, 8), put(WORLD + 0x510, CLOCK, 8);
    sec_now = 10 * 3600, day_now = 1;
    put(CLOCK + 0x28, sec_now, 4), put(CLOCK + 0x2c, day_now, 4);
    now_ms += 100000;
    view.state = COOP_JOINED, view.self = 1, view.n = 3, view.session = 101;
    for (int i = 0; i < 3; i++) view.member[i].id = (uint8_t)(i + 1), view.member[i].session = 101u + 101u * (unsigned)i;
    shown = 1u << 2 | 1u << 3;
    offer.token = 12, offer.accepted = 1, offer.n = 2;
    coop_rules_default(&offer.rules);
    assert(coop_feature_set(&offer.rules, COOP_CLOCK_RULE, 1));
    offer.rules.epoch = 1;
    context.version = COOP_GAMEPLAY_VERSION, context.size = sizeof context;
    context.capabilities = COOP_GAMEPLAY_DURABLE, context.offer = 12, context.rules_epoch = 1, context.terms = 7;   /* terms: the room's terms, any number but 0 */
    context.room_session = 101, context.save_generation = 1, context.area_generation = 1;
    context.accepted_session[2] = 202, context.accepted_session[3] = 303;
    publish();
    playing = 1;
}
static void frame(unsigned ms) {
    now_ms += ms;
    game_step(ms);
    Ctx c = {{0}};
    hos_oot_coop_clock_update(&c, 1);
}
static void run(unsigned ms) { for (unsigned done = 0; done < ms; done += 17) frame(17); }
static void member_sends(int id, uint64_t total, uint32_t sec, uint8_t flags, const char *area, uint32_t seq) {
    CoopClockMsg m = {.flags = flags, .seq = seq, .total = total, .sec = sec % 86400, .day = 1};
    snprintf(m.area, sizeof m.area, "%s", area);
    uint8_t b[COOP_MAX_MESSAGE];
    const size_t n = coop_clock_pack(b, sizeof b, &m);
    assert(n && handler);
    handler(id, b, n, NULL);
}
static int mark(void) { return n_sent; }
static int sent_to(int id, int from_index) {
    int count = 0;
    for (int i = from_index; i < n_sent; i++) count += sent[i].to == id && sent[i].kind == 13;
    return count;
}
static int says(const char *word) { return strstr(log_text, word) != NULL; }
static uint32_t forward_by(uint32_t from, uint32_t to) { return (to + 86400 - from) % 86400; }
static void start(void) { hos_oot_coop_clock_start(); }
/* a member that is ahead of this game by lead game seconds, in the same map, whose clock runs */
static void lead(int id, int64_t lead_s, uint32_t sec_offset, uint32_t *seq) {
    for (int i = 0; i < 2; i++) {
        member_sends(id, (uint64_t)((int64_t)K.eng.total + lead_s), sec_now + sec_offset, COOP_CLOCK_RUNNING, map_name, ++*seq);
        run(1000);
    }
}

int main(void) {
    uint32_t seq = 0;
    /* the build: the writer is registered once, durable, with one payload size, and the handler of kind 13 */
    reset();
    build_id = "00000000000000000000000000000000000000ff";
    start();
    assert(!K.on && !owner.writer[COOP_GAMEPLAY_CLOCK].write && !handler && says("not the build"));
    build_id = good_id;
    lookup_ok = 0; log_text[0] = 0;
    start();
    assert(!K.on && !owner.writer[COOP_GAMEPLAY_CLOCK].write && !handler && says("setter"));
    lookup_ok = 1;
    start();
    assert(K.on && owner.writer[COOP_GAMEPLAY_CLOCK].write == clock_write && owner.writer[COOP_GAMEPLAY_CLOCK].capability == COOP_GAMEPLAY_DURABLE);
    assert(owner.writer[COOP_GAMEPLAY_CLOCK].payload_size == sizeof(ClockWrite) && handler == on_clock && handler_kind == 13);
    for (int s = 0; s < COOP_GAMEPLAY_WRITERS; s++)
        assert(s == COOP_GAMEPLAY_CLOCK || !owner.writer[s].write);   /* no other slot is taken */
    log_text[0] = 0;
    start();                                                           /* twice is once: it asks nothing of the owner and says nothing */
    assert(K.on && !log_text[0]);

    /* off: no save played, nothing is read, no offer, no lock */
    reset();
    start();
    playing = 0;
    reads = 0;
    run(2000);
    assert(!reads && !offers_read && !n_sent && !set_calls);
    K.on = 0;                                                          /* the layer never started */
    playing = 1;
    run(2000);
    assert(!reads && !offers_read && !n_sent);
    K.on = 1;

    /* the rule: absent and 0 are off, 1 is on */
    for (int value = -1; value <= 1; value++) {
        reset();
        start();
        if (value >= 0) assert(coop_feature_set(&offer.rules, COOP_CLOCK_RULE, value));
        else memset(&offer.rules.features, 0, sizeof offer.rules.features);   /* omitted */
        run(9000);
        assert(K.consent == (value == 1) && n_sent == (value == 1 ? n_sent : 0));
        if (value != 1) assert(!n_sent && !K.live && !K.eng.on);
        else assert(n_sent > 0 && K.live && K.eng.on);
    }

    /* the room must be accepted in full */
    reset();
    start();
    offer.accepted = 0;
    run(3000);
    assert(!K.consent && !n_sent);
    offer.token = 0;
    run(1500);
    assert(!K.consent && !n_sent);

    /* a temporary copy has no durable capability: the owner refuses the ticket */
    reset();
    start();
    context.capabilities = COOP_GAMEPLAY_PRESENTATION | COOP_GAMEPLAY_TEMPORARY;
    publish();
    run(9000);
    assert(!K.consent && !n_sent && !K.eng.on);
    uint32_t sq = 0;
    lead(2, 5000, 6 * 3600, &sq);
    run(9000);
    assert(!set_calls);

    /* on: sends only to the members the player accepted, never to itself, in kind 13 */
    reset();
    start();
    shown = 1u << 1 | 1u << 3 | 1u << 5;                                /* itself (1), member 3, member 5 */
    view.n = 5;
    for (int i = 0; i < 5; i++) view.member[i].id = (uint8_t)(i + 1);
    run(4900);
    assert(K.consent && !n_sent);                                       /* the quiet time of the start */
    run(2500);
    assert(n_sent > 0 && sent_to(3, 0) > 0 && sent_to(5, 0) > 0 && !sent_to(1, 0) && !sent_to(2, 0) && !sent_to(4, 0));
    for (int i = 0; i < n_sent; i++) {
        CoopClockMsg m;
        assert(sent[i].kind == COOP_CLOCK_KIND && coop_clock_parse(sent[i].bytes, sent[i].n, &m) && !strcmp(m.area, "Field") && m.day < 8);
    }
    assert(says("shared day and night is on"));
    assert(sent_to(3, 0) == sent_to(5, 0) && sent_to(3, 0) <= 3);       /* about one a second */

    /* the player's own switch: off, and it is read again; the environment is read first */
    reset();
    start();
    ini_follow = 0;
    run(9000);
    assert(!K.live && !n_sent && says("local opt-out"));
    uint32_t q1 = 0;
    lead(2, 6000, 6 * 3600, &q1);
    run(9000);
    assert(!set_calls && !n_sent);
    ini_follow = 1;                                                     /* back on, read again within a few seconds */
    run(5200);
    assert(K.live);
    run(9000);
    assert(n_sent > 0);
    setenv("HOS_COOP_CLOCK_FOLLOW", "0", 1);
    ini_follow = 1;
    n_sent = 0;
    run(5200);
    assert(!K.live);
    n_sent = 0;
    run(3000);
    assert(!n_sent);
    setenv("HOS_COOP_CLOCK_FOLLOW", "1", 1);
    ini_follow = 0;                                                     /* the environment wins over the file */
    run(5200);
    assert(K.live);
    unsetenv("HOS_COOP_CLOCK_FOLLOW");

    /* a moment in which the owner is busy is not a revocation; a second of refusals is */
    reset();
    start();
    run(8000);
    const uint64_t total_before = K.eng.total;
    assert(K.consent && total_before > 0);
    ticket_fails = 1;
    run(600);
    assert(K.consent && K.eng.on && K.eng.total >= total_before);
    ticket_fails = 0;
    run(300);
    assert(K.consent && K.eng.on && K.eng.total >= total_before);
    ticket_fails = 1;
    run(1500);
    assert(!K.consent && !K.eng.on && !K.live);
    ticket_fails = 0;
    run(800);
    assert(K.consent && K.eng.on && K.eng.total < total_before);        /* and it starts again from nothing */

    /* the handler takes a message only through that member's ticket, and only while the layer is on */
    reset();
    start();
    run(500);
    member_sends(2, 5000, 100, COOP_CLOCK_RUNNING, "Field", 1);
    assert(K.eng.peer[2].any && K.eng.peer[2].session == 202 && K.eng.st.taken == 1);
    member_sends(4, 5000, 100, COOP_CLOCK_RUNNING, "Field", 1);        /* a member that is not accepted */
    assert(!K.eng.peer[4].any && K.eng.st.taken == 1);
    member_sends(0, 5000, 100, COOP_CLOCK_RUNNING, "Field", 1);
    assert(K.eng.st.taken == 1);
    ticket_fails = 1;
    member_sends(3, 5000, 100, COOP_CLOCK_RUNNING, "Field", 1);
    assert(!K.eng.peer[3].any);
    ticket_fails = 0;
    uint8_t junk[40] = {1, 2, 3};
    handler(2, junk, sizeof junk, NULL);
    assert(K.eng.st.bad == 1);
    ini_follow = 0;
    run(5200);
    assert(!K.live);
    {
        const int asked = tickets_asked;
        member_sends(3, 5000, 100, COOP_CLOCK_RUNNING, "Field", 1);
        assert(!K.eng.peer[3].any && tickets_asked == asked);           /* a layer that is off does not even ask the owner */
    }

    /* following: a member that runs ahead in the same map sets this game's clock once, through the owner, and it is seen to take */
    reset();
    start();
    run(8000);
    const uint32_t before = sec_now;
    seq = 0;
    lead(2, 6000, 6 * 3600, &seq);
    assert(set_calls == 0 || set_calls == 1);
    run(2500);
    assert(set_calls == 1 && K.eng.st.sets == 1 && !K.eng.st.failed && says("is set to") && says("the set took"));
    assert(set_world == WORLD && set_x1 < 86400);
    const uint32_t moved = forward_by(before, (uint32_t)set_x1);
    assert(moved > 5 * 3600 && moved < 8 * 3600);
    assert(seen_regs.x[0] == 0);
    assert(K.eng.total > 5000);                                         /* adopted: the member's total, not this game's plus anything */
    const int calls = set_calls;
    run(15000);
    assert(set_calls == calls);                                         /* nothing more to do: the two agree */

    /* the registers the game's routine clobbers are put back */
    reset();
    start();
    {
        Ctx c = {{0}};
        for (int i = 0; i < 32; i++) c.x[i] = 0x1000u + (unsigned)i;
        const Ctx before_regs = c;
        const ClockWrite w = {30000};
        CoopGameplayTicket t;
        playing = 1;
        run(100);
        assert(hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, 2, &t));
        ClockGame g = {&c};
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, &g) == 1);
        assert(set_calls == 1 && set_world == WORLD && set_x1 == 30000);
        assert(!memcmp(&c, &before_regs, sizeof c));
        /* the last look before the game is asked: no event, a game being played, a clock that reads, seconds that are a time of day */
        warp_event = 1;
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, &g) == 0 && set_calls == 1);
        warp_event = 0;
        playing = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, &g) == 0 && set_calls == 1);
        playing = 1;
        readable = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, &g) == 0 && set_calls == 1);
        readable = 1;
        const ClockWrite bad = {86400};
        assert(hos_oot_coop_gameplay_dispatch(&t, &bad, sizeof bad, &g) == 0 && set_calls == 1);
        put(CLOCK + 0x2c, 9, 4);                                         /* a day that is not one */
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, &g) == 0 && set_calls == 1);
        put(CLOCK + 0x2c, day_now, 4);
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, 2, &g) == 0);      /* a payload of another size */
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, NULL) == 0);
        lookup_ok = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, &g) == 0 && set_calls == 1);
        lookup_ok = 1;
    }

    /* the owner is asked at the moment of the set: a ticket that is gone is a refusal, nothing is set, and the next try waits */
    reset();
    start();
    run(8000);
    seq = 0;
    member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq);
    run(1000);
    member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq);
    context.accepted_session[2] = 999;                                  /* the member re-joined: this game's sample is of its old session */
    publish();
    run(3000);
    assert(set_calls == 0 && K.eng.st.denied >= 1 && says("refused a set"));
    context.accepted_session[2] = 202;
    publish();

    /* an owner that is busy this frame: the same set comes again, it is neither refused nor late */
    reset();
    start();
    run(8000);
    seq = 0;
    member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq);
    run(1000);
    member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq);
    owner_busy = 1;                                                     /* from the moment the member is known to run */
    run(400);
    assert(set_calls == 0 && !K.eng.st.denied);                         /* busy, not refused */
    owner_busy = 0;
    run(300);
    assert(set_calls == 1 && !K.eng.st.denied && !K.eng.st.failed);     /* the same set came again at once */
    /* an owner that stays busy for a long time is a ticket that is gone: refused, counted, and the next try waits */
    reset();
    start();
    run(8000);
    seq = 0;
    member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq);
    run(1000);
    member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq);
    owner_busy = 1;
    run(900);
    assert(set_calls == 0 && K.eng.st.denied == 1);
    owner_busy = 0;

    /* no event, no set; an event on the other side does not lead; another map is another clock */
    reset();
    start();
    run(8000);
    seq = 0;
    warp_event = 1;
    lead(2, 6000, 6 * 3600, &seq);
    lead(2, 6000, 6 * 3600, &seq);                                      /* it keeps speaking all through the event */
    lead(2, 6000, 6 * 3600, &seq);
    assert(set_calls == 0);
    warp_event = 0;
    run(300);
    assert(set_calls == 1);
    reset();
    start();
    run(8000);
    seq = 0;
    for (int i = 0; i < 4; i++) { member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Forest", ++seq); run(1000); }
    assert(set_calls == 0 && K.eng.peer[2].any);                        /* heard, but in another map */
    for (int i = 0; i < 2; i++) { member_sends(2, K.eng.total + 6000, sec_now + 6 * 3600, COOP_CLOCK_RUNNING, "Field", ++seq); run(1000); }
    assert(set_calls == 1);                                             /* the same map: followed */

    /* a clock that stands is neither led nor set */
    reset();
    start();
    standing = 1;
    run(9000);
    seq = 0;
    lead(2, 6000, 6 * 3600, &seq);
    run(4000);
    assert(set_calls == 0 && !coop_clock_running(&K.eng, now_ms));

    /* a clock that does not read: nothing is sent, nothing is set, nothing is read twice */
    reset();
    start();
    run(8000);
    readable = 0;
    n_sent = 0;
    run(4000);
    assert(!n_sent && !K.eng.have);

    /* the layer goes with the map: this game's map is what it says */
    reset();
    start();
    snprintf(map_name, sizeof map_name, "Forest");
    run(8000);
    for (int i = 0; i < n_sent; i++) {
        CoopClockMsg m;
        assert(coop_clock_parse(sent[i].bytes, sent[i].n, &m) && !strcmp(m.area, "Forest"));
    }
    assert(n_sent > 0);

    puts("PASS: shared day and night, the game side: build, writer, consent, opt-out, send, receive, set, refusals");
    return 0;
}
'''

# the two hooks the wire-up adds
def hook_checks(root):
    native = (root / "host/hos_main.c").read_text(encoding="utf-8")
    coop = (root / "host/oot_coop.c").read_text(encoding="utf-8")
    start = native.index("void hos_oot_lift_player(")
    hook = native[start:native.index("\n}\n", start)]
    call = "hos_oot_coop_clock_update(c, actor)"
    assert call in hook, "Link's update does not call the clock layer"
    assert hook.index("hos_oot_is_player(c, movement - 0x1d50)") < hook.index(call), "the clock layer runs before Link is verified"
    assert hook.index("oot_update_player_cheats(c, actor, components)") < hook.index(call), "the clock layer runs before the debug tools"
    assert hook.index("TryAcquireSRWLockExclusive(&cheats_lock)") < hook.index(call) < hook.index("ReleaseSRWLockExclusive(&cheats_lock)"), \
        "the clock layer does not run under the debug tools' lock"
    startfn = coop[coop.index("static int start(void) {"):]
    startfn = startfn[:startfn.index("\n}\n")]
    assert "hos_oot_coop_clock_start();" in startfn, "co-op's start does not register the clock layer"
    assert startfn.index("hos_oot_coop_players_start();") < startfn.index("hos_oot_coop_clock_start();") < startfn.index("if (want) sync_on();")


MUTATIONS = {
    "build-unchecked": ("if (strcmp(hos_main_build_id, CLOCK_BUILD)) {", "if (0) {"),
    "setter-unchecked": ("if (!a64_lookup(CLOCK_SET_FN)) {", "if (0) {"),
    "writer-is-temporary": ("COOP_GAMEPLAY_DURABLE, sizeof(ClockWrite)", "COOP_GAMEPLAY_TEMPORARY, sizeof(ClockWrite)"),
    "rule-ignored": ("offer.accepted && coop_clock_rule_on(&offer.rules) &&", "offer.accepted &&"),
    "acceptance-ignored": ("int ok = hos_oot_coop_offer(&offer) && offer.accepted && coop_clock_rule_on(&offer.rules) &&", "int ok = hos_oot_coop_offer(&offer) && coop_clock_rule_on(&offer.rules) &&"),
    "capability-ignored": ("hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, 0, &ticket);", "1;"),
    "opt-out-ignored": ("const int enabled = K.consent && K.follow;", "const int enabled = K.consent;"),
    "opt-out-never-read-again": ("if (!K.follow_at || now - K.follow_at >= FOLLOW_MS) {", "if (!K.follow_at) {"),
    "file-over-environment": ("return e ? !env_value_off(e) : hos_ini_option(\"coop_clock_follow\", 1) != 0;", "return hos_ini_option(\"coop_clock_follow\", 1) != 0 && (!e || !env_value_off(e));"),
    "busy-owner-drops-the-layer": ("if (!ok && K.consent && now - K.deny_since < DENY_MS) return;", "(void)0;"),
    "revocation-never-seen": ("if (!ok && K.consent && now - K.deny_since < DENY_MS) return;", "if (!ok && K.consent) return;"),
    "send-to-everyone": ("if ((shown >> id & 1) && id != K.self) coop_send_to", "if (id != K.self) coop_send_to"),
    "send-to-itself": ("if ((shown >> id & 1) && id != K.self) coop_send_to", "if ((shown >> id & 1)) coop_send_to"),
    "handler-ignores-the-ticket": ("!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, (unsigned)from, &ticket))\n        return;",
                                  "0)\n        return;\n    ticket.session = 202;"),
    "handler-ignores-the-switch": ("if (!__atomic_load_n(&K.live, __ATOMIC_ACQUIRE) || from < 1", "if (from < 1"),
    "write-in-an-event": ("!hos_oot_coop_playing() || hos_oot_coop_warp_event(g->c) ||", "!hos_oot_coop_playing() ||"),
    "write-while-not-played": ("if (!g || !g->c || !hos_oot_coop_playing() ||", "if (!g || !g->c ||"),
    "write-unreadable-clock": ("!read_clock(g->c, &sec, &day, &world) || sec >= COOP_CLOCK_DAY_S || day >= COOP_CLOCK_DAYS)", "!read_clock(g->c, &sec, &day, &world))"),
    "write-any-seconds": ("if (!set || !world || seconds >= COOP_CLOCK_DAY_S) return 0;", "if (!set || !world) return 0;"),
    "write-wrong-seconds": ("return set_time(g->c, world, w->seconds);", "return set_time(g->c, world, sec);"),
    "setter-wrong-world": ("c->x[0] = world, c->x[1] = seconds;", "c->x[0] = 0, c->x[1] = seconds;"),
    "setter-clobbers-registers": ("    set(c);\n    *c = saved;", "    set(c);\n    (void)saved;"),
    "session-not-checked": ("            if (ticket.session == set.session) {", "            if (1) {"),
    "busy-owner-is-a-refusal": ("} else if (++K.ticket_waits < TICKET_WAITS) {", "} else if (0) {"),
    "busy-owner-never-a-refusal": ("} else if (++K.ticket_waits < TICKET_WAITS) {", "} else if (1) {"),
    "busy-is-a-refusal": ("if (result >= 0) {   /* -1: the owner is busy this frame; the same set comes again */", "if (1) {"),
    "start-twice-registers-twice": ("    if (__atomic_load_n(&K.on, __ATOMIC_ACQUIRE)) return;\n    if (strcmp", "    if (strcmp"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    parser.add_argument("--mutations", action="store_true")
    args = parser.parse_args()
    root = args.source_root.resolve()
    source = (root / "host/oot_coop_clock.c").read_text(encoding="utf-8")
    production = source[source.index("#define CLOCK_BUILD"):]
    with tempfile.TemporaryDirectory(prefix="coop-clock-game-") as temp:
        folder = Path(temp)
        (folder / "a64.h").write_text("#pragma once\n#include <stdint.h>\ntypedef struct { uint64_t x[32]; } Ctx;\ntypedef void (*A64Fn)(Ctx *);\n")
        mono = folder / "mono.o"
        subprocess.run([args.cc, "-std=c99", "-O1", "-w", "-c", str(root / "third_party/monocypher/monocypher.c"), "-o", str(mono)], check=True)
        objects = [str(root / "host" / f) for f in ("coop_clock.c", "coop_state.c", "coop_proto.c")] + [str(mono), "-lm"]

        def run(name, text, broken=False):
            file, exe = folder / (name + ".c"), folder / (name + ".exe")
            file.write_text(FIXTURE.replace("@@CLOCK@@", text), encoding="utf-8")
            command = [args.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if broken else ["-Werror"]) + [
                "-Wno-unused-function", "-I" + str(folder), "-I" + str(root / "host"), str(file), *objects, "-o", str(exe)]
            subprocess.run(command, check=True)
            # a broken copy ends in assert()'s abort: no core dump (one desktop notification each), the soft limit only
            result = subprocess.run([str(exe)], capture_output=True, text=True, preexec_fn=no_cores)
            if broken:
                assert result.returncode != 0, "mutation survived: " + name
                print("CAUGHT:", name, "exit", result.returncode, flush=True)
            else:
                sys.stdout.write(result.stdout + result.stderr)
                result.check_returncode()

        run("clock", production)
        if args.mutations:
            for name, (old, new) in MUTATIONS.items():
                assert production.count(old) == 1, "mutation anchor missing or ambiguous: " + name
                run(name, production.replace(old, new, 1), True)
            print("PASS: %d compiled behavioral mutations caught" % len(MUTATIONS), flush=True)
    if (root / "host/oot_coop_clock.c").exists() and "hos_oot_coop_clock_update" in (root / "host/hos_main.c").read_text(encoding="utf-8"):
        hook_checks(root)
        print("PASS: Link's update calls the clock layer under the debug tools' lock; co-op's start registers it")


if __name__ == "__main__":
    main()
