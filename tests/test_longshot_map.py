"""scripts/longshot_map.py, the live map, against a fake bridge: a Unix socket that answers subscribe and sends oot
samples as docs/control.md shows them. The page's /state carries the latest sample and the map's trail (a point only
after Link moved a quarter metre, none while loading, none for a NaN), /events pushes the same, the page is served, and
an address that is not this PC's loopback is refused.

The collectibles (--game) on tests/test_longshot_save_editor.py's made-up game and saves: the area's markers at their
places, collected or not from the save's flags and keys, a live chest flag over the save's, the 100% with it, the newest
slot read again when it changes, and the bridge asked for the area's chest flags once Link is in it.

python -I -B tests/test_longshot_map.py
"""
import importlib.util
import json
import re
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path

RUN_ALL_SKIP = {"windows": "the fake bridge is a Unix socket; the client's pipe is checked by test_longshot_ctl.py"}
RUN_ALL_MODULES = ["zstandard"]   # (the made-up game's files are zstd frames, as in test_longshot_save_editor.py)

ROOT = Path(__file__).resolve().parents[1]
MAP = ROOT / "scripts" / "longshot_map.py"


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def fixtures():
    """test_longshot_save_editor.py's made-up game and saves (its builders, not its cases)"""
    return load("save_editor_fixtures", ROOT / "tests" / "test_longshot_save_editor.py")

SAMPLES = [
    {"map": "KokiriForest_Child", "pos": [0.0, 0.0, 0.0], "facing": 0, "loading": False, "age": "child", "life": 12,
     "max_life": 12},
    {"map": "KokiriForest_Child", "pos": [0.1, 0.0, 0.1], "facing": 10, "loading": False},     # under 0.25 m: not kept
    {"map": "KokiriForest_Child", "pos": [3.0, 1.0, 4.0], "facing": 90, "loading": False},
    {"map": "KokiriForest_Child", "pos": [float("nan"), 0.0, 0.0], "loading": False},          # unreadable: not kept
    {"map": "HyruleField_Child", "pos": [50.0, 0.0, 50.0], "loading": True},                    # loading: not kept
    {"map": "HyruleField_Child", "pos": [10.0, 0.0, -2.0], "facing": 180, "loading": False, "age": "child"},
]


class FakeBridge:
    def __init__(self, path, samples=None):
        self.path, self.requests, self.samples = path, [], samples or SAMPLES
        self.srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.srv.bind(path)
        self.srv.listen(2)
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        conn, _ = self.srv.accept()
        f = conn.makefile("rwb")
        conn.settimeout(0.02)
        sub = None

        def answer():   # (a request that came: its reply; a resubscribe takes the stream over, as the bridge's does)
            nonlocal sub
            try:
                line = f.readline()
            except (socket.timeout, OSError):
                return
            if line:
                req = json.loads(line)
                self.requests.append(req)
                sub = req["id"]
                f.write((json.dumps({"id": req["id"], "ok": True, "frame": 1, "events": ["oot"],
                                     "every": req.get("every")}) + "\n").encode())
                f.flush()

        while sub is None:
            answer()
        for i, game in enumerate(self.samples):
            line = json.dumps({"event": "oot", "sub": sub, "frame": 10 + i, "game": dict(game, frame=10 + i)})
            f.write(line.encode() + b"\n")   # (NaN as json.dumps writes it: the real bridge sends null, the client copes)
            f.flush()
            answer()
        end = time.monotonic() + 30
        while time.monotonic() < end:   # (keep the connection: the page's connected stays true)
            answer()


def get(url, timeout=5):
    with urllib.request.urlopen(url, timeout=timeout) as r:
        return r.headers.get("Content-Type"), r.read()


class LiveMap(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        os.chmod(self.dir.name, 0o700)
        self.sock = os.path.join(self.dir.name, "c.sock")
        self.bridge = FakeBridge(self.sock)
        env = dict(os.environ, HOS_CONTROL=self.sock)
        self.proc = subprocess.Popen([sys.executable, "-I", "-B", str(MAP), "--port", "0", "--every", "3"],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, text=True)
        self.url = self.proc.stdout.readline().strip()

    def tearDown(self):
        self.proc.terminate()
        self.proc.communicate(timeout=10)
        self.bridge.srv.close()
        self.dir.cleanup()

    def state_when(self, cond, timeout=10):
        end = time.monotonic() + timeout
        while True:
            s = json.loads(get(self.url + "state")[1])
            if cond(s) or time.monotonic() > end:
                return s
            time.sleep(0.05)

    def test_trail_and_state(self):
        self.assertTrue(self.url.startswith("http://127.0.0.1:"), self.url)
        s = self.state_when(lambda s: s["game"] and s["game"].get("frame") == 15)
        self.assertEqual(self.bridge.requests[0]["cmd"], "subscribe")
        self.assertEqual(self.bridge.requests[0]["events"], ["oot"])
        self.assertEqual(self.bridge.requests[0]["every"], 3)
        self.assertTrue(s["connected"])
        self.assertEqual(s["game"]["map"], "HyruleField_Child")
        self.assertEqual(s["trail"], [[10.0, -2.0]])   # (the loading sample's point left out)
        self.assertEqual(s["maps"], ["HyruleField_Child", "KokiriForest_Child"])

    def test_page_and_events(self):
        kind, body = get(self.url)
        self.assertTrue(kind.startswith("text/html"))
        self.assertIn(b"EventSource('/events')", body)
        with urllib.request.urlopen(self.url + "events", timeout=5) as r:
            self.assertEqual(r.headers.get("Content-Type"), "text/event-stream")
            line = r.readline().decode()
            self.assertTrue(line.startswith("data: "), line)
            self.assertIn("maps", json.loads(line[6:]))
        with self.assertRaises(urllib.error.HTTPError) as e:
            get(self.url + "x")
        self.assertEqual(e.exception.code, 404)
        e.exception.close()


class TrackRules(unittest.TestCase):
    """The trail's rules in process, sample by sample (the fake bridge's stream is too quick to poll between samples)"""

    def test_forest_trail_skips_small_steps_and_nan(self):
        spec = importlib.util.spec_from_file_location("longshot_map", MAP)
        m = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(m)
        track = m.Track()
        for game in SAMPLES[:4]:
            track.add(dict(game))
        view = track.view()[1]
        self.assertEqual(view["trail"], [[0.0, 0.0], [3.0, 4.0]])
        self.assertIsNone(view["game"]["pos"][0])   # (NaN as null: a browser's JSON.parse reads no NaN)
        json.dumps(view, allow_nan=False)


class CollectiblesCase(unittest.TestCase):
    """The made-up game: TestArea (both ages) has Gold Skulltulas a1 at (10, 0, 5) and a2 at (20, 0, 5), a chest holding a
    heart piece at (1, 2, 3) and heart pieces; OtherArea has Skulltula b1."""

    @classmethod
    def setUpClass(cls):
        cls.fx = fixtures()
        cls._tmp = tempfile.TemporaryDirectory()
        cls.game_dir = cls.fx.make_game(Path(cls._tmp.name) / "game")
        cls.m = load("longshot_map", MAP)
        cls.ed = cls.m.sibling("longshot_save_editor")
        cls.game = cls.ed.Game(cls.game_dir)

    @classmethod
    def tearDownClass(cls):
        cls._tmp.cleanup()

    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.addCleanup(self._t.cleanup)
        self.save = Path(self._t.name) / "save" / "5a3c9e1f0b7d24680000000000000001"
        self.fx.make_save_folder(self.save, self.game, slots=(0,), keys=[self.fx.SKULL["a1"]])

    def collect(self):
        c = self.m.Collectibles(self.ed, self.game, str(self.save))
        self.assertTrue(c.refresh())
        return c

    def test_markers_and_saved_state(self):
        c = self.collect()
        v = c.view("TestArea_Child", None)
        self.assertEqual(v["area"], "TestArea")
        skulls = sorted((m["x"], m["z"], m["have"]) for m in v["markers"] if m["cat"] == "skulltulas")
        self.assertEqual(skulls, [(10.0, 5.0, 1), (20.0, 5.0, 0)])    # (a1 in the save's keys, a2 not; b1 elsewhere)
        self.assertEqual(c.view("TestArea_Adult", None)["markers"], v["markers"])   # (the area's, for both ages)
        self.assertEqual([m["x"] for m in c.view("OtherArea", None)["markers"]], [7.0])
        counts = {r["cat"]: (r["have"], r["of"]) for r in v["counts"]}
        self.assertEqual(counts["skulltulas"], (1, 2))
        self.assertEqual(v["slot"], "slot_00")
        self.assertIsNotNone(v["complete"]["percent"])

    def test_live_chest_flag_over_the_save(self):
        c = self.collect()
        flags = c.flags_for("TestArea_Child")
        chest = self.fx.h("IsTreasureBoxOpen.%d" % self.fx.CHEST_PIECE)
        self.assertIn("0x%08x" % chest, flags)
        self.assertTrue(all(re.fullmatch(r"0x[0-9a-f]{8}", f) for f in flags))
        before = c.view("TestArea_Child", None)
        after = c.view("TestArea_Child", {"0x%08x" % chest: True})
        mark = lambda v: [m for m in v["markers"] if m["cat"] == "chests"][0]
        self.assertEqual((mark(before)["have"], mark(before)["live"]), (0, False))
        self.assertEqual((mark(after)["have"], mark(after)["live"]), (1, True))
        self.assertEqual(after["complete"]["have"] - before["complete"]["have"],
                         sum(1 for m in after["markers"] if m["live"]))      # (the chest, and its heart piece's own entry)
        self.assertEqual(after["complete"]["of"], before["complete"]["of"])
        self.assertEqual(c.view("TestArea_Child", {"0x%08x" % chest: None}), before)   # (unreadable: the save's)

    def test_newest_slot_read_again(self):
        c = self.collect()
        self.assertFalse(c.refresh())                        # (nothing changed)
        time.sleep(0.01)
        self.fx.make_save_folder(self.save, self.game, slots=(1,), keys=[self.fx.SKULL["a1"], self.fx.SKULL["a2"]])
        self.assertTrue(c.refresh())
        v = c.view("TestArea_Child", None)
        self.assertEqual(v["slot"], "slot_01")
        self.assertEqual({r["cat"]: r["have"] for r in v["counts"]}["skulltulas"], 2)
        fixed = self.m.Collectibles(self.ed, self.game, str(self.save), slot=0)
        fixed.refresh()
        self.assertEqual(fixed.view("TestArea_Child", None)["slot"], "slot_00")

    def test_bridge_asked_for_the_area_flags(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        os.chmod(d.name, 0o700)
        sock = os.path.join(d.name, "c.sock")
        samples = [{"map": "TestArea_Child", "pos": [0.0, 0.0, 0.0], "facing": 0, "loading": False}] * 5
        bridge = FakeBridge(sock, samples)
        self.addCleanup(bridge.srv.close)
        proc = subprocess.Popen([sys.executable, "-I", "-B", str(MAP), "--port", "0", "--game", self.game_dir,
                                 "--save", str(self.save)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                env=dict(os.environ, HOS_CONTROL=sock))
        self.addCleanup(lambda: (proc.terminate(), proc.communicate(timeout=10)))
        url = proc.stdout.readline().strip()
        self.assertTrue(url.startswith("http://127.0.0.1:"), url)
        end = time.monotonic() + 10
        while len(bridge.requests) < 2 and time.monotonic() < end:
            time.sleep(0.05)
        self.assertGreaterEqual(len(bridge.requests), 2, bridge.requests)
        self.assertNotIn("flags", bridge.requests[0])         # (before any sample: no area yet)
        chest = "0x%08x" % self.fx.h("IsTreasureBoxOpen.%d" % self.fx.CHEST_PIECE)
        self.assertIn(chest, bridge.requests[1]["flags"])
        s = json.loads(get(url + "state")[1])
        self.assertEqual(s["collect"]["area"], "TestArea")
        self.assertEqual(len([m for m in s["collect"]["markers"] if m["cat"] == "skulltulas"]), 2)


class Loopback(unittest.TestCase):
    def test_other_address_refused(self):
        r = subprocess.run([sys.executable, "-I", "-B", str(MAP), "--host", "0.0.0.0", "--port", "0"],
                           capture_output=True, text=True, timeout=20, env=dict(os.environ, HOS_CONTROL="/nonexistent"))
        self.assertEqual(r.returncode, 2)
        self.assertIn("this PC only", r.stderr)


if __name__ == "__main__":
    unittest.main()
