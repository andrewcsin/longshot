"""The vertex stage interpreter (gpu/vk/rt_spv_vm.h): a small module built in the test and run (tests/test_rt_spv_vm.cpp): an attribute, a constant block word, a storage word, a branch with a phi, Fma and Sin, the
outputs. No game, GPU or Vulkan.

python -I -B tests/test_rt_spv_vm.py [--cxx g++]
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
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_spv_vm.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_spv_vm.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("FAIL: test_rt_spv_vm.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("FAIL: test_rt_spv_vm.cpp failed:\n" + r.stderr + r.stdout)
    print("PASS rt spv vm: a module run with its attribute, constant, storage, branch, phi and arithmetic")


if __name__ == "__main__":
    main()
