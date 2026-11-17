"""A flame drawn as a mesh, its colour measured from the picture (gpu/vk/rt_flame_mesh.h, vk_rt_emit.cpp, vk_rt_emitters.cpp, vk_rt_path.cpp, shaders/rt_flame_measure.comp): the checks and the reduction built as C++ and run
(tests/test_rt_flame_mesh.cpp), and that the pieces are where they are read. No game, GPU or Vulkan.

python -I -B tests/test_rt_flame_mesh.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_flame_mesh.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_flame_mesh.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_flame_mesh.cpp did not build:" + chr(10) + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_flame_mesh.cpp failed:" + chr(10) + r.stderr + r.stdout)
        print(r.stdout.strip().replace("ok", "").strip())
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    emit = (VK / "vk_rt_emit.cpp").read_text(encoding="utf-8")
    path = (VK / "vk_rt_path.cpp").read_text(encoding="utf-8")
    comp = (SH / "rt_flame_measure.comp").read_text(encoding="utf-8")
    need("if (plan.blend_paths && mesh_flame_program(s, p)) return measured_flame_draw(s, p, d, v);" in em and "rt_flame_mesh::build(mr.places, mr.vertices, mr.strip, mesh)" in em and "t_measure.program = p.key, t_measure.slot = slot;" in em, "a named program of another family goes the mesh way: its triangles built and checked, its slot told to the pass")
    need("u.frag_hash != rt_emitters::kFlipbookHash" in em, "the flip-book family keeps its sprite route, any other named program is a mesh")
    need("o.location.count(15) ? 15u : 12u" in emit and "NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP" in emit, "the world place is location 15, else 12; a list or a strip of triangles")
    need("flame_measure_hook(cmd, k, p, at, now);" in path and "emitters::measure_take(p.key, &slot)" in path and "fm_dispatch(cmd, k, done.job, 1);" in path and "done.cmd == cmd" in path, "the hook copies the colour before a measured draw and reduces after the next draw, in the same recording")
    need("emitters::measure_result(e.slot, rgb, r[3]);" in path and "if (r[4] != e.slot) continue;" in path, "the result is read back later and checked against its slot")
    need("const float kChange = 1.0e-4, kScale = 256.0, kClamp = 8.0;" in comp and "const uint kMinPixels = 4u;" in comp and "materials.m[4096u + min(pc.slot, 4095u)]" in comp, "the shader has the header's numbers and writes the slot's record")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("emitters::draw_offscreen(s, p, d);" in scene and "emitters::measure_wanted() && !(at.n >= 1" in scene, "a named flame drawn into a layer other than the scene's is looked at, before the scene's early return")
    print("the pieces are where they are read")


if __name__ == "__main__":
    main()
