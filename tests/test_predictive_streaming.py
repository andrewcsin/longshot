"""Exercise camera-history prediction, portal persistence and speculative upload accounting without a game or GPU."""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="longshot-prediction-") as tmp:
        root = Path(tmp)
        history = root / "history"
        history.mkdir()
        for name, inputs in (("prediction", [history]), ("pressure", []), ("portals", [root / "portals.bin"])):
            exe = root / name
            subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                            "-I", str(ROOT / "gpu/vk"), str(ROOT / "tests" / f"stream_{name}_test.cpp"), "-o", str(exe)],
                           check=True)
            subprocess.run([str(exe), *map(str, inputs)], check=True)


if __name__ == "__main__":
    main()
