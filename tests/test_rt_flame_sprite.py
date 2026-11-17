"""The flip-book flame sprites as lights (gpu/vk/rt_flame_sprite.h, rt_light_grid.h, vk_rt_emitters.cpp, vk_rt_scene.cpp, shaders/rt_flame_emit.comp): the checks and the cheap path built as C++ and run
(tests/test_rt_flame_sprite.cpp), and that the pieces are where they are read. No game, GPU or Vulkan.

python -I -B tests/test_rt_flame_sprite.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_flame_sprite.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_flame_sprite.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_flame_sprite.cpp did not build:" + chr(10) + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_flame_sprite.cpp failed:" + chr(10) + r.stderr + r.stdout)
        print(r.stdout.strip().replace("ok", "").strip())
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    comp = (SH / "rt_flame_emit.comp").read_text(encoding="utf-8")
    glsl = (SH / "rt_lights_emissive.glsl").read_text(encoding="utf-8")
    need("flipbook_draw(s, p, d, v);" in em and "rt_flame_sprite::check(sp)" in em and "S.list.note(frame, e, S.stats, &is_new)" in em, "a family draw's sprites are checked and noted as lanes")
    need("flame_sprite_note(S, s, p);" in scene and "make_flame_emit(S)" in scene and "VK_IMAGE_VIEW_TYPE_2D_ARRAY" in scene, "the scene queues and runs the sprites' jobs")
    need("clamp(floor(pc.layer + 0.5), 0.0, float(layers - 1))" in comp and "for (int y = 0; y < 8; y++)" in comp and "min(pc.slot, 4095u)" in comp and "isnan(e)" in comp, "the job's indices are clamped, its loops fixed, its result finite")
    need("float rt_emissive_cos_emit(uint flags, vec3 np, vec3 Lv)" in glsl and "(flags & kEmissiveTwoSided) != 0u ? 1.0" in glsl, "the direction rule is one function")
    need("flames=0" in em or "flames_mode() == 0" in em, "flames=0 switches it all off")
    print("PASS flame sprites: the checks, the quad, the stack's transmittance, the cheap path, the job's bounds and the direction rule")


if __name__ == "__main__":
    main()
