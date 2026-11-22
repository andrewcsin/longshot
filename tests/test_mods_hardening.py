"""Game-free: what keeps a script mod from reaching past what the player gave it, in the real runtime (host/modapi/), through
the loader, with tests/modrt_test.c's stub host built as tests/test_modrt.py builds it, with AddressSanitizer where the
compiler links it (a use of freed memory then stops the run, where without it the run may go on by chance). Checks:

- confinement (host/sandbox.h): a player's script mod starts only in a confined game, or one whose sandbox was turned off
  on purpose (the host's hook says so); in a game that is not confined its script does not start, at the start too, and
  its row and the log say why. A test build with no hook starts it;
- a registry's changed listener that makes new registries (which moves the table of registries) while the change is
  still being told to the mods after it: each later mod hears it, and nothing reads the table where it was;
- one id claimed by two copies (host/modapi/loader.c; grants and storage are the id's): the folder at its id's place,
  mods/<owner>/<name>/, is the one that loads, whatever else claims the id (a folder directly in mods/, a package); with
  none there, copies in two places (two folders, or a folder and a package) load neither, and the row says why; versions
  of one mod as packages are still the resolver's to pick from (the newest);
- an export's code that runs after its call has returned (a getter of its answer, the own then of the promise it
  answers with, a getter of the error it threw) runs under a deadline: an endless one is interrupted, and the caller's
  call rejects, where the game hung for good;
- a mod's frame budget (8 ms of CPU) holds during the frame, not only after it: of ten callbacks of 4 ms each in one frame,
  those past the budget are cut short or not run, where all ten ran (40 ms) and the frame faulted after;
- longshot/files (host/modapi/files.c) refuses the names a mod's own file reads refuse (loader.c part_ok): a Windows
  device (CON, NUL, COM1, with an extension too) and a part that ends with '.' or a space, on every OS, so a path that is
  refused on Windows is refused on Linux too;

    python -I tests/test_mods_hardening.py [--cc gcc] [--only <check name part>]
"""
import argparse
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]

_spec = importlib.util.spec_from_file_location("test_modrt", ROOT / "tests" / "test_modrt.py")
modrt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(modrt)

ASAN_ENV = {"ASAN_OPTIONS": "detect_leaks=0:abort_on_error=0:exitcode=86:detect_stack_use_after_return=0"}

STARTS = 'import log from "longshot/log";\nlog.info("start");\n'


def drive(exe, commands, timeout=120):
    return modrt.drive(exe, commands, timeout=timeout, env=ASAN_ENV)


def asan_links(cc, tmp):
    src = tmp / "probe.c"
    src.write_text("int main(void) { return 0; }\n", encoding="utf-8")
    return subprocess.run([cc, "-fsanitize=address", str(src), "-o", str(tmp / "probe")], capture_output=True).returncode == 0


def check_confined(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    cache.mkdir(parents=True)
    s = modrt.write_mod(mods / "local" / "s", STARTS, {"id": "local/s", "permissions": []}, imports=False)
    boot = ["found %s local/s 0" % s, "listed local/s 1 - -", "resolve %s" % cache, "start", "frames 3", "tab local/s"]
    lines = drive(exe, ["confined 0"] + boot)
    text = "\n".join(lines)
    tab = [l for l in lines if l.startswith("tab ")]
    c.true("confine: a script mod on at the start of a game that is not confined does not start",
           not modrt.mod_lines(lines, "local/s"), text)
    c.true("confine: its row says why", tab and "not confined" in tab[0], text)
    c.true("confine: and the log says why", any("local/s" in l and "not confined" in l for l in lines if l.startswith("LOG")),
           text)
    lines = drive(exe, ["confined 1"] + boot)
    c.eq("confine: confined, it starts", modrt.mod_lines(lines, "local/s"), ["start"])
    lines = drive(exe, boot)
    c.eq("confine: no hook (a test build), it starts", modrt.mod_lines(lines, "local/s"), ["start"])


def together_mods(mods, cache, entries, after):
    """found/listed for each id, in this order (the load order), resolve, start, then the commands after"""
    return (["found %s %s 0" % (mods / mid, mid) for mid in entries] + ["listed %s 1 - -" % mid for mid in entries] +
            ["resolve %s" % cache, "start"] + list(after))


def write_together(folder, mid, main):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "mod.json").write_text('{"id": "%s", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", '
                                     '"entry": "main.js", "permissions": []}' % mid, encoding="utf-8")
    (folder / "main.js").write_text(main, encoding="utf-8")


def check_registry_moves(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    cache.mkdir(parents=True)
    # (the first in the load order makes 16 registries of its own in its listener: the table grows one at a time, so it
    #  moves; the second, which starts a frame later and adds the entry, hears the same change after it)
    write_together(mods / "local" / "maker", "local/maker", """import log from "longshot/log";
import { registry } from "longshot/mods";
let once = false;
registry("markers").changed.on(() => {
  if (once) return;
  once = true;
  for (let i = 0; i < 16; i++) registry("made" + i).add({ i });
  log.info("maker heard");
});
""")
    write_together(mods / "local" / "after", "local/after", """import log from "longshot/log";
import { registry } from "longshot/mods";
let n = 0;
registry("markers").changed.on(() => { if (n++ === 0) log.info("after heard"); });
registry("markers").add({ from: "after" });
""")
    lines = drive(exe, together_mods(mods, cache, ["local/maker", "local/after"], ["frames 4"]))
    text = "\n".join(lines)
    c.eq("registries: the mod that made registries in its listener heard the change", modrt.mod_lines(lines, "local/maker"),
         ["maker heard"])
    c.true("registries: the mod after it heard the same change", modrt.mod_lines(lines, "local/after") == ["after heard"],
           text)
    c.true("registries: no fault", not any("fault" in l for l in lines), text)


def claimant(mid, tag, version="1.0.0"):
    return ('{"id": "%s", "name": "T", "version": "%s", "api": "0.1", "runtime": "js", "entry": "main.js", '
            '"permissions": ["state.read"]}' % (mid, version),
            'import log from "longshot/log";\nlog.info("%s");\n' % tag)


def folder_copy(folder, mid, tag, version="1.0.0"):
    manifest, main = claimant(mid, tag, version)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "mod.json").write_text(manifest, encoding="utf-8")
    (folder / "main.js").write_text(main, encoding="utf-8")
    return folder


def package_copy(path, mid, tag, version="1.0.0"):
    manifest, main = claimant(mid, tag, version)
    path.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mod.json", manifest)
        z.writestr("main.js", main)
    return path


def check_one_id_two_copies(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    cache.mkdir(parents=True)
    home = folder_copy(mods / "a" / "victim", "a/victim", "home")
    loose = folder_copy(mods / "zzz", "a/victim", "loose")
    pkg = package_copy(mods / "a.victim_9.0.0.lsmod", "a/victim", "package", "9.0.0")

    def run(found):
        cmds = ["found %s %s %d" % (path, rel, package) for path, rel, package in found]
        cmds += ['listed a/victim 1 - ["state.read"]', "resolve %s" % cache, "start", "frames 3", "tab a/victim"]
        lines = drive(exe, cmds)
        return modrt.mod_lines(lines, "a/victim"), [l for l in lines if l.startswith("tab ")], "\n".join(lines)

    # a folder directly in mods/ claiming an installed mod's id, found first: the installed one loads, with the grants
    got, tab, text = run([(loose, "zzz", 0), (home, "a/victim", 0)])
    c.eq("one id: a folder directly in mods/ does not take the id of the mod at mods/a/victim", got, ["home"])
    got, tab, text = run([(pkg, "a.victim_9.0.0.lsmod", 1), (home, "a/victim", 0)])
    c.eq("one id: a newer package does not take it either", got, ["home"])
    # none at its place: copies in two places load neither, and say why
    got, tab, text = run([(loose, "zzz", 0), (pkg, "a.victim_9.0.0.lsmod", 1)])
    c.true("one id: a loose folder and a package, none at mods/a/victim: neither loads, the row says why",
           not got and tab and "two copies" in tab[0], text)
    other = folder_copy(mods / "yyy", "a/victim", "other")
    got, tab, text = run([(loose, "zzz", 0), (other, "yyy", 0)])
    c.true("one id: two loose folders: neither loads, the row says why", not got and tab and "two copies" in tab[0], text)
    # versions of one mod as packages: the resolver's pick, as before
    old = package_copy(mods / "a.victim_1.0.0.lsmod", "a/victim", "package 1", "1.0.0")
    got, tab, text = run([(old, "a.victim_1.0.0.lsmod", 1), (pkg, "a.victim_9.0.0.lsmod", 1)])
    c.eq("one id: two versions as packages, the newest loads", got, ["package"])


LOOPS_LIB = r"""
export function getter() { return { get x() { for (;;) {} } }; }
export function thrown() {
  const e = new Error("no");
  Object.defineProperty(e, "name", { get() { for (;;) {} } });
  throw e;
}
export function then() {
  const p = new Promise(() => {});
  p.then = function () { for (;;) {} };
  return p;
}
"""

LOOPS_APP = r"""
import log from "longshot/log";
import { update } from "longshot/game";
import { getter, thrown, then } from "mod:local/loops";
let once = false;
update.on(async () => {
  if (once) return;
  once = true;
  for (const [name, call] of [["getter", getter], ["thrown", thrown], ["then", then]]) {
    call().then(() => log.info(name + " answered"), (e) => log.info(name + " " + e.name));
  }
  log.info("called");
});
"""


def check_export_deadlines(exe, tmp, c):
    mods, cache = tmp / "mods", tmp / "cache"
    cache.mkdir(parents=True)
    lib = mods / "local" / "loops"
    lib.mkdir(parents=True)
    (lib / "mod.json").write_text('{"id": "local/loops", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", '
                                  '"entry": "main.js", "permissions": [], "exports": ["getter", "thrown", "then"]}',
                                  encoding="utf-8")
    (lib / "main.js").write_text(LOOPS_LIB, encoding="utf-8")
    app = mods / "local" / "app"
    app.mkdir(parents=True)
    (app / "mod.json").write_text('{"id": "local/app", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", '
                                  '"entry": "main.js", "permissions": ["state.read"], "dependencies": ["local/loops >= 1.0.0"]}',
                                  encoding="utf-8")
    (app / "main.js").write_text(LOOPS_APP, encoding="utf-8")
    cmds = ["found %s local/app 0" % app, "found %s local/loops 0" % lib, 'listed local/app 1 - ["state.read"]',
            "listed local/loops 1 - -", "resolve %s" % cache, "start", "frames 8"]
    try:
        lines = drive(exe, cmds, timeout=60)
    except subprocess.TimeoutExpired:
        c.true("exports: the callee's code after its call has a deadline (the game hung)", False)
        return
    got = modrt.mod_lines(lines, "local/app")
    text = "\n".join(lines)
    c.true("exports: the caller went on", "called" in got, text)
    c.true("exports: an endless getter of the answer is interrupted, the call rejects", "getter ModCallError" in got, text)
    c.true("exports: an endless getter of the error thrown is interrupted, the call rejects",
           any(l.startswith("thrown ") for l in got), text)


def check_frame_budget(exe, tmp, c):
    main = "".join('game.update.on(() => { game.flags.get("spin:4"); log.info("done %d"); });\n' % i for i in range(10))
    lines = modrt.run_direct(exe, tmp, "frame", main, after=["frames 1", "faults"])
    text = "\n".join(lines)
    done = [l for l in modrt.mod_lines(lines, "local/frame") if l.startswith("done ")]
    c.true("frame budget: callbacks past the frame's 8 ms are cut short or not run (%d of 10 ran)" % len(done),
           len(done) <= 3, text)
    c.eq("frame budget: one fault for the frame", [l for l in lines if l.startswith("faults")], ["faults local/frame 1 0"])


FILES_NAMES = r"""
import log from "longshot/log";
import files from "longshot/files";
for (const p of ["data/CON", "nul.json", "data/COM1.txt", "a./b.json", "data/x. ", "data/fine.json"]) {
  try { log.info(p + " " + files.exists(p)); } catch (e) { log.info(p + " " + e.name); }
}
"""


def check_files_names(exe, tmp, c):
    lines = modrt.run_direct(exe, tmp, "names", FILES_NAMES, grant=(), imports=False)
    c.eq("files: device names and parts ending with '.' or ' ' refused as part_ok refuses them",
         modrt.mod_lines(lines, "local/names"),
         ["data/CON ArgumentError", "nul.json ArgumentError", "data/COM1.txt ArgumentError", "a./b.json ArgumentError",
          "data/x.  ArgumentError", "data/fine.json false"])


CHECKS = (check_confined, check_registry_moves, check_one_id_two_copies, check_export_deadlines, check_frame_budget,
          check_files_names)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    p.add_argument("--only", help="run only the checks whose name holds this")
    a = p.parse_args()
    if os.name == "nt" or not shutil.which(a.cc):
        print("SKIP: no %s (or Windows): tests/modrt_test.c is the posix build's" % a.cc)
        return 0
    c = modrt.Checks()
    with tempfile.TemporaryDirectory(prefix="longshot-hardening-") as t:
        tmp = Path(t)
        asan = asan_links(a.cc, tmp)
        exe = modrt.build(a.cc, tmp, ["-fsanitize=address", "-fno-omit-frame-pointer"] if asan else [])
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
    print("PASS: mods' hardening%s" % (" (AddressSanitizer)" if asan else " (no AddressSanitizer here)"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
