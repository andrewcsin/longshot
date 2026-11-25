"""The mods' UI's rows too wide: gpu/vk/modui_layout.cpp compiled with tests/test_modui_row.cpp, which lays out the TS
menu's slider line (a Slider and its Tune Button, game/mods/menu) at the menu column's widths and checks the Button keeps
its whole word: the inputs, which fill whatever room they are given, give it up first. The real layout, not the fake
game's, which lays nothing out (the game showed "T..." while the fake game's tests passed).

    python -I -B tests/test_modui_row.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="modui-row-") as tmp:
        exe = Path(tmp) / "modui-row"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"),
                        str(ROOT / "tests" / "test_modui_row.cpp"), str(ROOT / "gpu" / "vk" / "modui_layout.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the mods' UI's rows too wide")


if __name__ == "__main__":
    main()
