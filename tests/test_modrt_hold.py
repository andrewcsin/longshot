"""How long a script mod can hold the game's main thread past its budget (Modding API spec 7.5), in the real runtime:
tests/modrt_test.c as tests/test_modrt.py builds it (host/modapi/runtime.c's budgets, worker.c's watchdog). Game-free.

- A loop of slow builtins (a TypedArray's fill): QuickJS-ng asks the interrupt handler only once every 10,000 of its
  steps, and a call of a builtin is one step however long it runs, so without more a callback looping on fill() runs for
  seconds before its 5 ms are looked at. Three such callbacks (three faults, then the mod stops) end in well under a
  second.
- One call far past its budget (700 ms of CPU in native code: the fake game's "spin:700" flag) stops the mod at once: a
  freeze of a second or more a callback would never make three faults in a minute when each is 30 s or more apart.
- A worker in one long builtin (a regular expression with a long literal, which asks the handler only once in 10,000
  of its tries, each as long as the literal) does not hold the main thread when its mod stops: the mod's runtime is
  destroyed at once (the stop is timed), and the worker, left to its pool thread, ends at its next check.
- Builtins whose own C loop is quadratic, and so unbounded in a 64 MB heap: a string's indexOf of a long needle (QuickJS-ng
  compares at each place), the default sort of an array of long equal strings, an array's indexOf of a long string. The
  prelude does those in steps the interrupt sees past a size, so each is interrupted at its budget; and the steps give
  the same answers as the builtins (indexOf, lastIndexOf, includes, split, replace and replaceAll, with $ patterns and a
  function, just past the size).
- Calls between mods (host/modapi/together.c, through the loader): a library whose export answers with a getter that
  never ends, called 200 times at once by a mod with no permissions. The answer's conversion runs the library's code
  too: it is the caller's time and its fault, and once the caller's 8 ms of a frame are spent its calls and answers
  wait for its next frame, so a frame takes milliseconds, not a second; the caller faults (and stops). (Not the library:
  the time is the caller's, spec 9.8, tests/test_mods_together.py.)

    python -I tests/test_modrt_hold.py [--cc gcc]
"""
import argparse
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import json
import time

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the runtime's test host (tests/modrt_test.c) links the POSIX way: checked on Linux"}
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
import test_modrt as modrt  # noqa: E402 (the runtime's build and driver)


def timed(exe, tmp, name, main, after, grant=("state.read",), timeout=120):
    """(seconds, lines) of a run of the mod; lines None when it was still running after timeout seconds"""
    root = modrt.write_mod(tmp / name, main)
    t0 = time.monotonic()
    try:
        lines = modrt.drive(exe, ["grant " + " ".join(grant), "run local/%s %s main.js" % (name, root)] + list(after),
                            timeout=timeout)
    except subprocess.TimeoutExpired:
        return time.monotonic() - t0, None
    return time.monotonic() - t0, lines


def held_ms(lines, mod_id):
    """The CPU time of each of the mod's faults for time, in ms, as their lines say ("(31.9 ms of CPU, ...")"""
    out = []
    for l in lines:
        if ("script runtime: %s: fault in " % mod_id) in l and " ms of CPU" in l:
            m = re.search(r"\(([0-9.]+) ms of CPU", l)
            if m:
                out.append(float(m.group(1)))
    return out


def check_builtin_loop(exe, tmp, c):
    # (a 32 MB Float64Array: each fill() is about a millisecond of C, and the loop is two of the interpreter's steps a turn,
    # so the interpreter's own count asks the handler once in some 5,000 fills)
    took, lines = timed(exe, tmp, "fill", "const ta = new Float64Array(1 << 22);\n"
                        "game.frame.on(() => { for (;;) ta.fill(0); });\n", ["frames 3"])
    held = held_ms(lines or [], "local/fill")
    c.true("hold: a loop of fill() on a big TypedArray is interrupted soon after its 5 ms: three faults, each under 100 ms "
           "of CPU", len(held) == 3 and max(held) < 100, "%r (%.1f s in all)" % (held, took))
    c.true("hold: and the third stopped the mod", lines is not None and
           any(l.startswith("gone local/fill: stopped after 3 faults") for l in lines), "\n".join(lines or []))


def check_overrun_stop(exe, tmp, c):
    took, lines = timed(exe, tmp, "spin", 'game.update.on(() => game.flags.get("spin:700"));\n', ["frames 1", "frames 1"])
    lines = lines or []
    faults = [l for l in lines if "script runtime: local/spin: fault in " in l]
    c.true("hold: one call 700 ms past its 5 ms stops the mod at once", any(l.startswith("gone local/spin:") for l in lines),
           "\n".join(lines))
    c.eq("hold: and it ran once (one fault), not again the next frame", len(faults), 1)


def check_stuck_worker(exe, tmp, c):
    root = modrt.write_mod(tmp / "wk", 'import { start } from "longshot/worker";\nstart("work.js");\n',
                           files={"work.js": 'const s = "a".repeat(1 << 21), re = new RegExp("a".repeat(1 << 19) + "b");\n'
                                             're.test(s);\n'})
    lines = modrt.drive(exe, ["grant state.read", "run local/wk %s main.js" % root, "sleepms 400", "faultstop local/wk",
                              "timereap", "wait"], timeout=120)
    reap = [int(l.split()[1]) for l in lines if l.startswith("timereap ")]
    c.true("hold: a mod whose worker is in one long builtin is destroyed at once when it stops (under 300 ms)",
           reap and reap[0] < 300e6, "%s\n%s" % (["%.0f ms" % (r / 1e6) for r in reap], "\n".join(lines)))
    c.true("hold: and the worker, left to its thread, ends at its next check", "idle 1" in lines, "\n".join(lines))


QUADRATIC = {
    # (2^21 places, each compared up to 2^20 characters: about 10^12 steps of C)
    "sindex": 'const h = "a".repeat(1 << 21), n = "a".repeat(1 << 20) + "b";\ngame.frame.on(() => { h.indexOf(n); });\n',
    "slast": 'const h = "a".repeat(1 << 21), n = "a".repeat(1 << 20) + "b";\ngame.frame.on(() => { h.lastIndexOf(n); });\n',
    "ssplit": 'const h = "a".repeat(1 << 21), n = "a".repeat(1 << 20) + "b";\ngame.frame.on(() => { h.split(n); });\n',
    # (8,192 references to one 4 MB string: each of the sort's ~10^5 comparisons reads all of it)
    "asort": 'const a = Array(1 << 13).fill("a".repeat(1 << 22));\ngame.frame.on(() => { a.sort(); });\n',
    # (65,536 of one 4 MB string, searched for another that differs only in its last character)
    "aindex": 'const s = "a".repeat(1 << 22), t = s.slice(0, -1) + "b", a = Array(1 << 16).fill(s);\n'
              'game.frame.on(() => { a.indexOf(t); });\n',
}


def check_quadratic(exe, tmp, c):
    for name, main in QUADRATIC.items():
        took, lines = timed(exe, tmp, name, main, ["frames 1"], timeout=30)
        c.true("hold: %s is interrupted at its budget (one callback under 2 s)" % name,
               lines is not None and took < 2 and any("local/%s: fault in " % name in l and "interrupted" in l
                                                       for l in lines),
               "still running after 30 s" if lines is None else "%.1f s:\n%s" % (took, "\n".join(lines)))


SAME = r"""
const hay = "ab".repeat(40000) + "NEEDLE" + "x".repeat(900) + "cd".repeat(40000) + "NEEDLE" + "x".repeat(900) + "ab";
const nd = "NEEDLE" + "x".repeat(900);
const out = [hay.indexOf(nd), hay.indexOf(nd, 90000), hay.indexOf(nd, -5), hay.indexOf(nd, 1e9), hay.lastIndexOf(nd),
  hay.lastIndexOf(nd, 100000), hay.lastIndexOf(nd, 5), hay.lastIndexOf(nd, NaN), hay.includes(nd), hay.includes(nd, 170000),
  hay.split(nd).map((p) => p.length).join("/"), hay.split(nd, 1).length, hay.split(nd, 0).length];
const r1 = hay.replace(nd, "<$&|$$|$1|$<n>|$");
out.push(r1.length, r1.slice(79995, 80010));
const r2 = hay.replace(nd, "[$`]");
out.push(r2.length, r2.slice(80000, 80004));
const r3 = hay.replace(nd, "[$']");
out.push(r3.length, r3.slice(80000, 80004));
const r4 = hay.replaceAll(nd, (m, p, s) => "{" + m.length + "," + p + "," + (s === hay) + "}");
out.push(r4.length, r4.slice(79998, 80020));
const r5 = hay.replaceAll(new String(nd), "#");
out.push(r5.length, r5.indexOf("#"), r5.lastIndexOf("#"));
let thrown = "";
try { hay.includes(/x/); } catch (e) { thrown += e.name; }
try { hay.replaceAll(/NEEDLE/, "z"); } catch (e) { thrown += "," + e.name; }
out.push(thrown, hay.replaceAll(/NEED(LE)/g, "$1").length, hay.split(/NEEDLE/).length);
const big = "q".repeat(5000), arr = ["a", big, "b", big];
out.push(arr.indexOf(big), arr.lastIndexOf(big), arr.includes(big), arr.indexOf(big, 2), arr.indexOf(big + "z"));
out.push([3, 20, 100, undefined, 1].sort().join(","), Array.from({ length: 70000 }, (_, i) => 69999 - i).toSorted()[1]);
const f = new Float64Array(70000).map((_, i) => (i % 3 ? -i : i));
f[5] = NaN, f[6] = -0, f[7] = 0;
const g = f.toSorted();
out.push(g[0], g[69999] !== g[69999], Object.is(g[g.indexOf(0) - 1], -0) || Object.is(g.find((x) => x === 0), -0),
  new BigInt64Array([3n, -1n, 2n]).sort().join(","));
log.info(out.join(" "));
"""


def same_want():
    hay = "ab" * 40000 + "NEEDLE" + "x" * 900 + "cd" * 40000 + "NEEDLE" + "x" * 900 + "ab"
    nd = "NEEDLE" + "x" * 900
    a, b = hay.find(nd), hay.rfind(nd)
    out = [a, hay.find(nd, 90000), a, -1, b, hay.rfind(nd, 0, 100000 + len(nd)), -1, b, "true", "false",
           "/".join(str(len(p)) for p in hay.split(nd)), 1, 0]
    r1 = hay[:a] + "<" + nd + "|$|$1|$<n>|$" + hay[a + len(nd):]
    out += [len(r1), r1[79995:80010]]
    r2 = hay[:a] + "[" + hay[:a] + "]" + hay[a + len(nd):]
    out += [len(r2), r2[80000:80004]]
    r3 = hay[:a] + "[" + hay[a + len(nd):] + "]" + hay[a + len(nd):]
    out += [len(r3), r3[80000:80004]]
    r4 = hay[:a] + "{%d,%d,true}" % (len(nd), a) + hay[a + len(nd):b] + "{%d,%d,true}" % (len(nd), b) + hay[b + len(nd):]
    out += [len(r4), r4[79998:80020]]
    r5 = hay.replace(nd, "#")
    out += [len(r5), r5.find("#"), r5.rfind("#")]
    out += ["TypeError,TypeError", len(hay) - 2 * 4, 3]
    out += [1, 3, "true", 3, -1]
    out += ["1,100,20,3,", 1]
    out += [-69998, "true", "true", "-1,2,3"]
    return " ".join(str(x) for x in out)


def check_same_answers(exe, tmp, c):
    lines = modrt.run_direct(exe, tmp, "same", SAME)
    c.eq("hold: the searches in steps give the builtins' answers", modrt.mod_lines(lines, "local/same"), [same_want()])


def write_manifest_mod(folder, manifest, files):
    folder.mkdir(parents=True, exist_ok=True)
    m = {"name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js", "permissions": []}
    m.update(manifest)
    (folder / "mod.json").write_text(json.dumps(m), encoding="utf-8")
    for name, text in files.items():
        (folder / name).write_text(text, encoding="utf-8")


def load_mods(mods, cache, entries, after):
    """(as tests/test_mods_together.py) found and listed for each (id, granted), resolve, start, then the commands after"""
    cmds = ["found %s %s 0" % (mods / mid, mid) for mid, _ in entries]
    cmds += ["listed %s 1 - %s" % (mid, json.dumps(g, separators=(",", ":")) if g else "-") for mid, g in entries]
    return cmds + ["resolve %s" % cache, "start"] + list(after)


SLOW_LIB = "export function f() { return { get x() { for (;;) {} } }; }\n"
GREEDY = r"""
import { update } from "longshot/game";
import { f } from "mod:local/slowlib";
let n = 0;
function again() { if (n++ < 100000) f().catch(again); }
update.on(() => { if (n === 0) for (let i = 0; i < 200; i++) again(); });
"""


def check_export_answers(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    write_manifest_mod(mods / "local" / "slowlib", {"id": "local/slowlib", "exports": ["f"]}, {"main.js": SLOW_LIB})
    write_manifest_mod(mods / "local" / "greedy", {"id": "local/greedy", "permissions": ["state.read"],
                                                  "dependencies": ["local/slowlib >= 1.0.0"]}, {"main.js": GREEDY})
    lines = modrt.drive(exe, load_mods(mods, cache, [("local/slowlib", None), ("local/greedy", ["state.read"])],
                                       ["frames 1", "timeframes 3"]), timeout=300)
    ns = [int(l.split()[2]) for l in lines if l.startswith("timeframes ")]
    c.true("hold: 200 calls whose answers never convert cost the caller's frame budget: 3 frames in under 150 ms",
           ns and ns[0] < 150e6, "%s" % ["%.0f ms" % (n / 1e6) for n in ns])
    faulted = lambda mid: any(("script runtime: %s: fault in " % mid) in l or l.startswith("gone %s:" % mid) for l in lines)
    c.true("hold: the conversion's overrun is the caller's fault", faulted("local/greedy"),
           "\n".join(l[:200] for l in lines if "fault" in l or l.startswith("gone"))[:3000])


CHECKS = (check_builtin_loop, check_overrun_stop, check_stuck_worker, check_quadratic, check_same_answers,
          check_export_answers)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    p.add_argument("--only", help="run only the checks whose name holds this")
    a = p.parse_args()
    if os.name == "nt":
        print("not run: %s" % RUN_ALL_SKIP["windows"])
        return 2
    if not shutil.which(a.cc):
        print("not run: no C compiler %s (--cc, else $CC, else gcc)" % a.cc)
        return 2
    c = modrt.Checks()
    with tempfile.TemporaryDirectory(prefix="longshot-modrt-hold-") as t:
        tmp = Path(t)
        exe = modrt.build(a.cc, tmp)
        for check in CHECKS:
            if a.only and a.only not in check.__name__:
                continue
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
    print("PASS: a script mod holds the game's thread little past its budget")
    return 0


if __name__ == "__main__":
    sys.exit(main())
