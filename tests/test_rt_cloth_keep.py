"""The swaying cloth's capture table (gpu/vk/rt_cloth_keep.h, used by vk_rt_scene.cpp): keys by place and by shape, which entries stand while their draw is not issued, the mesh slots given back and the
one captured longest ago giving up its slot when none is left. Built as C++ (tests/test_rt_cloth_keep.cpp: the tent's pieces as the probes name them, and a session of 5000 distinct pieces against 1024 slots),
and the scene has the hooks (a refused capture is counted, the entry and its slot are given back at the expiry, the keeping is the header's). No game, GPU or Vulkan.

python -I -B tests/test_rt_cloth_keep.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_cloth_keep.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_cloth_keep.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_cloth_keep.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_cloth_keep.cpp failed:\n" + r.stderr + r.stdout)
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    inc = (VK / "vk_rt_scene_inst.inc").read_text(encoding="utf-8")
    for want in ("cloth_keep::SlotPool mesh_pool;", "e.slot = take_mesh_slot(M);", "cloth_keep::victim(recs, frame_now, cloth_keep_frames(), &victim)", "erase_cloth_entry(M, victim);", "S.mesh_pool.give(it->second.slot);",
                 "cloth_keep::select_kept(recs, issued, frame, cloth_keep_frames(), standing);", "cloth_keep::place_of(program,", "S.st_noslot++", "for (const uint64_t k : expired) erase_cloth_entry(S, k)"):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    need("captures REFUSED for want of a slot" in inc and "piece swaps under one key" in inc, "the status line says the entries, the slots, the refusals and the swaps")
    need('env_int("RX_VK_RT_CLOTH_KEY", 1)' in scene, "the key by shape is the default (full7: 945 then 2,266 piece swaps a line by place, 0 by shape and the owner: tent works), the key by place a word")
    print("ok: test_rt_cloth_keep")


if __name__ == "__main__":
    main()
