"""scripts/playtest_panel/server.py, the playtest panel, and the flag helpers of scripts/longshot_bridge.py, without a game: a
stand-in for the bridge answers the panel's requests. MurMur3 against known values, the names files, the flags reply read
into hashes and values, the changes the flags loop records, going to a place (a warp the game ignores is sent again), the
extra panels, and the header the panel's own page sends (a request without it is refused).

python -I -B tests/test_playtest_panel.py
"""
import importlib.util
import json
import os
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import longshot_bridge  # noqa: E402

spec = importlib.util.spec_from_file_location("panel_server", ROOT / "scripts" / "playtest_panel" / "server.py")
server = importlib.util.module_from_spec(spec)
spec.loader.exec_module(server)


class FakeGame:
    """The panel's Game, answering from a dict of flags and a Link that arrives on the second warp"""

    def __init__(self):
        self.bools = {0x2a: 1, 0xbeef: 0}
        self.ints = {0xc0ffee: -3}
        self.map, self.pos, self.warps, self.sent = "Field", [0.0, 0.0, 0.0], 0, []

    def request(self, cmd, timeout=None, **args):
        self.sent.append((cmd, args))
        if cmd == "flags":
            return {"ok": True,
                    "bools": {"hashes": "".join("%08x" % h for h in self.bools), "values": "".join(str(v) for v in self.bools.values()),
                              "count": len(self.bools)},
                    "ints": {"hashes": "".join("%08x" % h for h in self.ints), "values": list(self.ints.values()), "count": len(self.ints)}}
        if cmd == "status":
            return {"ok": True, "game": {"map": self.map, "pos": list(self.pos), "loading": False, "life": 12, "max_life": 12}}
        if cmd == "teleport":
            self.map = args["to"]
            return {"ok": True, "sent": True, "map": self.map}
        if cmd == "warp":
            self.warps += 1
            if self.warps > 1:
                self.pos = [args["x"], args["y"], args["z"]]
            return {"ok": True, "warp": [args["x"], args["y"], args["z"]], "sent": True}
        if cmd == "edit" and args.get("verb") == "flagset":
            return {"ok": True, "done": "%s (bool) 0 -> %d" % (args["arg"], args["n"])}
        if cmd == "shot":
            return {"ok": True, "path": args.get("path")}
        return {"ok": True}

    def ask(self, cmd, retries=20, delay=1.0, **args):
        return self.request(cmd, **args)

    def status(self):
        return self.request("status")["game"]


class Flags(unittest.TestCase):
    def test_murmur3_known_values(self):
        self.assertEqual(longshot_bridge.murmur3(""), 0)
        self.assertEqual(longshot_bridge.murmur3("hello"), 0x248bfa47)
        self.assertEqual(longshot_bridge.murmur3("The quick brown fox jumps over the lazy dog"), 0x2e4ff723)

    def test_names_files(self):
        with tempfile.TemporaryDirectory() as d:
            text, js, obj = Path(d, "a.txt"), Path(d, "b.json"), Path(d, "c.json")
            text.write_text("# a comment\nHavePlayedEvent.Example  # trailing\n\nIsGet.Thing\n", encoding="utf-8")
            js.write_text(json.dumps(["PlayerStatus.Life"]), encoding="utf-8")
            obj.write_text(json.dumps({"flags": [{"name": "Given", "hash": "0x0000002a"}, {"name": "Hashed"}, {"hash": "0x1"}]}), encoding="utf-8")
            m = longshot_bridge.murmur3
            self.assertEqual(longshot_bridge.load_flag_names(text), {m("HavePlayedEvent.Example"): "HavePlayedEvent.Example", m("IsGet.Thing"): "IsGet.Thing"})
            self.assertEqual(longshot_bridge.load_flag_names(js), {m("PlayerStatus.Life"): "PlayerStatus.Life"})
            self.assertEqual(longshot_bridge.load_flag_names(obj), {0x2a: "Given", m("Hashed"): "Hashed"})

    def test_read_flags(self):
        r = longshot_bridge.read_flags(FakeGame())
        self.assertEqual(r, {"bools": {0x2a: 1, 0xbeef: 0}, "ints": {0xc0ffee: -3}})

    def test_the_loop_records_what_changed(self):
        g = FakeGame()
        with tempfile.TemporaryDirectory() as d:
            names = Path(d, "names.json")
            names.write_text(json.dumps({"flags": [{"name": "Chest.Opened", "hash": "0x0000beef"}]}), encoding="utf-8")
            f = server.Flags(g, [str(names)], str(Path(d, "learned.txt")), str(Path(d, "flags.jsonl")))
            f.read()
            first = f.snapshot(0)
            self.assertEqual(first["all"], {"0000002a": ["b", 1], "0000beef": ["b", 0], "00c0ffee": ["i", -3]})
            self.assertEqual(first["names"], {"0000beef": "Chest.Opened"})
            self.assertEqual(first["changes"], [])
            g.bools[0xbeef], g.ints[0xc0ffee] = 1, 5
            f.read()
            later = f.snapshot(first["seq"])
            self.assertNotIn("all", later)
            self.assertEqual([(c["hash"], c["old"], c["new"]) for c in later["changes"]], [("0000beef", 0, 1), ("00c0ffee", -3, 5)])
            self.assertEqual(f.snapshot(later["seq"])["changes"], [])
            logged = [json.loads(x) for x in Path(d, "flags.jsonl").read_text(encoding="utf-8").splitlines()]
            self.assertEqual([(c["hash"], c["name"], c["old"], c["new"]) for c in logged],
                             [("0000beef", "Chest.Opened", 0, 1), ("00c0ffee", None, -3, 5)])
            g.bools[longshot_bridge.murmur3("Some.Name")] = 0
            f.read()
            self.assertTrue(f.learn("Some.Name")["known"])
            self.assertFalse(f.learn("Not.There")["known"])
            self.assertEqual(Path(d, "learned.txt").read_text(encoding="utf-8"), "Some.Name\n")
            self.assertTrue(f.set("Chest.Opened", 0)["ok"])
            self.assertIn(("edit", {"verb": "flagset", "arg": "Chest.Opened", "n": 0}), g.sent)


class PanelServer(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        d = Path(self.tmp.name)
        (d / "extras").mkdir()
        (d / "extras" / "keys.html").write_text("<div>keys</div>", encoding="utf-8")
        (d / "extras" / "aaa.html").write_text('<!--{"title": "First card", "order": 10, "open": false}-->\n<div>a</div>', encoding="utf-8")
        (d / "extras" / "keys.js").write_text("console.log(1)", encoding="utf-8")
        (d / "extras" / "notes.txt").write_text("not a panel", encoding="utf-8")
        (d / "steps.json").write_text(json.dumps([{"id": 7, "title": "t", "actions": [{"label": "Rich", "do": [{"cmd": "rupees", "n": 500}]}],
                                                   "quick": ["it hit me"]}]), encoding="utf-8")
        (d / "buttons.json").write_text(json.dumps([{"label": "Heal", "do": [{"cmd": "health", "n": 20}]}]), encoding="utf-8")
        a = server.argparse.Namespace(run=None, runs=None, sock="unused", session=str(d / "session"), steps=str(d / "steps.json"),
                                      places=str(d / "none.json"), buttons=str(d / "buttons.json"), extras=str(d / "extras"),
                                      flag_names=[], port=0, messages=None, title="Mod UI")
        self.panel = server.Panel(a)
        self.game = self.panel.game = self.panel.flags.game = FakeGame()
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), server.handler(self.panel))
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()
        self.base = "http://127.0.0.1:%d" % self.httpd.server_address[1]

    def tearDown(self):
        self.httpd.shutdown()
        self.httpd.server_close()
        self.tmp.cleanup()

    def call(self, path, body=None, header=True, key=None):
        req = urllib.request.Request(self.base + path, data=None if body is None else json.dumps(body).encode(),
                                     headers={"Content-Type": "application/json", **({"X-Panel": "1"} if header else {}),
                                              **({"X-Panel-Key": key} if key else {})})
        with urllib.request.urlopen(req, timeout=20) as r:
            return r.read().decode()

    def test_goto_sends_the_warp_again_until_link_is_there(self):
        r = json.loads(self.call("/goto", {"label": "spot", "map": "Lake", "warps": [[10, 2, -5]]}))
        self.assertEqual(self.game.map, "Lake")
        self.assertEqual(self.game.warps, 2)
        self.assertEqual(r["reply"][-1], "arrived at [10, 2, -5]")

    def test_buttons_extras_and_state(self):
        r = json.loads(self.call("/button", {"label": "Heal"}))
        self.assertTrue(r["ok"])
        self.assertIn(("health", {"n": 20}), self.game.sent)
        self.assertFalse(json.loads(self.call("/button", {"label": "Nope"}))["ok"])
        state = json.loads(self.call("/state"))
        self.assertEqual(state["extras"], [{"name": "aaa", "js": False, "title": "First card", "order": 10, "open": False},
                                           {"name": "keys", "js": True, "title": "keys", "order": 50, "open": True}])
        self.assertEqual(state["title"], "Mod UI")
        self.assertEqual(state["status"]["map"], "Field")
        self.assertEqual(self.call("/extras/keys.html"), "<div>keys</div>")
        with self.assertRaises(urllib.error.HTTPError):
            self.call("/extras/notes.txt")
        with self.assertRaises(urllib.error.HTTPError):
            self.call("/extras/..%2Fbuttons.json")

    def test_a_post_without_the_panel_header_is_refused(self):
        with self.assertRaises(urllib.error.HTTPError) as e:
            self.call("/bridge", {"cmd": "quit"}, header=False)
        self.assertEqual(e.exception.code, 403)
        self.assertNotIn(("quit", {}), self.game.sent)

    def test_step_actions_messages_and_the_access_log(self):
        r = json.loads(self.call("/action", {"step": 7, "label": "Rich"}))
        self.assertTrue(r["ok"])
        self.assertIn(("rupees", {"n": 500}), self.game.sent)
        self.assertFalse(json.loads(self.call("/action", {"step": 7, "label": "Nope"}))["ok"])
        notes = Path(self.tmp.name) / "session" / "notes"
        self.assertEqual(json.loads(self.call("/state"))["messages"], [])
        with open(notes / "messages.jsonl", "a", encoding="utf-8") as f:
            f.write(json.dumps({"time": "10:00", "text": "try the left door"}) + "\n")
        self.assertEqual(json.loads(self.call("/state"))["messages"], [{"time": "10:00", "text": "try the left door"}])
        self.assertIn("POST /action", (notes / "access.log").read_text(encoding="utf-8"))

    def test_the_access_key_on_the_local_network(self):
        self.panel.key = "secret"
        for path in ("/state", "/state?key=wrong"):
            with self.assertRaises(urllib.error.HTTPError) as e:
                self.call(path)
            self.assertEqual(e.exception.code, 403)
        self.assertIn("Mod UI", self.call("/?key=secret"))
        self.assertIn("status", json.loads(self.call("/state", key="secret")))
        with self.assertRaises(urllib.error.HTTPError):
            self.call("/note", {"text": "x"})
        self.assertEqual(json.loads(self.call("/note", {"text": "x"}, key="secret"))["text"], "x")

    def test_the_steps_file_can_be_switched_without_a_restart(self):
        other = Path(self.tmp.name) / "other-steps.json"
        other.write_text(json.dumps([{"id": 1, "title": "other"}]), encoding="utf-8")
        self.assertEqual(json.loads(self.call("/state"))["steps_info"]["file"], "steps.json")
        notes = Path(self.tmp.name) / "session" / "notes"
        (notes / "steps-file.txt").write_text(str(other), encoding="utf-8")
        state = json.loads(self.call("/state"))
        self.assertEqual((state["steps_info"]["file"], state["steps"][0]["title"]), ("other-steps.json", "other"))
        (notes / "steps-file.txt").write_text(str(Path(self.tmp.name) / "gone.json"), encoding="utf-8")
        self.assertEqual(json.loads(self.call("/state"))["steps_info"]["file"], "steps.json")

    def test_a_card_that_fails_to_load_does_not_hide_the_others(self):
        page = (ROOT / "scripts" / "playtest_panel" / "index.html").read_text(encoding="utf-8")
        body = page[page.index("async function loadExtras"):]
        body = body[:body.index("\n}\n")]
        self.assertIn("try {", body)
        self.assertIn("did not load", body)

    def test_a_note_keeps_the_place(self):
        r = json.loads(self.call("/note", {"text": "here", "step": 3}))
        self.assertEqual((r["map"], r["step"], r["text"]), ("Field", 3, "here"))
        logged = (Path(self.tmp.name) / "session" / "notes" / "notes.jsonl").read_text(encoding="utf-8")
        self.assertIn('"text": "here"', logged)
        state = json.loads(self.call("/state"))
        written = json.loads((Path(self.tmp.name) / "session" / "notes" / "state.json").read_text(encoding="utf-8"))
        self.assertEqual((written["step"], written["status"]["map"]), (3, state["status"]["map"]))


if __name__ == "__main__":
    unittest.main()
