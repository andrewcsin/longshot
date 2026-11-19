"""The comparison of the map-lights feed's in-game check (scripts/map_lights_check.py compare) on made-up runs: the lamp lists, the pictures and the
logs it reads are invented here, so it is known to pass a run that shows what the feed should show and to fail, naming the check, for each thing missing: the
extra records, a record at the wrong place or of the wrong colour, a picture that does not shift beyond the A/A floor, a feed line in a run with the switch off,
a fatal line, and a game that opened nothing of ours. No game, no GPU.

    python -I -B tests/test_map_lights_check.py
"""
import contextlib
import importlib.util
import io
import json
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

RUN_ALL_MODULES = ["numpy", "PIL"]

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("map_lights_check", ROOT / "scripts" / "map_lights_check.py")
mlc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mlc)

EXPECT = {
    "scene": "S",
    "lights": [{"name": "spot", "position": [1.0, 2.0, 3.0], "tolerance_m": 0.02, "types": [1], "dominant_channel": 0, "dominance": 5.0},
               {"name": "point", "position": [4.0, 5.0, 6.0], "tolerance_m": 0.02, "types": [0, 2], "dominant_channel": 2, "dominance": 5.0}],
    "regions": {"lamp": {"box": [10, 10, 30, 30], "name": "box", "channels": "red_minus_green", "min_shift": 8.0},
                "ambient": {"box": [0, 0, 64, 48], "name": "whole", "channels": "blue_minus_red", "min_shift": 6.0}},
    "floor_factor": 4.0,
}


def rec(kind, at, colour):
    return {"type": kind, "colour": colour, "inv_range": 0.3, "at": at, "cos_inner": 0.8, "cos_outer": 0.5, "direction": [0, -1, 0]}


BASE = [rec(100, [0, 0, 0], [1, 1, 1]), rec(102, [0, 1, 0], [1, 1, 1]), rec(202, [0, 2, 0], [1, 1, 1])]


def make(tmp, name, records, feed_lines, served, fatal, opened, shift, noise):
    shots = tmp / ("run-%s-shots" % name)
    shots.mkdir()
    json.dump({"lists": [{"addr": "0x1", "count": len(records), "records": records}]}, open(shots / "lamps.json", "w"))
    json.dump({"feed_lines": feed_lines, "served_lines": served, "game_opened_ours": opened, "fatal": fatal}, open(shots / "log.json", "w"))
    rng = np.random.default_rng(abs(hash(name)) % 1000)
    for i in range(6):
        img = np.full((48, 64, 3), 100.0) + rng.normal(0, noise, (48, 64, 3))
        img[10:30, 10:30, 0] += shift[0]          # (red up in the lamp's region)
        img[:, :, 2] += shift[1]                  # (blue up everywhere)
        Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save(shots / ("a_%d.png" % i))


def verdict(tmp, **kw):
    for p in tmp.iterdir():
        if p.is_dir():
            for f in p.iterdir():
                f.unlink()
            p.rmdir()
    good = dict(b_records=BASE + [rec(1, [1.005, 2.0, 3.0], [8.8, 0.07, 0.0]), rec(0, [4.0, 5.01, 6.0], [0.0, 0.1, 6.0])], b_feed=["map lights: 1 scenes"], b_served=["map lights: x: y (0 -> 5 bytes)"],
                b_fatal=[], b_opened=["System/GameGraphics/LocationalLightRigSpotSetting/ML_1234abcd.bgyml"], shift=(40, 30), a_feed=[], noise=0.5, a2_shift=(0, 0))
    good.update(kw)
    make(tmp, "a1", BASE, good["a_feed"], [], [], [], (0, 0), good["noise"])
    make(tmp, "a2", BASE, [], [], [], [], good["a2_shift"], good["noise"])
    make(tmp, "b", good["b_records"], good["b_feed"], good["b_served"], good["b_fatal"], good["b_opened"], good["shift"], good["noise"])
    (tmp / "expect.json").write_text(json.dumps(EXPECT))
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = mlc.compare(str(tmp / "expect.json"), "a1", "a2", "b", str(tmp / "run"))
    return code, out.getvalue()


def main():
    with tempfile.TemporaryDirectory(prefix="map-lights-check-") as d:
        tmp = Path(d)

        def expect_fail(what, words, **kw):
            code, out = verdict(tmp, **kw)
            lines = [l for l in out.splitlines() if l.startswith("FAIL") and all(w in l for w in words)]
            if code != 1 or not lines:
                raise SystemExit("a run with %s did not fail the check (%r): %s" % (what, words, out))

        code, out = verdict(tmp)
        if code != 0 or "FAIL" in out:
            raise SystemExit("a run that shows what the feed should show failed:\n" + out)
        good = BASE + [rec(1, [1.005, 2.0, 3.0], [8.8, 0.07, 0.0]), rec(0, [4.0, 5.01, 6.0], [0.0, 0.1, 6.0])]
        expect_fail("one record short", ["records more"], b_records=good[:-1])
        expect_fail("the spot 10 cm away", ["spot", "within"], b_records=BASE + [rec(1, [1.1, 2.0, 3.0], [8.8, 0.07, 0.0]), good[-1]])
        expect_fail("the spot green", ["spot", "dominated"], b_records=BASE + [rec(1, [1.0, 2.0, 3.0], [0.1, 8.8, 0.0]), good[-1]])
        expect_fail("the point of a type the list does not have", ["point", "within"], b_records=BASE + [good[-2], rec(5, [4.0, 5.0, 6.0], [0, 0, 6])])
        expect_fail("no shift of the pictures", ["lamp"], shift=(0, 30))
        expect_fail("no ambient shift", ["ambient"], shift=(40, 0))
        expect_fail("an A/A floor as large as the shift", ["lamp"], shift=(20, 30), a2_shift=(10, 0))
        expect_fail("a feed line with the switch off", ["switch off"], a_feed=["map lights: x"])
        expect_fail("a fatal line", ["fatal"], b_fatal=["fatal: x"])
        expect_fail("nothing served", ["each file served"], b_served=[])
        expect_fail("nothing of ours opened", ["opened a file under a new name"], b_opened=[])
    print("PASS: the in-game check's comparison passes a run that shows the feed and fails, naming it, each missing thing")


if __name__ == "__main__":
    main()
