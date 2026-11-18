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
    need("mesh_flame_program(s, p, d, skinned, TargetFacts{true, v.width, v.height" in em and "return measured_flame_draw(s, p, d, v);" in em and "rt_flame_mesh::build(mr.places, mr.vertices, mr.strip, mesh)" in em and "t_measure.program = p.key, t_measure.slot = slot, t_measure.need = need, t_measure.area = area;" in em, "a draw the rule takes goes the mesh way: its triangles built and checked, its slot, rectangle and need told to the pass")
    need("const bool mesh = !evaluated && u.frag_hash != rt_emitters::kFlipbookHash;" in em and "skinned: a character's layer (an eye, a glint) is no light" in em and "no depth test: the interface or a screen effect" in em and "writes depth: not a layer over the world" in em, "the general rule: the refusals by the game's data, the flip-book family and the evaluated programs keep their own routes")
    need("o.location.count(15) ? 15u : 12u" in emit and "NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP" in emit, "the world place is location 15, else 12; a list or a strip of triangles")
    need("flame_measure_hook(cmd, k, p, at, now);" in path and "emitters::measure_take(p.key, &slot, &need, rect, &area, &behind)" in path and "fm_finish(cmd, k, now);" in path and "b.cmd == cmd" in path and "rt_flame_mesh::group_jobs(jobs, b.n)" in path, "the hook copies the colour before the first measured draw of a run and reduces after the last, in the same recording, with the draws' groups")
    need("emitters::measure_result(e.slot, rgb, r[3], e.frame, garea);" in path and "if (r[4] != e.slot) continue;" in path, "the result is read back later and checked against its slot")
    need("const float kChange = 1.0e-4, kScale = 256.0, kClamp = 8.0;" in comp and "const uint kMinPixels = 4u;" in comp and "materials.m[4096u + slot]" in comp and "const uint least = pc.mode == 2 ? max(need, kMinPixels) : kMinPixels;" in comp and "else if (pc.mode == 3) materials.m[4096u + slot] = vec4(0.0);" in comp, "the shader has the header's numbers, writes the slot's record by the group's mean times the draw's share, and holds a record the frame did not see in full")
    need("S.list.release_held(frame," in em and "release_flame_holds(S, frame, lamps);" in em and "S.list.held_keys(" in em and "e.hold = g_flame_hold.load();" in em, "a held flame is released by its place being in view with no draw, its lane slot kept in use")
    need("S.list.claim_held(p.key, mesh.centre, 0.8f, &lane_key, &merged)" in em and "rt_flame_mesh::projected_area_px(mesh.tris, v.view_proj" in em and "rt_emitters::has_lamp(p, lamps, nullptr, nullptr, rt_emitters::kFlameConfirm)" in em, "a partly covered flame holds its last full record; a game lamp keeps a held flame; the same flame is one light")
    pt = (SH / "rt_pt.comp").read_text(encoding="utf-8")
    need("e *= rt_emissive_flame_gain();" in pt and "float rt_emissive_flame_gain()" in (SH / "rt_lights_emissive.glsl").read_text(encoding="utf-8"), "the flames' own strength beside the glow strength")
    need("d2 = dot(d, d) + area * (1.0 / kPi);" in pt, "the flame's near field is bounded by the disc form")
    need("a.w & 2u" in comp and "S.behind_slot[lane] = ghash;" in em and "e.glass_sky = true;" in em and "kEmissiveHasSky" in (SH / "rt_pt.comp").read_text(encoding="utf-8"), "an opaque glass pane's sky is the colour measured behind its draw, held with the entry; the shader uses it instead of the area's cube")
    need("folded colour exactly white 1 1 1" in em and "the camera's space, not the world's" in em and "never seen: its pixels never change" in em and "census_empty" in em, "the census lists only what radiates; a place in the camera's space, a neutral white fold and a draw never seen are refused")
    need("no light, no stand-in light" in em and "if (e.withheld) {" in em, "a draw withheld from the emission records is no light at all, no stand-in light either")
    need("if (path_reach_) continue;" in (VK / "rt_light_grid.h").read_text(encoding="utf-8") and "g_stand_in_pixels" in em and "emitters::note_stand_in_pixels(c.w[pol::kCntLightGave]);" in path, "no stand-in light exists in the path-traced mode; the census totals the light that is not from the list")
    need("kBuiltinMeshFlames[] = {0xa2debe06673a442cull, 0xc9e980fbc3f581c6ull, 0xba32962d41ba50faull}" in em and "if (!g_emit_auto.load())" in em, "the built-in list stands only while the general rule is off")
    need("void census_tell(State& S) {" in em and "TAKEN" in em and "REFUSED" in em and "S.refused[m.program]" in em and "m.steady = m.steady_run >= rt_emitters::kSteadyRun;" in em, "the census says what was taken and what was refused and why; the evidence refuses a faint program and finds the steady ones")
    print("the pieces are where they are read")


if __name__ == "__main__":
    main()
