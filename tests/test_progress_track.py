"""The Progress tab's catalogue reads and its lines are worked out from the game's values (gpu/vk/progress_track.h).

tests/progress_track_test.cpp checks each kind of test (bool, enum, min, oneof, gs, key, not, either), the needs' paths,
requirements and choices, the texts (French, English, a note's parts), the counts, that the same values work nothing out
again and that what is not a catalogue is refused; then reads assets/progress/catalogue.tsv, the catalogue the build puts
in the game (builder/crates/build-compile/src/generated: progress_catalogue.h), which the launcher ships too.
python -I -B tests/test_progress_track.py [--cxx c++]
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
    with tempfile.TemporaryDirectory(prefix="longshot-progress-track-") as folder:
        exe = Path(folder) / "t"
        r = subprocess.run([cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "tests" / "progress_track_test.cpp"), "-o", str(exe)],
                           capture_output=True, text=True, timeout=120)
        if r.returncode:
            raise SystemExit("FAIL: progress_track_test.cpp does not compile\n" + r.stdout + r.stderr)
        r = subprocess.run([str(exe), str(ROOT / "assets" / "progress" / "catalogue.tsv")],
                           capture_output=True, text=True, timeout=30)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit("FAIL: progress_track_test failed")
    print("PASS: the Progress tab's catalogue reads, and its lines follow the game's values")


if __name__ == "__main__":
    main()
