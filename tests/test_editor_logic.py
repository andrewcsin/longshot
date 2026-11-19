"""The map editor's marker and list selection (gpu/vk/vk_editor_logic.h) compiled and run (tests/test_editor_logic.cpp): which
placed objects get a dot (the marker distance, the cap, behind the camera, off the picture, the filter, the letterbox), where, the
camera's position from the matrix, the calibration's switches (flip, transpose, the depth range) and the list near the camera.
Invented objects and an invented camera.

    python -I -B tests/test_editor_logic.py [--cxx g++]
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
    with tempfile.TemporaryDirectory(prefix="editor-logic-") as tmp:
        exe = Path(tmp) / "editor-logic"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "test_editor_logic.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the map editor's marker selection")


if __name__ == "__main__":
    main()
