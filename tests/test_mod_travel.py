"""longshot/world's destinations and travel and longshot/player's setAge, without a game.

tests/modapi_travel_test.c runs host/modapi/travel.c with the host's queue of map changes (host/hos_main.c's
hos_oot_teleport_ask, hos_oot_age_ask and hos_oot_teleport_result, the Debug tab's and the control bridge's) scripted: the
destinations' JSON, an ask by either age's map, an unknown map, an age refused, and every outcome settling its Promise
once (sent with its map, refused with the host's words, already that age, replaced by a later ask, not taken in 30 s and
cancelled), nothing asked while nothing waits (parity gate 5).

The fake game (assets/modding/packages/mod-tools/lib/fake-game.js) does the same in tests/mod_settings_fake.mjs's travel case.
Then, in the source: the Promises are settled after update at the acquire phase (loader.c), and the three features are
the host's own map change's, in Ocarina of Time builds only.

python -I -B tests/test_mod_travel.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
failures = []


def check(ok, why):
    if not ok:
        failures.append(why)
        print("FAIL: " + why)


def source_checks():
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    check(loader.index("lsapi_fire_game_update(&frame_payload);") < loader.index("modrt_travel_frame();"),
          "loader.c: the travels are not settled after update")
    sg = (ROOT / "host/modapi/services_game.c").read_text(encoding="utf-8")
    cut = sg[sg.index("case LSAPI_FEATURE_WORLD_DESTINATIONS:"):]
    cut = cut[:cut.index(";")]
    check("LSAPI_FEATURE_WORLD_TRAVEL" in cut and "LSAPI_FEATURE_PLAYER_SET_AGE" in cut and "!hos_game_is_mkw()" in cut,
          "services_game.c: travel's features are not the Ocarina of Time builds'")
    travel = (ROOT / "host/modapi/travel.c").read_text(encoding="utf-8")
    frame = travel[travel.index("void modrt_travel_frame(void) {"):]
    check(frame.split("\n")[1].strip() == "if (!ntravels) return;", "travel.c: a frame with nothing waiting does more than one load")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="mod-travel-") as tmp:
        tmp = Path(tmp)
        exe = tmp / ("modapi_travel_test.exe" if os.name == "nt" else "modapi_travel_test")
        flags = ["-std=gnu11", "-O1", "-g", "-D_GNU_SOURCE", "-DQUICKJS_NG_BUILD", "-I", str(ROOT / "host/posix"),
                 "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"), "-I", str(ROOT / "third_party/quickjs-ng")]
        subprocess.run([a.cc] + flags + ["-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "modapi_travel_test.c"),
                                         str(ROOT / "host" / "modapi" / "travel.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "modapi_travel_test: %s%s" % (r.stdout, r.stderr))
    if failures:
        sys.exit(1)
    print("PASS: world.destinations, world.travel and player.setAge over the host's queue of map changes")


if __name__ == "__main__":
    main()
