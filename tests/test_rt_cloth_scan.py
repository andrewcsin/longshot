"""The cloth probe (gpu/vk/rt_cloth_scan.h, vk_rt_cloth.cpp; RX_VK_RT_CLOTH_PROBE=1): the SPIR-V scan built as C++ and run on hand-made modules (tests/test_rt_cloth_scan.cpp: a position moved by a sine of a
uniform word is found, with its word; a sine of an attribute alone or no sine is not; through a variable), and that the scene hooks it without changing a draw: the probe is behind the switch, reads the vertex
stages of programs translated in this run and of the program cache, notes the draws taken as static models, and says its finding in the path mode's probe line. No game, GPU or Vulkan.

python -I -B tests/test_rt_cloth_scan.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_cloth_scan.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_cloth_scan.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_cloth_scan.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_cloth_scan.cpp failed:\n" + r.stderr + r.stdout)
    header = (VK / "rt_cloth_scan.h").read_text(encoding="utf-8")
    need("vulkan" not in header.lower().replace("nothing of vulkan here", ""), "rt_cloth_scan.h is free of Vulkan")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    cloth = (VK / "vk_rt_cloth.cpp").read_text(encoding="utf-8")
    need('env_on("RX_VK_RT_CLOTH_PROBE")' in cloth, "the probe is behind RX_VK_RT_CLOTH_PROBE")
    need("cloth::program_translated(p.key, p.variant, spirv[k]);" in scene and "program_cache_each(" in cloth, "the vertex stages of programs translated in this run and of the program cache are scanned")
    need("cloth::note_draw(facts);" in scene and "if (cloth::on() && !n.skinned) {" in scene, "the draws taken as static models are noted")
    need(scene.index("cloth::note_draw(facts);") < scene.index("if (static_map) keep_static(n);"), "noted before the draw is kept: the probe changes no draw")
    need("cloth::end_frame(S.presents);" in scene, "the line every 600 presents")
    casters = (VK / "vk_rt_casters.cpp").read_text(encoding="utf-8")
    need("cloth::describe(r.item.program)" in casters, "the path mode's probe line carries the cloth probe's account")
    need("its vertex stage moves the position by a sine" in cloth and "it has a joint attribute the skinned test did not take" in cloth, "the two findings the probe line says")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("RX_VK_RT_CLOTH_PROBE" in docs and "vk: rt cloth:" in docs, "docs/ray-tracing.md says the probe and its lines")
    print("ok: test_rt_cloth_scan")


if __name__ == "__main__":
    main()
