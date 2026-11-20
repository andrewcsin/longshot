"""`dev.py game-tests`: the mods' feature tests (tests/game-features/, or a mod you name) run in the real game, through the
PC's job queue, with one command (docs/dev/game-tests.md; the game's side: docs/modding/testing.md). Python's standard
library and Node 22 or later.

    dev.py game-tests                          the repository suite, tests/game-features/ (every mod in it)
    dev.py game-tests tests/game-features/items   one area's mod (or any mod folder, or a folder of mods)
       [--runtime DIR] [--save NAME] [--window] [--timeout S] [--json] [--dry-run]

What it does:
  - builds each mod (`longshot-mod build`: src/ to dist/) and its tests (test/ to dist/test/), so the game loads what
    the fake game runs;
  - starts the runtime (default rt-<checkout>, else rt-base, as `dev.py ab`) once, headless unless --window, as one job
    of the queue in shared mode,
    through the control bridge's supervisor, from the repository save NAME (assets/saves/; default kokiri-start) copied
    into a user folder of the run's own, with HOS_MOD_TESTS naming the target (the game's test mode: the mods load alone,
    in dev mode, their tests run once the save is loaded, then the game quits) and HOS_MOD_TESTS_SAVE the save;
  - waits for the game to quit (--timeout, 1800 s), copies logs/mod-tests/results.json and junit.xml into the
    development folder's runs/game-tests/<time>/ with the game's log, and prints each test's line as `longshot-mod test`
    does. --json prints the results' JSON instead (what `longshot-mod test --game` reads).
Exit status: 0 every test passed, 1 one failed, 2 the run did not finish, 3 nothing to run.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time

from . import build, common, packs

WHO = "dev.py game-tests"
SUITE = os.path.join(common.ROOT, "tests", "game-features")
TOOL = os.path.join(common.ROOT, "modapi", "packages", "mod-tools", "bin", "longshot-mod.js")
GAME_TEST = os.path.join(common.ROOT, "modapi", "packages", "mod-tools", "lib", "game-test.js")
DEFAULT_SAVE = "kokiri-start"
# (what every run sets: no sound, no Discord, the window behind the one in front, no settings file of the player's)
COMMON_ENV = {"HOS_AUDIO_MUTE": "1", "HOS_WINDOW_NOACTIVATE": "1"}


def say(text, err=False):
    common.say(WHO, text, err)


def die(text, code=2):
    say(text, err=True)
    sys.exit(code)


def mods_of(target):
    """The mod folders a target holds: itself when it has mod.json, else each folder of it that has one"""
    target = os.path.abspath(target)
    if os.path.isfile(os.path.join(target, "mod.json")):
        return [target]
    if not os.path.isdir(target):
        return []
    return sorted(os.path.join(target, n) for n in os.listdir(target)
                  if not n.startswith((".", "_", "-")) and os.path.isfile(os.path.join(target, n, "mod.json")))


def build_steps(mod, node="node"):
    """The commands that build a mod and its tests for the game: [argv, ...]"""
    steps = []
    if os.path.isdir(os.path.join(mod, "src")):
        steps.append([node, TOOL, "build", mod])
    script = ("import(%s).then((m) => { const f = m.buildTests(%s); console.log(f.length + ' test files'); })"
              % (json.dumps("file://" + GAME_TEST.replace(os.sep, "/")), json.dumps(mod)))
    steps.append([node, "--input-type=module", "-e", script])
    return steps


def default_runtime():
    for name in ("rt-" + build.pack_name(), "rt-base"):
        rt = os.path.join(build.own_dir(), name)
        if os.path.isdir(rt):
            return rt
    return os.path.join(build.own_dir(), "rt-" + build.pack_name())


def plan_of(a):
    target = os.path.abspath(a.target or SUITE)
    mods = mods_of(target)
    runtime = os.path.abspath(a.runtime or default_runtime())
    folder = os.path.join(common.dev_path("runs"), "game-tests", time.strftime("%Y%m%d-%H%M%S-")
                          + os.path.basename(target.rstrip(os.sep)))
    env = dict(COMMON_ENV, HOS_MOD_TESTS=target, HOS_MOD_TESTS_SAVE=a.save,
               HOS_MOD_TESTS_TIMEOUT=str(a.timeout))
    desc = "mod tests: %s (%d mod%s, save %s)" % (os.path.relpath(target, common.ROOT) if target.startswith(common.ROOT)
                                                  else target, len(mods), "" if len(mods) == 1 else "s", a.save)
    return {"target": target, "mods": mods, "runtime": runtime, "folder": folder, "save": a.save, "env": env,
            "desc": desc, "headless": not a.window, "timeout": a.timeout}


def plan_text(plan):
    lines = ["target: %s" % plan["target"], "mods: %s" % (", ".join(os.path.basename(m) for m in plan["mods"]) or "none"),
             "runtime: %s" % plan["runtime"], "save: %s (assets/saves/)" % plan["save"],
             "run folder: %s" % plan["folder"], "queue: shared, \"%s\"" % plan["desc"],
             "window: %s" % ("none (HOS_HEADLESS=1)" if plan["headless"] else "shown (--window)"),
             "switches: %s" % " ".join("%s=%s" % kv for kv in sorted(plan["env"].items()))]
    for m in plan["mods"]:
        for s in build_steps(m):
            lines.append("build: %s" % " ".join(s if s[1] != "--input-type=module" else s[:2] + ["-e", "<buildTests>"]))
    return "\n".join(lines)


def print_results(results, out=print):
    """Each test's line, as longshot-mod test prints a fake-game run"""
    for m in results.get("mods") or []:
        if m.get("error"):
            out("not ok - %s: %s" % (m.get("mod"), m["error"]))
        for t in m.get("tests") or []:
            if t["status"] == "passed":
                out("ok - %s: %s" % (t["file"], t["name"]))
            elif t["status"] == "skipped":
                out("ok - %s: %s # skip %s" % (t["file"], t["name"], t.get("message", "")))
            else:
                out("not ok - %s: %s" % (t["file"], t["name"]))
                out("\n".join("    " + l for l in str(t.get("stack") or t.get("message", "")).splitlines()))
    out("%d passed, %d failed%s (in the game)" % (results.get("passed", 0), results.get("failed", 0),
                                                 ", %d skipped" % results["skipped"] if results.get("skipped") else ""))


def run_game(plan, quiet):
    """The one game run: queued (shared), started from the save, waited for until it quits. Its results, or None"""
    import longshot_bridge
    os.makedirs(plan["folder"])
    opts, no_env = os.path.join(plan["folder"], "options.ini"), os.path.join(plan["folder"], "empty-env.txt")
    with open(opts, "w", encoding="utf-8") as f:
        f.write("skip_title_screen=1\n")   # (the test mode skips the title by itself; the row says so to a reader too)
    open(no_env, "w").close()
    env = dict(plan["env"], HOS_OPTIONS_FILE=opts, HOS_ENV_FILE=no_env)
    results_dir = os.path.join(plan["runtime"], "logs", "mod-tests")
    wrapper = [sys.executable, "-I", os.path.join(common.SCRIPTS, "dev.py"), "queue", "run", "game-tests",
               "--mode", "shared", "--desc", plan["desc"], "--"]
    if not quiet:
        say("queued (shared); %s" % plan["desc"])
    session = longshot_bridge.start_session(
        plan["runtime"], romfs=packs.runtime_romfs(plan["runtime"]), run=os.path.join(plan["folder"], "game"),
        user=os.path.join(plan["folder"], "user"), repo_save=plan["save"], env=env, ready="present",
        headless=plan["headless"], timeout=1800, wrapper=wrapper)
    end = time.monotonic() + plan["timeout"] + 600   # (the queue's wait, the start, the run: the game's own timeout first)
    info = session.info()
    while info["state"] not in ("finished", "failed"):
        if time.monotonic() > end:
            say("the game did not quit in time: stopped", err=True)
            try:
                info = session.stop(timeout=30, terminate=True)
            except longshot_bridge.Failed as e:
                say("could not stop it: %s" % e, err=True)
            break
        time.sleep(2)
        info = session.info()
    for name in ("results.json", "junit.xml"):
        p = os.path.join(results_dir, name)
        if os.path.isfile(p):
            shutil.copyfile(p, os.path.join(plan["folder"], name))
    if info.get("log") and os.path.isfile(info["log"]):
        shutil.copyfile(info["log"], os.path.join(plan["folder"], "longshot_log.txt"))
    p = os.path.join(plan["folder"], "results.json")
    if not os.path.isfile(p):
        say("no results (the game exited %s): its log is %s" % (info.get("exit_code"), info.get("log")), err=True)
        return None, info
    with open(p, encoding="utf-8") as f:
        return json.load(f), info


def cmd_game_tests(a):
    if not re.fullmatch(r"[a-z0-9-]+", a.save or ""):
        die("--save: a repository save's name (a-z, 0-9 and -: %s)" % DEFAULT_SAVE)
    if a.timeout < 30:
        die("--timeout: 30 seconds or more")
    plan = plan_of(a)
    if not plan["mods"]:
        die("no mod in %s (a folder with mod.json, or a folder of them)" % plan["target"], 3)
    if a.dry_run:
        print(plan_text(plan))
        return 0
    node = shutil.which("node")
    if not node:
        die("no node on the PATH: the mods and their tests are built with Node 22 or later")
    if not os.path.isfile(longshot_exe(plan["runtime"])):
        die("no runtime at %s: make one with `dev.py rt`, or name one with --runtime" % plan["runtime"])
    for m in plan["mods"]:
        for step in build_steps(m, node):
            r = subprocess.run(step, capture_output=True, text=True, encoding="utf-8", cwd=m)
            if r.returncode:
                die("%s: the build failed (%s):\n%s%s" % (os.path.basename(m), " ".join(step[:3]), r.stdout, r.stderr))
    sys.path.insert(0, common.SCRIPTS)
    results, info = run_game(plan, a.json)
    if results is None:
        return 2
    if a.json:
        print(json.dumps(results))
    else:
        print_results(results)
        say("results in %s" % plan["folder"])
    return results.get("exit", 1 if results.get("failed") else 0)


def longshot_exe(runtime):
    return os.path.join(runtime, "longshot.exe" if common.WINDOWS else "longshot")


def add_commands(sub):
    """`dev.py game-tests`"""
    p = sub.add_parser("game-tests", help="the mods' feature tests (tests/game-features/) in the real game, through the queue",
                       description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    p.add_argument("target", nargs="?", help="a mod folder or a folder of mods (default tests/game-features)")
    p.add_argument("--runtime", metavar="DIR", help="the runtime to run (default rt-<checkout>, else rt-base)")
    p.add_argument("--save", default=DEFAULT_SAVE, help="the repository save the run starts from (default %(default)s)")
    p.add_argument("--window", action="store_true", help="a window to watch the run in (default: none, HOS_HEADLESS=1)")
    p.add_argument("--timeout", type=int, default=1800, help="seconds the run may take (HOS_MOD_TESTS_TIMEOUT; "
                                                             "default %(default)s)")
    p.add_argument("--json", action="store_true", help="print the results' JSON (longshot-mod test --game reads it)")
    p.add_argument("--dry-run", action="store_true", help="print the plan, build and run nothing")
    p.set_defaults(func=cmd_game_tests)
