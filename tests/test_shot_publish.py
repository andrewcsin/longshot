"""Check atomic no-replace publication on the host filesystem, without the game."""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="shot-publication-") as folder:
        exe = Path(folder) / "shot-publication.exe"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT),
                        str(ROOT / "tests/shot_publish_test.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe), folder], check=True)


if __name__ == "__main__":
    main()

