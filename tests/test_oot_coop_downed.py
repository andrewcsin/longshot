"""Co-op's down but not out, the game side (host/oot_coop_downed.c, compiled as it is) against a synthetic guest memory: Link's actor, its Life component
and the life cell and maximum it holds, a stand-in for the game's Life step that asks the layer's policy answer as the hits layer does, the real room layer
(host/coop_downed_room.c), the real engine (host/coop_downed.c), the real capability owner (host/coop_gameplay.h) and stand-ins for the session and the
presence layer.

What it shows: the layer registers the DOWNED writer (durable, one payload size) and the handler of kind 23 only on the build whose Life component it
knows; it does nothing and reads nothing while co-op is off or no save is played; it is on only when the maker's signed rule 56 says 1, the room is
accepted and the owner grants the durable capability (never the temporary one, which is Go to friend's and needs rule 64; never on a temporary copy); its guard answers a loss on Link's own life cell and nothing else (a lethal one leaves a quarter
heart while a friend stands, a downed or just revived Link loses nothing, a heal and any other cell are not its); a member's message is taken only through
that member's current ticket; it sends only to members the player accepted; a revive is written once, through the owner, only to the cell that is still
Link's, and a busy owner is retried and an old write dropped; the pad is filtered by the state of the last frame and A is kept for the reviver; the maximum
cell is used only when it reads like quarter hearts; the test switches do what they say. --mutations compiles deliberately broken copies; each must fail.
With the wire-up committed it also reads the hooks: Link's update, the pad, co-op's start, the Life policy's dispatcher and the hits layer's two reasons.

    python -I -B tests/test_oot_coop_downed.py [--cc gcc] [--mutations]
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

# (the fixture only: the 234 broken copies of --mutations take ten minutes and more beside other jobs, past run_all's 600 s limit; run
# `python -I -B tests/test_oot_coop_downed.py --mutations` by hand after a change to the layer or this fixture: every broken copy must fail)
RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <assert.h>
#include <math.h>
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
#include "coop_downed_room.h"
#include "oot_coop.h"
#include "oot_coop_hits.h"
#include "oot_coop_warp.h"
#include "oot_coop_downed_hud.h"
#include "../gpu/vk/compat/longshot_env.h"

typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int lock_fail;
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
static int try_calls;
static int TryAcquireSRWLockExclusive(SRWLOCK *l) { (void)l; try_calls++; return !lock_fail; }

/* ---- synthetic guest memory: Link's actor, its parts, the Life component, the life cell's value object and the maximum's */
enum { ACTOR = 0x90000000, PARTS = 0x90010000, LIFE = 0x90020000, VALUE = 0x90030000, TOP = 0x90040000, CELL = VALUE + 8 };
static uint8_t actor_mem[0x400], parts_mem[0x400], life_mem[0x2000], value_mem[0x20], top_mem[0x20];
static int readable = 1, reads, stores;
static void *raw_region(uint64_t a, uint64_t n) {
    if (a >= ACTOR && a + n <= ACTOR + sizeof actor_mem) return actor_mem + (a - ACTOR);
    if (a >= PARTS && a + n <= PARTS + sizeof parts_mem) return parts_mem + (a - PARTS);
    if (a >= LIFE && a + n <= LIFE + sizeof life_mem) return life_mem + (a - LIFE);
    if (a >= VALUE && a + n <= VALUE + sizeof value_mem) return value_mem + (a - VALUE);
    if (a >= TOP && a + n <= TOP + sizeof top_mem) return top_mem + (a - TOP);
    return NULL;
}
static void *region(uint64_t a, uint64_t n) { return readable ? raw_region(a, n) : NULL; }
static void *hos_guest_range(uint64_t a, uint64_t n) { return region(a, n); }
static void put(uint64_t a, uint64_t v, int n) { uint8_t *p = raw_region(a, (uint64_t)n); assert(p); memcpy(p, &v, (size_t)n); }
static uint64_t get(uint64_t a, int n) { uint64_t v = 0; uint8_t *p = raw_region(a, (uint64_t)n); assert(p); memcpy(&v, p, (size_t)n); return v; }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { (void)c; uint32_t v; uint8_t *p = region(a, 4); assert(p); reads++; memcpy(&v, p, 4); return v; }
static uint64_t recomp_load64(Ctx *c, uint64_t a) { (void)c; uint64_t v; uint8_t *p = region(a, 8); assert(p); reads++; memcpy(&v, p, 8); return v; }
static void recomp_store32(Ctx *c, uint64_t a, uint32_t v) { (void)c; uint8_t *p = region(a, 4); assert(p); stores++; memcpy(p, &v, 4); }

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
static char map_name[64] = "Field";
int hos_oot_current_map(char *out, size_t cap) { snprintf(out, cap, "%s", map_name); return 1; }
static int playing, warp_event, offers_read;
int hos_oot_coop_playing(void) { return playing; }
int hos_oot_coop_warp_event(Ctx *c) { (void)c; return warp_event; }
static int place_calls, place_result = 1, place_moves = 1, local_safe = 1, local_loading, local_travelling, local_child;   /* place_moves: 0 the game keeps Link where he was, 1 puts him there, 2 puts him 5 m off */
static float place_pos[3];
int hos_oot_coop_warp_local(Ctx *c, uint64_t actor, uint64_t components, OotCoopWarpLocal *out) {
    (void)c, (void)actor, (void)components;
    memset(out, 0, sizeof *out);
    out->safe = local_safe, out->loading = local_loading, out->event = warp_event, out->travelling = local_travelling, out->child = local_child;
    return 1;
}
int hos_oot_coop_warp_place(Ctx *c, uint64_t components, const float pos[3]) {
    (void)c, (void)components;
    place_calls++;
    memcpy(place_pos, pos, sizeof place_pos);
    if (place_result && place_moves)
        for (int i = 0; i < 3; i++) {
            const float at = pos[i] + (i == 0 && place_moves == 2 ? 5.0f : 0.0f);
            uint32_t u;
            memcpy(&u, &at, 4);
            put(ACTOR + 0x31c + 4u * (unsigned)i, u, 4);
        }
    return place_result;
}
static int travel_calls, travel_dest = -1, travel_result = 1, dest_value = -1, dest_child;   /* dest_value: the destination the own map ("Field") has for the age dest_child, -1 none */
int hos_oot_coop_warp_destination(const char *map, int child) { return !strcmp(map, "Field") && child == dest_child ? dest_value : -1; }
int hos_oot_coop_warp_travel(Ctx *c, uint64_t actor, int destination) { (void)c, (void)actor; travel_calls++, travel_dest = destination; return travel_result; }
static uint32_t shown;
uint32_t hos_oot_coop_shown(void) { return shown; }
static int hud_calls, hud_nulls, hud_have;   /* the HUD's hand-over (host/oot_coop_downed_hud.c, tests/test_oot_coop_downed_hud.py): every call, those with NULL, and the last numbers */
static OotCoopDownedHudIn hud_last;
void oot_coop_downed_hud_publish(const OotCoopDownedHudIn *in) {
    hud_calls++;
    if (in) hud_last = *in, hud_have = 1;
    else hud_nulls++, hud_have = 0, memset(&hud_last, 0, sizeof hud_last);
}
static CoopView view;
void coop_view_get(CoopView *out) { *out = view; }
static CoopOffer offer;
int hos_oot_coop_offer(CoopOffer *out) { offers_read++; *out = offer; return offer.token != 0; }
static CoopGameplay owner;
static CoopGameplayContext context;
static int owner_busy, dispatch_busy, ticket_fails, dispatches, tickets_asked;
int hos_oot_coop_gameplay_register(const CoopGameplayWriter *w) { return coop_gameplay_register(&owner, w); }
int hos_oot_coop_gameplay_ticket(unsigned slot, unsigned member, CoopGameplayTicket *t) {
    tickets_asked++;
    if (ticket_fails || owner_busy) return 0;
    return coop_gameplay_ticket(&owner, slot, member, member ? context.accepted_session[member] : context.room_session, t);
}
int hos_oot_coop_gameplay_dispatch(const CoopGameplayTicket *t, const void *p, size_t n, void *g) {
    dispatches++;
    return owner_busy || dispatch_busy ? -1 : coop_gameplay_dispatch(&owner, t, p, n, g);
}
typedef struct { int to; uint8_t kind; uint8_t bytes[COOP_MAX_MESSAGE]; size_t n; } Sent;
static Sent sent[512];
static int n_sent;
int coop_send_to(int member, uint8_t kind, const void *bytes, size_t n) {
    if (n_sent < 512) { Sent *s = &sent[n_sent++]; s->to = member, s->kind = kind, s->n = n; memcpy(s->bytes, bytes, n); }
    return 1;
}
static CoopMsgFn handler;
static uint8_t handler_kind;
int coop_on_message(uint8_t kind, CoopMsgFn fn, void *user) { (void)user; handler = fn, handler_kind = kind; return 1; }
/* the hits layer's second reason to ask the policy */
static int guard_bound = 1, guard_state, guard_calls;
int hos_oot_hits_guard_on(int on) { guard_calls++; guard_state = on && guard_bound; return guard_bound; }
/* the presence layer: what each member last said (area and flags, age) and where its pose is */
static struct { int have; char area[COOP_POS_TEXT + 1]; uint8_t flags; uint64_t age; } pl[COOP_MAX_MEMBERS + 1];
static struct { int have; CoopPos pose; uint64_t age; } snap[COOP_MAX_MEMBERS + 1];
int hos_oot_coop_players_last(int id, char area[COOP_POS_TEXT + 1], uint8_t *flags, uint64_t *age_ms) {
    if (id < 1 || id > COOP_MAX_MEMBERS || !pl[id].have) return 0;
    if (area) memcpy(area, pl[id].area, COOP_POS_TEXT + 1);
    if (flags) *flags = pl[id].flags;
    if (age_ms) *age_ms = pl[id].age;
    return 1;
}
int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age_ms) {
    if (id < 1 || id > COOP_MAX_MEMBERS || !snap[id].have) return 0;
    *out = snap[id].pose;
    if (age_ms) *age_ms = snap[id].age;
    return 1;
}

@@DOWNED@@

/* ---- the harness */
static void publish(void) { coop_gameplay_publish(&owner, &context); }
static void member_here(int id, float x) {
    pl[id].have = 1, snprintf(pl[id].area, sizeof pl[id].area, "Field"), pl[id].flags = COOP_POS_IN_WORLD | COOP_POS_LOADED, pl[id].age = 100;
    snap[id].have = 1, snap[id].age = 100;
    memset(&snap[id].pose, 0, sizeof snap[id].pose);
    snap[id].pose.flags = COOP_POS_IN_WORLD, snap[id].pose.pos[0] = x;
    snprintf(snap[id].pose.area, sizeof snap[id].pose.area, "Field");
}
static void reset(void) {
    memset(&D, 0, sizeof D);
    memset(&owner, 0, sizeof owner); memset(&context, 0, sizeof context); memset(&view, 0, sizeof view); memset(&offer, 0, sizeof offer);
    memset(sent, 0, sizeof sent); memset(log_text, 0, sizeof log_text); memset(pl, 0, sizeof pl); memset(snap, 0, sizeof snap);
    n_sent = 0; handler = NULL; handler_kind = 0;
    readable = 1; build_id = good_id;
    try_calls = 0;
    owner_busy = dispatch_busy = ticket_fails = lock_fail = dispatches = warp_event = offers_read = tickets_asked = 0;
    place_calls = 0, place_result = place_moves = local_safe = 1, local_loading = local_travelling = local_child = 0;
    travel_calls = 0, travel_dest = -1, travel_result = 1, dest_value = -1, dest_child = 0;
    guard_bound = 1, guard_state = guard_calls = 0;
    reads = stores = 0;
    hud_calls = hud_nulls = hud_have = 0, memset(&hud_last, 0, sizeof hud_last);
    unsetenv("HOS_COOP_TEST_DOWN"); unsetenv("HOS_COOP_TEST_HOLD"); unsetenv("HOS_COOP_TRACE");
    snprintf(map_name, sizeof map_name, "Field");
    memset(actor_mem, 0, sizeof actor_mem); memset(parts_mem, 0, sizeof parts_mem); memset(life_mem, 0, sizeof life_mem);
    memset(value_mem, 0, sizeof value_mem); memset(top_mem, 0, sizeof top_mem);
    put(ACTOR + 0x270, PARTS, 8), put(PARTS + 0x2b8, LIFE, 8), put(LIFE + 0x18, ACTOR, 8);
    put(LIFE + 0x1c10, VALUE, 8), put(LIFE + 0x1c18, TOP, 8);
    put(CELL, 12, 4), put(TOP + 8, 12, 4);
    { const float x = 100.0f; uint32_t u; memcpy(&u, &x, 4); put(ACTOR + 0x31c, u, 4); }   /* Link stands at x = 100 */
    now_ms += 100000;
    view.state = COOP_JOINED, view.self = 1, view.n = 3, view.session = 101;
    for (int i = 0; i < 3; i++) {
        view.member[i].id = (uint8_t)(i + 1), view.member[i].session = 101u + 101u * (unsigned)i;
        snprintf(view.member[i].name, sizeof view.member[i].name, "Friend%d", i + 1);
    }
    shown = 1u << 2;
    member_here(2, 101.0f);
    offer.token = 12, offer.accepted = 1, offer.n = 2;
    coop_rules_default(&offer.rules);
    assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED, 1));
    assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED_BLEED, 10));
    assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED_SPECTATE, 1));
    offer.rules.epoch = 1;
    context.version = COOP_GAMEPLAY_VERSION, context.size = sizeof context;
    context.capabilities = COOP_GAMEPLAY_DURABLE, context.offer = 12, context.rules_epoch = 1, context.terms = 7;
    context.room_session = 101, context.save_generation = 1, context.area_generation = 1;
    context.accepted_session[2] = 202, context.accepted_session[3] = 303;
    publish();
    playing = 1;
}
static void frame(unsigned ms) {
    now_ms += ms;
    Ctx c = {{0}};
    hos_oot_coop_downed_update(&c, ACTOR);
}
static void run(unsigned ms) { for (unsigned done = 0; done < ms; done += 17) frame(17); }
static int life(void) { return (int)get(CELL, 4); }
static void set_life(int v) { put(CELL, (uint64_t)v, 4); }
static void start(void) { hos_oot_coop_downed_start(); }
/* a loss of `to` from `before` on Link's own cell, as the hits layer would ask */
static OotCoopLifeChange loss(uint32_t before, uint32_t to) { OotCoopLifeChange ch = {0}; ch.cell = CELL, ch.before = before, ch.requested = to; return ch; }
/* the game's Life step: the policy answers, the game writes what is answered */
static void game_hit(uint32_t damage) {
    const uint32_t before = (uint32_t)life();
    OotCoopLifeChange ch = loss(before, damage >= before ? 0 : before - damage);
    uint32_t a;
    set_life(hos_oot_coop_downed_life(&ch, &a) ? (int)a : (int)ch.requested);
}
static void say(int from, const uint8_t *bytes, size_t n) { assert(handler); handler(from, bytes, n, NULL); }
static void member_down(int id, int left_tenths) {
    CoopDownedStatus s = {0, COOP_DOWNED_STATE_DOWNED, (uint16_t)left_tenths, 0, 0};
    uint8_t b[8];
    const size_t n = coop_downed_pack_status(b, sizeof b, &s);
    assert(n);
    say(id, b, n);
}
static void member_holds(int id, int target, int holding) {
    CoopDownedRevive r = {0, (uint8_t)target, holding};
    uint8_t b[8];
    const size_t n = coop_downed_pack_revive(b, sizeof b, &r);
    assert(n);
    say(id, b, n);
}
static int says(const char *word) { return strstr(log_text, word) != NULL; }
static int sent_kind_to(int to, int from_index, int type) {
    int count = 0;
    for (int i = from_index; i < n_sent; i++) count += sent[i].to == to && sent[i].kind == 23 && sent[i].bytes[0] == type;
    return count;
}
static void ready(void) { reset(); start(); run(1000); }

int main(void) {
    /* the build: the writer is registered once, durable, with one payload size, and the handler of kind 23 */
    reset();
    build_id = "00000000000000000000000000000000000000ff";
    start();
    assert(!D.on && !owner.writer[COOP_GAMEPLAY_DOWNED].write && !handler && says("not the build"));
    build_id = good_id;
    start();
    assert(D.on && owner.writer[COOP_GAMEPLAY_DOWNED].write == downed_write && owner.writer[COOP_GAMEPLAY_DOWNED].capability == COOP_GAMEPLAY_DURABLE);
    assert(owner.writer[COOP_GAMEPLAY_DOWNED].payload_size == sizeof(DownedWrite) && handler == on_downed && handler_kind == COOP_K_DOWNED && handler_kind == 23);
    for (int s = 0; s < COOP_GAMEPLAY_WRITERS; s++)
        assert(s == COOP_GAMEPLAY_DOWNED || !owner.writer[s].write);   /* no other slot is taken */
    log_text[0] = 0;
    start();                                                           /* twice is once: it asks nothing of the owner and says nothing */
    assert(D.on && !log_text[0]);
    reset();
    start();
    owner.writer[COOP_GAMEPLAY_DOWNED].write = NULL;                   /* the slot taken by another layer */
    memset(&D, 0, sizeof D);
    {
        CoopGameplayWriter other = {COOP_GAMEPLAY_VERSION, sizeof other, COOP_GAMEPLAY_DOWNED, COOP_GAMEPLAY_DURABLE, 1, downed_write};
        assert(hos_oot_coop_gameplay_register(&other));
        handler = NULL;
        log_text[0] = 0;
        start();
        assert(!D.on && !handler && says("another writer"));
    }

    /* off: no save played, nothing is read, no offer, nothing said */
    reset();
    start();
    playing = 0;
    reads = 0;
    run(2000);
    assert(!reads && !offers_read && !n_sent && !stores && !guard_calls && !try_calls);   /* (not even the update's lock is tried) */
    D.on = 0;                                                          /* the layer never started */
    playing = 1;
    run(2000);
    assert(!reads && !offers_read && !n_sent);
    D.on = 1;

    /* the rule: absent and 0 are off, 1 is on */
    for (int value = -1; value <= 1; value++) {
        reset();
        start();
        if (value >= 0) assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED, value));
        else memset(&offer.rules.features, 0, sizeof offer.rules.features);   /* omitted */
        run(2000);
        assert(D.consent == (value == 1));
        if (value != 1) assert(!n_sent && !D.live && !guard_state && !D.cell && coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_OFF);
        else assert(D.live && guard_state && D.cell == CELL);
    }
    /* the room accepted, the owner's durable capability, a number of our own in the room */
    reset();
    start();
    offer.accepted = 0;
    run(2000);
    assert(!D.consent && !D.live);
    reset();
    start();
    context.capabilities = COOP_GAMEPLAY_TEMPORARY | COOP_GAMEPLAY_PRESENTATION;   /* (Go to friend's capability, and bodies: not the durable one) */
    publish();
    run(2000);
    assert(!D.consent && !D.live && !guard_state);                     /* the temporary capability is not the durable one */
    reset();
    start();
    view.state = COOP_OFF;
    run(2000);
    assert(!D.consent && !D.live);                                     /* not joined: no number of ours */
    reset();
    start();
    offer.token = 0;
    run(2000);
    assert(!D.consent);                                                /* no offer at all */

    /* a busy owner is not a revocation: the layer drops only after a second of refusals */
    ready();
    assert(D.consent && D.live);
    ticket_fails = 1;
    run(700);
    assert(D.consent && D.live);
    run(1500);
    assert(!D.consent && !D.live && !guard_state && says("down but not out is off"));
    ticket_fails = 0;
    run(1000);
    assert(D.consent && D.live && guard_state);

    /* on: Link's life cell, the guard, the pad */
    /* the update waits when its lock is busy; a Link that cannot be read for ten seconds is nothing that dies */
    ready();
    const int busy_mark = n_sent;
    offers_read = 0, lock_fail = 1;
    run(1000);
    assert(!offers_read && n_sent == busy_mark);
    lock_fail = 0;
    ready();
    readable = 0;
    run(10000);
    readable = 1;
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP && !stores);
    ready();
    assert(D.cell == CELL && D.live && guard_state && D.guard_bound);
    assert(offers_read >= 1 && offers_read <= 6);                      /* the offer is read at most four times a second */
    assert(coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_LAST_STAND);       /* a friend stands */
    {
        uint32_t a = 77;
        OotCoopLifeChange ch = loss(12, 5);
        assert(hos_oot_coop_downed_life(&ch, &a) && a == 5);           /* a hit that does not kill is as the game wanted */
        ch = loss(12, 12), a = 77;
        assert(!hos_oot_coop_downed_life(&ch, &a) && a == 77);         /* no loss: not its */
        ch = loss(12, 20), a = 77;
        assert(!hos_oot_coop_downed_life(&ch, &a));                    /* a heal: not its */
        ch = loss(0, 0), a = 77;
        assert(!hos_oot_coop_downed_life(&ch, &a));                    /* a life that is over is not held up */
        ch = loss(12, 0), ch.cell = CELL + 0x100, a = 77;
        assert(!hos_oot_coop_downed_life(&ch, &a));                    /* another Life component */
        ch = loss(12, 0), ch.cell = 0, a = 77;
        assert(!hos_oot_coop_downed_life(&ch, &a));                    /* no cell */
        ch = loss(12, 0), a = 77;
        assert(hos_oot_coop_downed_life(&ch, &a) && a == 1);           /* a lethal loss leaves a quarter heart */
        ch = loss(12, 0), a = 77;
        assert(hos_oot_coop_downed_life(&ch, &a) && a == 12);          /* and a second in the same frame takes nothing */
    }
    ready();
    {
        uint32_t a = 77;
        OotCoopLifeChange ch = loss(12, 0);
        ch.requested = (uint32_t)-4;
        assert(hos_oot_coop_downed_life(&ch, &a) && a == 1);           /* a request below 0 is as lethal as 0 */
    }
    ready();
    game_hit(30);
    assert(life() == 1);
    run(200);
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_DOWNED && says("now down"));
    assert(sent_kind_to(2, 0, COOP_DOWNED_MSG_STATUS) >= 1 && sent_kind_to(3, 0, COOP_DOWNED_MSG_STATUS) == 0);
    game_hit(5);
    assert(life() == 1);                                               /* a downed Link loses nothing */
    {
        uint64_t buttons = COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS;
        int32_t stick[4] = {30000, -30000, 100, 200};
        hos_oot_coop_downed_pad(&buttons, stick);
        assert(!(buttons & COOP_DOWNED_PAD_A) && (buttons & COOP_DOWNED_PAD_PLUS) && stick[0] == 9000 && stick[1] == -9000 && stick[2] == 100 && stick[3] == 200);
        assert(__atomic_load_n(&D.raw_a, __ATOMIC_RELAXED) == 1);      /* A as the player holds it is kept */
    }
    for (const Sent *s = sent; s < sent + n_sent; s++) assert(s->kind == 23 && s->to == 2 && s->n >= 2);   /* only to the member shown, only of kind 23 */

    /* off: the pad is the player's own, and A is not even noted */
    reset();
    start();
    {
        uint64_t buttons = COOP_DOWNED_PAD_A;
        int32_t stick[4] = {30000, 30000, 1, 2};
        __atomic_store_n(&D.pad_mode, (int)COOP_DOWNED_PADMODE_DOWNED, __ATOMIC_RELAXED);
        hos_oot_coop_downed_pad(&buttons, stick);
        assert(buttons == COOP_DOWNED_PAD_A && stick[0] == 30000 && !D.raw_a);
    }

    /* a revive: the member holds A beside the downed player for three seconds; the life is written once, through the owner, with the rule's hearts */
    ready();
    game_hit(30);
    run(200);
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_DOWNED);
    dispatches = 0;
    for (int i = 0; i < 100 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) {
        member_holds(2, 1, 1);
        run(50);
    }
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP && life() == 12 && dispatches >= 1 && says("life written: 12"));
    assert(stores == 1);
    game_hit(30);
    assert(life() == 12);                                              /* the mercy: nothing is taken for two seconds */
    /* the maximum cell: used only when it reads like quarter hearts */
    for (int mode = 0; mode < 3; mode++) {
        reset();
        start();
        assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED_HEARTS, 20));
        put(TOP + 8, mode == 0 ? 12 : mode == 1 ? 8 : 14, 4);        /* 12 is capped at the maximum; 8 (two hearts) is below any Link's and 14 is not a multiple of 4: not quarter hearts */
        run(1000);
        game_hit(30);
        run(200);
        for (int i = 0; i < 100 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) {
            member_holds(2, 1, 1);
            run(50);
        }
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP && life() == (mode == 0 ? 12 : 20));
    }
    /* a busy owner: the same write comes again; an old one is dropped */
    ready();
    game_hit(30);
    run(200);
    dispatch_busy = 1;
    for (int i = 0; i < 70 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) {
        member_holds(2, 1, 1);
        run(50);
    }
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP && life() == 1 && D.pending);   /* up in the machine, the write waits */
    run(1000);
    assert(life() == 1 && D.pending);
    dispatch_busy = 0;
    run(100);
    assert(life() == 12 && !D.pending && stores == 1);
    ready();
    game_hit(30);
    run(200);
    dispatch_busy = 1;
    for (int i = 0; i < 100 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) {
        member_holds(2, 1, 1);
        run(50);
    }
    run(3500);
    assert(life() == 1 && !D.pending && says("not taken for 3000 ms"));
    dispatch_busy = 0;

    /* the write itself: only a game being played, only the cell that is still Link's */
    ready();
    {
        Ctx c = {{0}};
        DownedGame g = {&c, ACTOR};
        DownedWrite w = {CELL, 9, DW_LIFE, {0}, 0};
        assert(downed_write(&g, &w) == 1 && life() == 9);
        w.cell = CELL + 4;
        assert(downed_write(&g, &w) == 0 && life() == 9);
        w.cell = CELL;
        playing = 0;
        assert(downed_write(&g, &w) == 0);
        playing = 1;
        readable = 0;
        assert(downed_write(&g, &w) == 0);
        readable = 1;
        put(LIFE + 0x18, ACTOR + 8, 8);
        assert(downed_write(&g, &w) == 0);                             /* the Life component is not this actor's */
        put(LIFE + 0x18, ACTOR, 8);
        assert(downed_write(NULL, &w) == 0 && downed_write(&g, &w) == 1);
    }

    /* a member's message: only through that member's current ticket, only while the layer is live */
    ready();
    {
        CoopDownedStatus s = {0, COOP_DOWNED_STATE_DOWNED, 450, 0, 0};
        uint8_t b[8];
        const size_t n = coop_downed_pack_status(b, sizeof b, &s);
        context.accepted_session[3] = 0;
        publish();
        say(3, b, n);                                                  /* a member this player did not accept in the room's session */
        say(2, b, n);
        assert(coop_downed_roster_state_of(&D.room.roster, 3) == COOP_DOWNED_STATE_UP && coop_downed_roster_state_of(&D.room.roster, 2) == COOP_DOWNED_STATE_DOWNED);
        say(0, b, n), say(9, b, n);
        memset(&D.room.roster, 0, sizeof D.room.roster);
        D.live = 0;
        say(2, b, n);
        assert(coop_downed_roster_state_of(&D.room.roster, 2) == COOP_DOWNED_STATE_UP);
        D.live = 1;
        ticket_fails = 1;
        say(2, b, n);
        assert(coop_downed_roster_state_of(&D.room.roster, 2) == COOP_DOWNED_STATE_UP);
        ticket_fails = 0;
    }

    /* the others as the presence layer shows them: who stands for the guard */
    for (int mode = 0; mode < 6; mode++) {
        ready();
        pl[2].age = 100;
        const char *what = "";
        int expect = 1;
        switch (mode) {
        case 0: what = "in a map"; break;
        case 1: pl[2].have = 0, what = "not heard", expect = 0; break;
        case 2: pl[2].age = 6000, what = "heard long ago", expect = 0; break;
        case 3: pl[2].flags = COOP_POS_LOADED, what = "loading", expect = 1; break;
        case 4: pl[2].flags = 0, what = "on the title screen", expect = 0; break;
        case 5: shown = 0, what = "not accepted", expect = 0; break;
        }
        run(500);
        assert((coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_LAST_STAND) == expect);
        (void)what;
    }
    ready();
    pl[2].flags = COOP_POS_LOADED;                                      /* loading, for two minutes: a door; for much longer: stuck */
    run(100000);
    assert(coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_LAST_STAND);
    run(40000);
    assert(coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_OFF);
    pl[2].flags = COOP_POS_IN_WORLD | COOP_POS_LOADED;
    run(500);
    assert(coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_LAST_STAND && !D.loading_since[2]);
    /* a member whose pose cannot be read has no place: nothing is held for it, until its pose is read */
    reset();
    setenv("HOS_COOP_TEST_HOLD", "1", 1);
    start();
    run(1000);
    snap[2].have = 0;
    run(2000);                                                           /* (a place read a moment ago is kept for 1.5 s) */
    member_down(2, 450);
    {
        const int from = n_sent;
        run(1000);
        assert(sent_kind_to(2, from, COOP_DOWNED_MSG_REVIVE) == 0);
        snap[2].have = 1;
        run(500);
        assert(sent_kind_to(2, from, COOP_DOWNED_MSG_REVIVE) >= 1);
    }
    for (int mode = 0; mode < 3; mode++) {   /* a pose heard long ago, one that says its Link is in no map, or one that shares no precise position, is no place */
        reset();
        setenv("HOS_COOP_TEST_HOLD", "1", 1);
        start();
        run(1000);
        if (mode == 0) snap[2].age = 6000;
        else if (mode == 1) snap[2].pose.flags = 0;
        else snap[2].pose.flags |= COOP_POS_SLOW;
        run(2000);
        member_down(2, 450);
        const int from = n_sent;
        run(1000);
        assert(sent_kind_to(2, from, COOP_DOWNED_MSG_REVIVE) == 0);
    }
    /* a snapshot that fails for a moment (the presence layer's lock is tried, never waited for) does not let go of a hold: the place is kept for 1.5 s, then gone */
    reset();
    setenv("HOS_COOP_TEST_HOLD", "1", 1);
    start();
    run(1000);
    member_down(2, 450);
    run(500);
    assert(D.last_holding);
    snap[2].have = 0;
    {
        const int from = n_sent;
        run(1000);
        assert(sent_kind_to(2, from, COOP_DOWNED_MSG_REVIVE) >= 3 && D.last_holding);
        run(1500);
        assert(!D.last_holding);
    }
    /* a friend loading into another map is no place, whatever was read a moment ago */
    reset();
    setenv("HOS_COOP_TEST_HOLD", "1", 1);
    start();
    run(1000);
    member_down(2, 450);
    run(500);
    assert(D.last_holding);
    pl[2].flags = COOP_POS_LOADED;
    snap[2].have = 0;
    run(500);
    assert(!D.last_holding);

    /* who gets what: statuses go to every member shown, never to ourselves, a revive to the target only */
    reset();
    start();
    shown = 1u << 1 | 1u << 2 | 1u << 3;                                  /* (our own number among them: nothing is sent to ourselves) */
    member_here(3, 40.0f);
    run(1000);
    game_hit(30);
    run(300);
    assert(sent_kind_to(2, 0, COOP_DOWNED_MSG_STATUS) >= 1 && sent_kind_to(3, 0, COOP_DOWNED_MSG_STATUS) >= 1 && sent_kind_to(1, 0, COOP_DOWNED_MSG_STATUS) == 0);
    assert(sent_kind_to(0, 0, COOP_DOWNED_MSG_STATUS) == 0);
    /* a member leaves: what it said is forgotten; one who joins is told again */
    member_down(3, 450);
    assert(coop_downed_roster_state_of(&D.room.roster, 3) == COOP_DOWNED_STATE_DOWNED);
    shown = 1u << 2;
    run(100);
    assert(coop_downed_roster_state_of(&D.room.roster, 3) == COOP_DOWNED_STATE_UP);
    const int before = n_sent;
    run(1000);
    const int quiet = sent_kind_to(2, before, COOP_DOWNED_MSG_STATUS);
    shown = 1u << 2 | 1u << 3;
    const int mark = n_sent;
    run(100);
    assert(sent_kind_to(2, mark, COOP_DOWNED_MSG_STATUS) >= 1 && quiet <= 3);

    /* a member lying beside us: we hold A (the test switch counts it as held) and the revive goes to it alone */
    reset();
    setenv("HOS_COOP_TEST_HOLD", "1", 1);
    start();
    assert(D.test_hold && says("HOS_COOP_TEST_HOLD"));
    shown = 1u << 2 | 1u << 3;
    member_here(3, 40.0f);
    run(1000);
    member_down(2, 450);
    {
        const int from = n_sent;
        run(1000);
        assert(sent_kind_to(2, from, COOP_DOWNED_MSG_REVIVE) >= 3 && sent_kind_to(3, from, COOP_DOWNED_MSG_REVIVE) == 0 && sent_kind_to(0, from, COOP_DOWNED_MSG_REVIVE) == 0);
        uint64_t buttons = COOP_DOWNED_PAD_A | COOP_DOWNED_PAD_PLUS;
        int32_t stick[4] = {1, 2, 3, 4};
        hos_oot_coop_downed_pad(&buttons, stick);
        assert(!(buttons & COOP_DOWNED_PAD_A) && (buttons & COOP_DOWNED_PAD_PLUS));   /* beside a downed member A is the revive's: the game does not get it */
        warp_event = 1;                                                /* an event has control: nothing is held */
        run(500);
        assert(!D.last_holding);
        warp_event = 0;
    }
    /* without the switch, the player's own A is the hold */
    reset();
    start();
    run(1000);
    member_down(2, 450);
    {
        const int from = n_sent;
        run(1000);
        assert(sent_kind_to(2, from, COOP_DOWNED_MSG_REVIVE) == 0);
        uint64_t buttons = COOP_DOWNED_PAD_A;
        int32_t stick[4] = {0};
        hos_oot_coop_downed_pad(&buttons, stick);
        run(300);
        const int from2 = n_sent;
        run(1000);
        assert(sent_kind_to(2, from2, COOP_DOWNED_MSG_REVIVE) >= 3);
        buttons = 0;
        hos_oot_coop_downed_pad(&buttons, stick);
        run(300);
        const int from3 = n_sent;
        run(1000);
        assert(sent_kind_to(2, from3, COOP_DOWNED_MSG_REVIVE) <= 1 && !D.last_holding);   /* let go: told once more, then nothing */
    }

    /* the test switch: a lethal hit at Link's n-th update with a friend standing, through the guard; with nobody standing the updates are not counted (a lone game would only die) */
    for (int stands = 1; stands >= 0; stands--) {
        reset();
        setenv("HOS_COOP_TEST_DOWN", "40", 1);
        start();
        assert(D.test_down_at == 40 && says("HOS_COOP_TEST_DOWN is on"));
        if (!stands) pl[2].have = 0;
        run(500);
        assert(life() == 12);                                          /* update 29 or so: not yet */
        run(stands ? 1000 : 3000);
        if (stands) {
            assert(life() == 1 && says("HOS_COOP_TEST_DOWN: a lethal hit"));
            assert(D.test_down_at == 0);                               /* once */
            run(300);
            assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_DOWNED);
        } else {
            assert(life() == 12 && D.test_down_at == 40 && D.test_down_updates == 0 && !says("HOS_COOP_TEST_DOWN: a lethal hit"));
            pl[2].have = 1;                                            /* the friend comes: the count starts */
            run(2500);
            assert(life() == 1 && D.test_down_at == 0);
        }
    }

    /* the rule goes off while down: the layer puts itself away */
    ready();
    game_hit(30);
    run(300);
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_DOWNED);
    assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED, 0));
    run(2000);
    assert(!D.live && !D.consent && !guard_state && !D.cell && !D.active && D.pad_mode == COOP_DOWNED_PADMODE_GAME);
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP && coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_OFF);
    {
        uint32_t a;
        OotCoopLifeChange ch = loss(12, 0);
        assert(!hos_oot_coop_downed_life(&ch, &a));
    }
    {
        uint64_t buttons = COOP_DOWNED_PAD_A;
        int32_t stick[4] = {30000, 0, 0, 0};
        hos_oot_coop_downed_pad(&buttons, stick);
        assert(buttons == COOP_DOWNED_PAD_A && stick[0] == 30000);
    }

    /* the HUD's numbers: every update of a live layer hands the screen this player's own state, the bleed-out time, the helper and the ring, whom he watches, whom he stands beside and that
       member's ring (only when it is his own help), and the members' names by number; a layer that is off hands NULL; a Link that is not read is not live */
    ready();
    {
        const int before = hud_calls;
        run(170);                                                        /* ten updates */
        assert(hud_calls == before + 10 && hud_nulls == 0 && hud_have && hud_last.live == 1 && hud_last.state == COOP_DOWNED_STATE_UP);
        assert(!hud_last.reviver && !hud_last.watching && !hud_last.revive_target && !hud_last.progress && !hud_last.target_progress);
        assert(!strcmp(hud_last.names[1], "Friend1") && !strcmp(hud_last.names[2], "Friend2") && !strcmp(hud_last.names[3], "Friend3") && !hud_last.names[4][0] && !hud_last.names[0][0]);
        snprintf(view.member[1].name, sizeof view.member[1].name, "Renamed");
        run(400);
        assert(!strcmp(hud_last.names[2], "Renamed"));                   /* the names are read again with the consent */
        view.member[1].id = 3, view.member[2].id = 8;                    /* numbers that are not the order: each name stands at its number (8 is the last member), and the old ones are forgotten */
        snprintf(view.member[2].name, sizeof view.member[2].name, "Eighth");
        run(400);
        assert(!strcmp(hud_last.names[1], "Friend1") && !strcmp(hud_last.names[3], "Renamed") && !strcmp(hud_last.names[8], "Eighth") && !hud_last.names[2][0]);
        view.n = 2;                                                      /* a member who left is not a name */
        run(400);
        assert(!strcmp(hud_last.names[1], "Friend1") && !strcmp(hud_last.names[3], "Renamed") && !hud_last.names[8][0]);
        view.n = 3, view.member[2].id = 9;                               /* a number that is no member is dropped, not written past the table */
        run(400);
        assert(!strcmp(hud_last.names[1], "Friend1") && !strcmp(hud_last.names[3], "Renamed") && !hud_last.names[8][0]);
        view.member[2].id = 0;
        run(400);
        assert(!strcmp(hud_last.names[1], "Friend1") && !hud_last.names[0][0]);
        memset(view.member[0].name, 'W', sizeof view.member[0].name - 1);   /* the longest name the room allows is carried whole, with its end */
        view.member[0].name[sizeof view.member[0].name - 1] = 0;
        run(400);
        assert(strlen(hud_last.names[1]) == sizeof view.member[0].name - 1 && hud_last.names[1][sizeof hud_last.names[1] - 1] == 0);
    }
    ready();                                                             /* down: the time left, the helper and the ring */
    game_hit(30);
    run(300);
    assert(hud_last.live == 1 && hud_last.state == COOP_DOWNED_STATE_DOWNED && hud_last.left_us > 9000000 && hud_last.left_us <= 10000000);
    assert(!hud_last.reviver && !hud_last.progress && !hud_last.revive_target);
    for (int i = 0; i < 30; i++) {
        member_holds(2, 1, 1);
        run(50);
    }
    assert(hud_last.state == COOP_DOWNED_STATE_DOWNED && hud_last.reviver == 2 && hud_last.progress >= 90 && hud_last.progress <= 170);   /* half-way through a three seconds' hold */
    assert(hud_last.left_us > 0 && !hud_last.watching);
    for (int i = 0; i < 100 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) {
        member_holds(2, 1, 1);
        run(50);
    }
    run(100);
    assert(hud_last.state == COOP_DOWNED_STATE_UP && !hud_last.reviver && !hud_last.progress);
    ready();                                                             /* watching: whom */
    game_hit(30);
    run(11500);
    assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_SPECTATING);
    assert(hud_last.live == 1 && hud_last.state == COOP_DOWNED_STATE_SPECTATING && hud_last.watching == 2 && !hud_last.reviver && !hud_last.revive_target);
    ready();                                                             /* up beside a downed member: his number and his ring, only while the ring is this player's */
    member_down(2, 450);
    run(1000);
    assert(hud_last.state == COOP_DOWNED_STATE_UP && hud_last.revive_target == 2 && hud_last.target_progress == 0);
    {
        CoopDownedStatus s = {0, COOP_DOWNED_STATE_DOWNED, 400, 1, 200};   /* member 2 is down and this player (member 1) is reviving it: the ring as it says */
        uint8_t b[8];
        say(2, b, coop_downed_pack_status(b, sizeof b, &s));
        run(100);
        assert(hud_last.revive_target == 2 && hud_last.target_progress == 200);
        s.reviver = 3;                                                 /* someone else is helping it: that ring is not ours */
        say(2, b, coop_downed_pack_status(b, sizeof b, &s));
        run(100);
        assert(hud_last.revive_target == 2 && hud_last.target_progress == 0);
    }
    ready();                                                             /* a Link that is not read: the screen shows nothing of it, and comes back */
    readable = 0;
    run(300);
    assert(hud_have && hud_last.live == 0);
    readable = 1;
    run(300);
    assert(hud_have && hud_last.live == 1);
    ready();                                                             /* the rule goes off: NULL on every update from then on, whatever the state was */
    game_hit(30);
    run(300);
    assert(hud_last.state == COOP_DOWNED_STATE_DOWNED && hud_nulls == 0);
    assert(coop_feature_set(&offer.rules, COOP_RULE_DOWNED, 0));
    run(2000);
    {
        const int nulls = hud_nulls, calls = hud_calls;
        run(170);
        assert(!hud_have && hud_nulls == nulls + 10 && hud_calls == calls + 10);
    }

    /* the Life policy is not bound: no guard, the rest runs, and it says so */
    reset();
    guard_bound = 0;
    start();
    run(1000);
    assert(D.live && !D.guard_bound && says("not bound") && coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_OFF);
    /* a Link that cannot be read (a chain that is not Link's): nothing is read twice, nothing is written, and no guard stands */
    reset();
    start();
    put(LIFE + 0x18, ACTOR + 8, 8);
    run(1000);
    assert(!D.cell && D.consent && coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_OFF);
    assert(n_sent == 0);                                               /* no Link to read: not even a threat is told */
    reset();
    start();
    readable = 0;
    run(1000);
    assert(!D.cell);
    {
        uint32_t a = 77;
        OotCoopLifeChange ch = loss(12, 0);
        ch.cell = 0;
        assert(!hos_oot_coop_downed_life(&ch, &a));                    /* no cell known is no cell: no answer */
    }
    readable = 1;
    /* a write that waits for a Link that cannot be read is not tried, and is made when it can */
    ready();
    D.pending = 1, D.pending_life = 5, D.write_since = now_ms;
    dispatches = 0;
    readable = 0;
    run(100);
    assert(dispatches == 0 && D.pending);
    readable = 1;
    run(100);
    assert(life() == 5 && !D.pending);
    /* the policy: not while the layer is off, not for a life that is over, and from the life it is asked about */
    ready();
    {
        uint32_t a = 77;
        OotCoopLifeChange ch = loss(12, 0);
        D.live = 0;
        assert(!hos_oot_coop_downed_life(&ch, &a));
        D.live = 1;
        ch = loss(0, (uint32_t)-4);
        assert(!hos_oot_coop_downed_life(&ch, &a));
        ch = loss(8, 0);
        assert(hos_oot_coop_downed_life(&ch, &a) && a == 1);           /* eight quarter hearts, a lethal loss: one is left */
    }
    /* the Co-op tab's rows: what a member last said of itself, this game's own state, and nothing while the layer is off or the number is nobody's */
    ready();
    {
        uint8_t st = 9;
        uint32_t left = 9;
        assert(!hos_oot_coop_downed_member(2, &st, &left) && st == 0 && left == 0);       /* up */
        member_down(2, 450);
        assert(hos_oot_coop_downed_member(2, &st, &left) && st == COOP_DOWNED_STATE_DOWNED && left == 45);
        run(10500);
        assert(hos_oot_coop_downed_member(2, &st, &left) && st == COOP_DOWNED_STATE_DOWNED && left == 35);   /* the count goes on, rounded up */
        CoopDownedStatus s = {0, COOP_DOWNED_STATE_OUT, 0, 0, 0};
        uint8_t b[8];
        say(2, b, coop_downed_pack_status(b, sizeof b, &s));
        assert(hos_oot_coop_downed_member(2, &st, &left) && st == COOP_DOWNED_STATE_OUT && left == 0);
        s.state = COOP_DOWNED_STATE_SPECTATING;
        say(2, b, coop_downed_pack_status(b, sizeof b, &s));
        assert(hos_oot_coop_downed_member(2, &st, &left) && st == COOP_DOWNED_STATE_SPECTATING && left == 0);
        assert(!hos_oot_coop_downed_member(256 + 2, &st, &left) && st == 0 && left == 0);   /* (a number out of range is no member, not member 2 by a wrapped cast) */
        lock_fail = 1;
        assert(!hos_oot_coop_downed_member(2, &st, &left) && st == 0 && left == 0);       /* the layer's lock is busy: no answer, the row keeps what it showed */
        lock_fail = 0;
        assert(!hos_oot_coop_downed_member(0, &st, &left) && !hos_oot_coop_downed_member(COOP_MAX_MEMBERS + 1, &st, &left) && !hos_oot_coop_downed_member(5, &st, &left));
        D.live = 0;
        assert(!hos_oot_coop_downed_member(2, &st, &left));                                 /* the layer is off */
        D.live = 1;
    }
    ready();
    {
        uint8_t st = 9;
        uint32_t left = 9;
        assert(!hos_oot_coop_downed_member(1, &st, &left));                                 /* this game, up */
        game_hit(30);
        run(1000);
        assert(hos_oot_coop_downed_member(1, &st, &left) && st == COOP_DOWNED_STATE_DOWNED && left >= 8 && left <= 10);   /* the rule's 10 s, a second gone */
        lock_fail = 1;
        assert(hos_oot_coop_downed_member(1, &st, &left) && st == COOP_DOWNED_STATE_DOWNED);   /* its own state needs no lock */
        lock_fail = 0;
        D.last_state = COOP_DOWNED_STATE_SPECTATING;                                          /* (white box: a left time that outlived the down is not shown) */
        D.last_left_us = 5000000;
        assert(hos_oot_coop_downed_member(1, &st, &left) && st == COOP_DOWNED_STATE_SPECTATING && left == 0);
    }

    /* the respawn's move beside a friend: the engine asks once, the adapter puts Link 1.25 m from the friend along its heading in the same map, and the answer comes in a later frame
       (done once Link reads near the place). Variants: 0 done; 1 the game refuses; 2 the game keeps him where he was; 3 the friend is in another map; 4 the owner is busy a second; 5 the owner stays
       busy; 6 not a safe moment; 7 a load; 8 a heading that is not a number; 9 the layer goes off while the placement waits; 10 an event; 11 the game puts him 5 m off */
    for (int variant = 0; variant < 12; variant++) {
        ready();
        place_result = variant != 1, place_moves = variant == 2 || variant == 9 ? 0 : variant == 11 ? 2 : 1, local_safe = variant != 6, local_loading = variant == 7, warp_event = variant == 10;
        snap[2].pose.yaw = variant == 8 ? NAN : 0.5f, snap[2].pose.pos[1] = 0.0f, snap[2].pose.pos[2] = 0.0f;
        if (variant == 3) {
            snprintf(pl[2].area, sizeof pl[2].area, "Cave");
            snprintf(snap[2].pose.area, sizeof snap[2].pose.area, "Cave");
        }
        game_hit(30);
        run(300);
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_DOWNED);
        for (int i = 0; i < 400 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_SPECTATING; i++) run(100);   /* the bleed-out's 10 s */
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_SPECTATING);
        if (variant == 4 || variant == 5) dispatch_busy = 1;
        for (int i = 0; i < 100 && !says("the respawn moves this player beside member 2"); i++) run(100);   /* three quiet seconds */
        assert(says("the respawn moves this player beside member 2"));
        const uint64_t asked = now_ms;
        if (variant == 4) {
            run(1000);
            assert(place_calls == 0 && coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_SPECTATING);
            dispatch_busy = 0;
        }
        if (variant == 9) {
            offer.accepted = 0;
            run(2500);
            assert(!D.consent && D.mv.phase == MV_NONE && D.mv.answer == COOP_DOWNED_MOVED_NONE && place_calls == 1 && !says("failed"));
            continue;
        }
        for (int i = 0; i < 300 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) run(100);
        const uint64_t took = now_ms - asked;
        dispatch_busy = 0;
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP);
        run(300);
        assert(D.mv.phase == MV_NONE && D.mv.answer == COOP_DOWNED_MOVED_NONE);
        const int calls[] = {1, 1, 1, 0, 1, 0, 0, 0, 0, 1, 0, 1};
        assert(place_calls == calls[variant]);
        if (variant == 0 || variant == 4) {
            assert(says("placed beside member 2") && !says("failed"));
            assert(fabsf(place_pos[0] - (101.0f + 1.25f * cosf(0.5f))) < 0.01f && fabsf(place_pos[1] - 0.1f) < 0.01f && fabsf(place_pos[2] + 1.25f * sinf(0.5f)) < 0.01f);
            assert(life() == 12);
            assert(variant == 4 ? took >= 1250 && took < 4000 : took >= 250 && took < 2000);   /* (4: the placement came a second late, and Link is read 250 ms after it) */
        } else {
            assert(says("the move beside member 2 failed") && !says("placed beside"));
            if (variant != 5) assert(life() == 12);                        /* (up where he lies, with the revive's hearts) */
            if (variant == 2 || variant == 11) assert(took >= 2000 && took < 6000);
            else if (variant == 5) assert(took >= 3000 && took < 9000);
            else assert(took < 1500);
        }
    }
    /* the same move, below the engine: a number that is no member, a member never read or read long ago, and the writer's own checks */
    ready();
    {
        CoopDownedRoomIn in;
        memset(&in, 0, sizeof in);
        snprintf(in.scene, sizeof in.scene, "Field");
        move_start(&in, 0, now_ms);
        assert(D.mv.answer == COOP_DOWNED_MOVED_FAILED && says("not a member") && D.mv.phase == MV_NONE);
        D.mv.answer = COOP_DOWNED_MOVED_NONE;
        log_text[0] = 0;
        move_start(&in, COOP_MAX_MEMBERS + 1, now_ms);
        assert(D.mv.answer == COOP_DOWNED_MOVED_FAILED && D.mv.phase == MV_NONE && says("not a member"));
        D.mv.answer = COOP_DOWNED_MOVED_NONE;
        log_text[0] = 0;
        move_start(&in, 3, 100);                                           /* never read, early in the session: still no place */
        assert(D.mv.answer == COOP_DOWNED_MOVED_FAILED && says("no place of that member is known"));
        D.mv.answer = COOP_DOWNED_MOVED_NONE;
        move_start(&in, 3, now_ms);                                        /* never read */
        assert(D.mv.answer == COOP_DOWNED_MOVED_FAILED && says("no place of that member is known") && D.mv.phase == MV_NONE);
        D.mv.answer = COOP_DOWNED_MOVED_NONE;
        D.held[3].at = now_ms - 2000, D.held[3].position[0] = 5.0f, snprintf(D.held[3].scene, sizeof D.held[3].scene, "Field");
        move_start(&in, 3, now_ms);                                        /* read 2 s ago: too long */
        assert(D.mv.answer == COOP_DOWNED_MOVED_FAILED && D.mv.phase == MV_NONE);
        D.mv.answer = COOP_DOWNED_MOVED_NONE;
        D.held[3].at = now_ms - 1000;
        move_start(&in, 3, now_ms);                                        /* read a second ago: placed */
        assert(D.mv.answer == COOP_DOWNED_MOVED_NONE && D.mv.phase == MV_PLACE);
        CoopGameplayTicket t;
        assert(hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &t));
        const DownedWrite w = {0, 0, DW_PLACE, {1.0f, 2.0f, 3.0f}, 0};
        Ctx c = {{0}};
        const DownedGame g = {&c, ACTOR};
        place_calls = 0;
        playing = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, (void *)&g) == 0 && place_calls == 0);
        playing = 1;
        put(ACTOR + 0x270, 0, 8);
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, (void *)&g) == 0 && place_calls == 0);
        put(ACTOR + 0x270, PARTS, 8);
        assert(hos_oot_coop_gameplay_dispatch(&t, &w, sizeof w, (void *)&g) == 1 && place_calls == 1 && place_pos[2] == 3.0f);
        /* the map change through the writer: only a game being played, only with Link's parts readable, not in an event, not loading, at a safe moment, with no travel under way */
        const DownedWrite wt = {0, 0, DW_TRAVEL, {0, 0, 0}, 5};
        travel_calls = 0;
        playing = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 0 && travel_calls == 0);
        playing = 1;
        put(ACTOR + 0x270, 0, 8);
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 0 && travel_calls == 0);
        put(ACTOR + 0x270, PARTS, 8);
        local_safe = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 0 && travel_calls == 0);
        local_safe = 1, local_travelling = 1;
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 0 && travel_calls == 0);
        local_travelling = 0, local_loading = 1;
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 0 && travel_calls == 0);
        local_loading = 0, warp_event = 1;
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 0 && travel_calls == 0);
        warp_event = 0;
        assert(hos_oot_coop_gameplay_dispatch(&t, &wt, sizeof wt, (void *)&g) == 1 && travel_calls == 1 && travel_dest == 5);
    }

    /* the spectator camera: while this player watches a friend whose place is fresh in this map, the gameplay view looks at him from behind (the eye 2.5 m behind along his heading, 1.5 m up; the
       target his chest); otherwise, and before and after, the game's own camera */
    for (int scenario = 0; scenario < 4; scenario++) {   /* 0 follows, the clock jumps, the layer is off, then the respawn ends it; 1 the friend's place goes; 2 the friend is in another map; 3 his heading is no number */
        double eye[3], target[3];
        ready();
        snap[2].pose.yaw = scenario == 3 ? NAN : 0.5f, snap[2].pose.pos[1] = 0.0f, snap[2].pose.pos[2] = 0.0f;
        if (scenario == 2) {
            snprintf(pl[2].area, sizeof pl[2].area, "Cave");
            snprintf(snap[2].pose.area, sizeof snap[2].pose.area, "Cave");
        }
        assert(!hos_oot_coop_downed_camera(eye, target));                  /* up: the game's own */
        game_hit(30);
        run(300);
        assert(!hos_oot_coop_downed_camera(eye, target));                  /* down, not yet watching */
        for (int i = 0; i < 400 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_SPECTATING; i++) run(100);
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_SPECTATING);
        run(100);
        if (scenario >= 2) {
            assert(!hos_oot_coop_downed_camera(eye, target) && !says("the camera follows"));
            continue;
        }
        assert(hos_oot_coop_downed_camera(eye, target) && says("the camera follows member 2"));
        assert(fabs(target[0] - 101.0) < 1e-3 && fabs(target[1] - 1.0) < 1e-3 && fabs(target[2]) < 1e-3);
        assert(fabs(eye[0] - (101.0 - 2.5 * cos(0.5))) < 1e-3 && fabs(eye[1] - 2.5) < 1e-3 && fabs(eye[2] - 2.5 * sin(0.5)) < 1e-3);
        if (scenario == 0) {
            now_ms += 300;                                                 /* no frame for 300 ms: the game's own, until a frame sets it again */
            assert(!hos_oot_coop_downed_camera(eye, target));
            run(100);
            assert(hos_oot_coop_downed_camera(eye, target));
            D.live = 0;
            assert(!hos_oot_coop_downed_camera(eye, target));              /* the layer is off */
            D.live = 1;
            assert(!says("back on this player's Link"));
            for (int i = 0; i < 300 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) run(100);
            run(100);
            assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP && !hos_oot_coop_downed_camera(eye, target) && says("back on this player's Link"));
            int follows = 0, back = 0;                                     /* each said once, not every frame */
            for (const char *p = log_text; (p = strstr(p, "the camera follows member 2")); p++) follows++;
            for (const char *p = log_text; (p = strstr(p, "the camera is back on this player's Link")); p++) back++;
            assert(follows == 1 && back == 1);
        } else {
            snap[2].have = 0;                                              /* his place stops coming: it is kept 1.5 s, then the game's own camera */
            run(1000);
            assert(hos_oot_coop_downed_camera(eye, target) && !says("back on this player's Link"));
            run(700);
            assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_SPECTATING && !hos_oot_coop_downed_camera(eye, target) && says("back on this player's Link"));
        }
    }

    /* the respawn at the entrance of the player's own map: the engine asks for it when the move beside a friend failed (the friend is in another map, or has no place); the adapter asks the map
       change through the writer, waits for Link's updates to stop (the load) and for the arrival event to end, and answers done. Variants: 0 done (an event plays on arrival); 1 the own map has no entrance
       (he gets up where he lies); 2 the game refuses; 3 the map never reloads; 4 the owner is busy a second, then a load shows; 5 the owner stays busy; 6 not a safe moment; 7 a travel is under way;
       8 the friend has no place and a travel shows after the load; 9 the actor changes with no gap; 10 Link is loading; 11 an event plays */
    for (int variant = 0; variant < 12; variant++) {
        ready();
        dest_value = variant == 1 ? -1 : 3, dest_child = local_child = 1;
        travel_result = variant != 2, local_safe = variant != 6, local_travelling = variant == 7, local_loading = variant == 10, warp_event = variant == 11;
        snap[2].pose.yaw = 0.5f;
        if (variant == 8) snap[2].have = 0;
        else {
            snprintf(pl[2].area, sizeof pl[2].area, "Cave");
            snprintf(snap[2].pose.area, sizeof snap[2].pose.area, "Cave");
        }
        game_hit(30);
        run(300);
        assert(D.entrance_dest == -1);                                     /* not watching yet: no entrance asked about */
        for (int i = 0; i < 400 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_SPECTATING; i++) run(100);
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_SPECTATING);
        run(100);
        assert(D.entrance_dest == (variant == 1 ? -1 : 3));
        if (variant == 4 || variant == 5) dispatch_busy = 1;
        for (int i = 0; i < 100 && !says("the respawn moves this player to the entrance") && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) run(100);
        assert(says("the respawn moves this player beside member 2") && says("the respawn moves this player to the entrance") == (variant != 1));
        const uint64_t asked = now_ms;
        if (variant == 4) {
            (void)0;
            run(1000);
            assert(travel_calls == 0);
            dispatch_busy = 0;
        }
        int loaded = 0;
        for (int i = 0; i < 300 && coop_downed_now(&D.room.machine) != COOP_DOWNED_STATE_UP; i++) {
            if (travel_calls == 1 && !loaded && variant != 3 && variant != 2) {
                loaded = 1;
                if (variant == 9) D.mv.actor0 ^= 1;                        /* (the actor is another one, with no pause between two updates) */
                else now_ms += 2000;                                       /* no update at all for two seconds: the map reloads */
                warp_event = variant == 0 || variant == 11 ? 1 : 0, local_loading = variant == 4, local_travelling = variant == 8;
                if (variant != 9) run(600);                                /* what the arrival shows */
                warp_event = local_loading = local_travelling = 0;
            }
            run(100);
        }
        const uint64_t took = now_ms - asked;
        dispatch_busy = 0;
        assert(coop_downed_now(&D.room.machine) == COOP_DOWNED_STATE_UP);
        run(300);
        assert(D.mv.phase == MV_NONE && D.mv.answer == COOP_DOWNED_MOVED_NONE);
        if (variant == 0 || variant == 4 || variant == 8) {
            assert(travel_calls == 1 && travel_dest == 3 && says("back at the entrance of this player's own map") && !says("the move to the entrance"));
            assert(life() == 12 && took >= (variant == 4 ? 4300 : 3300) && took < 9000);   /* (a second busy first in 4,) 2 s of load, 0.6 s of arrival, 0.75 s of quiet */
        } else if (variant == 9) {
            assert(travel_calls == 1 && says("back at the entrance of this player's own map") && life() == 12 && took < 2500);
        } else if (variant == 1) {
            assert(travel_calls == 0 && !says("the move to the entrance") && life() == 12 && took < 3000);
        } else if (variant == 3) {
            assert(travel_calls == 1 && says("the map did not come back") && took >= 15000 && took < 18000 && life() == 12);
        } else if (variant == 5) {
            assert(travel_calls == 0 && says("the owner was busy") && took >= 3000 && took < 9000);
        } else {   /* 2, 6, 7, 10, 11: refused */
            assert(travel_calls == (variant == 2 ? 1 : 0) && says("the game refused the map change") && !says("back at the entrance") && life() == 12 && took < 3000);
        }
    }
    return 0;
}
'''


def hook_checks(root):
    native = (root / "host/hos_main.c").read_text(encoding="utf-8")
    coop = (root / "host/oot_coop.c").read_text(encoding="utf-8")
    pad = (root / "host/nn_hid.c").read_text(encoding="utf-8")
    world = (root / "host/oot_coop_world.c").read_text(encoding="utf-8")
    hits = (root / "host/oot_coop_hits.c").read_text(encoding="utf-8")
    start = native.index("void hos_oot_lift_player(")
    hook = native[start:native.index("\n}\n", start)]
    call = "hos_oot_coop_downed_update(c, actor)"
    assert call in hook, "Link's update does not call the downed layer"
    assert hook.index("hos_oot_is_player(c, movement - 0x1d50)") < hook.index(call), "the downed layer runs before Link is verified"
    assert hook.index("TryAcquireSRWLockExclusive(&cheats_lock)") < hook.index(call) < hook.index("ReleaseSRWLockExclusive(&cheats_lock)"), \
        "the downed layer does not run under the debug tools' lock"
    startfn = coop[coop.index("static int start(void) {"):]
    startfn = startfn[:startfn.index("\n}\n")]
    assert "hos_oot_coop_downed_start();" in startfn, "co-op's start does not register the downed layer"
    assert startfn.index("hos_oot_coop_players_start();") < startfn.index("hos_oot_coop_downed_start();") < startfn.index("if (want) sync_on();")
    npad = pad[pad.index("static void npad_states(Ctx *c) {"):]
    npad = npad[:npad.index("\n}\n")]
    assert "if (connected) hos_oot_coop_downed_pad(&buttons, stick);" in npad, "the pad hook is not in npad_states"
    assert npad.index("rx_option(HOS_OPT_CHAT_FOCUS, 0)") < npad.index("hos_oot_coop_downed_pad(&buttons, stick)") < npad.index("buttons |= stick_buttons(stick);"), \
        "the pad hook is not between the chat-focus filter and the stick buttons"
    policy = world[world.index("static uint32_t policy_before("):]
    policy = policy[:policy.index("\n}\n")]
    assert "if (hos_oot_coop_downed_life(ch, &answer)) return answer;" in policy, "the Life policy does not ask the downed guard"
    assert policy.index("hos_oot_coop_downed_life(ch, &answer)") < policy.index("!pol_get(ch->owner, &s)"), \
        "the Life policy asks the downed guard after the world's table (the step test switch's trace may read the table before it: it answers nothing)"
    assert hits.count("policy_asked()") == 2 and "static int policy_asked(void)" in hits and "H.guard_on" in hits, "the hits layer does not ask the policy for either reason"
    view = native[native.index("void hos_oot_free_view("):]
    view = view[:view.index("\n}\n")]
    assert "if (!enabled && hos_oot_coop_downed_camera(eye, target) && oot_spectator_matrix(eye, target, matrix)) {" in view, "the gameplay view hook does not ask the downed camera (unless the free camera is on)"
    assert "oot_build_free_view(c, enabled ? view : 0, view + 8);" in view and view.index("hos_oot_coop_downed_camera") < view.index("oot_build_free_view"), "the free camera is not the fallback of the gameplay view hook"
    assert "recomp_store32(c, view + 8 + (uint64_t)i * 4, bits);" in view, "the spectator matrix is not stored in the gameplay view"


MUTATIONS = {
    "build-unchecked": ("if (strcmp(hos_main_build_id, DOWNED_BUILD)) {", "if (0) {"),
    "writer-is-temporary": ("COOP_GAMEPLAY_DURABLE, sizeof(DownedWrite)", "COOP_GAMEPLAY_TEMPORARY, sizeof(DownedWrite)"),
    "writer-wrong-slot": ("sizeof writer, COOP_GAMEPLAY_DOWNED, COOP_GAMEPLAY_DURABLE", "sizeof writer, COOP_GAMEPLAY_SPARE, COOP_GAMEPLAY_DURABLE"),
    "handler-wrong-kind": ("coop_on_message(COOP_K_DOWNED, on_downed, NULL);", "coop_on_message(COOP_K_CLOCK, on_downed, NULL);"),
    "start-twice-registers-twice": ("    if (__atomic_load_n(&D.on, __ATOMIC_ACQUIRE)) return;\n    if (strcmp", "    if (strcmp"),
    "taken-slot-ignored": ("    if (!hos_oot_coop_gameplay_register(&writer)) {", "    if (0) {"),
    "rule-ignored": ("offer.accepted && (rules = coop_downed_room_rules(&offer.rules)).on &&", "offer.accepted && (rules = coop_downed_room_rules(&offer.rules)).on | 1 &&"),
    "acceptance-ignored": ("int ok = hos_oot_coop_offer(&offer) && offer.accepted && (rules", "int ok = hos_oot_coop_offer(&offer) && (rules"),
    "capability-ignored": ("hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket);\n    if (ok) {", "1;\n    if (ok) {"),
    "joined-ignored": ("        ok = D.self != 0;\n", "        ok = 1;\n"),
    "self-not-read": ("D.self = view.state == COOP_JOINED ? view.self : 0;", "D.self = 1;"),
    "busy-owner-drops-the-layer": ("if (!ok && D.consent && now - D.deny_since < DENY_MS) return;", "(void)0;"),
    "revocation-never-seen": ("if (!ok && D.consent && now - D.deny_since < DENY_MS) return;", "if (!ok && D.consent) return;"),
    "consent-read-every-frame": ("if (D.consent_at && now - D.consent_at < CONSENT_MS) return;", "(void)0;"),
    "rules-not-kept": ("    if (ok) D.rules = rules;\n", ""),
    "guard-switch-never": ("        D.guard_bound = hos_oot_hits_guard_on(enabled);\n", "        D.guard_bound = 1;\n"),
    "guard-switch-always-on": ("D.guard_bound = hos_oot_hits_guard_on(enabled);", "D.guard_bound = hos_oot_hits_guard_on(1);"),
    "guard-unbound-ignored": ("in.guard_live = enabled && D.guard_bound && has;", "in.guard_live = enabled && has;"),
    "guard-without-a-cell": ("in.guard_live = enabled && D.guard_bound && has;", "in.guard_live = enabled && D.guard_bound;"),
    "live-never": ("    __atomic_store_n(&D.live, enabled, __ATOMIC_RELEASE);\n", ""),
    "cell-never-published": ("    __atomic_store_n(&D.cell, has ? ll.cell : 0, __ATOMIC_RELEASE);\n", ""),
    "cell-kept-when-gone": ("__atomic_store_n(&D.cell, has ? ll.cell : 0, __ATOMIC_RELEASE);", "if (has) __atomic_store_n(&D.cell, ll.cell, __ATOMIC_RELEASE);"),
    "policy-any-cell": ("|| !ch->cell || ch->cell != __atomic_load_n(&D.cell, __ATOMIC_ACQUIRE)) return 0;", "|| !ch->cell) return 0;"),
    "policy-no-cell": ("if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || !ch->cell || ch->cell", "if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || ch->cell"),
    "policy-when-off": ("if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || !ch->cell ||", "if (!ch->cell ||"),
    "policy-heals": ("if (before < 1 || wanted >= before) return 0;", "if (before < 1) return 0;"),
    "policy-dead-life": ("if (before < 1 || wanted >= before) return 0;", "if (wanted >= before) return 0;"),
    "policy-no-loss": ("if (before < 1 || wanted >= before) return 0;", "if (before < 1 || wanted > before) return 0;"),
    "policy-sum-wrong": ("const int64_t sum = before - wanted;", "const int64_t sum = before;"),
    "policy-answer-wrong": ("*answer = (uint32_t)(before - take);", "*answer = (uint32_t)take;"),
    "policy-wrong-life": ("coop_downed_life_guard_step(coop_downed_room_guard(&D.room), (int32_t)before,", "coop_downed_life_guard_step(coop_downed_room_guard(&D.room), 12,"),
    "policy-signed-wrong": ("const int64_t before = (int32_t)ch->before, wanted = (int32_t)ch->requested;", "const int64_t before = (int32_t)ch->before, wanted = (int64_t)ch->requested;"),
    "chain-owner-unchecked": ("|| rd64(c, life + LIFE_OWNER) != actor) return 0;", ") return 0;"),
    "chain-cell-offset": ("LIFE_CELL = 0x1c10", "LIFE_CELL = 0x1c14"),
    "cell-value-offset": ("CELL_VALUE = 8,", "CELL_VALUE = 4,"),
    "max-always-used": ("if (m >= MAX_PLAUSIBLE_MIN && m <= MAX_PLAUSIBLE_MAX && m % 4 == 0) out->has_max = 1, out->max = m;", "out->has_max = 1, out->max = m;"),
    "max-not-multiple": ("&& m <= MAX_PLAUSIBLE_MAX && m % 4 == 0)", "&& m <= MAX_PLAUSIBLE_MAX)"),
    "max-never-used": ("out->has_max = 1, out->max = m;", "out->has_max = 0, out->max = 0;"),
    "max-too-small": ("if (m >= MAX_PLAUSIBLE_MIN && m", "if (m >= 1 && m"),
    "test-down-never": ('D.test_down_at = env_int("HOS_COOP_TEST_DOWN", 0);', "D.test_down_at = 0;"),
    "test-down-without-guard": ("const int32_t take = coop_downed_life_guard_step(coop_downed_room_guard(&D.room), ll->life, ll->life);", "const int32_t take = ll->life;"),
    "test-down-every-time": ("D.test_down_at = 0, test_down(c, &ll)", "test_down(c, &ll)"),
    "test-down-early": ("++D.test_down_updates >= D.test_down_at", "++D.test_down_updates >= 1"),
    "test-down-counts-alone": ("D.test_down_at && coop_downed_life_guard_get(coop_downed_room_guard(&D.room)) == COOP_DOWNED_GUARD_LAST_STAND && ++D.test_down_updates", "D.test_down_at && ++D.test_down_updates"),
    "test-hold-never": ("D.test_hold = env_on(\"HOS_COOP_TEST_HOLD\");", "D.test_hold = 0;"),
    "test-hold-ignored": ("in.button = __atomic_load_n(&D.raw_a, __ATOMIC_RELAXED) || D.test_hold;", "in.button = __atomic_load_n(&D.raw_a, __ATOMIC_RELAXED);"),
    "a-ignored": ("in.button = __atomic_load_n(&D.raw_a, __ATOMIC_RELAXED) || D.test_hold;", "in.button = D.test_hold;"),
    "event-ignored": ("in.able = !hos_oot_coop_warp_event(c);", "in.able = 1;"),
    "send-to-everyone": ("if ((shown >> id & 1) && id != D.self) coop_send_to", "if (id != D.self) coop_send_to"),
    "send-to-itself": ("if ((shown >> id & 1) && id != D.self) coop_send_to", "if ((shown >> id & 1)) coop_send_to"),
    "send-wrong-kind": ("coop_send_to(id, COOP_K_DOWNED, s->bytes, s->n);", "coop_send_to(id, COOP_K_CLOCK, s->bytes, s->n);"),
    "send-one-wrong-kind": ("coop_send_to(s->to, COOP_K_DOWNED, s->bytes, s->n);", "coop_send_to(s->to, COOP_K_CLOCK, s->bytes, s->n);"),
    "send-one-to-all": ("    if (s->to) {\n        coop_send_to(s->to,", "    if (0) {\n        coop_send_to(s->to,"),
    "handler-ignores-the-ticket": ("!hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, (unsigned)from, &ticket))\n        return;", "0)\n        return;"),
    "handler-ticket-for-us": ("hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, (unsigned)from, &ticket))", "hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket))"),
    "handler-ignores-the-switch": ("if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || from < 1", "if (from < 1"),
    "handler-any-sender": ("|| from < 1 || from > COOP_MAX_MEMBERS ||", "||"),
    "write-while-not-played": ("if (!g || !g->c || !hos_oot_coop_playing() ||", "if (!g || !g->c ||"),
    "write-any-cell": ("|| now.cell != w->cell) return 0;", ") return 0;"),
    "write-unreadable-life": ("!read_life(g->c, g->actor, &now) ||", ""),
    "write-wrong-value": ("recomp_store32(g->c, w->cell, w->life);", "recomp_store32(g->c, w->cell, w->life + 1);"),
    "write-wrong-cell": ("recomp_store32(g->c, w->cell, w->life);", "recomp_store32(g->c, w->cell + 4, w->life);"),
    "write-never-ok": ("    recomp_store32(g->c, w->cell, w->life);\n    return 1;", "    recomp_store32(g->c, w->cell, w->life);\n    return 0;"),
    "write-not-asked": ("    if (out.has_write_life) D.pending = 1, D.pending_life = (uint32_t)out.write_life, D.write_since = now;\n", ""),
    "write-wrong-life": ("D.pending_life = (uint32_t)out.write_life,", "D.pending_life = (uint32_t)in.life,"),
    "write-without-a-ticket": ("        if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {\n            const DownedWrite w = {ll.cell", "        if (1) {\n            const DownedWrite w = {ll.cell"),
    "write-ticket-wrong-slot": ("if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {\n            const DownedWrite w = {ll.cell", "if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, 0, &ticket)) {\n            const DownedWrite w = {ll.cell"),
    "move-without-a-ticket": ("        if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {\n            const DownedWrite w = {0, 0, DW_PLACE", "        if (1) {\n            const DownedWrite w = {0, 0, DW_PLACE"),
    "move-ticket-wrong-slot": ("if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_DOWNED, 0, &ticket)) {\n            const DownedWrite w = {0, 0, DW_PLACE", "if (hos_oot_coop_gameplay_ticket(COOP_GAMEPLAY_CLOCK, 0, &ticket)) {\n            const DownedWrite w = {0, 0, DW_PLACE"),
    "write-busy-is-done": ("        if (result == 1) {", "        if (result) {"),
    "write-refused-is-done": ("        if (result == 1) {", "        if (1) {"),
    "write-never-dropped": ("    if (D.pending && now - D.write_since >= WRITE_RETRY_MS) {", "    if (0) {"),
    "write-dropped-at_once": ("    if (D.pending && now - D.write_since >= WRITE_RETRY_MS) {", "    if (D.pending && now - D.write_since >= 0) {"),
    "write-kept-without-a-link": ("    if (D.pending && has) {", "    if (D.pending) {"),
    "write-time-not-kept": ("D.pending_life = (uint32_t)out.write_life, D.write_since = now;", "D.pending_life = (uint32_t)out.write_life;"),
    "pad-when-off": ("    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE)) return;\n    __atomic_store_n(&D.raw_a,", "    __atomic_store_n(&D.raw_a,"),
    "pad-a-not-kept": ("    __atomic_store_n(&D.raw_a, (int)(*buttons & COOP_DOWNED_PAD_A), __ATOMIC_RELAXED);\n", ""),
    "pad-a-after-filter": ("    __atomic_store_n(&D.raw_a, (int)(*buttons & COOP_DOWNED_PAD_A), __ATOMIC_RELAXED);\n    const CoopDownedPadMode mode", "    const CoopDownedPadMode mode"),
    "pad-stick-kept": ("    for (int i = 0; i < 4; i++) stick[i] = pad.stick[i];\n", ""),
    "pad-buttons-kept": ("    *buttons = pad.buttons;\n", ""),
    "pad-mode-never": ("    __atomic_store_n(&D.pad_mode, enabled ? (int)out.pad : (int)COOP_DOWNED_PADMODE_GAME, __ATOMIC_RELEASE);\n", ""),
    "pad-mode-kept-off": ("enabled ? (int)out.pad : (int)COOP_DOWNED_PADMODE_GAME", "(int)out.pad"),
    "member-loading-ignored": ("m->loading = heard && (flags & COOP_POS_LOADED) && !(flags & COOP_POS_IN_WORLD);", "m->loading = 0;"),
    "member-loading-in-world": ("m->loading = heard && (flags & COOP_POS_LOADED) && !(flags & COOP_POS_IN_WORLD);", "m->loading = heard && (flags & COOP_POS_LOADED);"),
    "member-in-game-ignored": ("m->in_game = heard && (flags & COOP_POS_IN_WORLD) != 0;", "m->in_game = heard;"),
    "member-stale-heard": ("&& age < FRESH_MS;\n        m->in_game", ";\n        m->in_game"),
    "member-loading-time-lost": ("m->loading_us = (now - D.loading_since[id]) * 1000;", "m->loading_us = 0;"),
    "member-loading-time-ms": ("m->loading_us = (now - D.loading_since[id]) * 1000;", "m->loading_us = (now - D.loading_since[id]);"),
    "member-loading-start-lost": ("            if (!D.loading_since[id]) D.loading_since[id] = now;\n", "            D.loading_since[id] = now;\n"),
    "member-loading-never-ends": ("        } else {\n            D.loading_since[id] = 0;\n        }\n        CoopPos pose;", "        }\n        CoopPos pose;"),
    "member-unshown-counted": ("        if (id == D.self || !(shown >> id & 1)) {", "        if (id == D.self) {"),
    "member-no-position": ("            m->has_position = 1;\n            memcpy(m->position, pose.pos, sizeof m->position);", "            memcpy(m->position, pose.pos, sizeof m->position);"),
    "member-held-no-position": ("            m->has_position = 1;\n            memcpy(m->position, D.held[id].position, sizeof m->position);", "            memcpy(m->position, D.held[id].position, sizeof m->position);"),
    "member-position-lost": ("            memcpy(m->position, pose.pos, sizeof m->position);\n", ""),
    "member-scene-lost": ("            memcpy(m->scene, pose.area, sizeof m->scene);\n            D.held[id].at = now;", "            D.held[id].at = now;"),
    "member-place-not-held": ("} else if (m->in_game && D.held[id].at && now - D.held[id].at < POSE_HOLD_MS) {", "} else if (0) {"),
    "member-place-held-forever": ("} else if (m->in_game && D.held[id].at && now - D.held[id].at < POSE_HOLD_MS) {", "} else if (m->in_game && D.held[id].at) {"),
    "member-place-held-unseen": ("} else if (m->in_game && D.held[id].at && now - D.held[id].at < POSE_HOLD_MS) {", "} else if (D.held[id].at && now - D.held[id].at < POSE_HOLD_MS) {"),
    "member-place-not-remembered": ("            D.held[id].at = now;\n", ""),
    "member-held-position-lost": ("            memcpy(m->position, D.held[id].position, sizeof m->position);\n", ""),
    "member-held-scene-lost": ("            memcpy(m->scene, D.held[id].scene, sizeof m->scene);\n", ""),
    "member-held-position-not-kept": ("            memcpy(D.held[id].position, pose.pos, sizeof D.held[id].position);\n", ""),
    "member-held-scene-not-kept": ("            memcpy(D.held[id].scene, pose.area, sizeof D.held[id].scene);\n", ""),
    "member-stale-pose": ("hos_oot_coop_players_snapshot(id, &pose, &age) && age < FRESH_MS &&", "hos_oot_coop_players_snapshot(id, &pose, &age) &&"),
    "member-pose-not-in-world": ("(pose.flags & COOP_POS_IN_WORLD) && !(pose.flags & COOP_POS_SLOW) && pose.area[0]) {", "!(pose.flags & COOP_POS_SLOW) && pose.area[0]) {"),
    "member-slow-pose": ("&& !(pose.flags & COOP_POS_SLOW) && pose.area[0]) {", "&& pose.area[0]) {"),
    "move-never-taken": ("in.move_beside_takes = has;", "in.move_beside_takes = 0;"),
    "move-ask-ignored": ("    if (out.move_beside) move_start(&in, out.move_beside, now);\n", ""),
    "move-step-lost": ("    move_step(c, actor, &in, now);\n", ""),
    "move-answer-kept": ("in.moved = (CoopDownedMoved)D.mv.answer, D.mv.answer = COOP_DOWNED_MOVED_NONE;", "in.moved = (CoopDownedMoved)D.mv.answer;"),
    "move-not-reset": ("coop_downed_room_reset(&D.room), memset(&D.mv, 0, sizeof D.mv);", "coop_downed_room_reset(&D.room);"),
    "move-number-unchecked": ("if (number < 1 || number > COOP_MAX_MEMBERS) {", "if (0) {"),
    "move-number-zero-ok": ("if (number < 1 || number > COOP_MAX_MEMBERS) {", "if (number > COOP_MAX_MEMBERS) {"),
    "move-number-high-ok": ("if (number < 1 || number > COOP_MAX_MEMBERS) {", "if (number < 1) {"),
    "move-place-unknown-ok": ("if (!h->at || now - h->at >= POSE_HOLD_MS) {", "if (0) {"),
    "move-place-never-read-ok": ("if (!h->at || now - h->at >= POSE_HOLD_MS) {", "if (now - h->at >= POSE_HOLD_MS) {"),
    "move-place-stale-ok": ("if (!h->at || now - h->at >= POSE_HOLD_MS) {", "if (!h->at) {"),
    "move-scene-ignored": ("if (strcmp(h->scene, in->scene)) {", "if (0) {"),
    "move-heading-unchecked": ("if (!isfinite(h->yaw)) {", "if (0) {"),
    "move-target-x-lost": ("h->position[0] + 1.25f * cosf(h->yaw)", "h->position[0]"),
    "move-target-x-sign": ("h->position[0] + 1.25f * cosf(h->yaw)", "h->position[0] - 1.25f * cosf(h->yaw)"),
    "move-target-distance": ("1.25f * cosf(h->yaw)", "2.5f * cosf(h->yaw)"),
    "move-target-height-lost": ("h->position[1] + 0.1f", "h->position[1]"),
    "move-target-z-lost": ("h->position[2] - 1.25f * sinf(h->yaw)", "h->position[2]"),
    "move-target-z-sign": ("h->position[2] - 1.25f * sinf(h->yaw)", "h->position[2] + 1.25f * sinf(h->yaw)"),
    "move-unverified": ("if (isfinite(d2) && d2 <= MOVE_NEAR_SQ) {", "if (1) {"),
    "move-near-far": ("d2 <= MOVE_NEAR_SQ", "d2 <= 400"),
    "move-check-early": ("    if (now - D.mv.since < MOVE_KEEP_MS) return;\n", ""),
    "move-never-fails": ("else if (now - D.mv.since >= MOVE_FAIL_MS) {", "else if (0) {"),
    "move-busy-forever": ("move_fail(\"the game refused the placement\");\n        else if (now - D.mv.since >= MOVE_TRY_MS) move_fail(\"the owner was busy\");", "move_fail(\"the game refused the placement\");\n        else if (0) move_fail(\"the owner was busy\");"),
    "move-refused-ignored": ("else if (result == 0) move_fail(\"the game refused the placement\");", "else if (0) move_fail(\"the game refused the placement\");"),
    "move-done-kept": ("hos_log(\"coop: downed: placed beside member %u\", D.mv.member);\n        D.mv.phase = MV_NONE, D.mv.answer = COOP_DOWNED_MOVED_DONE;", "hos_log(\"coop: downed: placed beside member %u\", D.mv.member);\n        D.mv.answer = COOP_DOWNED_MOVED_DONE;"),
    "move-fail-kept": ("D.mv.phase = MV_NONE, D.mv.answer = COOP_DOWNED_MOVED_FAILED;", "D.mv.answer = COOP_DOWNED_MOVED_FAILED;"),
    "move-check-never-starts": ("if (result == 1) D.mv.phase = MV_CHECK, D.mv.since = now;", "if (result == 1) D.mv.phase = MV_CHECK;"),
    "place-op-ignored": ("if (w->op == DW_PLACE) return", "if (0) return"),
    "place-not-playing": ("if (w->op == DW_PLACE) return g && g->c && hos_oot_coop_playing() && place_link(g, w->pos);", "if (w->op == DW_PLACE) return g && g->c && place_link(g, w->pos);"),
    "place-parts-unread": ("return parts && hos_oot_coop_warp_local(g->c, g->actor, parts, &local) && !local.event && !local.loading && local.safe && hos_oot_coop_warp_place", "return hos_oot_coop_warp_local(g->c, g->actor, parts, &local) && !local.event && !local.loading && local.safe && hos_oot_coop_warp_place"),
    "place-unsafe-ok": ("!local.loading && local.safe && hos_oot_coop_warp_place", "!local.loading && hos_oot_coop_warp_place"),
    "place-loading-ok": ("!local.event && !local.loading && local.safe && hos_oot_coop_warp_place", "!local.event && local.safe && hos_oot_coop_warp_place"),
    "place-event-ok": ("&& !local.event && !local.loading && local.safe && hos_oot_coop_warp_place", "&& !local.loading && local.safe && hos_oot_coop_warp_place"),
    "entrance-not-offered": ("in.move_entrance_takes = D.entrance_dest >= 0;", "in.move_entrance_takes = 0;"),
    "entrance-always-offered": ("in.move_entrance_takes = D.entrance_dest >= 0;", "in.move_entrance_takes = 1;"),
    "entrance-ask-ignored": ("    if (out.move_entrance && in.move_entrance_takes) entrance_start(now);\n", ""),
    "entrance-without-takes": ("if (out.move_entrance && in.move_entrance_takes) entrance_start(now);", "if (out.move_entrance) entrance_start(now);"),
    "entrance-asked-before-watching": ("D.entrance_dest = has && D.last_state == COOP_DOWNED_STATE_SPECTATING ? entrance_dest(c, actor, in.scene) : -1;", "D.entrance_dest = has ? entrance_dest(c, actor, in.scene) : -1;"),
    "entrance-age-lost": ("hos_oot_coop_warp_destination(scene, local.child)", "hos_oot_coop_warp_destination(scene, 0)"),
    "entrance-dest-lost": ("D.mv.dest = D.entrance_dest;", "D.mv.dest = 0;"),
    "travel-op-ignored": ("if (w->op == DW_TRAVEL) return", "if (0) return"),
    "travel-not-playing": ("if (w->op == DW_TRAVEL) return g && g->c && hos_oot_coop_playing() && travel_link(g, w->dest);", "if (w->op == DW_TRAVEL) return g && g->c && travel_link(g, w->dest);"),
    "travel-parts-unread": ("return parts && hos_oot_coop_warp_local(g->c, g->actor, parts, &local) && !local.event && !local.loading && local.safe && !local.travelling", "return hos_oot_coop_warp_local(g->c, g->actor, parts, &local) && !local.event && !local.loading && local.safe && !local.travelling"),
    "travel-unsafe-ok": ("local.safe && !local.travelling && hos_oot_coop_warp_travel", "!local.travelling && hos_oot_coop_warp_travel"),
    "travel-busy-ok": ("&& !local.travelling && hos_oot_coop_warp_travel", "&& hos_oot_coop_warp_travel"),
    "travel-loading-ok": ("!local.event && !local.loading && local.safe && !local.travelling", "!local.event && local.safe && !local.travelling"),
    "travel-event-ok": ("&& !local.event && !local.loading && local.safe && !local.travelling", "&& !local.loading && local.safe && !local.travelling"),
    "travel-refused-ignored": ("else if (result == 0) move_fail(\"the game refused the map change\");", "else if (0) move_fail(\"the game refused the map change\");"),
    "travel-busy-forever": ("move_fail(\"the game refused the map change\");\n        else if (now - D.mv.since >= MOVE_TRY_MS) move_fail(\"the owner was busy\");", "move_fail(\"the game refused the map change\");\n        else if (0) move_fail(\"the owner was busy\");"),
    "travel-never-gives-up": ("} else if (now - D.mv.since >= TRAVEL_FAIL_MS) {", "} else if (0) {"),
    "reload-by-actor-lost": ("if (actor != D.mv.actor0 || now - D.mv.last_at >= TRAVEL_GAP_MS) D.mv.reloaded = 1;", "if (now - D.mv.last_at >= TRAVEL_GAP_MS) D.mv.reloaded = 1;"),
    "reload-by-gap-lost": ("if (actor != D.mv.actor0 || now - D.mv.last_at >= TRAVEL_GAP_MS) D.mv.reloaded = 1;", "if (actor != D.mv.actor0) D.mv.reloaded = 1;"),
    "reload-not-needed": ("if (D.mv.reloaded && now - D.mv.busy_at >= TRAVEL_SETTLE_MS) {", "if (now - D.mv.busy_at >= TRAVEL_SETTLE_MS) {"),
    "reload-settle-lost": ("D.mv.reloaded && now - D.mv.busy_at >= TRAVEL_SETTLE_MS", "D.mv.reloaded"),
    "reload-event-ignored": ("|| local.event || local.loading || !local.safe || local.travelling) D.mv.busy_at", "|| local.loading || !local.safe || local.travelling) D.mv.busy_at"),
    "reload-loading-ignored": ("|| local.event || local.loading || !local.safe || local.travelling) D.mv.busy_at", "|| local.event || !local.safe || local.travelling) D.mv.busy_at"),
    "reload-travelling-ignored": ("|| local.event || local.loading || !local.safe || local.travelling) D.mv.busy_at", "|| local.event || local.loading || !local.safe) D.mv.busy_at"),
    "reload-actor-not-kept": ("D.mv.last_at = now, D.mv.actor0 = actor;", "D.mv.last_at = now;"),
    "reload-last-not-kept": ("    D.mv.last_at = now;\n    const uint64_t parts", "    const uint64_t parts"),
    "entrance-done-kept": ("        D.mv.phase = MV_NONE, D.mv.answer = COOP_DOWNED_MOVED_DONE;\n    } else if (now - D.mv.since >= TRAVEL_FAIL_MS) {", "        D.mv.answer = COOP_DOWNED_MOVED_DONE;\n    } else if (now - D.mv.since >= TRAVEL_FAIL_MS) {"),
    "camera-not-set": ("    camera_set(&out, now);\n", ""),
    "camera-here-ignored": ("out->camera_here ? out->camera_watching : 0", "out->camera_watching"),
    "camera-nobody-ok": ("who && isfinite(h->yaw);", "isfinite(h->yaw);"),
    "camera-yaw-unchecked": ("who && isfinite(h->yaw);", "who;"),
    "camera-target-not-copied": ("target[i] = h->position[i];", "target[i] = 0;"),
    "camera-chest-lost": ("        target[1] += 1.0;\n", ""),
    "camera-eye-height-lost": ("eye[1] = target[1] + 1.5", "eye[1] = target[1]"),
    "camera-eye-back-lost": ("eye[0] = target[0] - 2.5 * cos(h->yaw)", "eye[0] = target[0]"),
    "camera-eye-back-sign": ("target[0] - 2.5 * cos(h->yaw)", "target[0] + 2.5 * cos(h->yaw)"),
    "camera-eye-z-lost": ("eye[2] = target[2] + 2.5 * sin(h->yaw)", "eye[2] = target[2]"),
    "camera-eye-z-sign": ("target[2] + 2.5 * sin(h->yaw)", "target[2] - 2.5 * sin(h->yaw)"),
    "camera-eye-distance": ("2.5 * cos(h->yaw)", "4.0 * cos(h->yaw)"),
    "camera-never-fresh": ("D.cam.on && coop_now_ms() - D.cam.at < CAM_FRESH_MS;", "D.cam.on;"),
    "camera-live-ignored": ("int hos_oot_coop_downed_camera(double eye[3], double target[3]) {\n    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE)) return 0;\n", "int hos_oot_coop_downed_camera(double eye[3], double target[3]) {\n"),
    "camera-eye-not-given": ("memcpy(eye, D.cam.eye, sizeof D.cam.eye), ", ""),
    "camera-target-not-given": ("memcpy(target, D.cam.target, sizeof D.cam.target);\n    ReleaseSRWLockExclusive(&D.cam_lock);\n    return ok;", "(void)target;\n    ReleaseSRWLockExclusive(&D.cam_lock);\n    return ok;"),
    "camera-member-lost": ("D.cam.member = on ? who : 0, D.cam.at = now;", "D.cam.member = 0, D.cam.at = now;"),
    "camera-time-not-kept": ("D.cam.member = on ? who : 0, D.cam.at = now;", "D.cam.member = on ? who : 0;"),
    "camera-said-every-frame": ("        D.cam_logged = D.cam.member;\n", ""),
    "member-count-lost": ("    in.members_n = enabled ? members_of(now, members) : 0;", "    in.members_n = 0;"),
    "member-left-unseen": ("        if ((D.shown_was >> id & 1) && !(shown >> id & 1)) coop_downed_room_left(&D.room, (uint8_t)id);\n", ""),
    "member-joined-unseen": ("        if (!(D.shown_was >> id & 1) && (shown >> id & 1)) coop_downed_room_joined(&D.room);\n", ""),
    "member-shown-not-kept": ("    D.shown_was = shown;\n", ""),
    "off-room-not-reset": ("    if (!enabled) coop_downed_room_reset(&D.room), memset(&D.mv, 0, sizeof D.mv);", "    (void)0;"),
    "off-always-put-away": ("    if (!enabled && !D.active) {", "    if (!enabled) {"),
    "active-not-kept": ("    D.active = enabled, D.was_playing = playing;", "    D.was_playing = playing;"),
    "position-lost": ("        for (int i = 0; i < 3; i++) in.position[i] = rdf(c, actor + A_POS + 4u * (unsigned)i);\n", ""),
    "scene-lost": ("        hos_oot_current_map(in.scene, sizeof in.scene);\n", ""),
    "life-lost": ("in.has_life = has, in.life = has ? ll.life : 0,", "in.has_life = has, in.life = 12,"),
    "has-life-always": ("in.has_life = has,", "in.has_life = 1,"),
    "update-skipped-when-busy": ("    if (!TryAcquireSRWLockExclusive(&D.game_lock)) return;", "    (void)0;"),
    "update-while-not-played": ("    if (!hos_oot_coop_playing() && !D.was_playing) return;", "    (void)0;"),
    "update-when-not-started": ("    if (!__atomic_load_n(&D.on, __ATOMIC_ACQUIRE)) return;\n    /* co-op off", "    /* co-op off"),
    "member-view-up-counted": ("    if (said == COOP_DOWNED_STATE_UP) return 0;", "    (void)0;"),
    "member-view-left-not-rounded-up": ("*left_s = (uint32_t)((left_us + 999999) / 1000000);", "*left_s = (uint32_t)(left_us / 1000000);"),
    "member-view-left-always": ("    if (said == COOP_DOWNED_STATE_DOWNED) *left_s =", "    *left_s ="),
    "member-view-state-lost": ("    *state = said;\n    if (said == COOP_DOWNED_STATE_DOWNED)", "    *state = 0;\n    if (said == COOP_DOWNED_STATE_DOWNED)"),
    "member-view-when-off": ("    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || id < 1 || id > COOP_MAX_MEMBERS) return 0;\n    uint64_t left_us", "    if (id < 1 || id > COOP_MAX_MEMBERS) return 0;\n    uint64_t left_us"),
    "member-view-anybody": ("    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE) || id < 1 || id > COOP_MAX_MEMBERS) return 0;\n    uint64_t left_us", "    if (!__atomic_load_n(&D.live, __ATOMIC_ACQUIRE)) return 0;\n    uint64_t left_us"),
    "member-view-waits-for-the-lock": ("        if (!TryAcquireSRWLockExclusive(&D.lock)) return 0;\n        coop_downed_room_view(", "        coop_downed_room_view("),
    "member-view-self-from-the-roster": ("    if (id == D.self) {\n        said =", "    if (0) {\n        said ="),
    "member-view-self-left-lost": ("        left_us = __atomic_load_n(&D.last_left_us, __ATOMIC_RELAXED);", "        left_us = 0;"),
    "member-view-left-not-kept": ("    __atomic_store_n(&D.last_left_us, out.frame.left_us, __ATOMIC_RELAXED);\n", ""),
    "member-view-state-time": ("coop_downed_room_view(&D.room, (uint8_t)id, coop_now_ms() * 1000, &v);", "coop_downed_room_view(&D.room, (uint8_t)id, 0, &v);"),
    "hud-never-published": ("        oot_coop_downed_hud_publish(&hud);\n", "        (void)hud;\n"),
    "hud-null-early-lost": ("        oot_coop_downed_hud_publish(NULL);\n        D.was_playing = playing;", "        D.was_playing = playing;"),
    "hud-always-live-when-unread": ("        hud.live = has;", "        hud.live = enabled;"),
    "hud-always-live": ("        hud.live = has;", "        hud.live = 1;"),
    "hud-never-live": ("        hud.live = has;", "        hud.live = 0;"),
    "hud-state-lost": ("hud.state = (uint8_t)out.frame.state,", "hud.state = 0,"),
    "hud-left-lost": ("hud.left_us = out.frame.left_us,", "hud.left_us = 0,"),
    "hud-reviver-lost": ("hud.reviver = out.frame.reviver;", "hud.reviver = 0;"),
    "hud-progress-lost": ("hud.progress = (uint8_t)(out.frame.progress * 255.0f);", "hud.progress = 0;"),
    "hud-progress-scale": ("hud.progress = (uint8_t)(out.frame.progress * 255.0f);", "hud.progress = (uint8_t)(out.frame.progress * 25.0f);"),
    "hud-watching-lost": ("hud.watching = out.frame.watching,", "hud.watching = 0,"),
    "hud-target-lost": ("hud.revive_target = out.revive_target;", "hud.revive_target = 0;"),
    "hud-target-ring-lost": ("hud.target_progress = has_target_view && target_view.reviver == D.self ? target_view.progress : 0;", "hud.target_progress = 0;"),
    "hud-target-ring-anyones": ("has_target_view && target_view.reviver == D.self ? target_view.progress : 0;", "has_target_view ? target_view.progress : 0;"),
    "hud-target-ring-always": ("has_target_view && target_view.reviver == D.self ? target_view.progress : 0;", "target_view.reviver == D.self || 1 ? target_view.progress : 0;"),
    "hud-names-lost": ("        memcpy(hud.names, hud_names, sizeof hud.names);\n", ""),
    "names-not-cleared": ("        memset(hud_names, 0, sizeof hud_names);\n", ""),
    "names-by-order": ("snprintf(hud_names[view.member[i].id],", "snprintf(hud_names[i + 1],"),
    "names-id-zero": ("if (view.member[i].id >= 1 && view.member[i].id <= OOT_HUD_MEMBERS) snprintf", "if (view.member[i].id >= 0 && view.member[i].id <= OOT_HUD_MEMBERS) snprintf"),
    "names-id-last": ("if (view.member[i].id >= 1 && view.member[i].id <= OOT_HUD_MEMBERS) snprintf", "if (view.member[i].id >= 1 && view.member[i].id < OOT_HUD_MEMBERS) snprintf"),
    "names-id-over": ("if (view.member[i].id >= 1 && view.member[i].id <= OOT_HUD_MEMBERS) snprintf", "if (view.member[i].id >= 1 && view.member[i].id <= OOT_HUD_MEMBERS + 1) snprintf"),
    "names-count": ("for (int i = 0; i < view.n && i < COOP_MAX_MEMBERS; i++)\n            if (view.member[i].id", "for (int i = 0; i < COOP_MAX_MEMBERS; i++)\n            if (view.member[i].id"),
    "names-not-read": ("        memset(hud_names, 0, sizeof hud_names);\n        for (int i = 0; i < view.n && i < COOP_MAX_MEMBERS; i++)\n            if (view.member[i].id >= 1 && view.member[i].id <= OOT_HUD_MEMBERS) snprintf(hud_names[view.member[i].id], sizeof hud_names[0], \"%s\", view.member[i].name);\n", "        memset(hud_names, 0, sizeof hud_names);\n"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    parser.add_argument("--mutations", action="store_true")
    parser.add_argument("--mutation", help="one broken copy by name")
    args = parser.parse_args()
    root = args.source_root.resolve()
    source = (root / "host/oot_coop_downed.c").read_text(encoding="utf-8")
    production = source[source.index("#define DOWNED_BUILD"):]
    survivors = []
    with tempfile.TemporaryDirectory(prefix="coop-downed-game-") as temp:
        folder = Path(temp)
        (folder / "a64.h").write_text("#pragma once\n#include <stdint.h>\ntypedef struct { uint64_t x[32]; } Ctx;\ntypedef void (*A64Fn)(Ctx *);\n")
        mono = folder / "mono.o"
        subprocess.run([args.cc, "-std=c99", "-O1", "-w", "-c", str(root / "third_party/monocypher/monocypher.c"), "-o", str(mono)], check=True)
        objects = [str(root / "host" / f) for f in ("coop_downed_room.c", "coop_downed.c", "coop_state.c", "coop_proto.c")] + [str(mono), "-lm"]
        sanitize = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"] if os.name != "nt" else []

        def run(name, text, broken=False):
            file, exe = folder / (name + ".c"), folder / (name + ".exe")
            file.write_text(FIXTURE.replace("@@DOWNED@@", text), encoding="utf-8")
            command = [args.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if broken else ["-Werror"]) + sanitize + [
                "-Wno-unused-function", "-I" + str(folder), "-I" + str(root / "host"), str(file), *objects, "-o", str(exe)]
            built = subprocess.run(command, capture_output=True, text=True)
            if built.returncode:
                if broken:
                    print("NOT COMPILED:", name, built.stderr[:300], flush=True)
                    raise SystemExit(1)
                sys.stderr.write(built.stdout + built.stderr)
                raise SystemExit(1)
            # a broken copy ends in assert()'s abort: no core dump (one desktop notification each), the soft limit only
            result = subprocess.run([str(exe)], capture_output=True, text=True, preexec_fn=no_cores)
            if broken:
                if result.returncode == 0:
                    survivors.append(name)
                    print("SURVIVED:", name, flush=True)
                    return
                print("CAUGHT:", name, "exit", result.returncode, flush=True)
            else:
                sys.stdout.write(result.stdout + result.stderr)
                result.check_returncode()

        for name, (old, new) in MUTATIONS.items():
            assert production.count(old) == 1, "mutation anchor missing or ambiguous: %s (%d)" % (name, production.count(old))
        if args.mutation:
            old, new = MUTATIONS[args.mutation]
            run(args.mutation, production.replace(old, new, 1), True)
            return
        run("downed", production)
        print("PASS: the downed layer against a synthetic guest")
        if args.mutations:
            for name, (old, new) in MUTATIONS.items():
                run(name, production.replace(old, new, 1), True)
            if survivors:
                print("FAIL: %d of %d mutations survived: %s" % (len(survivors), len(MUTATIONS), ", ".join(survivors)), flush=True)
                raise SystemExit(1)
            print("PASS: all %d compiled behavioral mutations caught (%d of %d)" % (len(MUTATIONS), len(MUTATIONS), len(MUTATIONS)), flush=True)
    if (root / "host/oot_coop_downed.c").exists() and "hos_oot_coop_downed_update" in (root / "host/hos_main.c").read_text(encoding="utf-8"):
        hook_checks(root)
        print("PASS: Link's update calls the layer under the debug tools' lock, the pad hook sits in npad_states, co-op's start registers it, the Life policy asks it first")


if __name__ == "__main__":
    main()
