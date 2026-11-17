"""Execute the temporary kit's actual acceptance/owner dispatch boundary without a game."""
import argparse
import importlib.util
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "coop.h"
#include "coop_gameplay.h"
#include "oot_coop_kit.h"
typedef struct { int unused; } Ctx;
static struct {
    int lock, on, bound, loaded, gate, presence, scene;
    CoopSync *eng;
    CoopGameplay gameplay;
    OotCoopKitRun kit;
    OotCoopKitWork kit_work;
    uint32_t kit_offer, kit_epoch;
    uint64_t kit_session, kit_generation, save_generation, area_generation;
    CoopView view;
} G;
static int locked, native_calls, temporary = 1, busy;   /* busy: that many more refusals of the lock (negative: always) */
static unsigned sleeps;
static uint64_t now_ms = 1;
static volatile int hos_oot_coop_kit_active;
static CoopOffer current;
static CoopView room;
static int TryAcquireSRWLockExclusive(int *lock) { (void)lock; if (busy) { if (busy > 0) busy--; return 0; } assert(!locked); locked = 1; return 1; }
static void ReleaseSRWLockExclusive(int *lock) { (void)lock; assert(locked); locked = 0; }
static uint64_t coop_now_ms(void) { return now_ms; }
static void coop_sleep_ms(uint32_t ms) { sleeps++; now_ms += ms; }
static char last_log[400];      /* the last line the game would have logged */
static void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf(last_log, sizeof last_log, fmt, ap); va_end(ap); }
int coop_profile_active(void) { return temporary; }
void coop_view_get(CoopView *out) { *out = room; }
void coop_sync_temporary(CoopSync *s, int active) { (void)s; (void)active; }
/* what the stubbed engine presents: on a copy, the terms once the player accepted to see and talk, and the member it recorded */
int coop_sync_presence(CoopSync *s, CoopPresence *out, uint64_t now) {
    (void)s; (void)now; memset(out, 0, sizeof *out);
    if (!current.presence_accepted) return 0;
    out->terms = 5, out->members = 1u << 2, out->session[2] = 202, out->rules = current.rules;
    return 1;
}
int coop_sync_offer(CoopSync *s, CoopOffer *out, uint64_t now) { (void)s; (void)now; *out = current; return current.token != 0; }
int coop_sync_open(CoopSync *s) { (void)s; return 0; }
int coop_sync_member_accepted(const CoopSync *s, int id, uint64_t session) { (void)s; (void)id; (void)session; return 0; }
int oot_coop_kit_step(Ctx *c, OotCoopKitRun *r, const OotCoopKitWork *w) {
    (void)c; assert(locked && temporary && w->kit.bits == 3 && w->kit.age == 0);
    if (r->state == OOT_KIT_CANCELLED) return 0;
    native_calls++; r->state = OOT_KIT_READY; r->offer = w->offer; r->epoch = w->epoch; r->generation = w->generation;
    return 1;
}
@@REGISTRY@@
@@PRODUCTION@@
static void setup(void) {
    memset(&G, 0, sizeof G); memset(&current, 0, sizeof current); memset(&room, 0, sizeof room);
    temporary=1; G.on=G.bound=G.loaded=G.gate=1; G.eng=(CoopSync *)(uintptr_t)1;
    G.save_generation=G.area_generation=1;
    room.state=COOP_JOINED; room.session=101; room.n=1; room.member[0].id=2; room.member[0].session=202;
    G.view=room; current.token=7; current.rules.epoch=8;
    assert(coop_feature_set(&current.rules,32,0)); assert(coop_feature_set(&current.rules,40,3));
    assert(coop_feature_set(&current.rules,83,1)); assert(coop_feature_set(&current.rules,COOP_RULE_PRESENCE,1));
    native_calls=0; hos_oot_coop_kit_active=0;
}
static void frame(Ctx *c, int open) {
    TryAcquireSRWLockExclusive(&G.lock); gameplay_context_locked(); ReleaseSRWLockExclusive(&G.lock);
    temporary_kit_present(c,10,open);
}
static void accept_kit(Ctx *c) {
    char stamp[64]; current.presence_accepted=1; frame(c,1);
    assert(hos_oot_coop_kit_token(stamp,sizeof stamp) && hos_oot_coop_kit_accept(stamp,current.token));
    frame(c,1);
}
int main(void) {
    Ctx c={0}; char stamp[64]; setup(); G.on=0; hos_oot_coop_kit_update(&c); assert(!native_calls); G.on=1;
    frame(&c,1); hos_oot_coop_kit_update(&c); assert(!native_calls && !G.gameplay.context.capabilities);
    current.presence_accepted=1; frame(&c,1); hos_oot_coop_kit_update(&c);
    assert(!native_calls && G.gameplay.context.capabilities==COOP_GAMEPLAY_PRESENTATION); /* presence alone is not a kit */
    accept_kit(&c); CoopGameplayTicket stale;
    assert(coop_gameplay_ticket(&G.gameplay,COOP_GAMEPLAY_KIT,0,101,&stale));
    assert(!hos_oot_coop_kit_ready(7,8)); hos_oot_coop_kit_update(&c); assert(native_calls==1 && hos_oot_coop_kit_ready(7,8));
    { /* (hold: B's Ready was refused as "kit is not verified" with a verified kit: the look takes the lock with a TryAcquire, and a busy lock read as no) the look tells
         a busy lock from a no, names the condition that failed, and waits a busy lock out for the time it is given (the PvP update's own look gives none) */
        char why[200];
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==1);
        busy=-1; sleeps=0;
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==-1 && strstr(why,"busy") && !sleeps && !hos_oot_coop_kit_ready(7,8));
        now_ms=1000; sleeps=0;
        assert(hos_oot_coop_kit_check(7,8,600,why,sizeof why)==-1 && strstr(why,"busy") && sleeps>=1 && now_ms-1000<=601);
        busy=3; sleeps=0; now_ms=1000;
        assert(hos_oot_coop_kit_check(7,8,600,why,sizeof why)==1 && sleeps==3 && !busy && !locked);
        busy=0;
        { /* (PvP hold: A's Ready was refused "Accept these signed terms first" while the room's lock was only busy) the presentation look tells a busy lock (-1) from "not presented" (0) and waits a
             busy lock out for the time it is given; the plain look (the adapter's, every quarter second) never waits and is unchanged: 0 when the lock is busy */
            CoopRules prules; uint32_t pmembers;
            busy=-1; sleeps=0; now_ms=1000;
            assert(hos_oot_coop_presentation_wait(&prules,&pmembers,0)==-1 && !sleeps && !hos_oot_coop_presentation(&prules,&pmembers) && !pmembers);
            assert(hos_oot_coop_presentation_wait(&prules,&pmembers,600)==-1 && sleeps>=1 && now_ms-1000<=601);
            busy=3; sleeps=0; now_ms=1000;
            assert(hos_oot_coop_presentation_wait(&prules,&pmembers,600)>=0 && sleeps==3 && !busy && !locked);
            busy=0;
        }
        assert(hos_oot_coop_kit_check(8,8,0,why,sizeof why)==0 && strstr(why,"offer") && !locked);
        assert(hos_oot_coop_kit_check(7,9,0,why,sizeof why)==0 && strstr(why,"epoch"));
        G.kit.generation++; assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==0 && strstr(why,"generation")); G.kit.generation--;
        { const unsigned caps=G.gameplay.context.capabilities; G.gameplay.context.capabilities &= ~COOP_GAMEPLAY_TEMPORARY;
          assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==0 && strstr(why,"capabilit")); G.gameplay.context.capabilities=caps; }
        G.kit.state=OOT_KIT_APPLYING; assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==0 && strstr(why,"state")); G.kit.state=OOT_KIT_READY;
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==1 && hos_oot_coop_kit_ready(7,8));
    }
    frame(&c,1); hos_oot_coop_kit_update(&c); assert(native_calls==1);
    current.presence_accepted=0; gameplay_revoke_locked(&room);
    assert(!hos_oot_coop_kit_ready(7,8) && G.kit.state==OOT_KIT_CANCELLED);
    /* (hold n6: A's ready kit was cancelled with no line in its log, 11 s before its first Ready; the only other place that cancels a setup logs it) a kit cancelled by the
       room's context says so and why */
    assert(strstr(last_log,"coop: kit: setup cancelled") && strstr(last_log,"presence") && strstr(last_log,"restart a temporary baseline"));
    { /* (hold n4: after the other player left and came back and both accepted again, a Ready on both games said only "the kit's state is 4, not ready (2)": state 4 is
         CANCELLED, the setup does not come back by itself (the reaccept below gives nothing), and nobody was told what to do; hold n5: a map change cancels it the same
         way, so the words name it too) the words say the setup was cancelled when the room or the game changed (a player left or came back, a map change, a load)
         and what gets a kit again; the number stays, docs/coop.md names it */
        char why[200];
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==0 && strstr(why,"the kit's state is 4, not ready (2)") && strstr(why,"cancelled") && strstr(why,"a player left") &&
               strstr(why,"a map change") && strstr(why,"a load") && strstr(why,"new temporary copy") && strlen(why)<190);
    }
    assert(!coop_gameplay_dispatch(&G.gameplay,&stale,&G.kit_work,sizeof G.kit_work,&c));
    accept_kit(&c); hos_oot_coop_kit_update(&c); assert(native_calls==1); /* reaccept never gives again */
    for(int changed=0;changed<4;changed++) {
        setup(); accept_kit(&c); assert(hos_oot_coop_kit_token(stamp,sizeof stamp));
        if(changed==0)current.rules.epoch++;
        if(changed==1)room.state=COOP_LEFT;
        if(changed==2)room.session++;
        if(changed==3)G.save_generation++;
        assert(!hos_oot_coop_kit_accept(stamp,7)); hos_oot_coop_kit_update(&c);
        /* the kit's consent is bound to the whole offer, its charter epoch and this save, and ends with any of them; see and talk, bound to the room's
           terms, goes on over the charter's epoch (an admission) and over a save's generation, and ends only with the room itself (leave, session) */
        assert(!native_calls && G.gameplay.context.capabilities == (changed == 0 || changed == 3 ? COOP_GAMEPLAY_PRESENTATION : 0));
    }
    setup(); accept_kit(&c); frame(&c,0); hos_oot_coop_kit_update(&c); assert(!native_calls);
    { /* (holds n6 and n7: a game that stopped ticking for 5 to 7 s lost its ready kit for good, and with it the next duel in that copy) a stall, the game's play clock not ticking
         while the scene stands (the gate closed, the scene still there), ends a round but keeps the kit; a load, a map change or a transition (no scene) still cancel it */
        char why[200];
        setup(); accept_kit(&c); hos_oot_coop_kit_update(&c); assert(native_calls==1 && hos_oot_coop_kit_ready(7,8));
        G.scene=1; G.gate=0; temporary_kit_present(&c,10,0);
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==1 && G.kit.state==OOT_KIT_READY);
        G.gate=1; temporary_kit_present(&c,10,1);
        assert(hos_oot_coop_kit_ready(7,8));
        G.scene=0; G.gate=0; temporary_kit_present(&c,10,0);
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==0 && G.kit.state==OOT_KIT_CANCELLED && strstr(why,"cancelled"));
    }
    { /* (hold n9: a revived player's kit was cancelled in the death event, `no kit consent is recorded`, so his next Ready was refused and the other game counted down alone) an event,
         a death's or a conversation's, with the scene standing and the gate open (not safe to play, but the same scene) ends a round and keeps the kit; a load, a map change or Link
         out of the world (no scene) still cancel it */
        char why[200];
        setup(); accept_kit(&c); hos_oot_coop_kit_update(&c); assert(native_calls==1 && hos_oot_coop_kit_ready(7,8));
        G.scene=1; G.gate=1; temporary_kit_present(&c,10,0);      /* safe is 0 with the gate open: an event */
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==1 && G.kit.state==OOT_KIT_READY);
        G.scene=0; G.gate=0; temporary_kit_present(&c,10,0);
        assert(hos_oot_coop_kit_check(7,8,0,why,sizeof why)==0 && G.kit.state==OOT_KIT_CANCELLED);
    }
    setup(); current.presence_accepted=1; assert(coop_feature_set(&current.rules,40,16));
    assert(!hos_oot_coop_kit_token(stamp,sizeof stamp)); frame(&c,1); hos_oot_coop_kit_update(&c); assert(!native_calls);
    setup(); current.presence_accepted=1; assert(hos_oot_coop_kit_token(stamp,sizeof stamp)); temporary=0;
    assert(!hos_oot_coop_kit_accept(stamp,7) && !hos_oot_coop_kit_token(stamp,sizeof stamp));
    CoopOffer o; assert(!offer_of(&o,1) && strstr(o.refusal,"Temporary save")); temporary=1; assert(offer_of(&o,1));
    { /* (hold n7: both games stalled for 5 to 7 s in the same minute, the duel was interrupted for the play flag, and each kit was cancelled with the line "the kit's consent
         no longer holds", which does not say which part of the consent) the line names the part: here the save's generation moved under a ready kit */
        setup(); accept_kit(&c); hos_oot_coop_kit_update(&c); assert(native_calls==1 && hos_oot_coop_kit_ready(7,8));
        G.save_generation++; gameplay_revoke_locked(&room);
        assert(G.kit.state==OOT_KIT_CANCELLED && strstr(last_log,"setup cancelled") && strstr(last_log,"the save was loaded again or its tables were rebuilt"));
        setup(); accept_kit(&c); hos_oot_coop_kit_update(&c); assert(native_calls==1 && hos_oot_coop_kit_ready(7,8));
        G.kit_session++; gameplay_revoke_locked(&room);
        assert(G.kit.state==OOT_KIT_CANCELLED && strstr(last_log,"the kit's consent was given in another room session"));
    }
    puts("PASS: kit requires explicit copy consent; presence-only, wrong generation, normal save, epoch/session/leave, stale ticket, off, repeat and unsupported kit refuse");
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    a = p.parse_args()
    spec = importlib.util.spec_from_file_location("oot_fixture", ROOT / "tests/test_oot_coop.py")
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    source = (a.source_root / "host/oot_coop.c").read_text()
    functions = ["static int presentation_locked(", "static int kit_consent_locked(", "static const char *kit_consent_why(", "static int kit_stamp_locked(",
                 "int hos_oot_coop_kit_token(", "int hos_oot_coop_kit_accept(", "static void gameplay_revoke_locked(",
                 "static int offer_of(", "static void gameplay_context_locked(", "static int kit_write(",
                 "static void temporary_kit_present(", "void hos_oot_coop_kit_update(", "int hos_oot_coop_kit_check(", "int hos_oot_coop_kit_ready(",
                 "int hos_oot_coop_presentation_wait(", "int hos_oot_coop_presentation("]
    production = "\n".join(helper.piece(source, marker) for marker in functions)
    state = (a.source_root / "host/coop_state.c").read_text()
    registry = state[state.index("// Add each lane's definitions"):state.index("static void features_write(")]
    registry = registry.replace(helper.piece(state, "static int features_equal("), "")
    with tempfile.TemporaryDirectory(prefix="coop-kit-gate-") as name:
        folder = Path(name)
        c, exe = folder / "fixture.c", folder / "fixture.exe"
        c.write_text(FIXTURE.replace("@@REGISTRY@@", registry).replace("@@PRODUCTION@@", production))
        subprocess.run([a.cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        "-I" + str(a.source_root / "host"), str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
