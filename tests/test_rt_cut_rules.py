"""The hull of a cut-out object and the cascades' mesh cards (gpu/vk/rt_cut_rules.h, used by vk_rt_scene.cpp): the verdicts built as C++ (tests/test_rt_cut_rules.cpp: #6099's facts from the tree probe, a wall that
must never be a hull, the bug that made zero hulls in two sessions), and that the scene takes the verdict from the header, tells each candidate once with the verdict and why, and has both rules OFF by default.
No game, GPU or Vulkan.

python -I -B tests/test_rt_cut_rules.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_cut_rules.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_cut_rules.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_cut_rules.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_cut_rules.cpp failed:\n" + r.stderr + r.stdout)
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    for want in ("cut_rules::hull_verdict(hf)", "hf.has_lit_slot = gm != S.geo_material.end() && gm->second.slot != 0;", "cut_rules::cascade_verdict(true, cards, program_cuts(p), cascut_on())", "candidate hull", 'env_int("RX_VK_RT_HULLS", 0)',
                 'env_int("RX_VK_RT_CASCADE_CUT", 0)', "S.geo_material.find(GeoHash{}(n.g))"):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    need("S.geo_material.find(GeoHash{}(n.g)) == S.geo_material.end()" not in scene, "the absence test that never held is gone")
    print("ok: test_rt_cut_rules")


if __name__ == "__main__":
    main()
