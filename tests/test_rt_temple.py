"""The path mode inside a building (gpu/vk/rt_temple_policy.h, vk_rt_temple.cpp; the hooks in vk_rt_scene.cpp and vk_rt_path.cpp; docs/ray-tracing.md "Inside a building"): the rules built as C++ and run
(tests/test_rt_temple.cpp), the hooks as the text has them, the words documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_temple.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, text):
    if not ok:
        raise SystemExit(text)


def read(path):
    return path.read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_temple.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_temple.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_temple.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_temple.cpp failed:\n" + r.stderr + r.stdout)
    scene = read(VK / "vk_rt_scene.cpp")
    need("temple::frame(S.cam.eye, S.cam.valid, pt_on(), S.presents)) preload_mark(S, true);" in scene, "the scene does not call the estimate and the preload marking")
    need("casters::keptclass() || temple::keptclass()" in scene, "shell=1 does not turn the kept class on")
    need("temple::note_model(GeoHash{}(n.g)" in scene and "n.g.count >= 900" in scene, "the scene does not tell the camera's big models' boxes")
    need("rt::temple::ray_mask(0x9f)" in read(VK / "vk_rt_path.cpp"), "the path mode's mask is not the estimate's")
    t = read(VK / "vk_rt_temple.cpp")
    need("Live live;   // (both rules off" in t and "the boxes are read whatever the words say" in t, "the rules are not off by default or the estimate depends on them")
    need('getenv("RX_VK_RT_SHELL")' in t and 'getenv("RX_VK_RT_ROOFKEEP")' in t and "vk: rt temple:" in t, "the start words or the status line")
    need("if (chosen != 0x9fu) return chosen;" in t, "a mask the owner chose (suncards) is changed")
    docs = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("Inside a building", "shell=0|1", "roofkeep=0|1", "vk: rt temple:", "light_ray_mask"):
        need(word in docs, "docs/ray-tracing.md does not say " + word)
    print("PASS rt temple: the words, the estimate of being inside and its hysteresis, the masks, the preload marking, the hooks, the docs")


if __name__ == "__main__":
    main()
