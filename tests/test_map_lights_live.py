"""The live module (host/map_lights_live.c) on an invented guest memory image laid out by the study's offsets (tests/map_lights_live_check.c): the
chain to the manager's second search table, each refusal (nothing written, off until the next map load), every field landing at its offset, the colour
divided by its luma, the cone's full angles in radians, the range never written, the queue's merging, nothing written while a map loads, the spares, a
map load noticed. No game and nothing made from it.

    python -I -B tests/test_map_lights_live.py [--cc gcc]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="map-lights-live-") as tmp:
        exe = Path(tmp) / "live-check"
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(ROOT / "tests" / "map_lights_live_check.c"),
                        str(ROOT / "host" / "map_lights_live.c"), "-o", str(exe), "-lm"], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the live module writes the proven fields at their offsets, refuses and switches off on every failed check, and writes nothing while a map loads")


if __name__ == "__main__":
    main()
