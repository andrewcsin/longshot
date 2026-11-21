"""A stand-in for the game behind `longshot mod`'s commands (tests/test_modtool_cli.py): the control bridge's protocol
(host/control.c; docs/dev/reference/control-bridge.md) on a Unix socket, with the mods capability (mods, mod_reload,
mod_logs, mod_restart, mod_test, mod_eval: eval answers only with HOS_CONTROL_EVAL=1, as the game's gate) and the
commands the client forwards (shot, press, stick, sequence, teleport, wait), as far as the commands use them. Standard
library only.

    fake_bridge_game.py [args...]   as the game exe `longshot mod run` starts: HOS_CONTROL names the socket; the
                                    arguments and the dev run's switches are written to <game>/logs/fake-run.json, the
                                    discovery file logs/control.json as the game writes it, and it serves until quit;
                                    each request as it comes is a line of logs/fake-asked.jsonl
    fake_bridge_game.py --mod-tests <folder>
                                    as `longshot mod test --game` starts it: one passed test in logs/mod-tests/results.json,
                                    as the game's test mode writes it; its arguments and HOS_HEADLESS in logs/fake-tests.json
"""
import json
import os
from pathlib import Path
import socket
import sys
import threading

GAME = Path(__file__).resolve().parents[1]   # (bin/longshot in the game folder)
MODS = [{"id": "tester/heart-test", "name": "Heart Test", "version": "0.1.0", "state": "running", "why": "", "system": False,
         "canReload": True, "canRestart": False, "faults": 0, "lastFault": ""},
        {"id": "system/mod-inspector", "name": "Mod Inspector", "version": "0.5.0", "state": "running", "why": "",
         "system": True, "canReload": False, "canRestart": False, "faults": 0, "lastFault": ""}]


def serve(path, record):
    done = threading.Event()
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    if os.path.exists(path):
        os.remove(path)
    srv.bind(path)
    srv.listen(4)
    (GAME / "logs").mkdir(exist_ok=True)
    (GAME / "logs" / "control.json").write_text(json.dumps({"protocol": 1, "pid": os.getpid(), "socket": path,
                                                           "version": "0.0-fake", "dev": True, "capabilities": ["mods"]}))

    def client(conn):
        f = conn.makefile("rwb")
        for raw in f:
            req = json.loads(raw)
            rid, cmd = req.get("id"), req.get("cmd")
            out = {"id": rid, "ok": True, "frame": 100}
            if cmd == "status":
                out.update({"protocol": 1, "fps": 60.0, "state": "play", "version": "0.0-fake", "pid": os.getpid(),
                            "dev": True, "capabilities": ["mods"], "modCommands": ["mods", "mod_reload", "mod_logs",
                                                                                   "mod_restart", "mod_test", "mod_eval"],
                            "eval": os.environ.get("HOS_CONTROL_EVAL") == "1"})
            elif cmd in ("mod_restart", "mod_test", "mod_eval") and req.get("mod") != "tester/heart-test":
                out = {"id": rid, "ok": False, "frame": 100, "error": "refused", "message": "no mod %s in this game" % req.get("mod")}
            elif cmd == "mod_restart":
                out.update({"mod": req["mod"], **({"relaunching": True} if req.get("manifest") else {"state": "running"})})
            elif cmd == "mod_test":
                out.update({"mod": req["mod"], "results": {"where": "game", "live": True, "passed": 1, "failed": 0, "skipped": 0,
                            "exit": 0, "mods": [{"mod": req["mod"], "tests": [{"file": "test/main.test.ts",
                                                                                "name": "live: %s" % req.get("filter"),
                                                                                "status": "passed"}]}]}})
            elif cmd == "mod_eval":
                if os.environ.get("HOS_CONTROL_EVAL") != "1":
                    out = {"id": rid, "ok": False, "frame": 100, "error": "refused",
                           "message": 'eval refused by the gate "HOS_CONTROL_EVAL": not set'}
                elif "throw" in req.get("code", ""):
                    out.update({"mod": req["mod"], "value": None, "error": {"message": "Error: boom", "stack": "Error: boom\n"
                                "    at <eval> (/longshot-eval-1.ts:1:7)"}, "lines": [], "linesCut": 0})
                else:
                    out.update({"mod": req["mod"], "value": {"code": req.get("code")}, "error": None,
                                "lines": [{"level": "info", "text": "said in eval"}], "linesCut": 0})
            elif cmd == "shot":
                out.update({"path": req.get("path") or str(GAME / "shots" / "shot-1.png"), "present": 101, "width": 640,
                            "height": 360})
            elif cmd in ("press", "stick", "sequence"):
                out.update({"start": 101, "end": 101 + int(req.get("frames") or 8)})
            elif cmd == "teleport":
                if "to" not in req:
                    out["destinations"] = [{"index": 0, "child": "FieldA_Child", "adult": None}]
                else:
                    out.update({"sent": True, "map": "FieldA_Child", "accepted": True})
            elif cmd == "wait":
                out["frame"] = 150
            elif cmd == "mods":
                out.update({"dev": True, "mods": MODS, "prompt": {"mod": "tester/heart-test", "kind": "start"}})
            elif cmd == "mod_reload":
                if req.get("mod") != "tester/heart-test":
                    out = {"id": rid, "ok": False, "frame": 100, "error": "refused", "message": "no mod %s in this game" % req.get("mod")}
                else:
                    out["queued"] = True
            elif cmd == "mod_logs":
                n = req.get("lines") or 3
                out.update({"mod": req.get("mod"), "lines": [{"frame": i, "level": "info", "text": "line %d" % i}
                                                            for i in range(1, 4)][-n:]})
            elif cmd == "subscribe":
                out["events"] = req.get("events")
                f.write((json.dumps(out) + "\n").encode())
                for i in range(2):
                    f.write((json.dumps({"event": "mod_log", "sub": rid, "frame": 200 + i, "mod": req.get("mod"),
                                         "level": "warn", "text": "new %d" % i}) + "\n").encode())
                f.flush()
                record.setdefault("subscribed", []).append(req)
                continue
            elif cmd == "quit":
                out["quitting"] = True
                f.write((json.dumps(out) + "\n").encode())
                f.flush()
                done.set()
                break
            else:
                out = {"id": rid, "ok": False, "frame": 100, "error": "unknown_command", "message": cmd}
            record.setdefault("asked", []).append(req)
            with open(GAME / "logs" / "fake-asked.jsonl", "a") as asked:
                asked.write(json.dumps(req) + "\n")
            f.write((json.dumps(out) + "\n").encode())
            f.flush()
            if req.get("cmd") == "mod_logs" and record.get("subscribed"):   # (log --follow: the game goes after its lines)
                done.set()
                break
        conn.close()

    srv.settimeout(0.2)
    while not done.is_set():
        try:
            conn, _ = srv.accept()
        except socket.timeout:
            continue
        threading.Thread(target=client, args=(conn,), daemon=True).start()
    srv.close()
    os.remove(path)
    (GAME / "logs" / "control.json").unlink()


def main():
    if "--mod-tests" in sys.argv:
        folder = sys.argv[sys.argv.index("--mod-tests") + 1]
        (GAME / "logs" / "mod-tests").mkdir(parents=True, exist_ok=True)
        (GAME / "logs" / "fake-tests.json").write_text(json.dumps({"args": sys.argv[1:], "folder": folder,
                                                                   "headless": os.environ.get("HOS_HEADLESS")}))
        (GAME / "logs" / "mod-tests" / "results.json").write_text(json.dumps({
            "passed": 1, "failed": 0, "skipped": 0, "exit": 0,
            "mods": [{"mod": "tester/heart-test", "tests": [{"file": "test/main.test.ts", "name": "in the fake's game",
                                                             "status": "passed"}]}]}))
        return 0
    path = os.environ.get("HOS_CONTROL")
    record = {"args": sys.argv[1:], "env": {k: os.environ.get(k) for k in ("HOS_CONTROL", "HOS_SANDBOX", "HOS_MODS_LIST",
                                                                          "HOS_T_LAUNCH", "HOS_CONTROL_MEM",
                                                                          "HOS_CONTROL_EVAL")},
              "cwd": os.getcwd()}
    (GAME / "logs").mkdir(exist_ok=True)
    (GAME / "logs" / "fake-run.json").write_text(json.dumps(record))
    serve(path, record)
    (GAME / "logs" / "fake-run.json").write_text(json.dumps(record))
    return 0


if __name__ == "__main__":
    sys.exit(main())
