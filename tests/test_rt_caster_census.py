"""The casters' census (gpu/vk/rt_caster_census.h, vk_rt_casters.cpp; RX_VK_RT_CASTER_CENSUS=1): the comparison built as C++ and run on invented instances (tests/test_rt_caster_census.cpp), and that
the scene tells it what it places, the path mode's probe asks for the sun ray's instances in order and prints what placed the instance, and nothing of it changes an instance. No game, GPU or Vulkan.

python -I -B tests/test_rt_caster_census.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_caster_census.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_caster_census.cpp"), "-o", str(exe)], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_caster_census.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_caster_census.cpp failed:\n" + r.stderr + r.stdout)
    header = (VK / "rt_caster_census.h").read_text(encoding="utf-8")
    need("vulkan" not in header.lower().replace("nothing of vulkan here", ""), "rt_caster_census.h is free of Vulkan")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    for want in ("const bool census_frame = casters::begin(S.presents);", "if (census_frame && persist) T.make_all_urgent();", "casters::note(row, census_src, item,", "casters::note_mesh(", "casters::end(S.presents);",
                 "casters::note_static(", "casters::note_camera_models(", "std::string describe_scene_instance_sources(uint32_t index, bool brief)"):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    need(scene.count("casters::note_mesh(") == 2, "both mesh draws' instances are told")
    # the census changes no instance: it is told after the mask is set and the instance pushed
    place = scene[scene.index("const auto place = [&]("):]
    need(place.index("in.mask = n.late") < place.index("casters::note(row, census_src, item,"), "the census is told what place() made, after the mask is set")
    casters = (VK / "vk_rt_casters.cpp").read_text(encoding="utf-8")
    # a row is made field by field: a positional initializer of Row put a field before `real`, `real` took the present's number and indexed report_kept's arrays past their end (the check1 build's crash)
    need("set_row(S, row, make_row(" in casters and casters.count("make_row(") == 3 and "S.presents});" not in casters, "rows are made by make_row, never by a positional initializer")
    need("const size_t k = std::min<size_t>(r.real, kept::kReals - 1);" in casters and "r.real = real < kept::kReals ? real :" in casters, "a row's class is clamped where it is made and where it indexes")
    need('env_on("RX_VK_RT_CASTER_CENSUS")' in casters and "presents % 600 == 599" in casters and "report(S)" in casters, "the census is behind RX_VK_RT_CASTER_CENSUS and logs every 600 presents")
    policy = (VK / "rt_pt_policy.h").read_text(encoding="utf-8")
    shader = (VK / "shaders" / "rt_pt.comp").read_text(encoding="utf-8")
    need("kCntProbeSun = 675" in policy and "kCntWords == 772" in policy and "kCntProbeSun = 675u" in shader, "the probe's sun words are 675.. (after the eye ray's and the emission's) and the counters end at 772")
    need("((uint(pt.probe.w) & 0xffu) & ~0x80u)" in shader and shader.count("kCntProbeSun + list * 13u") >= 3, "the shader lists the sun ray's instances with the mask and without 0x80")
    path = (VK / "vk_rt_path.cpp").read_text(encoding="utf-8")
    need("describe_scene_instance_sources(s.eye_instance)" in path and "probe pixel's sun ray" in path, "the path mode's probe prints the source and the sun ray's instances")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("RX_VK_RT_CASTER_CENSUS" in docs and "vk: rt casters:" in docs and "probe pixel's sun ray" in docs, "docs/ray-tracing.md says the census and the probe's lines")
    print("ok: test_rt_caster_census")


if __name__ == "__main__":
    main()
