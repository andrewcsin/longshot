"""The emissive triangles of the lights we make, for the path mode to aim rays at (gpu/vk/rt_emissive.h, rt_light_grid.h, rt_emit_islands.h, vk_rt_emitters.cpp, shaders/rt_lights_emissive.glsl): the
pure parts built as C++ and run (tests/test_rt_emissive.cpp), that the shader reads the region as the C++ writes it, where the region lives, what the hooks are, and that the interface is documented.
No game, GPU or Vulkan.

python -I -B tests/test_rt_emissive.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_emissive.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_emissive.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_emissive.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_emissive.cpp failed:\n" + r.stderr + r.stdout)

    glsl = (SH / "rt_lights_emissive.glsl").read_text(encoding="utf-8")
    head = (VK / "rt_emissive.h").read_text(encoding="utf-8")
    grid = (VK / "rt_light_grid.h").read_text(encoding="utf-8")
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    lights = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    # 1. the shader's constants and reads are the header's
    need("kHeadWords = 16, kSlotWords = 128, kLightWords = 16, kTriWords = 12;" in head and "kEmissiveHead = 16u, kEmissiveSlotWords = 128u, kEmissiveLightWords = 16u, kEmissiveTriWords = 12u;" in glsl, "the layout's constants")
    need("kOneSided = 1,    " in head and "kEmissiveOneSided = 1u, kEmissiveHasSlot = 2u, kEmissiveGuess = 4u, kEmissiveEstimate = 4u, kEmissiveBulb = 8u, kEmissiveClosed = 16u, kEmissiveTwoSided = 32u, kEmissiveBothFaces = 64u, kEmissiveHasSky = 128u, kEmissiveSunPasses = 256u;" in glsl, "the flags")
    need("rt_grid[7] + ((rt_grid[4] - 8u) / 20u) * kEmissivePaneLight" in glsl and "kEmissivePaneLight = 96u" in glsl and "kPaneLightWords = rt_emitters::kPatchesMax * rt_emitters::kPatchWords" in grid and
         "emissive_region_word(const Params& p) { return pane_region_word(p) + p.capacity * kPaneLightWords; }" in grid, "the region is after the pane region, found by the header's words 7 and 4")
    need("rt_grid[e + 3u] + light * kEmissiveLightWords" in glsl and "rt_grid[e + 4u]" in glsl and "out.words[3] = kHeadWords + kSlotWords, out.words[4]" in head, "the records and the triangles are where the header says")
    need("xi.y < uintBitsToFloat(rt_grid[wk + 7u]) ? k : rt_grid[wk + 11u]" in glsl and "xi[1] < prob ? k : b.words[tri(k) + 11]" in head, "the alias pick is the C++'s")
    need("const float r = sqrt(xi.z), u = 1.0 - r, t3 = xi.w * r, t2 = r - t3;" in glsl and "const float r = std::sqrt(xi[2]), u = 1.0f - r, w = xi[3] * r, t = r - w;" in head, "the point in the triangle is the C++'s")
    need("(rt_grid[e + kEmissiveHead + slot / 32u] >> (slot % 32u)) & 1u" in glsl and "out.words[kHeadWords + s.slot / 32] |= 1u << (s.slot % 32)" in head, "the slot bits")
    need('#include "rt_lights_emissive.glsl"' in (SH / "rt_pt.comp").read_text(encoding="utf-8"), "rt_pt.comp (the path agent's) includes it after the panes' and calls rt_emissive_sample (emitsample)")
    # 2. the data: where it is made, written and given
    need("S.emissive" not in em and "io.emissive = S.book.emissive().words;" in em and "update_words(cmd, S.grid_buffer, io.head[7] + io.capacity * rt_emitters::kPatchesMax * rt_emitters::kPatchWords, io.emissive.data(), io.emissive.size());" in lights,
         "the region is written into the grid's buffer when it changed")
    need("emitters::note_draw_slot(m.slot," in scene and "S.window_slots.count(gh) != 0 || (S.emission_owner.count(m.slot) != 0 && S.emission_owner[m.slot] == gh)" in scene, "the scene tells the slot of the draw's lights, and whether it has a record")
    need("e.withheld = !guided && e.kind == rt_emitters::kWindow && (!rt_emitters::window_emission_ok(pd.pane_flat" in em and "if (e.withheld) continue;" in grid, "a withheld draw is not in the list")
    need("rt_emissive::icosphere(e.place, e.drawn_radius, *ball);" in grid and "e.drawn_radius = d.radius;" in (VK / "rt_emitters_policy.h").read_text(encoding="utf-8"), "a bulb's ball is made from its place and drawn radius")
    need("the emissive list (what the path mode aims rays at)" in em, "the status line")
    need("float rt_emissive_cos_bound(float a, float s)" in glsl and "rt_emissive_cos_bound(dot(N, L), s)" in glsl and "rt_emissive_cos_bound(dot(em.normal, -L), s)" in glsl, "the target's cosines are bounded over the light's extent")
    need("float rt_emissive_cos_e(vec3 np, vec3 Lv)" in glsl and "return max(dot(np, -Lv), 0.0);" in glsl, "a back face is refused by the sign")
    need("bool rt_emissive_cell_samples_slot(uvec2 cell, uint slot)" in glsl, "a hit counts unless the vertex before could have sampled the light")
    need("if (path_reach_) now.back().range = std::max(now.back().range, emissive_reach(" in grid and "S.book.set_path_reach(on);" in em, "the path mode lists a light where its record's power reaches")
    need("candidates the cap left out" in em or "left out by the cap" in em, "the cap's cut is told")
    need("uint rt_emissive_cell_count(uvec2 cell)" in glsl and "rt_grid[e + rt_grid[e + 8u] + (cell.x - rt_grid[5])] >> 16" in glsl and "list[c.first + k] = ranked[k].second | (k == 0 ? n << 16 : 0u);" in head,
         "the cell lists: the shader reads what the C++ writes")
    need("e.kind == rt_emitters::kBulb && e.glass_tris" in grid and "b.e.glass_tris = g.e.tris" in (VK / "rt_emitters_policy.h").read_text(encoding="utf-8"), "a bulb with its glass merged in is the glass's triangles")
    # 3. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for word in ("Emissive triangles", "rt_lights_emissive.glsl", "rt_emissive_sample", "rt_emissive_target", "rt_emissive_slot_sampled", "alias table", "the emissive list"):
        need(word in doc, "docs/ray-tracing.md: " + word)


if __name__ == "__main__":
    main()
