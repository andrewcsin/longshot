"""The flame census (gpu/vk/rt_flame_census.h, vk_rt_emitters.cpp, vk_rt_emit.cpp): the lines built as C++ and run (tests/test_rt_flame_census.cpp), that the hooks are where the census reads them and
that the switch and the lines are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_flame_census.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SH = VK / "shaders"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_flame_census.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_flame_census.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_flame_census.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_flame_census.cpp failed:\n" + r.stderr + r.stdout)
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    emit = (VK / "vk_rt_emit.cpp").read_text(encoding="utf-8")
    pol = (VK / "rt_emitters_policy.h").read_text(encoding="utf-8")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("if (g_census.load()) census_draw(s, p, d);" in em, "the census is asked of each blended draw, before the recogniser's tests")
    need("RX_VK_RT_FLAME_CENSUS" in em and 'flamecensus=' in pol, "the switch: the environment's word and the control file's")
    need("flame census: program" in (VK / "rt_flame_census.h").read_text(encoding="utf-8") and "S.census.clear();" in em, "the lines are told once an interval and the rows start again")
    need("memory_read_as_submitted(addr + at, rec, bytes)" in emit and "bool particle_look(" in emit, "the records are read on the CPU as the census of the instanced draws reads them")
    need("return void(particle_flame_draw(s, p, d, v));" in em and "bool particle_places(" in emit and "make_particle_flame(pd, tuning()" in em, "a particle system's draw is read for its live particles and made a flame or refused")
    need("the particle flame table" in docs.lower() and "a2debe06673a442c" in docs, "the torch run's table is documented")
    need("flamecensus=1" in docs and "flame census: program" in docs, "the census is documented")
    print("PASS flame census: the lines, the cap, the hooks and the switch documented")


if __name__ == "__main__":
    main()
