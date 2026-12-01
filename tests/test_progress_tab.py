"""The Progress tab's list, apart from its drawing (gpu/vk/progress_tab.h).

tests/progress_tab_test.cpp checks the pace of the game's reads (the first at once, then not before 250 ms), that a failed
read keeps the lines and says why, the three filters (Left, Doable, All), a heading for each chapter with lines kept and
none for the others, and the selection: headings stepped over, kept within the list, staying on its line when the list
changes or going to the nearest one.
python -I -B tests/test_progress_tab.py [--cxx c++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "c++"))
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    with tempfile.TemporaryDirectory(prefix="longshot-progress-tab-") as folder:
        exe = Path(folder) / "t"
        r = subprocess.run([cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "tests" / "progress_tab_test.cpp"), "-o", str(exe)],
                           capture_output=True, text=True, timeout=120)
        if r.returncode:
            raise SystemExit("FAIL: progress_tab_test.cpp does not compile\n" + r.stdout + r.stderr)
        r = subprocess.run([str(exe), str(ROOT / "assets" / "progress" / "catalogue.tsv")],
                           capture_output=True, text=True, timeout=30)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit("FAIL: progress_tab_test failed")
    print("PASS: the Progress tab lists the story first then area by area, shows one of three choices, and reads the game only every 250 ms")


if __name__ == "__main__":
    main()
