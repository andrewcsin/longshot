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
    need("if (plan.blend_paths && mesh_flame_program(s, p)) return measured_flame_draw(s, p, d, v);" in em and "rt_flame_mesh::build(mr.places, mr.vertices, mr.strip, mesh)" in em and "t_measure.program = p.key, t_measure.slot = slot, t_measure.need = need;" in em, "a named program of another family goes the mesh way: its triangles built and checked, its slot told to the pass")
    need("u.frag_hash != rt_emitters::kFlipbookHash" in em, "the flip-book family keeps its sprite route, any other named program is a mesh")
    need("o.location.count(15) ? 15u : 12u" in emit and "NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP" in emit, "the world place is location 15, else 12; a list or a strip of triangles")
    need("flame_measure_hook(cmd, k, p, at, now);" in path and "emitters::measure_take(p.key, &slot, &need)" in path and "fm_dispatch(cmd, k, done.job, 1);" in path and "done.cmd == cmd" in path, "the hook copies the colour before a measured draw and reduces after the next draw, in the same recording")
    need("emitters::measure_result(e.slot, rgb, r[3], e.frame);" in path and "if (r[4] != e.slot) continue;" in path, "the result is read back later and checked against its slot")
    need("const float kChange = 1.0e-4, kScale = 256.0, kClamp = 8.0;" in comp and "const uint kMinPixels = 4u;" in comp and "materials.m[4096u + min(pc.slot, 4095u)]" in comp, "the shader has the header's numbers and writes the slot's record")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("emitters::draw_offscreen(s, p, d, at.width, at.height" in scene and "emitters::measure_wanted() && !(at.n >= 1" in scene, "a named flame drawn into a layer other than the scene's is looked at, before the scene's early return")
    comp_text = comp
    need("else if (pc.mode == 3) materials.m[4096u + min(pc.slot, 4095u)] = vec4(0.0);" in comp_text and "const uint least = pc.mode == 2 ? max(pc.need, kMinPixels) : kMinPixels;" in comp_text and "emitters::flame_hold() ? 2 : 3" in path, "a covered flame keeps its record (mode 2); flamehold=0 is the old rule (mode 3)")
    need("S.list.release_held(frame," in em and "release_flame_holds(S, frame, lamps);" in em and "S.list.held_keys(" in em and "e.hold = g_flame_hold.load();" in em, "a held flame is released by its place being in view with no draw, its lane slot kept in use")
    pt = (SH / "rt_pt.comp").read_text(encoding="utf-8")
    need("e *= rt_emissive_flame_gain();" in pt and "float rt_emissive_flame_gain()" in (SH / "rt_lights_emissive.glsl").read_text(encoding="utf-8"), "the flames' own strength beside the glow strength")
    need("emitters::measure_take(p.key, &slot, &need)" in path and "rt_flame_mesh::projected_area_px(mesh.tris, v.view_proj" in em and "rt_emitters::has_lamp(p, lamps, nullptr, nullptr, rt_emitters::kFlameConfirm)" in em, "a partly covered flame holds its last full record; a game lamp keeps a held flame")
    need("S.list.claim_held(p.key, mesh.centre, 0.8f, &lane_key, &merged)" in em and "d2 = dot(d, d) + area * (1.0 / kPi);" in (SH / "rt_pt.comp").read_text(encoding="utf-8"), "the same flame is claimed, not stacked; the flame's near field is bounded by the disc form")
    need("kBuiltinMeshFlames[] = {0xa2debe06673a442cull, 0xc9e980fbc3f581c6ull, 0xba32962d41ba50faull}" in em, "the torch's program is a flame mesh without a word")
    print("the pieces are where they are read")


if __name__ == "__main__":
    main()
