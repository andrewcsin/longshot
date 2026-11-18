"""The kept class and the preload set (gpu/vk/rt_kept_policy.h, rt_inst_bound.h; keptclass=0|1 and keepall=1|0, vk_rt_casters.cpp, vk_rt_scene.cpp, vk_rt_scene_inst.inc): the policy built as C++ (tests/test_rt_kept.cpp:
the words, the mask a remembered or static shadow map caster takes in the path-traced mode, the preload set not aged, with its own cap and let go first for the memory) and that the scene has the hooks:
the older modes' masks are the same with the word off, the store's rows are written again when the word changes, the status line. No game, GPU or Vulkan.

python -I -B tests/test_rt_kept.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_kept.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_kept.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_kept.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_kept.cpp failed:\n" + r.stderr + r.stdout)
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    inc = (VK / "vk_rt_scene_inst.inc").read_text(encoding="utf-8")
    casters = (VK / "vk_rt_casters.cpp").read_text(encoding="utf-8")
    need("in.mask = kept::caster_mask(n.mask, true, path_mode, casters::keptclass() || temple::keptclass(), census_src == static_cast<int>(casters::kRemembered) || census_src == static_cast<int>(casters::kStaticMap));" in scene, "place() takes the kept class from the policy, for remembered and static shadow map casters only")
    need("if (in.mask == kBlocker && shown)" in scene, "the old rule's condition stands")
    need("const bool kept_changed = casters::poll(S.presents);" in scene and "if (kept_changed && persist) T.make_all_urgent();" in scene, "the store's rows are written again when keptclass changes")
    need("const bool path_mode = pt_on();" in scene, "the kept class is of the path-traced mode only")
    need('getenv("RX_VK_RT_PT_CTL")' in casters and 'getenv("RX_VK_RT_KEPTCLASS")' in casters, "the word is read from the path mode's control file, and the environment at the start")
    need("preload_mark(S, keepall != 0)" in scene and "uint32_t preload_mark(State& S, bool on)" in inc and "r.frames < 8" in inc, "keepall marks the remembered models")
    need("&& !r.preload) {" in scene, "the preload set is not aged and not sent away by the distance")
    need("RX_VK_RT_PRELOAD_MAX" in inc and "p.preloaded = pre;" in inc and "cands.push_back({slot, T.tick() - drawn, bytes, pre, dist});" in inc, "the bounds' pass knows the preload set")
    need("casters::report_kept(" in scene and "vk: rt kept: instances now" in casters, "the status line")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("keptclass=0|1" in docs and "keepall=1" in docs and "vk: rt kept:" in docs and "RX_VK_RT_PRELOAD_MAX" in docs, "docs/ray-tracing.md says the words, the cap and the line")
    print("ok: test_rt_kept")


if __name__ == "__main__":
    main()
