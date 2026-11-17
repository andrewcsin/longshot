"""The instance store's hard bounds (gpu/vk/rt_inst_bound.h; vk_rt_scene_inst.inc applies them): the policy built as C++ and soaked on a long synthetic walk (tests/test_rt_inst_bound.cpp: the
slots, the pinned bottom levels' memory and the video memory stay under their bounds, what is in view is never let go), and that the scene has the hooks, the defaults and the status line. No game,
GPU or Vulkan.

python -I -B tests/test_rt_inst_bound.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_inst_bound.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_inst_bound.cpp"), "-o", str(exe)], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_inst_bound.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_inst_bound.cpp failed:\n" + r.stderr + r.stdout)
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    inc = (VK / "vk_rt_scene_inst.inc").read_text(encoding="utf-8")
    for want in ("inst_bound_pass(S, now, budget);", "inst_bound_report(S, texture_frame_no());", "T.tick() < S.bound_hold", 'env_int("RX_VK_RT_KEEP_AGE", static_cast<int>(inst_limits().max_age))', "S.blas_budget = budget;"):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    for want in ("RX_VK_RT_INST_MAX", "RX_VK_RT_INST_AGE", "RX_VK_RT_INST_BOUND", "vk: rt scene: WARNING: the bottom levels use", "vk: rt scene: WARNING: video memory is", "vk: rt scene bound:", "S.bound_hold = T.tick() + 300", "S.table_guard.allowed(", "S.table_guard.fire(", "held by kept records alone", "refused for room since the start"):
        need(want in inc, "vk_rt_scene_inst.inc has " + want)
    bound = (VK / "rt_inst_bound.h").read_text(encoding="utf-8")
    need("table_high = 0.50, table_low = 0.35" in bound and "struct TableGuard" in bound and "uint32_t max_slots = 9000;" in bound and "uint64_t max_age = 9000;" in bound and "blas_high = 0.90" in bound and "vram_high = 0.85" in bound, "the defaults")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("`RX_VK_RT_INST_MAX=<n>`" in docs and "vk: rt scene bound:" in docs and "WARNING" in docs, "docs/ray-tracing.md says the bounds, the switches and the line")
    print("ok: test_rt_inst_bound")


if __name__ == "__main__":
    main()
