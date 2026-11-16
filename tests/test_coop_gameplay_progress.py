"""Execute the runtime's actual progress writer/dispatch with a recording native boundary."""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "coop.h"
#include "coop_state.h"
#include "coop_gameplay.h"
#include "oot_coop_kit.h"
typedef struct { int unused; } Ctx;
typedef struct { uint32_t hash; int cat, is_int; } GFlag;
static GFlag flag = {123, COOP_CAT_ITEMS, 0};
static int locked, guest_calls, writes, takes, cancel_after_take, untaken;
static int temporary;
int coop_profile_active(void) { return temporary; }
static int TryAcquireSRWLockExclusive(int *lock) { (void)lock; assert(!locked); locked = 1; return 1; }
static void ReleaseSRWLockExclusive(int *lock) { (void)lock; assert(locked); locked = 0; }
static struct {
    int lock, open, bound, gate, loaded, presence, on;
    CoopSync *eng;
    CoopView view;
    CoopGameplay gameplay;
    uint64_t save_generation, area_generation, applied_log_at;
    uint32_t kit_offer, kit_epoch;
    uint64_t kit_session, kit_generation;
    unsigned applied[COOP_CAT_N], applied_total;
    unsigned ring_waits, mend_lift, mend_ocarina;
    uint64_t ring_said, mgr;
    int mend_lift_rank, meter_want;
    OotCoopKitRun kit;
} G;
static CoopOffer current;
static CoopView room;
#define TRACE_ON 0
enum { APPLY_PER_FRAME = 8 };
static uint64_t coop_now_ms(void) { return 1; }
static void hos_log(const char *format, ...) { (void)format; }
void coop_view_get(CoopView *out) { *out = room; }
int coop_sync_offer(CoopSync *engine, CoopOffer *out, uint64_t now) { (void)engine; (void)now; *out = current; return current.token != 0; }
int coop_sync_open(CoopSync *engine) { (void)engine; return current.accepted; }
int coop_sync_member_accepted(const CoopSync *engine, int id, uint64_t session) { (void)engine; return id == 2 && session == 202 && current.accepted; }
void coop_sync_temporary(CoopSync *engine, int active) { (void)engine; (void)active; }
/* what the stubbed engine presents: the terms once the player accepted them (the room: terms_on, while current.accepted is the whole offer, which a newcomer who
   waits keeps at 0; on a copy: once the player accepted to see and talk), and member 2 */
static int terms_on;
int coop_sync_presence(CoopSync *engine, CoopPresence *out, uint64_t now) {
    (void)engine; (void)now; memset(out, 0, sizeof *out);
    if (!(temporary ? current.presence_accepted : terms_on)) return 0;
    out->terms = 5, out->members = 1u << 2, out->session[2] = 202, out->rules = current.rules;
    return 1;
}
static int presence_rule_present, presence_rule_value;
static int warp_rule_present, warp_rule_value;
int coop_feature_present(const CoopRules *rules, int id, int *value) {
    (void)rules;
    if (id == COOP_RULE_WARP) { *value = warp_rule_value; return warp_rule_present; }
    assert(id == 99); *value = presence_rule_value; return presence_rule_present;
}
int coop_sync_take(CoopSync *engine, CoopApply *out, int max) {
    (void)engine; assert(locked && max > 0); takes++;
    out[0] = (CoopApply){0, COOP_CAT_ITEMS, 123, 1};
    if (cancel_after_take) coop_gameplay_publish(&G.gameplay, NULL);
    return 1;
}
void coop_sync_untake(CoopSync *engine, const CoopApply *value) { (void)engine; (void)value; untaken++; }
void coop_sync_pool_wrote(CoopSync *engine, uint32_t hash, int32_t value) { (void)engine; (void)hash; (void)value; }
const char *coop_cat_name(int category) { (void)category; return "items"; }
static const GFlag *flag_by_hash(uint32_t hash) { return hash == flag.hash ? &flag : NULL; }
static int int_pending(Ctx *ctx, uint64_t mgr, uint32_t hash) { (void)ctx; (void)mgr; (void)hash; guest_calls++; return 0; }
static int32_t raw_of(Ctx *ctx, const GFlag *f) { (void)ctx; (void)f; guest_calls++; return 0; }
static int apply_value(const GFlag *f, const CoopApply *value, int32_t raw, int32_t *out) { (void)raw; *out = value->value; return f != NULL; }
static int mends;
static volatile int hos_oot_coop_kit_active, hos_oot_coop_meter_wanted;
static void mend_note(uint32_t hash, int32_t value) { (void)hash; (void)value; }
static void meter_note(int32_t value) { (void)value; }
static int mend_lift(Ctx *ctx, uint64_t mgr) { (void)ctx; (void)mgr; if (!G.mend_lift) return 0; assert(locked); mends++; return 1; }
static int mend_ocarina(Ctx *ctx, uint64_t mgr) { (void)ctx; (void)mgr; if (!G.mend_ocarina) return 0; assert(locked); mends += 100; return 1; }
/* the meter's mend (the game's own pickup, given from Link's update): once, then nothing is wanted any more */
static int mend_meter(Ctx *ctx, uint64_t mgr) {
    (void)ctx; if (!G.meter_want) return 0; assert(locked && mgr == 1234); mends += 10000; G.meter_want = 0; hos_oot_coop_meter_wanted = 0; return 1;
}
static int set_flag(Ctx *ctx, uint64_t mgr, int integer, uint32_t hash, int32_t value) {
    (void)ctx; (void)mgr; (void)integer; assert(locked && hash == 123 && value == 1); writes++; guest_calls++; return 1;
}
@@PRODUCTION@@
int main(void) {
    Ctx ctx = {0};
    G.eng = (CoopSync *)(uintptr_t)1;
    apply(&ctx, 1234); assert(!takes && !guest_calls && !writes);
    G.open = G.bound = G.gate = G.loaded = 1;
    G.save_generation = 1; G.area_generation = 1;
    room.state = COOP_JOINED; room.session = 101; room.n = 1;
    room.member[0].id = 2; room.member[0].session = 202;
    G.view = room;
    current.token = 9; current.accepted = 1; current.rules.epoch = 3;
    terms_on = 1;
    apply(&ctx, 1234); assert(takes == 1 && writes == 1 && !locked);
    assert(!G.presence);   // missing permission is not the registry default
    presence_rule_present = 1;
    gameplay_context_locked(); assert(!G.presence);   // explicit off
    presence_rule_value = 1;
    gameplay_context_locked(); assert(G.presence == 1);
    presence_rule_value = COOP_PRESENCE_ADULT_BODY;
    gameplay_context_locked(); assert(G.presence == COOP_PRESENCE_ADULT_BODY);
    presence_rule_value = COOP_PRESENCE_SUPPORTED;
    gameplay_context_locked(); assert(G.presence == COOP_PRESENCE_SUPPORTED);
    presence_rule_value = COOP_PRESENCE_EQUIPMENT;
    gameplay_context_locked(); assert(!G.presence); // gear alone grants no position/body capability
    presence_rule_value = COOP_PRESENCE_SUPPORTED;
    gameplay_context_locked(); assert(G.presence);
    assert(!(G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY));
    warp_rule_present = 1;
    gameplay_context_locked(); assert(!(G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY));
    warp_rule_value = 1;
    gameplay_context_locked(); assert(G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY);
    current.accepted = 0;   /* a newcomer waits: the terms are accepted, the whole offer is not: Go to friend's capability stays, the durable one goes */
    gameplay_context_locked(); assert((G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY) && !(G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE) && G.presence);
    assert(!G.gameplay.context.offer && !G.gameplay.context.rules_epoch);
    current.accepted = 1;
    gameplay_context_locked(); assert((G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY) && (G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE));
    assert(G.gameplay.context.offer == current.token && G.gameplay.context.rules_epoch == current.rules.epoch);
    terms_on = 0; gameplay_context_locked(); assert(!G.gameplay.context.capabilities); terms_on = 1;   /* the terms withdrawn take it all */
    warp_rule_value = 2;
    gameplay_context_locked(); assert(!(G.gameplay.context.capabilities & COOP_GAMEPLAY_TEMPORARY));
    warp_rule_present = warp_rule_value = 0;
    G.save_generation = 0;
    gameplay_context_locked(); assert(!G.presence);   // invalid native context fails closed
    G.save_generation = 1, presence_rule_value = 0;
    gameplay_context_locked(); assert(!G.presence);
    cancel_after_take = 1;
    const int before = guest_calls;
    apply(&ctx, 1234); assert(takes == 2 && writes == 1 && guest_calls == before && !locked);
    cancel_after_take = 0;
    current.accepted = 0;
    apply(&ctx, 1234); assert(takes == 2 && guest_calls == before && writes == 1);
    current.accepted = 1; G.gate = 0;
    apply(&ctx, 1234); assert(takes == 2 && guest_calls == before && writes == 1);
    G.gate = 1; temporary = 1;
    apply(&ctx, 1234); assert(takes == 2 && guest_calls == before && writes == 1 && !G.gameplay.context.capabilities);
    current.accepted = 0; current.presence_accepted = 1;
    presence_rule_value = COOP_PRESENCE_SUPPORTED;
    warp_rule_present = warp_rule_value = 1;
    apply(&ctx, 1234);
    assert(takes == 2 && guest_calls == before && writes == 1);
    assert(G.gameplay.context.capabilities == COOP_GAMEPLAY_PRESENTATION); // see/talk, even with warp enabled, is not kit consent
    G.kit_offer = current.token; G.kit_epoch = current.rules.epoch;
    G.kit_session = room.session; G.kit_generation = G.save_generation;
    gameplay_context_locked();
    assert(G.gameplay.context.capabilities == (COOP_GAMEPLAY_PRESENTATION | COOP_GAMEPLAY_TEMPORARY));
    apply(&ctx, 1234); assert(takes == 2 && guest_calls == before && writes == 1); // even kit consent grants no durable writer
    for (int stale = 0; stale < 4; stale++) {
        if (stale == 0) G.kit_offer++;
        if (stale == 1) G.kit_epoch++;
        if (stale == 2) G.kit_session++;
        if (stale == 3) G.kit_generation++;
        gameplay_context_locked(); assert(G.gameplay.context.capabilities == COOP_GAMEPLAY_PRESENTATION);
        G.kit_offer = current.token; G.kit_epoch = current.rules.epoch;
        G.kit_session = room.session; G.kit_generation = G.save_generation;
    }
    current.presence_accepted = 0;
    gameplay_context_locked(); assert(!G.gameplay.context.capabilities); // a kit stamp cannot revive revoked see/talk consent
    assert(!untaken);
    // what the room's items still need (lift grade, ocarina's name) is asked through the same writer's ticket, once a frame, only while it is held
    temporary = 0; current.accepted = 1; current.presence_accepted = 1; G.gate = 1; G.mend_lift = G.mend_ocarina = 0;
    apply(&ctx, 1234); assert(mends == 0 && !locked);   // nothing waits for a mend: no request
    G.mend_lift = 5; apply(&ctx, 1234); assert(mends == 1 && !locked);
    G.mend_lift = 0; G.mend_ocarina = 5; apply(&ctx, 1234); assert(mends == 101 && !locked);   // an ocarina's name waits: asked through the same ticket
    G.gate = 0; G.mend_lift = 5; G.mend_ocarina = 5; apply(&ctx, 1234); assert(mends == 101 && !locked);   // no ticket (the game is not being played): none
    // the room's meter size waits for Link's update (another thread than the present): the game's own pickup is asked through the same writer's
    // ticket, the progress one, and only while it is held: not before a size is wanted, not with sync off, not on a temporary copy, not after consent
    // was revoked, not for a save that is not bound
    G.mend_lift = G.mend_ocarina = 0; G.gate = 1; G.on = 1; G.mgr = 1234; temporary = 0; current.accepted = current.presence_accepted = 1;
    apply(&ctx, 1234); assert(G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE && !locked);
    const int base_mends = mends;
    hos_oot_coop_meter_update(&ctx); assert(mends == base_mends && !locked);   // nothing wanted: the lock is not even tried
    G.meter_want = 240; hos_oot_coop_meter_wanted = 1;
    G.on = 0; hos_oot_coop_meter_update(&ctx); assert(mends == base_mends && !locked && G.meter_want == 240); G.on = 1;
    G.mgr = 0; hos_oot_coop_meter_update(&ctx); assert(mends == base_mends && G.meter_want == 240); G.mgr = 1234;
    G.bound = 0; hos_oot_coop_meter_update(&ctx); assert(mends == base_mends && G.meter_want == 240); G.bound = 1;
    // (a copy: no progress is shared; the durable ticket does not survive it, and the present publishes it again once the save is a normal one)
    temporary = 1; hos_oot_coop_meter_update(&ctx); assert(mends == base_mends && G.meter_want == 240 && !locked && !(G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE));
    temporary = 0; apply(&ctx, 1234); assert(G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE);
    hos_oot_coop_meter_update(&ctx); assert(mends == base_mends + 10000 && !G.meter_want && !hos_oot_coop_meter_wanted && !locked);   // asked once, with the manager
    G.meter_want = 240; hos_oot_coop_meter_wanted = 1;
    current.accepted = 0; hos_oot_coop_meter_update(&ctx);   // the whole offer's acceptance withdrawn since the last present: seen first, no durable ticket (the terms stand: only the temporary capability stays)
    assert(mends == base_mends + 10000 && G.meter_want == 240 && !(G.gameplay.context.capabilities & COOP_GAMEPLAY_DURABLE) && !locked);
    terms_on = 0; hos_oot_coop_meter_update(&ctx);   // the terms withdrawn too: nothing at all, still no ticket
    assert(mends == base_mends + 10000 && G.meter_want == 240 && !G.gameplay.context.capabilities && !locked);
    terms_on = 1; current.accepted = 1; hos_oot_coop_meter_update(&ctx); assert(mends == base_mends + 10000 && G.meter_want == 240);   // (the present publishes it again)
    apply(&ctx, 1234); hos_oot_coop_meter_update(&ctx); assert(mends == base_mends + 20000 && !G.meter_want && !locked);
    G.meter_want = 240; hos_oot_coop_meter_wanted = 1; G.gate = 0; apply(&ctx, 1234);   // the game is not being played: the present closed the context
    hos_oot_coop_meter_update(&ctx); assert(mends == base_mends + 20000 && G.meter_want == 240 && !locked);
    G.gate = 1; G.meter_want = 0; hos_oot_coop_meter_wanted = 0;
    puts("PASS: actual progress apply uses one registered writer; off, revoked queued ticket, revoked acceptance and invalid game context make no native calls; "
         "the meter's give from Link's update uses the same ticket and never runs on a temporary copy");
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    args = p.parse_args()
    spec = importlib.util.spec_from_file_location("oot_fixture", ROOT / "tests/test_oot_coop.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    source = (args.source_root / "host/oot_coop.c").read_text()
    # (the writer, the meter's hook and what they need of the engine, cut out of the source by their text)
    markers = ["#define F_MAGIC_SIZE", "typedef struct { Ctx *ctx; uint64_t mgr; } ProgressWrite;", "static int progress_write(",
               "static int presentation_locked(", "static int kit_consent_locked(", "static void gameplay_revoke_locked(",
               "static void gameplay_context_locked(", "static void apply(", "void hos_oot_coop_meter_update("]
    production = "\n".join(module.piece(source, marker) for marker in markers)
    with tempfile.TemporaryDirectory(prefix="coop-progress-owner-") as name:
        folder = Path(name)
        fixture, exe = folder / "fixture.c", folder / "fixture.exe"
        fixture.write_text(FIXTURE.replace("@@PRODUCTION@@", production))
        subprocess.run([args.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(args.source_root / "host"),
                        str(fixture), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
