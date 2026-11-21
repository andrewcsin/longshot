"""`longshot mod`'s commands as the game runs them (host/modtool/ in QuickJS-ng, mod-tools' lib/game-cli.js from the game
folder's sdk/), against a fake game folder: the exe (tests/modtool_main.c, built by tests/modtool_build.py) in its bin/,
the SDK installed by nx2/sdk.py, and a stand-in for the running game's control bridge (tests/fake_bridge_game.py).

- `where --json` finds the game folder from the exe, its SDK, mods, logs and Dev profile, and the running game;
- `new` writes mods/<owner>/<name>/ from the template with the SDK's types, and `longshot-mod lint` passes on it (Node);
- `run` starts the game in the Dev profile: --user dev/user and --mod-dev, HOS_SANDBOX=1, HOS_MODS_LIST=dev/mods.json,
  HOS_CONTROL on the private socket, launch.json's switches, the player's newest save copied into dev/user, the
  player's own list and saves untouched; then `status`, `reload`, `log`, `log --follow` and `stop` through the bridge;
- `dev` on the mod in the game's mods/: its log lines from the bridge's mod_log, each change checked and reloaded with
  mod_reload (one that does not link is not); `test --game` starts this game in its test mode and prints its results;
  `test` without --game and `shaders` say they need Node.

Linux (a Unix socket); Windows skips the bridge's part.

    python -I -B tests/test_modtool_cli.py [--cc gcc]
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from modtool_build import build   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import sdk   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]


def node_exe():
    found = shutil.which("node")
    if found:
        return found
    mise = Path.home() / ".local/share/mise/installs/node"
    for d in sorted(mise.glob("*/bin/node"), reverse=True) if mise.is_dir() else []:
        return str(d)
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    failures = []

    def check(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + ("" if ok else ": " + str(detail)[-3000:]))
        if not ok:
            failures.append(name)

    short = len(tempfile.gettempdir()) <= 40 or not os.path.isdir("/tmp")
    with tempfile.TemporaryDirectory(prefix="mt-", dir=None if short else "/tmp") as t:
        tmp = Path(t)
        exe, _ = build(a.cc, tmp / "build")
        game = tmp / "game"
        (game / "bin").mkdir(parents=True)
        (game / "image.bin").write_bytes(b"")
        (game / "longshot_version.txt").write_text("version=v0.9-test\nsource=abc\nmods_api=0.1\n")
        tool = game / "bin" / ("longshot-mod-test" + (".exe" if os.name == "nt" else ""))
        shutil.copy(exe, tool)
        shutil.copy(exe, game / "bin" / "longshot")   # (the game's exe, until run's part puts the fake game there)
        sdk.install(ROOT, str(game), "v0.9-test", "0.1")
        # (the player: their user folder, as the launcher's launch.json names it, with two saves; their own list)
        player = tmp / "player"
        for uid, when in (("old", 1000000000), ("new", 2000000000)):
            (player / "save" / uid).mkdir(parents=True)
            (player / "save" / uid / "slot.bin").write_bytes(uid.encode())
            os.utime(player / "save" / uid / "slot.bin", (when, when))
        (player / "longshot_options.ini").write_text("fps_counter=1\n")
        (player / "mods.json").write_text('{"mods": [{"id": "theirs/mod", "enabled": true}]}\n')
        (game / "launch.json").write_text(json.dumps({"version": 1, "user": str(player), "modsList": str(player / "mods.json"),
                                                      "env": {"HOS_T_LAUNCH": "1", "HOS_CONTROL_MEM": "rw"}}))
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_", "HOS_"))}
        env["LONGSHOT_LAUNCHER_HOME"] = str(tmp / "launcher")   # (no launcher's builds here)
        env["XDG_RUNTIME_DIR"] = str(tmp / "run")
        (tmp / "run").mkdir(mode=0o700)

        def mod(*args, cwd=None, timeout=120):
            return subprocess.run([str(tool), "mod", *args], capture_output=True, text=True, env=env, cwd=cwd or tmp,
                                  timeout=timeout)

        r = mod("where", "--json")
        w = json.loads(r.stdout) if r.returncode == 0 else {}
        check("where --json: the game folder is the exe's (bin/ beside image.bin)", w.get("game") == str(game), r.stdout + r.stderr)
        check("where --json: the version and the mods API from longshot_version.txt",
              w.get("version") == "v0.9-test" and w.get("modsApi") == "0.1", w)
        check("where --json: the SDK, mods, logs and the Dev profile",
              w.get("sdk", {}).get("dir") == str(game / "sdk") and w.get("mods") == str(game / "mods") and
              w.get("logs") == str(game / "logs") and w.get("dev", {}).get("list") == str(game / "dev" / "mods.json") and
              w.get("dev", {}).get("trust") == str(game / "dev" / "mods-trust.json"), w)
        check("where --json: the player's user folder from launch.json", w.get("user") == str(player), w)
        check("where --json: no running game", w.get("running") is None, w)
        r = mod("nope")
        check("an unknown command: exit 2, the usage", r.returncode == 2 and "usage: longshot mod" in r.stderr, r.stderr)

        r = mod("new", "heart-test", "--owner", "tester", "--json")
        made = json.loads(r.stdout) if r.returncode == 0 else {}
        mdir = game / "mods" / "tester" / "heart-test"
        want = {".gitignore", ".longshot-mod.json", ".longshot/types/longshot.d.ts", ".longshot/types/mod-tools/index.d.ts",
                ".longshot/types/mod-tools/game-test.d.ts", "AGENTS.md", "CLAUDE.md", "README.md", "mod.json", "src/main.ts",
                "test/main.test.ts", "tsconfig.json"}
        check("new: mods/<owner>/<name>/ with the template's files and the SDK's types", set(made.get("files", [])) == want,
              r.stdout + r.stderr)
        manifest = json.loads((mdir / "mod.json").read_text()) if (mdir / "mod.json").is_file() else {}
        check("new: mod.json's id and API filled in", manifest.get("id") == "tester/heart-test" and manifest.get("api") == "0.1",
              manifest)
        check("new: CLAUDE.md points at AGENTS.md", (mdir / "CLAUDE.md").read_text().strip() == "@AGENTS.md")
        marker = json.loads((mdir / ".longshot-mod.json").read_text())
        check("new: .longshot-mod.json names the game", marker.get("game") == str(game), marker)
        check("new: no {{placeholder}} left", not any("{{" in f.read_text(errors="replace") for f in mdir.rglob("*") if f.is_file()))
        r = mod("new", "heart-test", "--owner", "tester")
        check("new: a mod that is there already is left alone (exit 1)", r.returncode == 1, r.stderr)
        r = mod("new", "Bad Name")
        check("new: a name that is not a mod's is refused (exit 2)", r.returncode == 2, r.stderr)
        node = node_exe()
        if node:
            r = subprocess.run([node, str(ROOT / "modapi/packages/mod-tools/bin/longshot-mod.js"), "lint", str(mdir)],
                               capture_output=True, text=True, timeout=300)
            check("new: longshot-mod lint passes on the new mod", r.returncode == 0, r.stdout + r.stderr)
            r = subprocess.run([node, str(ROOT / "modapi/packages/mod-tools/bin/longshot-mod.js"), "where", "--json", "--game",
                                str(game)], capture_output=True, text=True, timeout=120, env=env)
            fw = json.loads(r.stdout) if r.returncode == 0 else {}
            check("npm longshot-mod where: forwarded to the game's own longshot mod (its exe found the game)",
                  fw.get("how") == "this game" and fw.get("game") == str(game), r.stdout + r.stderr)
            r = subprocess.run([node, str(ROOT / "modapi/packages/mod-tools/bin/longshot-mod.js"), "where", "--json", "--game",
                                str(tmp / "nogame")], capture_output=True, text=True, timeout=120, env=env)
            check("npm longshot-mod where: no game there, so Node says so", r.returncode == 2 and "no game found" in r.stderr,
                  r.stdout + r.stderr)
        else:
            print("skip: no node, so longshot-mod lint and the npm forwarding were not run")

        if os.name == "nt":
            print("skip (Windows): the control bridge's part runs on a Unix socket")
        else:
            fake = ROOT / "tests" / "fake_bridge_game.py"
            shutil.copy(fake, game / "bin" / "longshot")   # (the game exe run starts: bin/longshot, no renderer beside it)
            text = (game / "bin" / "longshot").read_text()
            (game / "bin" / "longshot").write_text("#!%s -I\n%s" % (sys.executable, text))
            (game / "bin" / "longshot").chmod(0o755)
            r = mod("run", "--wait", "30", "--json")
            ran = json.loads(r.stdout) if r.returncode == 0 else {}
            check("run: the game answers on its control bridge", ran.get("answering") is True, r.stdout + r.stderr)
            rec = json.loads((game / "logs" / "fake-run.json").read_text()) if (game / "logs" / "fake-run.json").is_file() else {}
            check("run: --user dev/user and --mod-dev", rec.get("args") == ["--user", str(game / "dev" / "user"), "--mod-dev"], rec)
            e = rec.get("env", {})
            check("run: the sandbox on, the Dev profile's list, the private socket",
                  e.get("HOS_SANDBOX") == "1" and e.get("HOS_MODS_LIST") == str(game / "dev" / "mods.json") and
                  e.get("HOS_CONTROL") == ran.get("socket") and str(tmp / "run") in (e.get("HOS_CONTROL") or ""), e)
            check("run: launch.json's switches, but never a control switch from it",
                  e.get("HOS_T_LAUNCH") == "1" and e.get("HOS_CONTROL_MEM") is None, e)
            check("run: the game started in its folder", rec.get("cwd") == str(game), rec)
            check("run: dev/mods.json made, the trust file not written",
                  (game / "dev" / "mods.json").is_file() and not (game / "dev" / "mods-trust.json").exists())
            seeded = game / "dev" / "user" / "save"
            check("run: the player's newest save copied into dev/user, the older one not",
                  (seeded / "new" / "slot.bin").read_bytes() == b"new" and not (seeded / "old").exists()
                  if (seeded / "new" / "slot.bin").is_file() else False, list(seeded.rglob("*")) if seeded.exists() else None)
            check("run: the player's settings copied", (game / "dev" / "user" / "longshot_options.ini").is_file())
            check("run: the player's own list and saves untouched",
                  json.loads((player / "mods.json").read_text())["mods"][0]["id"] == "theirs/mod" and
                  (player / "save" / "old" / "slot.bin").read_bytes() == b"old")
            r = mod("run", "--wait", "5")
            check("run again while it runs: refused (exit 1)", r.returncode == 1 and "runs already" in r.stderr, r.stderr)
            r = mod("where", "--json")
            check("where --json: the running game from logs/control.json",
                  (json.loads(r.stdout).get("running") or {}).get("alive") is True, r.stdout)
            r = mod("status", "--json")
            st = json.loads(r.stdout) if r.returncode == 0 else {}
            check("status --json: the game and its mods, and the prompt that waits",
                  st.get("status", {}).get("dev") is True and [m["id"] for m in st.get("mods") or []] ==
                  ["tester/heart-test", "system/mod-inspector"] and (st.get("prompt") or {}).get("mod") == "tester/heart-test",
                  r.stdout + r.stderr)
            r = mod("attach", "--json")
            check("attach: the pid and the socket", r.returncode == 0 and json.loads(r.stdout).get("socket") == ran.get("socket"),
                  r.stdout + r.stderr)
            r = mod("reload", cwd=mdir)
            check("reload: the mod of the folder here", r.returncode == 0 and "tester/heart-test: reload asked for" in r.stdout,
                  r.stdout + r.stderr)
            r = mod("reload", "local/nope")
            check("reload: the game's refusal said, exit 1", r.returncode == 1 and "no mod local/nope" in r.stderr, r.stderr)
            r = mod("log", "tester/heart-test", "--lines", "2")
            check("log: the mod's last lines", r.returncode == 0 and r.stdout.split("\n")[:2] ==
                  ["      2 info  line 2", "      3 info  line 3"], r.stdout + r.stderr)
            r = mod("log", "tester/heart-test", "--follow", timeout=60)
            out = r.stdout.splitlines()
            check("log --follow: the last lines, the new ones as they come, until the game closes",
                  r.returncode == 0 and "    200 warn  new 0" in out and "    201 warn  new 1" in out and out[-1] == "(the game closed)",
                  r.stdout + r.stderr)
            for _ in range(50):   # (the fake ends with the connection log --follow had)
                if not (game / "logs" / "control.json").exists():
                    break
                time.sleep(0.1)
            r = mod("stop")
            check("stop with no game: said, exit 1", r.returncode == 1 and "no running game" in r.stderr, r.stderr)
            r = mod("run", "--wait", "30", "--no-seed")
            check("run again: the game answers", r.returncode == 0, r.stdout + r.stderr)
            asked = game / "logs" / "fake-asked.jsonl"
            asked.unlink(missing_ok=True)   # (dev's own requests from here: reload's above were before)
            reloads = lambda: [json.loads(x) for x in asked.read_text().splitlines()   # noqa: E731
                               if json.loads(x).get("cmd") == "mod_reload"] if asked.is_file() else []
            r = mod("dev", "--once", "--no-types", cwd=mdir)
            check("dev --once: the mod in the game's mods/ is checked, nothing copied, no reload",
                  r.returncode == 0 and "in the game's mods folder" in r.stdout and "checked" in r.stdout and not reloads(),
                  r.stdout + r.stderr)
            dev = subprocess.Popen([str(tool), "mod", "dev", "--no-types"], cwd=mdir, env=env, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True)
            seen = []
            done = threading.Event()

            def read():
                for line in dev.stdout:
                    seen.append(line.rstrip("\n"))
                done.set()
            threading.Thread(target=read, daemon=True).start()

            def wait_for(text, s=30):
                for _ in range(s * 10):
                    if any(text in x for x in seen):
                        return True
                    time.sleep(0.1)
                return False
            check("dev: attached, the mod's log lines from the bridge (subscribe mod_log)",
                  wait_for("watching") and wait_for("game:     200 warn  new 0"), "\n".join(seen))
            main_ts = mdir / "src" / "main.ts"
            good = main_ts.read_text()
            main_ts.write_text(good + "\n// a change\n")
            check("dev: a change checked, and the game asked to reload it (mod_reload, no file touched)",
                  wait_for("the game reloads it at its next frame") and [x.get("mod") for x in reloads()] ==
                  ["tester/heart-test"], "\n".join(seen))
            main_ts.write_text('import { nothing } from "./gone.js";\nnothing();\n')
            check("dev: a change that does not link: said, and no reload asked for",
                  wait_for("not reloaded: the game would not load it") and len(reloads()) == 1, "\n".join(seen))
            main_ts.write_text(good)
            for _ in range(300):
                if len(reloads()) >= 2:
                    break
                time.sleep(0.1)
            check("dev: fixed again, reloaded", len(reloads()) == 2, "\n".join(seen))
            dev.terminate()
            dev.wait(timeout=30)
            r = mod("test", "--game", cwd=mdir)
            ran_tests = json.loads((game / "logs" / "fake-tests.json").read_text()) \
                if (game / "logs" / "fake-tests.json").is_file() else {}
            check("test --game: this game started in its test mode on the mod, with no window, its results printed",
                  r.returncode == 0 and ran_tests.get("args") == ["--mod-tests", str(mdir)] and
                  ran_tests.get("headless") == "1" and "ok - test/main.test.ts: in the fake's game" in r.stdout and
                  "1 passed, 0 failed (in the game)" in r.stdout, r.stdout + r.stderr + json.dumps(ran_tests))
            r = mod("test", cwd=mdir)
            check("test without --game: the fake game's needs Node, said (exit 2)",
                  r.returncode == 2 and "needs Node" in r.stderr and "test --game" in r.stderr, r.stderr)
            r = mod("shaders", cwd=mdir)
            check("shaders: Node's, said (exit 2)", r.returncode == 2 and "needs Node" in r.stderr, r.stderr)
            r = mod("stop")
            check("stop: the game quits", r.returncode == 0 and "the game closes" in r.stdout, r.stdout + r.stderr)
    if failures:
        print("FAIL: %d of the checks" % len(failures))
        return 1
    print("PASS: longshot mod where, new, run, status, attach, reload, log, dev, test --game and stop")
    return 0


if __name__ == "__main__":
    sys.exit(main())
