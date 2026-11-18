"""Bottom-level compaction (gpu/vk/rt_blas_compact.h, vk_rt_scene.cpp; blascompact=1, off by default): the bookkeeping driven without Vulkan (tests/test_rt_blas_compact.cpp: the happy path, a model let go while its size is
asked or its copy is in flight, a row rewritten while the old address is in a frame in flight, the word switched off half way, a size query that never returns, a rebuild from changed memory, a long run with no slot leaked),
and that the scene makes the Vulkan calls with the flags and usages the device allows. No game, GPU or Vulkan.

python -I -B tests/test_rt_blas_compact.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_blas_compact.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_blas_compact.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_blas_compact.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_blas_compact.cpp failed:\n" + r.stderr + r.stdout)
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    for want in ("VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR", "VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR", "VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR", "as_props(cmd, 1, &", "as_copy(cmd, &", "S.compactor.dropped(b.cid",
                 "S.compactor.rebuilt(", "c.set_enabled(compact_wanted(S), frame);", 'env_int("RX_VK_RT_BLAS_COMPACT", 0)',):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    need("VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT" in scene, "the size is read without waiting, with its availability")
    need("if (!b.as && compact_wanted(S) && !b.cut) b.compact_flag = true;" in scene and "k.compactable = true;" in scene, "the flag is set only on a build that makes its structure new, never on a rebuild in place")
    print("ok: test_rt_blas_compact")


if __name__ == "__main__":
    main()
