"""The cloth kernels' x86 intrinsics on NEON (game/crates/cloth/kernels/cloth_sse_neon.hpp, through kernels/neon's
headers): on AArch64, every intrinsic the kernels use gives Intel's bits (tests/cloth_sse_neon_test.cpp: 413 cases,
every lane, NaNs, signed zeros, infinities, subnormals, integer extremes), built at -O0 and -O2. The kernels' own results on top of it are held by the
cloth tests (test_cloth_kernels and the others), which build them the same way on AArch64 (cloth_kit.neon_flags).

    python -I -B tests/test_cloth_sse_neon.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cloth_kit import KDIR, neon_flags  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
RUN_ALL_SKIP = {"windows": "the NEON form of the cloth kernels' intrinsics is AArch64's alone"}
ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    args = parser.parse_args()
    if platform.machine().lower() not in ("aarch64", "arm64"):
        print("SKIP: not an AArch64 PC (on x86-64 the kernels use the compiler's own intrinsics)")
        return
    with tempfile.TemporaryDirectory(prefix="cloth-sse-neon-") as tmp:
        for level in ("-O0", "-O2"):
            exe = Path(tmp) / ("t" + level)
            subprocess.run([args.cxx, "-std=c++17", level, "-ffp-contract=off", "-Wall", "-Wextra", "-Werror", *neon_flags(),
                            "-I", str(KDIR), str(ROOT / "tests" / "cloth_sse_neon_test.cpp"), "-o", str(exe)],
                           check=True, timeout=300)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            if r.returncode:
                raise SystemExit("FAIL (%s):\n%s%s" % (level, r.stdout, r.stderr))
            print("PASS (%s): %s" % (level, r.stdout.strip().splitlines()[-1]))


if __name__ == "__main__":
    main()
