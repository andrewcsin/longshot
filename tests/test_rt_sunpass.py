"""The sun through a confirmed opening (gpu/vk/rt_sunpass.h, tests/test_rt_sunpass.cpp): the set's life, the mask for each ray kind, a door of the same block kept out, the no-double-count rule; and that the hooks are where the design
says (the emitters' word and set, the scene's marked block, the light's flag, the shader's two uses and its counters).

python -I -B tests/test_rt_sunpass.py [--cxx g++]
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
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_sunpass.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_sunpass.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_sunpass.cpp failed:\n%s%s" % (r.stderr, r.stdout))
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    sc = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    pt = (VK / "shaders" / "rt_pt.comp").read_text(encoding="utf-8")
    glsl = (VK / "shaders" / "rt_lights_emissive.glsl").read_text(encoding="utf-8")
    grid = (VK / "rt_light_grid.h").read_text(encoding="utf-8")
    need("rt_sunpass::Set sun_set;" in em and "S.sun_set.confirm(" in em and "S.sun_set.expire(" in em and "S.sun_set.clear()" in em and "bool sun_passes_box(" in em, "the emitters keep the set: confirm, expire, clear, the box test")
    need("emitters::sun_pass_active()" in sc and "emitters::sun_passes_box(n.object, lo, hi)" in sc and "rt_sunpass::kPassMask" in sc and sc.count("THE SUN THROUGH A CONFIRMED OPENING") == 1, "the scene's intake has one marked block of its own")
    need("kEmissiveSunPasses = 256u" in glsl and "(em.flags & kEmissiveSunPasses) == 0u" in pt and "counts.c[788]" in pt and "counts.c[787]" in pt and "(pt.frame.z & 128) != 0" in pt, "the shader drops the sun's part for a pane that passes it and counts")
    need("kSunPasses = 256" in (VK / "rt_emissive.h").read_text(encoding="utf-8") and "sun_passes" in grid, "the light's flag")
    print("ok")


if __name__ == "__main__":
    main()
