# SPDX-License-Identifier: GPL-3.0-or-later
"""The safety net of the load default under memory pressure (gpu/vk/vk_programs.cpp load_wait_note, load_default.h): a first
use's wait for its load while the PC's RAM was short (under 1536 MB available, linux_pressure.h's reserve) counts neither toward
longshot_load_start.txt nor toward the strike, and the log says so once; waits with RAM to spare, or RAM not known, count as
before, one session over kNowMs still leaving the marker. load_wait_note and its state are cut from the source and run on
stand-ins (tests/load_wait_pressure_test.cpp), one case a process. No game or GPU is needed.

    python -I tests/test_load_wait_pressure.py [--cxx clang++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import between, block  # noqa: E402

CASES = ("short", "room", "unknown", "mixed", "struck", "edge")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    src = (ROOT / "gpu/vk/vk_programs.cpp").read_text(encoding="utf-8")
    head = "void load_wait_note(int64_t ns) {"
    cut = between(src, "std::atomic<int64_t> wait_worst_ns", head) + block(src, head) + "\n"
    with tempfile.TemporaryDirectory(prefix="load-wait-pressure-") as tmp:
        tmp = Path(tmp)
        (tmp / "load_wait_note.inc").write_text(cut, encoding="utf-8")
        exe = tmp / "load-wait-pressure"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(tmp),
                        str(ROOT / "tests/load_wait_pressure_test.cpp"), "-o", str(exe)], check=True)
        failed = []
        for case in CASES:
            folder = tmp / case
            folder.mkdir()
            if subprocess.run([str(exe), case, str(folder)], timeout=60).returncode:
                failed.append(case)
        if failed:
            raise SystemExit("load_wait_note under memory pressure: failed " + ", ".join(failed))


if __name__ == "__main__":
    main()
