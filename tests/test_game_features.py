"""The mods' feature-test suite, tests/game-features/ (docs/dev/game-tests.md): one TypeScript mod per area of the Modding
API, each with its own tests in the mods' own test format (test/*.test.ts, `satisfies Tests`), run here against the fake
game (`longshot-mod test` in each folder). The same files run in the real game with `python -I scripts/dev.py game-tests`
(the game's test mode, assets/modding/docs/testing.md): asked for, never made here. Game-free.

Also checked, as text: every area the suite promises has its folder, each area's mod.json and tests are there, no
test in a both-places test reaches for the fake game's own helpers without marking itself `fake: true` (the runner's
FAKE_ONLY list, modapi/testing/runner.js), and a test that runs in the game sets only flags the game's list has: in the
game `game.setFlag` is `game.flags.set`, which refuses a name the list lacks (UnknownNameError), while the fake game makes
any flag it is given (the first game run of spawn and attach, 2026-11-20: "no flag named \"features.attach.ask\"").

With Node 22 or later on the PATH (and the mods' TypeScript compiled as the game compiles it, by oxc-transform, which
@longshot/mod-tools brings: nothing is built, no dist/); without them the fake-game part is skipped and says so.

    python -I -B tests/test_game_features.py
"""
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SUITE = ROOT / "tests" / "game-features"
TOOL = ROOT / "assets" / "modding" / "packages" / "mod-tools" / "bin" / "longshot-mod.js"
RUNNER = ROOT / "modapi" / "testing" / "runner.js"
AREAS = ("items", "actors", "rules", "ui", "text", "world", "audio", "content", "flags", "input", "camera", "storage",
         "events", "gfx", "spawn", "attach", "placements", "trees", "assets")


def fake_only_names():
    text = RUNNER.read_text(encoding="utf-8")
    block = text[text.index("const FAKE_ONLY = new Set(["):text.index("]);", text.index("const FAKE_ONLY"))]
    return set(re.findall(r'"([A-Za-z]+)"', block))


def check_layout(failures):
    for area in AREAS:
        mod = SUITE / area
        if not (mod / "mod.json").is_file():
            failures.append("tests/game-features/%s: no mod.json" % area)
            continue
        man = json.loads((mod / "mod.json").read_text(encoding="utf-8"))
        if man.get("id") != "features/%s" % area:
            failures.append("tests/game-features/%s/mod.json: id %r, not features/%s" % (area, man.get("id"), area))
        if not list((mod / "test").glob("*.test.ts")):
            failures.append("tests/game-features/%s: no test/*.test.ts" % area)
        if man.get("entry") != "src/main.ts" or (mod / "dist").exists():
            failures.append("tests/game-features/%s: the game runs src/ as it is (\"entry\": \"src/main.ts\", no dist/), "
                            "not %r" % (area, man.get("entry")))


def check_markers(failures):
    """A test that calls one of the fake game's own helpers marks itself fake: true, or checks game.isReal first: as text,
    test by test (a top-level entry of the default export is one test)"""
    fake = fake_only_names()
    for f in sorted(SUITE.glob("*/test/*.test.ts")):
        text = f.read_text(encoding="utf-8")
        for m in re.finditer(r'\n  "([^"\n]+)": (\{|async)', text):
            start = m.end()
            nxt = re.search(r'\n  "[^"\n]+": (\{|async)', text[start:])
            body = text[start:start + nxt.start()] if nxt else text[start:]
            used = sorted(n for n in fake if re.search(r"\bgame\.%s\b" % n, body))
            if used and m.group(2) == "async" and "isReal" not in body:
                failures.append("%s: %r uses %s, the fake game's own, in both places: mark it { fake: true, run } or check "
                                "game.isReal" % (f.relative_to(ROOT).as_posix(), m.group(1), ", game.".join(used)))


def flag_word(mod_id):
    """content.flag's word for a mod: "M" and the FNV-1a 32 of its id (lib/fake-content.js wordOf, host/mod_patch.c)"""
    h = 0x811C9DC5
    for b in mod_id.encode("utf-8"):
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return "M%08x" % h


def game_flags():
    """The game's own flags the API knows by name (lib/schema.json's write ranges, Link's life and rupees): a build has
    them in its list"""
    writes = json.loads((ROOT / "assets" / "modding" / "packages" / "mod-tools" / "lib" / "schema.json").read_text(
        encoding="utf-8"))["writes"]
    return {n for r in writes["ranges"] for n in (r["flag"], r.get("maxFlag")) if n}


def check_flag_names(failures):
    """Each flag a test that runs in the game sets (game.setFlag, or a chained .setFlag) is one the game's list has: one
    of the game's own the API knows, or one of the mod's content flags (its word, then an id its content module declares
    with flag({ id: "..." })). A name given by a const of the test file is read through it; one that cannot be read fails"""
    known = game_flags()
    for f in sorted(SUITE.glob("*/test/*.test.ts")):
        mod = f.parents[1]
        man = json.loads((mod / "mod.json").read_text(encoding="utf-8"))
        declared = set()
        if isinstance(man.get("content"), str) and (mod / man["content"]).is_file():
            declared = set(re.findall(r'\bflag\(\{\s*id:\s*"([A-Za-z][A-Za-z0-9]*)"',
                                      (mod / man["content"]).read_text(encoding="utf-8")))
        mine = {"%s.%s" % (flag_word(man["id"]), i) for i in declared}
        text = f.read_text(encoding="utf-8")
        consts = dict(re.findall(r'\b([A-Z][A-Z0-9_]*) = "([^"\n]*)"', text))
        for m in re.finditer(r'\n  "([^"\n]+)": (\{|async)', text):
            start = m.end()
            nxt = re.search(r'\n  "[^"\n]+": (\{|async)', text[start:])
            body = text[start:start + nxt.start()] if nxt else text[start:]
            if m.group(2) == "{" and re.match(r"\s*fake: true\b", body) and not re.match(r"[^\n]*\bgame: true\b", body):
                continue   # (the fake game only: its flags are the test's to make)
            for arg in re.findall(r"\.setFlag\(\s*([^,)]+?)\s*,", body):
                name = arg[1:-1] if re.fullmatch(r'"[^"]*"', arg) else consts.get(arg)
                where = "%s: %r" % (f.relative_to(ROOT).as_posix(), m.group(1))
                if name is None:
                    failures.append("%s sets a flag named by %s, not a string or a const of the file's: it cannot be "
                                    "checked against the game's list" % (where, arg))
                elif name not in known and name not in mine:
                    failures.append("%s runs in the game and sets the flag %r, which the game's list does not have (in "
                                    "the game game.setFlag is game.flags.set: UnknownNameError). Declare it in the mod's "
                                    "content module (flag({ id, kind }), named %s.<id>) or mark the test { fake: true, run }"
                                    % (where, name, flag_word(man["id"])))


def check_fake(failures):
    node = shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH: the suite did not run in the fake game")
        return
    r = subprocess.run([node, "--version"], capture_output=True, text=True)
    try:
        major = int(r.stdout.strip().lstrip("v").split(".")[0])
    except ValueError:
        major = 0
    if major < 22:
        print("SKIP: node %s is older than 22: the suite did not run in the fake game" % r.stdout.strip())
        return
    skipped = []
    for area in AREAS:
        mod = SUITE / area
        if not (mod / "mod.json").is_file():
            continue
        r = subprocess.run([node, str(TOOL), "test", str(mod)], capture_output=True, text=True, encoding="utf-8",
                           timeout=300)
        if r.returncode == 77:   # (TypeScript, and no compiler here: it says what to install)
            skipped.append("%s: %s" % (area, (r.stdout + r.stderr).strip().splitlines()[-1]))
        elif r.returncode != 0:
            failures.append("tests/game-features/%s in the fake game:\n%s%s" % (area, r.stdout, r.stderr))
        else:
            print(r.stdout.strip())
    for s in skipped:
        print("SKIP:", s)


def main():
    failures = []
    check_layout(failures)
    check_markers(failures)
    check_flag_names(failures)
    check_fake(failures)
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("PASS: tests/game-features/ (%d areas) in the fake game" % len(AREAS))
    return 0


if __name__ == "__main__":
    sys.exit(main())
