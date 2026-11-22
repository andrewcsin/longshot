"""The control bridge's mod jobs in the game (host/modapi/control_mods.c; docs/dev/reference/control-bridge.md#mods):
mod_eval, mod_test and mod_restart, as the bridge's thread asks them (modrt_control_ask, _job) and the main thread does
them over the frames. Game-free: tests/modrt_test.c stands in for the host and the game (the loader's path: found,
listed, resolve, start, then frames), with the bridge's frame phase added (ctlon) as host/control.c adds it.

What it checks:
  - mod_eval refused by each gate alone, the refusal naming it: dev mode (--mod-dev), HOS_CONTROL_EVAL=1 in the game's
    environment (unset, or another value), a folder mod (a package is refused), not a system mod, no permission of the
    unsafe tier granted it (the trust file's grants come to the loader as these do);
  - with every gate holding, the code runs in the mod's own runtime: its imports resolve as the mod's (the running
    entry's module, its exports), its default export comes back as JSON with the mod's log lines while it ran, a top-level
    await settles, a throw comes back as its error with the stack and faults nothing, code that does not compile says so;
  - it runs with the mod's grants alone: a call that needs a permission the mod was not granted throws PermissionError;
  - mod_test runs the mod's test/ live with the test mode's runner (no HOS_MOD_TESTS, the game goes on), filtered by name,
    and answers in results.json's shape; refused outside dev mode;
  - mod_restart starts a running folder mod again from its entry (lifecycle.stopping first, a new runtime), and a stopped
    one as its page's Start again; a system mod's is refused.

    python -I tests/test_control_mods.py [--cc gcc]
"""
import argparse
import json
import os
import shutil
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import test_modrt  # noqa: E402  (the harness's build and its line driver)

RUN_ALL_ARGS = ["--cc", "gcc"]

MAIN = ('import log from "longshot/log";\nimport { stopping } from "longshot/lifecycle";\n'
        'export const hearts = () => 3;\nexport let seen = 0;\nexport function see() { seen++; return seen; }\n'
        'log.info("start");\nstopping.on((e) => log.info("stopping " + e.reason));\n')
TESTS = r'''
export default {
  "hearts are three": async (game, assert) => { assert.equal(1 + 2, 3); },
  "hearts fail": async (game, assert) => { assert.equal(1, 2); },
  "another": async () => {},
};
'''


def boot(folder, rel, mid, grants='["state.read"]', cache=None):
    return ["found %s %s 0" % (folder, rel), "listed %s 1 - %s" % (mid, grants), "resolve %s" % cache,
            "state play FieldA_Child child 12", "player 1 12 12 0 0 0 0", "start", "frames 3", "ctlon"]


def asked(lines):
    return [l for l in lines if l.startswith("ask ")]


def jobs(lines):
    out = []
    for l in lines:
        if l.startswith("job 1 "):
            out.append(json.loads(l[6:]))
        elif l.startswith("job "):
            out.append(l)
    return out


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    a = p.parse_args()
    if os.name == "nt" or not shutil.which(a.cc):
        print("no %s (or Windows): the bridge's mod jobs were not checked" % a.cc)
        return 0
    c = test_modrt.Checks()
    with tempfile.TemporaryDirectory(prefix="longshot-ctlmods-") as t:
        tmp = Path(t)
        exe = test_modrt.build(a.cc, tmp)
        game = tmp / "game"
        cache = game / "modcache"
        cache.mkdir(parents=True)
        mods = tmp / "mods"
        ev = test_modrt.write_mod(mods / "local" / "ev", MAIN, {"id": "local/ev", "name": "Ev"}, imports=False,
                                  files={"test/main.test.js": TESTS})
        base = boot(ev, "local/ev", "local/ev", cache=cache)

        def code(name, text):
            f = tmp / (name + ".ts")
            f.write_text(text, encoding="utf-8")
            return f

        good = code("good", 'import * as main from "./main.js";\nimport log from "longshot/log";\nlog.info("from eval");\n'
                    "export default { hearts: main.hearts(), seen: main.see(), sum: 1 + 1 };\n")

        def eval_lines(pre, f=good, mid="local/ev", lines=None, env=None):
            got = test_modrt.drive(exe, pre + (lines if lines is not None else base) +
                                   ["ctlevalon", "ctlask mod_eval %s %s" % (mid, f), "ctlwait 1 10"], env=env)
            return got

        # ---- each gate alone ----
        on = ["devmode 1", "setenv HOS_CONTROL_EVAL 1"]
        got = eval_lines(["setenv HOS_CONTROL_EVAL 1"])
        c.true("eval: refused without dev mode, the gate named",
               any(l.startswith('ask 0 refused eval refused by the gate "dev mode"') for l in got), "\n".join(got))
        got = eval_lines(["devmode 1", "unsetenv HOS_CONTROL_EVAL"])
        c.true("eval: refused without HOS_CONTROL_EVAL, the gate named",
               any(l.startswith('ask 0 refused eval refused by the gate "HOS_CONTROL_EVAL"') for l in got) and "evalon 0" in got,
               "\n".join(got))
        got = eval_lines(["devmode 1", "setenv HOS_CONTROL_EVAL yes"])
        c.true("eval: HOS_CONTROL_EVAL other than 1 is refused", any('gate "HOS_CONTROL_EVAL"' in l for l in asked(got)),
               "\n".join(got))
        pkg = mods / "a.pkg_1.0.0.lsmod"
        with zipfile.ZipFile(pkg, "w", zipfile.ZIP_DEFLATED) as z:
            z.writestr("mod.json", json.dumps({"id": "a/pkg", "name": "Pkg", "version": "1.0.0", "api": "0.1",
                                               "runtime": "js", "entry": "main.js", "permissions": ["state.read"]}))
            z.writestr("main.js", MAIN)
        got = eval_lines(on, mid="a/pkg", lines=["found %s a.pkg_1.0.0.lsmod 1" % pkg, 'listed a/pkg 1 - ["state.read"]',
                                                 "resolve %s/" % cache, "start", "frames 3", "ctlon"])
        c.true("eval: a package is refused by the gate \"a folder mod\"",
               any('job -1 refused eval refused by the gate "a folder mod"' in l for l in got) and
               any(l.startswith("ask 1 ") for l in got), "\n".join(got))
        sysdir = game / "system_mods" / "sy"
        test_modrt.write_mod(sysdir, MAIN, {"id": "system/sy", "name": "Sy", "permissions": ["state.read"],
                                            "system": {"enabled": "with-mods"}}, imports=False)
        sha = test_modrt.tree_hash(sysdir)
        got = eval_lines(on, mid="system/sy", lines=["systrust sy %s 1" % sha, "sysscan %s/ 1" % game, "listed system/sy 1 - -",
                                                     "resolve %s" % cache, "start", "frames 3", "ctlon"])
        c.true("eval: a system mod is refused by the gate \"not a system mod\"",
               any('job -1 refused eval refused by the gate "not a system mod"' in l for l in got), "\n".join(got))
        got = eval_lines(on, lines=boot(ev, "local/ev", "local/ev", '["state.read","memory.read"]', cache))
        c.true("eval: a mod granted an unsafe permission is refused by the gate \"no unsafe grant\", naming it",
               any('job -1 refused eval refused by the gate "no unsafe grant": local/ev is granted memory.read' in l
                   for l in got), "\n".join(got))
        got = eval_lines(on, mid="local/nope")
        c.true("eval: no such mod, said", any("job -1 refused" in l and "no mod local/nope" in l for l in got), "\n".join(got))

        # ---- every gate holds: the mod's own runtime ----
        got = eval_lines(on)
        js = [j for j in jobs(got) if isinstance(j, dict)]
        r = js[0] if js else {}
        c.true("eval: every gate holds: evalon", "evalon 1" in got, "\n".join(got))
        c.eq("eval: its default export, the running entry's module imported as the mod's", r.get("value"),
             {"hearts": 3, "seen": 1, "sum": 2})
        c.true("eval: the mod's log lines while it ran, and no error",
               r.get("error") is None and any("from eval" in l.get("text", "") for l in r.get("lines", [])), json.dumps(r))
        later = code("later", 'import * as main from "./main.js";\nexport default main.see();\n')
        got = test_modrt.drive(exe, on + base + ["ctlask mod_eval local/ev %s" % good, "ctlwait 1 10",
                                                 "ctlask mod_eval local/ev %s" % later, "ctlwait 2 10"])
        js = [j for j in jobs(got) if isinstance(j, dict)]
        c.eq("eval: the module is the running one (its state kept between evals)", [j.get("value") for j in js][1:], [2])
        waits = code("waits", "await Promise.resolve();\nexport default 5;\n")
        got = eval_lines(on, waits)
        c.eq("eval: a top-level await settles", [j.get("value") for j in jobs(got) if isinstance(j, dict)], [5])
        throws = code("throws", 'function boom() { throw new Error("boom"); }\nboom();\nexport default 1;\n')
        got = eval_lines(on, throws, lines=base + ["frames 2"]) + []
        js = [j for j in jobs(got) if isinstance(j, dict)]
        err = (js[0].get("error") or {}) if js else {}
        c.true("eval: a throw comes back as its error with the stack",
               "boom" in err.get("message", "") and "boom" in err.get("stack", "") and "longshot-eval-1" in err.get("stack", ""),
               "\n".join(got))
        got = test_modrt.drive(exe, on + base + ["ctlask mod_eval local/ev %s" % throws, "ctlwait 1 10", "frames 3",
                                                 "page local/ev", "running"])
        c.true("eval: a throw faults nothing: the mod runs on", "running local/ev" in got and
               not any("fault in" in l and "local/ev" in l for l in got), "\n".join(got))
        bad = code("bad", "export default (\n")
        got = eval_lines(on, bad)
        js = [j for j in jobs(got) if isinstance(j, dict)]
        c.true("eval: code that does not compile says so", js and js[0].get("error") and js[0].get("value") is None,
               "\n".join(got))
        ungranted = code("ungranted", 'import memory from "longshot/memory";\nexport default memory.read(0x84000000, 1);\n')
        got = eval_lines(on, ungranted)
        js = [j for j in jobs(got) if isinstance(j, dict)]
        c.true("eval: the mod's grants alone: a call needing a permission it lacks throws PermissionError",
               js and "PermissionError" in (js[0].get("error") or {}).get("message", ""), "\n".join(got))

        # ---- mod_test: the mod's tests live ----
        filt = tmp / "filter.txt"
        filt.write_text("hearts", encoding="utf-8")
        got = test_modrt.drive(exe, ["devmode 1"] + base + ["ctlask mod_test local/ev %s" % filt, "ctlwait 1 400",
                                                            "running"], timeout=120)
        js = [j for j in jobs(got) if isinstance(j, dict)]
        res = js[0].get("results", {}) if js else {}
        names = sorted(t.get("name") for m in res.get("mods", []) for t in m.get("tests", []))
        c.true("mod_test: results.json's shape (where, counts, exit, mods), live, the filter's tests alone",
               res.get("where") == "game" and res.get("live") is True and res.get("passed") == 1 and res.get("failed") == 1 and
               res.get("exit") == 1 and res.get("filter") == "hearts" and names == ["hearts are three", "hearts fail"],
               "\n".join(got))
        c.true("mod_test: the game and the mod go on (no quit), the runner gone", "running local/ev" in got and
               not any(l.startswith("EXIT") or l.startswith("quit") for l in got), "\n".join(got))
        got = test_modrt.drive(exe, base + ["ctlask mod_test local/ev -"])
        c.true("mod_test: refused outside dev mode", any(l.startswith("ask 0 refused a live test run is refused") for l in got),
               "\n".join(got))

        # ---- mod_restart ----
        got = test_modrt.drive(exe, base + ["ctlask mod_restart local/ev -", "ctlwait 1 30", "running"])
        js = [j for j in jobs(got) if isinstance(j, dict)]
        starts = test_modrt.mod_lines(got, "local/ev")
        c.true("mod_restart: a running folder mod stopped (lifecycle.stopping) and started again from its entry",
               js and js[0].get("state") == "running" and starts.count("start") == 2 and "stopping disabled" in starts and
               "running local/ev" in got, "\n".join(got))
        got = test_modrt.drive(exe, base + ["faultstop local/ev", "frames 2", "ctlask mod_restart local/ev -", "ctlwait 1 30",
                                            "running"])
        js = [j for j in jobs(got) if isinstance(j, dict)]
        c.true("mod_restart: a stopped mod started again, as its page's Start again",
               js and js[0].get("state") == "running" and test_modrt.mod_lines(got, "local/ev").count("start") == 2,
               "\n".join(got))
        got = test_modrt.drive(exe, ["systrust sy %s 1" % sha, "sysscan %s/ 1" % game, "listed system/sy 1 - -",
                                     "resolve %s" % cache, "start", "frames 3", "ctlon", "ctlask mod_restart system/sy -",
                                     "ctlwait 1 5"])
        c.true("mod_restart: a system mod's refused", any('job -1 refused a restart refused by the gate "not a system mod"' in l
                                                         for l in got), "\n".join(got))
    for f in c.failures:
        print("FAIL:", f)
    if c.failures:
        return 1
    print("PASS: the bridge's mod_eval behind each of its gates, in the mod's own runtime and grants; mod_test live in "
          "results.json's shape; mod_restart")
    return 0


if __name__ == "__main__":
    sys.exit(main())
