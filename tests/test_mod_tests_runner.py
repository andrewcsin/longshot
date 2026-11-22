"""The game's test mode (assets/modding/docs/testing.md; host/modapi/testing.c, modapi/testing/runner.js): a mod's own tests run in
the game's script runtime, in a runtime of the runner's own beside the mod's, with the same `Tests` file format the fake game
runs. Game-free: tests/modrt_test.c stands in for the host and the game (the loader's path: found, listed, resolve, start,
then frames), with HOS_MOD_TESTS set, as the game's --mod-tests sets it, and its `tests <folder>` giving the runner a
teleport, an age switch and an exit that is printed, not made.

What it checks:
  - a test that passes, one whose assert fails, one past its `timeout` (frames), one whose code runs past the budget (a
    fault: the runner fails that test and goes on), one marked `fake: true` (skipped here), one with `skip`, a file whose
    default export is no object, and another file after them: every one reported, none stopping the run;
  - the fake game's own helpers refused in the real game (FakeOnlyError), `game.isReal`, the mod's log read through
    `game.logs`, the setup API's press (a filter the game reads), loadSave without the run's save (skipped, saying why),
    teleport (the destination asked by its map, the map waited for, then Link placed: player.setPosition);
  - results.json (the counts, each test's status) and junit.xml (well formed, one testsuite a mod, a failure and an error
    kept apart), and the exit code (1: a test failed; 0 all passed; 2 no mod to test, or results that could not be
    written: a run whose report is lost is not a pass);
  - a mod that does not start: its tests reported as one error, and the next mod still tested;
  - the runner's module is the runner's alone: a mod importing "longshot/testing" is refused;
  - the start (modrt_tests_args): the folder asked for made whole, a relative one too, and one too long for the start
    refused with exit 2 before any switch is set; HOS_MOD_TESTS_OUT, a results' folder of the run's own, made and
    emptied, the game folder's logs/mod-tests/ left alone;
  - the test files are the mod's test/ as they are (no build, no dist/): a .test.ts one compiled by the game itself
    (host/modapi/ts.c), when this runtime is built with the game's compiler (host/ts's library).

    python -I tests/test_mod_tests_runner.py [--cc gcc]   (Linux: RUN_ALL_SKIP; LONGSHOT_TS_A names the TypeScript compiler)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_modrt  # noqa: E402  (the harness's build and its line driver)

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the runtime's test host (tests/modrt_test.c) links the POSIX way (-ldl, -lpthread, --wrap): "
                           "checked on Linux; Windows builds the same sources into the game"}

MAIN = ('import { update } from "longshot/game";\nimport log from "longshot/log";\nlog.info("at the entry");\n'
        'let said = false;\nupdate.on(() => { if (!said) { said = true; log.info("hello from the mod"); } });\n')

TESTS_A = r'''
export default {
  "passes": async (game, assert) => {
    await game.frames(2);
    assert.ok(game.isReal);
    assert.equal(game.player().life, 12);
    assert.deepEqual(game.state().map, "FieldA_Child");
  },
  "fails": async (game, assert) => {
    assert.equal(1 + 1, 3, "one and one is not three");
  },
  "times out": { timeout: 5, run: async (game) => { await game.frames(50); } },
  "faults": async (game) => { await game.frames(1); for (;;) {} },
  "fake only": { fake: true, run: async () => { throw new Error("ran in the real game"); } },
  "skipped": { skip: "not built yet", run: async () => { throw new Error("ran though skipped"); } },
  "refuses the fake's helpers": async (game, assert) => {
    assert.throws(() => game.setActor("bomb", {}), /FakeOnlyError: game\.setActor: fake game only/);
    assert.throws(() => game.damage({ hit: 4 }), /fake game only/);
    assert.throws(() => game.ui, /FakeOnlyError: game\.ui: fake game only/);
  },
  "reads the mod's log": async (game, assert) => {
    await game.frames(1);
    // (from the mod's start, as the fake game's game.logs: its entry's line and its first update's, before any test)
    const texts = game.logs.map((l) => l.text);
    assert.deepEqual(texts.slice(0, 2), ["at the entry", "hello from the mod"]);
    assert.equal(await game.waitFor(() => game.logs.find((l) => l.text === "at the entry")?.text, 5), "at the entry");
    assert.deepEqual(game.faults, []);
  },
  "presses through a filter": async (game, assert) => {
    await game.press("a", 3);
    assert.ok(true);
  },
  "skips without its save": async (game) => {
    await game.loadSave("kokiri-start");
    throw new Error("went on without the save");
  },
};
'''
TESTS_B = r'''
export default {
  "a later file runs": async (game, assert) => { await game.frames(1); assert.equal(typeof game.frame, "number"); },
};
'''
TESTS_BAD = "export default 42;\n"
TESTS_TP = r'''
export default {
  "teleports by the map, then places Link": async (game, assert) => {
    await game.teleport("Town", { x: 1, y: 2, z: 3 });
    assert.equal(game.state().map, "Town");
  },
};
'''


def test_mod(folder, mod_id, tests, main=MAIN, perms=("state.read",)):
    test_modrt.write_mod(folder, main, {"id": mod_id, "permissions": list(perms)}, imports=False)
    for name, text in tests.items():
        p = folder / "test" / name   # (run as they are: nothing is built, no dist/)
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")
    return folder


def run(exe, tmp, mods, script, env_extra=None, out=None):
    """The test mode over these mods ([(rel, folder)]): found, listed with no grant (the test mode grants the manifest's),
    resolved, started, then script's lines; the output lines and the results. out: the results' folder (made here when
    not given)"""
    if out is None:
        out = tmp / "results"
        out.mkdir(exist_ok=True)
    cache = tmp / "modcache"
    lines = []
    for rel, folder in mods:
        lines += ["found %s %s 0" % (folder, rel)]
    ids = [json.loads((folder / "mod.json").read_text())["id"] for _, folder in mods]
    lines += ["listed %s 1 - -" % i for i in ids]
    lines += ["tests %s" % out, "resolve %s" % cache, "state play FieldA_Child child 12", "player 1 12 12 0 0 0 0",
              "pad 0 0 0 0 0", "start"] + script
    env = {"HOS_MOD_TESTS": str(tmp)}
    env.update(env_extra or {})
    got = test_modrt.drive(exe, lines, timeout=120, env=env)
    results = json.loads((out / "results.json").read_text(encoding="utf-8")) if (out / "results.json").is_file() else None
    junit = (out / "junit.xml").read_text(encoding="utf-8") if (out / "junit.xml").is_file() else None
    return got, results, junit


def by_name(results):
    return {(t["file"], t["name"]): t for m in results["mods"] for t in m["tests"]}


def check_run(exe, tmp, c):
    mods = tmp / "mods"
    a = test_mod(mods / "t", "local/t", {"a.test.js": TESTS_A, "b.test.js": TESTS_B, "bad.test.js": TESTS_BAD})
    broken = test_mod(mods / "u", "local/u", {"x.test.js": TESTS_B}, main='throw new Error("the entry breaks");\n')
    lines, results, junit = run(exe, tmp, [("t", a), ("u", broken)], ["frames 400"])
    text = "\n".join(lines)
    c.true("run: the results were written", results is not None and junit is not None, text[-3000:])
    if not results:
        return
    t = by_name(results)
    want = {
        ("test/a.test.js", "passes"): "passed",
        ("test/a.test.js", "fails"): "failed",
        ("test/a.test.js", "times out"): "error",
        ("test/a.test.js", "faults"): "error",
        ("test/a.test.js", "fake only"): "skipped",
        ("test/a.test.js", "skipped"): "skipped",
        ("test/a.test.js", "refuses the fake's helpers"): "passed",
        ("test/a.test.js", "reads the mod's log"): "passed",
        ("test/a.test.js", "presses through a filter"): "passed",
        ("test/a.test.js", "skips without its save"): "skipped",
        ("test/b.test.js", "a later file runs"): "passed",
        ("test/bad.test.js", "(the file)"): "error",
    }
    for k, status in want.items():
        got = t.get(k, {}).get("status")
        c.eq("run: %s: %s" % k, got, status)
        if got != status and k in t:
            c.failures.append("  (its message: %s)" % t[k].get("message"))
    c.true("run: the failed assert's message is kept", "one and one is not three" in t.get(("test/a.test.js", "fails"),
                                                                                          {}).get("message", ""))
    c.true("run: the timeout says so", "timed out" in t.get(("test/a.test.js", "times out"), {}).get("message", ""))
    c.true("run: the fault says so", "faulted" in t.get(("test/a.test.js", "faults"), {}).get("message", ""),
           str(t.get(("test/a.test.js", "faults"))))
    c.true("run: loadSave says which save it needs",
           'needs the save "kokiri-start"' in t.get(("test/a.test.js", "skips without its save"), {}).get("message", ""))
    c.eq("run: fake-only says why", t.get(("test/a.test.js", "fake only"), {}).get("message"), "fake game only")
    mods_by_id = {m["mod"]: m for m in results["mods"]}
    c.true("run: the mod that did not start is one error",
           "local/u" in mods_by_id and "did not start" in (mods_by_id["local/u"].get("error") or ""), json.dumps(results)[:2000])
    c.eq("run: the counts", (results["passed"], results["failed"], results["skipped"]), (5, 5, 3))
    c.eq("run: the exit code in the results", results["exit"], 1)
    c.true("run: the game was asked to quit with 1", "testsquit 1" in lines, text[-2000:])
    c.true("run: each test is said in the log", any("mod tests: not ok - test/a.test.js: fails" in l for l in lines))
    c.true("run: the press reached the game's read (a filter's publish with A held)",
           any(l.startswith("PAD publish 1 0x1 ") for l in lines), "\n".join(l for l in lines if l.startswith("PAD"))[:800])
    try:
        root = ET.fromstring(junit)
    except ET.ParseError as e:
        c.failures.append("run: junit.xml is not XML: %s" % e)
        return
    suites = root.findall("testsuite")
    c.eq("run: junit: a testsuite a mod", [s.get("name") for s in suites], ["local/t", "local/u"])
    s = suites[0]
    c.eq("run: junit: the counts", (s.get("tests"), s.get("failures"), s.get("errors"), s.get("skipped")), ("12", "1", "3", "3"))
    case = {x.get("name"): x for x in s.findall("testcase")}
    c.true("run: junit: a failure", case.get("fails") is not None and case["fails"].find("failure") is not None)
    c.true("run: junit: an error", case.get("faults") is not None and case["faults"].find("error") is not None)
    c.true("run: junit: a skip", case.get("skipped") is not None and case["skipped"].find("skipped") is not None)
    c.eq("run: junit: the file is the class", case.get("passes").get("classname") if case.get("passes") is not None else None,
         "local/t.test/a.test")


def check_teleport(exe, tmp, c):
    mods = tmp / "mods"
    a = test_mod(mods / "t", "local/t", {"tp.test.js": TESTS_TP})
    # (the arrival's own event after the load, mode "movie": Link is placed once it is over and he has been in play 30 frames)
    lines, results, _ = run(exe, tmp, [("t", a)], ["frames 10", "state movie Town child 12", "frames 20",
                                                    "state play Town child 12", "frames 80"])
    text = "\n".join(lines)
    c.true("teleport: results", results is not None, text[-2000:])
    if not results:
        return
    t = by_name(results)
    st = t.get(("test/tp.test.js", "teleports by the map, then places Link"), {})
    c.eq("teleport: passed", st.get("status"), "passed")
    if st.get("status") != "passed":
        c.failures.append("  (its message: %s)" % st.get("message"))
    c.true("teleport: the destination asked by its map (Town is the second)", "teleport 1" in lines, text[-2000:])
    c.true("teleport: then Link placed", any(l.startswith("actorwrite @4000 - 1,2,3") for l in lines), text[-2000:])
    c.true("teleport: exit 0", "testsquit 0" in lines)


def check_nothing(exe, tmp, c):
    (tmp / "mods").mkdir()
    lines, results, _ = run(exe, tmp, [], ["frames 3"])
    c.true("nothing to test: results say so", results is not None and "no mod to test" in (results.get("error") or ""),
           "\n".join(lines)[-1500:])
    c.true("nothing to test: exit 2", "testsquit 2" in lines)


def check_not_written(exe, tmp, c):
    """every test passed, but its results could not be written (the results' folder is a file): not a pass, exit 2, and
    no part of a report left"""
    a = test_mod(tmp / "mods" / "t", "local/t", {"b.test.js": TESTS_B})
    out = tmp / "results"
    out.write_text("not a folder")
    lines, results, junit = run(exe, tmp, [("t", a)], ["frames 200"], out=out)
    text = "\n".join(lines)
    c.true("not written: the tests passed", any("1 passed, 0 failed" in l for l in lines), text[-1500:])
    c.true("not written: the game was asked to quit with 2, not 0", "testsquit 2" in lines and "testsquit 0" not in lines,
           text[-1500:])
    c.true("not written: the log says so", any("NOT written" in l for l in lines), text[-1500:])


def check_module_private(exe, tmp, c):
    """a mod, not a runner, importing longshot/testing: refused (the runner's module, testing.c)"""
    main = 'import run from "longshot/testing";\nimport log from "longshot/log";\nlog.info(typeof run);\n'
    lines = test_modrt.run_direct(exe, tmp, "priv", main, imports=False)
    c.true("module: a mod cannot import longshot/testing", any(l.startswith("run failed") and "longshot/testing" in l
                                                               for l in lines), "\n".join(lines))


def tests_args(exe, tmp, asked, extra=None, game="game"):
    """modrt_tests_args as the game's start calls it (the game folder tmp/game), with HOS_MOD_TESTS=asked and extra: its
    exit code, the switches it set ({name: value or None}) and its stderr"""
    game = tmp / game
    game.mkdir(exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("HOS_", "RX_", "LONGSHOT_"))}
    env["HOS_MOD_TESTS"] = str(asked)
    env.update(extra or {})
    r = subprocess.run([str(exe)], input="testsargs %s\n" % game, capture_output=True, text=True, encoding="utf-8",
                       timeout=60, env=env, cwd=str(tmp))
    said = {}
    for line in r.stdout.splitlines():
        if line.startswith("testsenv "):
            _, name, value = line.split(" ", 2)
            said[name] = None if value == "-" else value
    return r.returncode, said, r.stderr


def check_paths(exe, tmp, c):
    """the folder asked for made whole, however long: a relative one under the start's folder, and one longer than the
    start's own buffers refused (exit 2, saying why) before any switch is set"""
    mod = test_mod(tmp / "suite" / "m", "local/m", {"b.test.js": TESTS_B})
    code, said, err = tests_args(exe, tmp, "suite/m")
    c.eq("paths: a relative folder: started", code, 0)
    c.eq("paths: made whole", said.get("HOS_MOD_TESTS"), str(mod.resolve()))
    c.eq("paths: one mod: its parent is the mods folder", said.get("HOS_MODS"), str(mod.resolve().parent))
    c.eq("paths: one mod: only its folder", said.get("HOS_MOD_TESTS_ONLY"), "m")
    c.eq("paths: the run's own list", said.get("HOS_MODS_LIST"), str(tmp / "game" / "modcache" / "mod-tests" / "mods.json"))
    deep = tmp / "deep"
    while len(str(deep)) < 1500:   # (longer than the 1024 bytes the start kept a path in; the system takes 4096)
        deep = deep / ("d" * 60)
    long_mod = test_mod(deep / "m", "local/m", {"b.test.js": TESTS_B})
    code, said, err = tests_args(exe, tmp, long_mod)
    c.eq("paths: a folder too long: refused, exit 2", code, 2)
    c.true("paths: a folder too long: says why", "too long" in err, err[-1000:])
    c.eq("paths: a folder too long: no switch set", {k: v for k, v in said.items() if v is not None}, {})


def check_out_folder(exe, tmp, c):
    """HOS_MOD_TESTS_OUT: the results' folder of the run's own (dev.py game-tests gives each run one), made and emptied of
    an earlier run's reports; the game folder's logs/mod-tests/ left alone. Too long for the start: refused, exit 2"""
    test_mod(tmp / "suite" / "m", "local/m", {"b.test.js": TESTS_B})
    out = tmp / "run" / "mod-tests"
    out.mkdir(parents=True)
    for name in ("results.json", "junit.xml"):
        (out / name).write_text("an earlier run's")
    code, said, err = tests_args(exe, tmp, "suite/m", {"HOS_MOD_TESTS_OUT": str(out)})
    c.eq("out: started", code, 0)
    c.eq("out: an earlier run's reports removed", sorted(p.name for p in out.iterdir()), [])
    c.true("out: the game folder's logs/mod-tests/ not made", not (tmp / "game" / "logs" / "mod-tests").exists())
    made = tmp / "run" / "new"
    code, _, err = tests_args(exe, tmp, "suite/m", {"HOS_MOD_TESTS_OUT": str(made)}, game="game2")
    c.true("out: a folder not there is made", code == 0 and made.is_dir(), err[-500:])
    code, said, err = tests_args(exe, tmp, "suite/m", {"HOS_MOD_TESTS_OUT": str(tmp / ("o" * 1100))}, game="game3")
    c.eq("out: too long: refused, exit 2", code, 2)
    c.eq("out: too long: no switch set", {k: v for k, v in said.items() if v is not None}, {})


TESTS_TS = r'''
const one: number = 1;
interface Seen { n: number }
export default {
  "a TypeScript test file, compiled by the game": async (game: unknown, assert: { equal(a: unknown, b: unknown): void }) => {
    const s: Seen = { n: one };
    assert.equal(s.n, 1);
  },
};
'''


def check_typescript(exe, tmp, c):
    """test/*.test.ts run as they are: the game compiles them as it loads them (ts.c), as it does the mod's src/"""
    if not test_modrt.TS_LIB.is_file():
        print("note: no %s (python -I scripts/longshot_ts.py build): the .test.ts check was not run" % test_modrt.TS_LIB)
        return
    a = test_mod(tmp / "mods" / "t", "local/t", {"a.test.ts": TESTS_TS})
    lines, results, _ = run(exe, tmp, [("t", a)], ["frames 200"])
    text = "\n".join(lines)
    c.true("typescript: results", results is not None, text[-2000:])
    if not results:
        return
    st = by_name(results).get(("test/a.test.ts", "a TypeScript test file, compiled by the game"), {})
    c.eq("typescript: test/a.test.ts passed", st.get("status"), "passed")
    c.true("typescript: exit 0", "testsquit 0" in lines, text[-1500:])


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    a = p.parse_args()
    if os.name == "nt":   # (a skip is not a pass: run by hand where it cannot run, it says why and exits 2)
        print("not run: %s" % RUN_ALL_SKIP["windows"])
        return 2
    if not shutil.which(a.cc):
        print("not run: no C compiler %s (--cc, else $CC, else gcc)" % a.cc)
        return 2
    c = test_modrt.Checks()
    with tempfile.TemporaryDirectory(prefix="longshot-modtests-") as t:
        tmp = Path(t)
        exe = test_modrt.build(a.cc, tmp)
        for check in (check_run, check_teleport, check_nothing, check_not_written, check_module_private, check_paths,
                      check_out_folder, check_typescript):
            sub = tmp / check.__name__
            sub.mkdir()
            try:
                check(exe, sub, c)
            except Exception as e:   # (one check's crash is its failure, not the end of the others)
                c.failures.append("%s: %r" % (check.__name__, e))
    for f in c.failures:
        print("FAIL:", f)
    if c.failures:
        return 1
    print("the test mode: pass, fail, timeout, fault isolation, fake-only refusals, the setup API, JSON and JUnit pass")
    return 0


if __name__ == "__main__":
    sys.exit(main())
