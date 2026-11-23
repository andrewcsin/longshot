"""The pure pieces of the bridge's `aim` (host/oot_aim.h), no game: the layer names and presets, the ray through a point of the
picture from the gameplay view, what a hit's normal says and the facing out of a wall, the pad's camera-relative nudge and the
ring of place and nudge events. tests/oot_aim_test.c is built with the header and run. Also checks that the bridge's users of it
still call it the way the test does (host/hos_main.c oot_aim_run and oot_aim_tick, host/control_aim.inc).

python -I -B tests/test_oot_aim.py [--cc gcc] [--source-root OTHER_CHECKOUT]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def need(cond, what):
    if not cond:
        print("FAIL: " + what, file=sys.stderr)
        sys.exit(1)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    a = p.parse_args()
    host = a.source_root / "host"
    main_c = (host / "hos_main.c").read_text(encoding="utf-8")
    inc = (host / "control_aim.inc").read_text(encoding="utf-8")
    need("static void oot_aim_run(" in main_c and "oot_aim_tick(c, actor, now);" in main_c, "hos_main.c runs aim at Link's update")
    need("oot_aim_view_ray(" in main_c and "oot_aim_layers_parse(" in main_c, "hos_main.c takes the ray and the layers from host/oot_aim.h")
    need("a64_lookup(OOT_AIM_CAST_FN)" in main_c, "hos_main.c calls the game's own synchronous ray query")
    need("oot_aim_push(" in inc and "oot_aim_since(" in inc and "oot_aim_nudge(" in inc, "control_aim.inc keeps the events with host/oot_aim.h")
    need("oot_aim_yaw_face(" in inc and "oot_aim_btn_step(" in inc and "OOT_AIM_REMOVE" in inc, "control_aim.inc faces placed things toward Link and takes the single button")
    need("hos_control_aim_want(&layers, &range, &ray_layer, via, rvia, sizeof via)" in main_c and "h.link_ok" in main_c, "hos_main.c hands Link's place and the remove request over")
    with tempfile.TemporaryDirectory(prefix="aim-") as tmp:
        exe = os.path.join(tmp, "oot_aim_test.exe" if os.name == "nt" else "oot_aim_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(host),
                        str(ROOT / "tests" / "oot_aim_test.c"), "-o", exe], check=True)
        r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        print(r.stderr, end="", file=sys.stderr)
        return r.returncode


if __name__ == "__main__":
    sys.exit(main())
