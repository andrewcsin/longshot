"""Co-op's smooth movement of the other players, the game-free machines (host/coop_follow.c, compiled as it is).

tests/coop_follow_test.c runs the rules of host/coop_follow.h one by one: the follower (a place taken to the game frame's time and followed in
even steps, never past the place it follows, exactly there at a stop and held exactly still while the other player is still), the even frame
time, the turner, the easing of a jump after a cutscene, the metrics the log prints, one body's frame, hostile numbers, and random walkers on
frames of 7 to 60 a second against what the body is drawn at without the follower. Most cases are daurosk's follow_test.cpp and snap_test.cpp
(oot-remake-multiplayer, lichii/hook/coop_follow.h and coop_snap.h) written again as C. --mutations compiles deliberately broken copies of the
production files, each breaking one rule, and every one must make the fixture fail.

    python -I -B tests/test_coop_follow.py [--cc gcc|clang] [--mutations | --mutation NAME]
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc", "--mutations"]

ROOT = Path(__file__).resolve().parents[1]

F = "coop_follow.c"
H = "coop_follow.h"

# name: [(file under host/, text, replacement), ...]. Each text occurs once in its file. A mutated production file must make the compiled fixture fail.
MUTATIONS = {
    # the follower
    "follower-bad-numbers-pass-as-numbers": [(F, "if (!finite3(target) || !finite3(velocity)) {", "if (0) {")],
    "follower-frame-time-uncapped": [(F, "fmin(now_ms - f->last_ms, (double)COOP_FOLLOW_MAX_STEP_MS)", "(now_ms - f->last_ms)")],
    "follower-velocity-not-smoothed": [(F, "for (int i = 0; i < 3; i++) f->vel[i] += (velocity[i] - f->vel[i]) * k;", "for (int i = 0; i < 3; i++) f->vel[i] = velocity[i];")],
    "follower-stop-carried-on": [(F, "if (first || still) {\n        copy3(f->vel, velocity);", "if (first) {\n        copy3(f->vel, velocity);")],
    "follower-ahead-uncapped": [(F, "clampd(now_ms - (double)target_ms, -(double)COOP_FOLLOW_AHEAD_MAX_MS, (double)COOP_FOLLOW_AHEAD_MAX_MS)", "(now_ms - (double)target_ms)")],
    "follower-ahead-capped-one-way": [(F, "clampd(now_ms - (double)target_ms, -(double)COOP_FOLLOW_AHEAD_MAX_MS, (double)COOP_FOLLOW_AHEAD_MAX_MS)",
                                       "clampd(now_ms - (double)target_ms, -1e9, (double)COOP_FOLLOW_AHEAD_MAX_MS)")],
    "follower-time-zero-is-the-epoch": [(F, "target_ms == 0 ? 0.0 : clampd(now_ms - (double)target_ms,", "clampd(now_ms - (double)target_ms,")],
    "follower-held-while-moving": [(F, "if (still && coop_follow_distance(want, f->rest) < COOP_FOLLOW_SAME_M) {", "if (coop_follow_distance(want, f->rest) < COOP_FOLLOW_SAME_M) {")],
    "follower-held-in-a-band": [(H, "#define COOP_FOLLOW_SAME_M 1e-5f", "#define COOP_FOLLOW_SAME_M 0.02f")],
    "follower-jump-not-taken": [(F, "if (gap > COOP_FOLLOW_JUMP_M) {", "if (0) {")],
    "follower-jump-too-far": [(H, "#define COOP_FOLLOW_JUMP_M 0.75f", "#define COOP_FOLLOW_JUMP_M 7.5f")],
    "follower-passes-the-place": [(F, "if (along < 0.0f && (still || coop_follow_distance(next, want) > COOP_FOLLOW_PASS_M)) copy3(next, want);", "(void)along;")],
    "follower-wobble-cut": [(F, "(still || coop_follow_distance(next, want) > COOP_FOLLOW_PASS_M)) copy3(next, want);", "1) copy3(next, want);")],
    "follower-wobble-carried-far": [(H, "#define COOP_FOLLOW_PASS_M 0.02f", "#define COOP_FOLLOW_PASS_M 0.5f")],
    "follower-no-soft-gap": [(F, "const float tau = still || gap >= COOP_FOLLOW_SOFT_M ? COOP_FOLLOW_TAU_MS", "const float tau = 1 ? COOP_FOLLOW_TAU_MS")],
    "follower-slow-closing": [(H, "#define COOP_FOLLOW_TAU_MS 40.0f", "#define COOP_FOLLOW_TAU_MS 400.0f")],
    "follower-never-rests": [(F, "if (still && coop_follow_distance(drawn, want) <= COOP_FOLLOW_REST_M) {", "if (0) {")],
    "follower-rests-far-away": [(H, "#define COOP_FOLLOW_REST_M 0.005f", "#define COOP_FOLLOW_REST_M 0.5f")],
    "follower-velocity-backwards": [(F, "next[i] += f->vel[i] * (float)dt_ms / 1000.0f;", "next[i] -= f->vel[i] * (float)dt_ms / 1000.0f;")],
    "follower-no-feed-forward": [(F, "next[i] += f->vel[i] * (float)dt_ms / 1000.0f;", "next[i] += 0.0f;")],
    "follower-forgets-the-hold-at-a-new-place": [(F, "        f->resting = 0;\n    }\n    float drawn[3];", "    }\n    float drawn[3];")],
    # the even frame time
    "cadence-pulls-nothing": [(H, "#define COOP_CADENCE_PULL 0.1", "#define COOP_CADENCE_PULL 0.0")],
    "cadence-pulls-everything": [(H, "#define COOP_CADENCE_PULL 0.1", "#define COOP_CADENCE_PULL 1.0")],
    "cadence-limit-fixed": [(F, "const double limit = fmax(COOP_CADENCE_RESYNC_MS, COOP_CADENCE_RESYNC_FRAMES * base);", "const double limit = COOP_CADENCE_RESYNC_MS;")],
    "cadence-resync-goes-back": [(F, "return c->smooth_ms = fmax(now, c->smooth_ms);", "return c->smooth_ms = now;")],
    "cadence-same-frame-steps-again": [(F, "if (c->have && now_ms >= c->raw_ms && now_ms - c->raw_ms < COOP_CADENCE_SAME_FRAME_MS) return c->smooth_ms;   // the same frame", "")],
    "cadence-clock-back-not-afresh": [(F, "if (!c->have || now_ms < c->raw_ms) {", "if (!c->have) {")],
    "cadence-period-never-learnt": [(H, "#define COOP_CADENCE_PERIOD_BLEND 0.1", "#define COOP_CADENCE_PERIOD_BLEND 0.0")],
    # the heading
    "turner-big-turn-eased": [(H, "#define COOP_TURN_JUMP_RAD 2.0f", "#define COOP_TURN_JUMP_RAD 20.0f")],
    "turner-passes-the-heading": [(F, "if (left * gap < 0.0f) next = want;", "(void)left, (void)gap;")],
    "turner-no-lag": [(H, "#define COOP_TURN_LAG_MS 20.0 ", "#define COOP_TURN_LAG_MS 0.0 ")],
    "turner-stop-carried-on": [(F, "t->rate = stopped ? 0.0f : t->rate +", "t->rate = t->rate +")],
    "turner-never-held": [(F, "if (fabsf(t->rate) < 1e-3f && fabsf(coop_turn_between(drawn, want)) <= COOP_TURN_REST_RAD) {", "if (0) {")],
    "turner-long-way-round": [(F, "float d = remainderf(a - b, TWO_PI_F);   // -pi..pi", "float d = a - b;")],
    "turner-rate-of-a-jump": [(F, "t->rate = stopped ? 0.0f : t->rate + ((jump ? 0.0f : turn / seconds) - t->rate) * k;", "t->rate = stopped ? 0.0f : t->rate + (turn / seconds - t->rate) * k;")],
    "turner-bad-number-eased": [(F, "    if (!isfinite(target)) {\n        coop_turner_reset(t);\n        *out = target;\n        return;\n    }", "")],
    # the jump after a cutscene
    "snap-not-eased": [(F, "if (ease && moved < COOP_SNAP_WARP_M) {", "if (0) {")],
    "snap-warp-eased": [(F, "if (ease && moved < COOP_SNAP_WARP_M) {", "if (ease) {")],
    "snap-held-eased": [(F, "coop_smoother_step(&b->smooth, followed, now_ms, !held, &jump, out->pos);", "coop_smoother_step(&b->smooth, followed, now_ms, 1, &jump, out->pos);")],
    "snap-jump-is-the-drawn-step": [(F, "const float moved = coop_follow_distance(target, s->last_target);", "const float moved = coop_follow_distance(target, s->drawn);")],
    "snap-long-frame-is-a-jump": [(F, "allowed += COOP_SNAP_MOVE_SPEED * (float)(frame < COOP_SNAP_MOVE_FRAME_MS ? frame : COOP_SNAP_MOVE_FRAME_MS) / 1000.0f;", "(void)frame;")],
    "snap-long-silence-is-no-jump": [(F, "(float)(frame < COOP_SNAP_MOVE_FRAME_MS ? frame : COOP_SNAP_MOVE_FRAME_MS)", "(float)frame")],
    "snap-ease-too-short": [(H, "#define COOP_SNAP_EASE_MS 250u", "#define COOP_SNAP_EASE_MS 25u")],
    "snap-ease-too-fast": [(H, "#define COOP_SNAP_EASE_SPEED 15.0f", "#define COOP_SNAP_EASE_SPEED 150.0f")],
    "snap-jump-distance": [(H, "#define COOP_SNAP_M 0.75f", "#define COOP_SNAP_M 7.5f")],
    "snap-warp-distance": [(H, "#define COOP_SNAP_WARP_M 20.0f", "#define COOP_SNAP_WARP_M 2000.0f")],
    "snap-spawn-from-anywhere": [(F, "&& coop_follow_distance(made_at, target) <= COOP_SNAP_SPAWN_LAG_M) {", ") {")],
    "snap-spawn-after-the-first-step": [(F, "if (!s->have_drawn && finite3(made_at)", "if (finite3(made_at)")],
    "snap-spawn-not-known": [(F, "s->from_spawn = s->spawned, s->spawned = 0;", "s->from_spawn = 0, s->spawned = 0;")],
    "snap-meter-warp-is-near": [(F, "if (d < COOP_SNAP_WARP_M) m->near_snaps++;", "m->near_snaps++;")],
    "snap-meter-sees-nothing": [(F, "if (isfinite(d) && d > COOP_SNAP_M) {", "if (isfinite(d) && d > COOP_SNAP_WARP_M * 100.0f) {")],
    "snap-set-keeps-the-ease": [(F, "s->have_last_ms = 0, s->have_offset = 0;", "s->have_last_ms = 0;")],
    # the metrics
    "steps-nothing-moves": [(H, "#define COOP_FOLLOW_MOVING_M 0.01f", "#define COOP_FOLLOW_MOVING_M 1.0f")],
    "steps-game-never-moves-it": [(F, "        if (read) {\n            const float g = coop_follow_distance(read, s->last_drawn);", "        if (0) {\n            const float g = coop_follow_distance(read, s->last_drawn);")],
    "steps-report-at-once": [(H, "#define COOP_FOLLOW_REPORT_MS 5000u", "#define COOP_FOLLOW_REPORT_MS 50u")],
    "steps-worst-is-the-least": [(F, "if (u > s->uneven_max) s->uneven_max = u;", "if (u < s->uneven_max) s->uneven_max = u;")],
    "still-held-not-counted": [(F, "if (ds == 0.0f && dt == 0.0f) s->r.held++;", "(void)ds;")],
    "still-step-is-the-least": [(F, "if (ds > s->r.drawn_step) s->r.drawn_step = ds;", "if (ds < s->r.drawn_step) s->r.drawn_step = ds;")],
    "still-counts-moving-frames": [(F, "if (still && s->have_last && s->last_ms < now_ms) {", "if (s->have_last && s->last_ms < now_ms) {")],
    # one body's frame
    "body-snap-not-read": [(F, "if (coop_snap_meter_step(&b->meter, read, &snap)) out->snap = 1, out->snap_m = snap;", "(void)snap, (void)b;")],
    "body-spawn-not-eased": [(F, "coop_smoother_spawned(&b->smooth, read, place);   // a new body: eased from where the game made it (no spawn pop)", "")],
    "body-held-keeps-the-follower": [(F, "        coop_follower_reset(&b->follow);\n        coop_turner_reset(&b->turn);\n    }\n    float jump = 0.0f;", "    }\n    float jump = 0.0f;")],
    "body-heading-not-followed": [(F, "coop_turner_step(&b->turn, yaw, now_ms, even_ms, &heading);", "heading = yaw;")],
    "body-place-not-followed": [(F, "coop_follower_step(&b->follow, place, velocity, now_ms, even_ms, followed);", "(void)velocity, (void)even_ms;")],
    "body-warp-eased-flag": [(F, "out->warp = jump >= COOP_SNAP_WARP_M;", "out->warp = 0;")],
}


def build(cc, root, temp, edits, sanitize, name):
    folder = temp / name
    folder.mkdir()
    host = root / "host"
    for f in (F, H):
        shutil.copy(host / f, folder / f)
    for file, old, new in edits:
        text = (folder / file).read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: %s (%d): %s" % (name, text.count(old), old[:70]))
        (folder / file).write_text(text.replace(old, new, 1), encoding="utf-8")
    exe = folder / "coop_follow_test.exe"
    # (a broken copy may leave a variable or a parameter unused: only the code under test is held to -Werror)
    command = [cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if edits else ["-Werror"]) + sanitize + [
        "-I" + str(folder), "-I" + str(host), str(root / "tests" / "coop_follow_test.c"), str(folder / F), "-lm", "-o", str(exe)]
    r = subprocess.run(command, capture_output=True, text=True, timeout=300)
    if r.returncode:
        return None, r.stdout + r.stderr
    return exe, ""


def run_plain(cc, root, temp):
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
    for i, extra in enumerate(tries):
        exe, why = build(cc, root, temp, [], extra, "plain%d" % i)
        if exe:
            print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
            break
        if i + 1 == len(tries):
            print(why)
            print("FAIL: the fixture does not compile")
            return 1
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        print("FAIL: tests/coop_follow_test.c exited %d" % r.returncode)
        return 1
    return 0


def run_docs(root):
    docs = (root / "docs" / "coop.md").read_text(encoding="utf-8")
    need = ["Credits and ports", "`host/coop_follow.h`, `host/coop_follow.c`", "lichii/hook/coop_follow.h"]
    missing = [n for n in need if n not in docs]
    if missing:
        print("FAIL: docs/coop.md has no credits row for coop_follow (missing: %s)" % ", ".join(missing))
        return 1
    for f in (F, H):
        text = (root / "host" / f).read_text(encoding="utf-8")
        if "SPDX-License-Identifier: GPL-3.0-or-later" not in text.splitlines()[0] or "Ported from daurosk/oot-remake-multiplayer" not in text:
            print("FAIL: host/%s lost its notice or its credit line" % f)
            return 1
    print("PASS: the notices of both files and the credits row")
    return 0


def run_mutation(cc, root, temp, name):
    exe, why = build(cc, root, temp, MUTATIONS[name], [], "m-" + name)
    if not exe:
        return name, False, "the mutated copy does not compile: " + why[:400]
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
    return name, r.returncode != 0, (r.stderr.strip().splitlines() or ["no output"])[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="one deliberately broken copy; the fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every deliberately broken copy; each must make the fixture fail")
    a = p.parse_args()
    root = a.source_root.resolve()
    with tempfile.TemporaryDirectory(prefix="hookshot-coop-follow-") as temp:
        temp = Path(temp)
        if a.mutation:
            name, caught, line = run_mutation(a.cc, root, temp, a.mutation)
            print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", name, line))
            return 0 if caught else 1
        if run_plain(a.cc, root, temp) or run_docs(root):
            return 1
        if a.mutations:
            with concurrent.futures.ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 2)) as pool:
                results = list(pool.map(lambda n: run_mutation(a.cc, root, temp, n), sorted(MUTATIONS)))
            survived = [n for n, caught, _ in results if not caught]
            for n, caught, line in results:
                print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", n, line))
            if survived:
                print("FAIL: %d of %d mutations survived: %s" % (len(survived), len(results), ", ".join(survived)))
                return 1
            print("PASS: all %d compiled mutations caught" % len(results))
    return 0


if __name__ == "__main__":
    sys.exit(main())
