"""Down but not out's HUD, the host's side (host/oot_coop_downed_hud.c, compiled as it is from its marker on, with stand-ins for the lock and the clock).
What it shows: what the numbers of a frame mean for the screen (nothing while the layer is not live; down: the seconds left rounded up and capped, the helper's
name and ring only for a member who is one; watching: the watched member's name or none; up beside a downed member: his name and his ring; out and unknown states
nothing; names cut at their end), and the hand-over to the renderer (a publish is read back whole, a publish of nothing or NULL takes it back at once, an old one
(400 ms) is not shown, and the callback's off path takes no lock). --mutations compiles deliberately broken copies; each must fail.

    python -I -B tests/test_oot_coop_downed_hud.py [--cc gcc] [--mutations]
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
        # One byte, not zero (as tests/test_oot_coop_downed.py and hs-nocore.sh do): with zero the kernel still hands a crash to systemd-coredump and every deliberate abort leaves a desktop notification
        hard = resource.getrlimit(resource.RLIMIT_CORE)[1]
        resource.setrlimit(resource.RLIMIT_CORE, (1 if hard == resource.RLIM_INFINITY or hard >= 1 else 0, hard))
else:
    no_cores = None

RUN_ALL_ARGS = ["--cc", "gcc", "--mutations"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "coop_downed.h"
#include "oot_coop_downed_hud.h"

typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int held, acquires;
static void AcquireSRWLockExclusive(SRWLOCK *l) { assert(!*l); *l = 1; held++; acquires++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { assert(*l); *l = 0; held--; }
static uint64_t now_ms = 1000000;
static uint64_t coop_now_ms(void) { return now_ms; }

@@HUD@@

static OotCoopDownedHudIn base(void) {
    OotCoopDownedHudIn in;
    memset(&in, 0, sizeof in);
    in.live = 1;
    snprintf(in.names[0], sizeof in.names[0], "Nobody");   /* (row 0 is no member's: a number of 0 must never show it) */
    for (int i = 1; i <= OOT_HUD_MEMBERS; i++) snprintf(in.names[i], sizeof in.names[i], "Player%d", i);
    return in;
}
static MkwVkCoopDownedHud made(const OotCoopDownedHudIn *in) {
    MkwVkCoopDownedHud out;
    memset(&out, 0xAB, sizeof out);
    oot_coop_downed_hud_make(in, &out);
    return out;
}
static int nothing(const MkwVkCoopDownedHud *h) {
    static const MkwVkCoopDownedHud zero;
    return !memcmp(h, &zero, sizeof zero);
}
static int shows_nothing(const OotCoopDownedHudIn *in) {
    const MkwVkCoopDownedHud h = made(in);
    return nothing(&h);
}
int main(void) {
    // ---- not live: nothing, whatever the numbers say
    {
        OotCoopDownedHudIn in = base();
        in.live = 0; in.state = COOP_DOWNED_STATE_DOWNED; in.left_us = 5000000; in.reviver = 2; in.progress = 9;
        assert(shows_nothing(&in));
        in.state = COOP_DOWNED_STATE_SPECTATING; in.watching = 3;
        assert(shows_nothing(&in));
        in.state = COOP_DOWNED_STATE_UP; in.revive_target = 3;
        assert(shows_nothing(&in));
    }
    // ---- down: the seconds left, rounded up and capped
    {
        const struct { uint64_t us; uint16_t s; } t[] = {{0, 0}, {1, 1}, {999999, 1}, {1000000, 1}, {1000001, 2}, {41000000, 41}, {41500000, 42}, {65535000000ull, 65535},
                                                         {65535000001ull, 65535}, {65536000000ull, 65535}, {UINT64_MAX, 65535}};
        for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
            OotCoopDownedHudIn in = base();
            in.state = COOP_DOWNED_STATE_DOWNED; in.left_us = t[i].us;
            const MkwVkCoopDownedHud h = made(&in);
            assert(h.kind == HOS_COOP_HUD_DOWN && h.left_s == t[i].s && !h.helped && !h.progress && !h.name[0]);
        }
    }
    // ---- down and helped: the helper's name and the ring; only a member can help, and the ring is the helper's
    {
        OotCoopDownedHudIn in = base();
        in.state = COOP_DOWNED_STATE_DOWNED; in.left_us = 41000000; in.progress = 128; in.revive_target = 4; in.target_progress = 77; in.watching = 5;
        in.reviver = 0;
        MkwVkCoopDownedHud h = made(&in);
        assert(h.kind == HOS_COOP_HUD_DOWN && !h.helped && h.progress == 0 && !h.name[0]);                        // nobody helps: the ring of nobody is not drawn
        for (int r = 1; r <= OOT_HUD_MEMBERS; r++) {
            in.reviver = (uint8_t)r;
            h = made(&in);
            char want[32]; snprintf(want, sizeof want, "Player%d", r);
            assert(h.kind == HOS_COOP_HUD_DOWN && h.left_s == 41 && h.helped == 1 && h.progress == 128 && !strcmp(h.name, want));
        }
        in.reviver = OOT_HUD_MEMBERS + 1;
        h = made(&in);
        assert(h.kind == HOS_COOP_HUD_DOWN && !h.helped && !h.progress && !h.name[0]);                            // a number that is no member
        in.reviver = 255;
        h = made(&in);
        assert(!h.helped && !h.name[0]);
        in.reviver = 2; in.progress = 255;
        h = made(&in);
        assert(h.progress == 255 && h.helped);
        in.progress = 0;
        h = made(&in);
        assert(h.helped == 1 && h.progress == 0);                                                                  // helped, the ring not yet begun
    }
    // ---- watching: the watched member's name, or none
    {
        OotCoopDownedHudIn in = base();
        in.state = COOP_DOWNED_STATE_SPECTATING; in.left_us = 9000000; in.reviver = 2; in.progress = 50; in.revive_target = 3; in.target_progress = 90;
        in.watching = 0;
        MkwVkCoopDownedHud h = made(&in);
        assert(h.kind == HOS_COOP_HUD_WATCH && !h.name[0] && !h.left_s && !h.helped && !h.progress);
        for (int w = 1; w <= OOT_HUD_MEMBERS; w++) {
            in.watching = (uint8_t)w;
            h = made(&in);
            char want[32]; snprintf(want, sizeof want, "Player%d", w);
            assert(h.kind == HOS_COOP_HUD_WATCH && !strcmp(h.name, want) && !h.left_s && !h.helped && !h.progress);
        }
        in.watching = OOT_HUD_MEMBERS + 1;
        h = made(&in);
        assert(h.kind == HOS_COOP_HUD_WATCH && !h.name[0]);
    }
    // ---- up beside a downed member: his name and his ring
    {
        OotCoopDownedHudIn in = base();
        in.state = COOP_DOWNED_STATE_UP; in.left_us = 9000000; in.reviver = 2; in.progress = 50; in.watching = 6;
        in.revive_target = 0; in.target_progress = 90;
        assert(shows_nothing(&in));                                                                               // nobody to help: nothing
        for (int t = 1; t <= OOT_HUD_MEMBERS; t++) {
            in.revive_target = (uint8_t)t;
            const MkwVkCoopDownedHud h = made(&in);
            char want[32]; snprintf(want, sizeof want, "Player%d", t);
            assert(h.kind == HOS_COOP_HUD_REVIVE && h.progress == 90 && !strcmp(h.name, want) && !h.left_s && !h.helped);
        }
        in.revive_target = OOT_HUD_MEMBERS + 1;
        assert(shows_nothing(&in));
        in.revive_target = 3; in.target_progress = 0;
        MkwVkCoopDownedHud h = made(&in);
        assert(h.kind == HOS_COOP_HUD_REVIVE && h.progress == 0);                                                  // beside him, not yet holding
    }
    // ---- out, an unknown state, and a target of a player who is not up: nothing, or the player's own state first
    {
        OotCoopDownedHudIn in = base();
        in.state = COOP_DOWNED_STATE_OUT; in.left_us = 9000000; in.reviver = 2; in.watching = 3; in.revive_target = 4;
        assert(shows_nothing(&in));
        in.state = 4;
        assert(shows_nothing(&in));
        in.state = 255;
        assert(shows_nothing(&in));
        in.state = COOP_DOWNED_STATE_DOWNED;
        assert(made(&in).kind == HOS_COOP_HUD_DOWN);                                                              // down, he cannot revive: his own state is the one shown
        in.state = COOP_DOWNED_STATE_SPECTATING;
        assert(made(&in).kind == HOS_COOP_HUD_WATCH);
    }
    // ---- names are cut at their end
    {
        OotCoopDownedHudIn in = base();
        memset(in.names[2], 'W', sizeof in.names[2]);
        in.state = COOP_DOWNED_STATE_SPECTATING; in.watching = 2;
        MkwVkCoopDownedHud h = made(&in);
        assert(h.name[sizeof h.name - 1] == 0 && strlen(h.name) == sizeof h.name - 1);
        in.state = COOP_DOWNED_STATE_DOWNED; in.reviver = 2;
        h = made(&in);
        assert(h.name[sizeof h.name - 1] == 0 && strlen(h.name) == sizeof h.name - 1);
        in.state = COOP_DOWNED_STATE_UP; in.revive_target = 2;
        h = made(&in);
        assert(h.name[sizeof h.name - 1] == 0 && strlen(h.name) == sizeof h.name - 1);
    }
    // ---- the hand-over: nothing before anything is published, and the callback's off path takes no lock
    {
        MkwVkCoopDownedHud out;
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 0 && nothing(&out) && acquires == 0);
        oot_coop_downed_hud_publish(NULL);
        assert(acquires == 0);                                                                                    // nothing shown, nothing to take back: no lock
        OotCoopDownedHudIn up = base();                                                                          // up and beside nobody: a frame that shows nothing
        oot_coop_downed_hud_publish(&up);
        assert(acquires == 0);
        OotCoopDownedHudIn off = base();
        off.live = 0; off.state = COOP_DOWNED_STATE_DOWNED; off.left_us = 5000000;
        oot_coop_downed_hud_publish(&off);
        assert(acquires == 0);
        // a published frame is read back whole
        OotCoopDownedHudIn down = base();
        down.state = COOP_DOWNED_STATE_DOWNED; down.left_us = 41000000; down.reviver = 3; down.progress = 100;
        oot_coop_downed_hud_publish(&down);
        assert(acquires == 1 && held == 0);
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 1 && held == 0 && acquires == 2);
        assert(out.kind == HOS_COOP_HUD_DOWN && out.left_s == 41 && out.helped == 1 && out.progress == 100 && !strcmp(out.name, "Player3"));
        // 399 ms on it is still shown, 400 ms on it is not (Link's update stopped), and the callback leaves nothing behind
        now_ms += 399;
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 1 && out.kind == HOS_COOP_HUD_DOWN);
        now_ms += 1;
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 0 && nothing(&out) && held == 0);
        // the next frame brings it back, with the new numbers, and the new time
        down.left_us = 40000000; down.reviver = 0;
        oot_coop_downed_hud_publish(&down);
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 1 && out.left_s == 40 && !out.helped && !out.name[0]);
        now_ms += 399;
        assert(hos_coop_downed_hud(&out) == 1);
        // another situation replaces it whole
        OotCoopDownedHudIn watch = base();
        watch.state = COOP_DOWNED_STATE_SPECTATING; watch.watching = 5;
        oot_coop_downed_hud_publish(&watch);
        assert(hos_coop_downed_hud(&out) == 1 && out.kind == HOS_COOP_HUD_WATCH && !strcmp(out.name, "Player5") && !out.left_s && !out.helped);
        // a frame that shows nothing takes it back at once, and the off path is then one read
        const int before = acquires;
        oot_coop_downed_hud_publish(&up);
        assert(acquires == before + 1);                                                                           // the take-back itself
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 0 && nothing(&out) && acquires == before + 1);                       // and now no lock
        oot_coop_downed_hud_publish(&up);
        assert(acquires == before + 1);
        // NULL (the layer is off) takes it back as well
        oot_coop_downed_hud_publish(&watch);
        assert(hos_coop_downed_hud(&out) == 1);
        const int shown = acquires;
        oot_coop_downed_hud_publish(NULL);
        assert(acquires == shown + 1 && held == 0);
        memset(&out, 0xAB, sizeof out);
        assert(hos_coop_downed_hud(&out) == 0 && nothing(&out) && acquires == shown + 1);
        // not live takes it back too
        oot_coop_downed_hud_publish(&watch);
        assert(hos_coop_downed_hud(&out) == 1);
        oot_coop_downed_hud_publish(&off);
        assert(hos_coop_downed_hud(&out) == 0 && nothing(&out));
        // a stale one is still taken back by the next publish of nothing, and a new one shows at once
        oot_coop_downed_hud_publish(&watch);
        now_ms += 5000;
        assert(hos_coop_downed_hud(&out) == 0);
        oot_coop_downed_hud_publish(&watch);
        assert(hos_coop_downed_hud(&out) == 1 && out.kind == HOS_COOP_HUD_WATCH);
        assert(held == 0);
    }
    puts("PASS downed HUD host side: the meaning of a frame's numbers, the publish and the callback (whole, taken back, old, the off path without a lock)");
    return 0;
}
'''

MUTATIONS = {
    "not-live-ignored": ("    if (!in->live) return;\n", "    (void)0;\n"),
    "down-state": ("if (in->state == COOP_DOWNED_STATE_DOWNED) {", "if (in->state == COOP_DOWNED_STATE_OUT) {"),
    "down-seconds-floor": ("in->left_us / 1000000 + (in->left_us % 1000000 != 0)", "in->left_us / 1000000"),
    "down-seconds-ceil-more": ("in->left_us / 1000000 + (in->left_us % 1000000 != 0)", "in->left_us / 1000000 + 1"),
    "down-seconds-scale": ("in->left_us / 1000000 + (in->left_us % 1000000 != 0)", "in->left_us / 1000001 + (in->left_us % 1000001 != 0)"),
    "down-cap-removed": ("(uint16_t)(seconds > 65535 ? 65535 : seconds)", "(uint16_t)seconds"),
    "down-cap-value": ("seconds > 65535 ? 65535 : seconds", "seconds > 65534 ? 65534 : seconds"),
    "down-cap-above": ("seconds > 65535 ? 65535 : seconds", "seconds > 65536 ? 65535 : seconds"),
    "down-kind": ("out->kind = HOS_COOP_HUD_DOWN;", "out->kind = HOS_COOP_HUD_WATCH;"),
    "down-reviver-zero": ("if (in->reviver >= 1 && in->reviver <= OOT_HUD_MEMBERS) {", "if (in->reviver >= 0 && in->reviver <= OOT_HUD_MEMBERS) {"),
    "down-reviver-top": ("if (in->reviver >= 1 && in->reviver <= OOT_HUD_MEMBERS) {", "if (in->reviver >= 1 && in->reviver < OOT_HUD_MEMBERS) {"),
    "down-reviver-over": ("if (in->reviver >= 1 && in->reviver <= OOT_HUD_MEMBERS) {", "if (in->reviver >= 1) {"),
    "down-helped-lost": ("            out->helped = 1;\n", ""),
    "down-progress-lost": ("            out->progress = in->progress;\n            name_of(in, in->reviver, out);", "            name_of(in, in->reviver, out);"),
    "down-progress-target": ("            out->progress = in->progress;\n            name_of(in, in->reviver, out);", "            out->progress = in->target_progress;\n            name_of(in, in->reviver, out);"),
    "down-name-lost": ("            name_of(in, in->reviver, out);", "            (void)0;"),
    "down-name-watching": ("            name_of(in, in->reviver, out);", "            name_of(in, in->watching, out);"),
    "watch-state": ("} else if (in->state == COOP_DOWNED_STATE_SPECTATING) {", "} else if (in->state == COOP_DOWNED_STATE_OUT) {"),
    "watch-kind": ("out->kind = HOS_COOP_HUD_WATCH;", "out->kind = HOS_COOP_HUD_DOWN;"),
    "watch-name-lost": ("        name_of(in, in->watching, out);", "        (void)0;"),
    "watch-name-reviver": ("        name_of(in, in->watching, out);", "        name_of(in, in->reviver, out);"),
    "up-state": ("} else if (in->state == COOP_DOWNED_STATE_UP && in->revive_target", "} else if (in->revive_target"),
    "up-target-zero": ("in->revive_target >= 1 && in->revive_target <= OOT_HUD_MEMBERS)", "in->revive_target >= 0 && in->revive_target <= OOT_HUD_MEMBERS)"),
    "up-target-top": ("in->revive_target >= 1 && in->revive_target <= OOT_HUD_MEMBERS)", "in->revive_target >= 1 && in->revive_target < OOT_HUD_MEMBERS)"),
    "up-target-over": ("in->revive_target >= 1 && in->revive_target <= OOT_HUD_MEMBERS)", "in->revive_target >= 1)"),
    "up-kind": ("out->kind = HOS_COOP_HUD_REVIVE;", "out->kind = HOS_COOP_HUD_DOWN;"),
    "up-progress-lost": ("        out->progress = in->target_progress;", "        (void)0;"),
    "up-progress-own": ("        out->progress = in->target_progress;", "        out->progress = in->progress;"),
    "up-name-lost": ("        name_of(in, in->revive_target, out);", "        (void)0;"),
    "name-zero": ("if (number < 1 || number > OOT_HUD_MEMBERS) return;", "if (number > OOT_HUD_MEMBERS) return;"),
    "name-top": ("if (number < 1 || number > OOT_HUD_MEMBERS) return;", "if (number < 1 || number >= OOT_HUD_MEMBERS) return;"),
    "name-over": ("if (number < 1 || number > OOT_HUD_MEMBERS) return;", "if (number < 1) return;"),
    "name-long": ("memcpy(out->name, in->names[number], sizeof out->name - 1);", "memcpy(out->name, in->names[number], sizeof out->name);"),
    "make-not-cleared": ("    memset(out, 0, sizeof *out);\n    if (!in->live) return;", "    if (!in->live) return;"),
    "publish-null-made": ("    if (in) oot_coop_downed_hud_make(in, &hud);\n    else memset(&hud, 0, sizeof hud);", "    oot_coop_downed_hud_make(in, &hud);"),
    "publish-null-shows": ("    else memset(&hud, 0, sizeof hud);", "    else hud.kind = HOS_COOP_HUD_WATCH;"),
    "publish-quick-exit-removed": ("    if (!hud.kind && !__atomic_load_n(&H.on, __ATOMIC_ACQUIRE)) return;", "    (void)0;"),
    "publish-quick-exit-always": ("    if (!hud.kind && !__atomic_load_n(&H.on, __ATOMIC_ACQUIRE)) return;", "    if (!hud.kind) return;"),
    "publish-hud-lost": ("    H.hud = hud;\n", ""),
    "publish-time-lost": ("    H.at = coop_now_ms();\n", ""),
    "publish-on-always": ("__atomic_store_n(&H.on, hud.kind != 0, __ATOMIC_RELEASE);", "__atomic_store_n(&H.on, 1, __ATOMIC_RELEASE);"),
    "publish-on-never": ("__atomic_store_n(&H.on, hud.kind != 0, __ATOMIC_RELEASE);", "__atomic_store_n(&H.on, 0, __ATOMIC_RELEASE);"),
    "publish-unlock-lost": ("    __atomic_store_n(&H.on, hud.kind != 0, __ATOMIC_RELEASE);\n    ReleaseSRWLockExclusive(&H.lock);", "    __atomic_store_n(&H.on, hud.kind != 0, __ATOMIC_RELEASE);"),
    "callback-not-cleared": ("int hos_coop_downed_hud(MkwVkCoopDownedHud *out) {\n    memset(out, 0, sizeof *out);", "int hos_coop_downed_hud(MkwVkCoopDownedHud *out) {"),
    "callback-off-takes-lock": ("    if (!__atomic_load_n(&H.on, __ATOMIC_ACQUIRE)) return 0;\n    AcquireSRWLockExclusive(&H.lock);", "    AcquireSRWLockExclusive(&H.lock);"),
    "callback-never-off": ("    if (!__atomic_load_n(&H.on, __ATOMIC_ACQUIRE)) return 0;\n", ""),
    "callback-fresh-longer": ("coop_now_ms() - H.at < HUD_FRESH_MS;", "coop_now_ms() - H.at <= HUD_FRESH_MS;"),
    "callback-fresh-shorter": ("coop_now_ms() - H.at < HUD_FRESH_MS;", "coop_now_ms() - H.at < HUD_FRESH_MS - 1;"),
    "callback-never-stale": ("coop_now_ms() - H.at < HUD_FRESH_MS;", "1;"),
    "callback-no-copy": ("    if (fresh) *out = H.hud;\n", ""),
    "callback-always-copy": ("    if (fresh) *out = H.hud;\n", "    *out = H.hud;\n"),
    "callback-unlock-lost": ("    if (fresh) *out = H.hud;\n    ReleaseSRWLockExclusive(&H.lock);", "    if (fresh) *out = H.hud;"),
    "callback-answer": ("    return fresh;\n}", "    return 1;\n}"),
    "fresh-ms": ("enum { HUD_FRESH_MS = 400 };", "enum { HUD_FRESH_MS = 500 };"),
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--source-root", type=Path, default=ROOT)
    parser.add_argument("--mutations", action="store_true")
    parser.add_argument("--mutation", help="one broken copy by name")
    args = parser.parse_args()
    root = args.source_root.resolve()
    source = (root / "host/oot_coop_downed_hud.c").read_text(encoding="utf-8")
    production = source[source.index("#define HUD_BUILD"):]
    survivors = []
    sanitize = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"] if os.name != "nt" else []
    with tempfile.TemporaryDirectory(prefix="coop-downed-hud-host-") as temp:
        folder = Path(temp)

        def run(name, text, broken=False):
            file, exe = folder / (name + ".c"), folder / (name + ".exe")
            file.write_text(FIXTURE.replace("@@HUD@@", text), encoding="utf-8")
            command = [args.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if broken else ["-Werror"]) + sanitize + [
                "-Wno-unused-function", "-I" + str(root / "host"), str(file), "-o", str(exe)]
            built = subprocess.run(command, capture_output=True, text=True)
            if built.returncode:
                sys.stderr.write(built.stdout + built.stderr)
                raise SystemExit("NOT COMPILED: " + name)
            result = subprocess.run([str(exe)], capture_output=True, text=True, preexec_fn=no_cores)
            if broken:
                if result.returncode == 0:
                    survivors.append(name)
                    print("SURVIVED:", name, flush=True)
                else:
                    print("CAUGHT:", name, "exit", result.returncode, flush=True)
            else:
                sys.stdout.write(result.stdout + result.stderr)
                result.check_returncode()

        for name, (old, new) in MUTATIONS.items():
            assert production.count(old) == 1, "mutation anchor missing or ambiguous: %s (%d)" % (name, production.count(old))
        if args.mutation:
            old, new = MUTATIONS[args.mutation]
            run(args.mutation, production.replace(old, new, 1), True)
            raise SystemExit(1 if survivors else 0)
        run("downed_hud", production)
        if args.mutations:
            for name, (old, new) in MUTATIONS.items():
                run(name, production.replace(old, new, 1), True)
            if survivors:
                raise SystemExit("SURVIVORS: " + ", ".join(survivors))
            print("PASS: all %d broken copies caught" % len(MUTATIONS))


if __name__ == "__main__":
    main()
