"""A chest's gift counts once in a pool (host/coop_state.c: coop_sync_chest, the record's `chest` field and the take-back; docs/coop.md, "Known limits of progress
sync"). The engine's checks are tests/coop_sync_test.c's `chest-once` (a fake game that tells its engine its chests as the host does: one chest opened by two or three
players at once, apart, over a lossy path, with a key taken before, a door's key spent meanwhile and a pooled wallet; a forged chest field; a record of a key the player did not
accept). This driver runs them on the real engine, then breaks each rule on purpose in a copy of host/coop_state.c and requires the checks to fail by an assertion (a copy that
does not compile, or a check that still passes, is a failure of this driver). The game side's half (tests/oot_coop_test.c check_chests) is broken the same way by
tests/test_oot_coop.py --mutations.

    python -I -B tests/test_coop_chest_once.py [--cc gcc] [--mutation NAME]     (no name: the unbroken checks, then every mutation)
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "the broken copies are source roots of links and the engine's own checks run on Windows in tests/test_coop_sync.py"}
# name: (the text of host/coop_state.c, what it becomes, what the mutation breaks)
MUTATIONS = {
    "chest-not-signed": ("    put32(&at, r->chest);\n    return (size_t)(at - m);", "    return (size_t)(at - m);",
                         "the chest a record names is not under its signature: another member's copy of it can name another chest"),
    "chest-not-read": (", r.chest = get32(f + 20);", ";", "a record that arrives names no chest, so no game ever sees another's tie"),
    "record-size-short": ("REC_SIZE = 2 + 4 + COOP_PK_LEN + 4 * 6 + COOP_SIG_LEN,", "REC_SIZE = 2 + 4 + COOP_PK_LEN + 4 * 5 + COOP_SIG_LEN,",
                          "the record's size does not hold the chest field"),
    "nobody-takes-back": ("        contribute(s, p, 1, p->tie.units, now);\n        return;", "        return;",
                          "a game that sees a lower key's record for its chest keeps its gain: the pool holds two"),
    "everyone-takes-back": ("if (r->kid >= s->kid || r->chest != p->tie.chest", "if (r->kid == s->kid || r->chest != p->tie.chest",
                            "every game takes its gain back, the lowest key's too: the chest's key is in nobody's pool"),
    "takes-back-twice": ("        p->tie.done = 1;\n        tracef(s, \"pool %s %08x: the chest %08x gave member", "        tracef(s, \"pool %s %08x: the chest %08x gave member",
                         "a game takes its gain back at every look, not once"),
    "uncounted-record-decides": ("r->epoch != p->tie.epoch || !rec_counts(s, r)) continue;", "r->epoch != p->tie.epoch) continue;",
                                "a record of a key this player did not accept takes its gain back"),
    "chest-not-tied": ("        tie_gift(s, p, chest, units, now);\n        tie_check(s, p, now);", "        (void)tie_gift, (void)tie_check;",
                       "coop_sync_chest ties nothing: the record names no chest"),
    "gains-not-noted": ("if (d > 0 && contribute(s, p, 0, (uint32_t)d, now)) gift_note(p, now, (uint32_t)d);", "if (d > 0) contribute(s, p, 0, (uint32_t)d, now);",
                        "a pool's gains are not kept for the chest that gave them"),
    "early-gains-tied": ("p->gifts[i].at >= since_ms && ", "", "a key taken before the chest's event began is its gift too"),
    "window-uncapped": ("    if (since_ms + CHEST_WINDOW_MS < now) since_ms = now - CHEST_WINDOW_MS;\n", "",
                        "an event that began minutes ago (or never: since 0) ties every gain kept"),
    "tick-does-not-look-again": ("        tie_check(s, &s->pools[k], now);\n    }", "    }",
                                 "a record that comes to count later (the player accepts its key) takes nothing back until another record arrives"),
}


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600, **kw)


def build(cc, folder, source):
    """The fixture compiled against the engine at host/coop_state.c of source (a root with host/ and third_party/); (exe, compiler output)."""
    mono = folder / "monocypher.o"
    exe = folder / "coop_sync_test.exe"
    extra = [] if os.name == "nt" else ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    r = run([cc, "-std=c99", "-O2", "-w", "-c", str(ROOT / "third_party" / "monocypher" / "monocypher.c"), "-o", str(mono)] + extra)
    if r.returncode:
        return None, r.stdout + r.stderr
    # (a broken copy leaves a function unused and the like: only the real engine is held to -Werror, by tests/test_coop_sync.py)
    r = run([cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-error", "-I" + str(source / "host"), str(ROOT / "tests" / "coop_sync_test.c"),
             str(source / "host" / "coop_state.c"), str(source / "host" / "coop_proto.c"), str(mono), "-o", str(exe)] + extra)
    return (exe if r.returncode == 0 else None), r.stdout + r.stderr


def source_copy(folder, old, new):
    """A root whose host/ is the checkout's, links to every file but host/coop_state.c, which is a copy with old changed to new (old must be there once)."""
    text = (ROOT / "host" / "coop_state.c").read_text(encoding="utf-8")
    if text.count(old) != 1:
        raise SystemExit("mutation anchor missing or ambiguous (%d): %s" % (text.count(old), old[:80]))
    root = folder / "root"
    (root / "host").mkdir(parents=True)
    for entry in (ROOT / "host").iterdir():
        if entry.name != "coop_state.c":
            (root / "host" / entry.name).symlink_to(entry)
    (root / "host" / "coop_state.c").write_text(text.replace(old, new, 1), encoding="utf-8")
    (root / "third_party").symlink_to(ROOT / "third_party")
    return root


def run_fixture(exe):
    env = dict(os.environ)
    env["ASAN_OPTIONS"] = "detect_leaks=0"
    return run([str(exe), "chest-once"], env=env)


def mutation(cc, name):
    """(caught, the first line of what caught it)."""
    old, new, _ = MUTATIONS[name]
    with tempfile.TemporaryDirectory(prefix="longshot-coop-chest-") as temp:
        folder = Path(temp)
        exe, output = build(cc, folder, source_copy(folder, old, new))
        if exe is None:
            return False, "the broken copy does not compile: " + output.strip()[-300:]
        r = run_fixture(exe)
        lines = [l for l in (r.stderr + r.stdout).splitlines() if l.startswith("FAIL")]
        if r.returncode and lines:
            return True, lines[0]
        return False, "returned %d with no assertion failing: %s" % (r.returncode, (r.stderr.strip().splitlines() or ["no output"])[-1][:200])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--mutation", choices=sorted(MUTATIONS))
    a = p.parse_args()
    if a.mutation:
        caught, line = mutation(a.cc, a.mutation)
        print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", a.mutation, line))
        return 0 if caught else 1
    with tempfile.TemporaryDirectory(prefix="longshot-coop-chest-") as temp:
        folder = Path(temp)
        exe, output = build(a.cc, folder, ROOT)
        if exe is None:
            print(output)
            print("FAIL: the fixture does not compile")
            return 1
        r = run_fixture(exe)
        sys.stdout.write(r.stdout)
        sys.stdout.write(r.stderr)
        if r.returncode:
            print("FAIL: tests/coop_sync_test.c chest-once exited %d" % r.returncode)
            return 1
    results = [(n,) + mutation(a.cc, n) for n in sorted(MUTATIONS)]
    for n, caught, line in results:
        print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", n, line))
    survived = [n for n, caught, _ in results if not caught]
    if survived:
        print("FAIL: %d of %d mutations survived: %s" % (len(survived), len(results), ", ".join(survived)))
        return 1
    print("PASS: all %d broken copies of the engine caught" % len(results))
    return 0


if __name__ == "__main__":
    sys.exit(main())
