"""The map editor's tag file (gpu/vk/vk_editor_tags.h) compiled and run (tests/test_editor_tags.cpp) in a temporary folder: the folder
made at the first save, byte-identical text for an unchanged set (nothing written again), a reload giving the same set, a warning when
the file's record differs from the scene's lists, a tag whose object is gone kept, a file that does not parse (or is from a newer
format) left untouched until the user allows it, with the reader's position told, and a failing writer reported.

    python -I -B tests/test_editor_tags.py [--cxx g++]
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
    with tempfile.TemporaryDirectory(prefix="editor-tags-") as tmp:
        exe = Path(tmp) / "editor-tags"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "test_editor_tags.cpp"), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe), tmp], check=True)
    print("PASS: the map editor's tag file")


if __name__ == "__main__":
    main()
