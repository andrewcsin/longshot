"""The map editor's pure logic (gpu/vk/map_editor.h) compiled and run (tests/test_map_editor.cpp): the tags and their JSON
file (round trip, byte-identical re-save, a newer version refused, every truncation and a set of malformed documents failing
cleanly), the pick maths from a window pixel to the world and back (letterbox, flipped viewport, both depth conventions),
and the match of a point or ray to placed objects. Invented data only.

    python -I -B tests/test_map_editor.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="map-editor-") as tmp:
        exe = Path(tmp) / "map-editor"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "test_map_editor.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the map editor's logic")


if __name__ == "__main__":
    main()
