"""The panes of the lights we make, the live words of the control file and the day's rules (gpu/vk/rt_emitters_policy.h, rt_emit_islands.h, rt_light_grid.h, vk_rt_emitters.cpp,
shaders/rt_lights_panes.glsl, rt_show_lamps.comp, rt_di_def.comp): the pure parts built as C++ and run (tests/test_rt_panes.cpp), that the shaders read the pane region as the grid writes it
and their ray goes to a pane only under `panes=point` (bit 8 of the mask, which the rays' own mask never sees), that the live words are read once a frame from the lamp shadows' file,
and that the words are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_panes.py [--cxx g++]
"""
import argparse
import re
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


def function(text, marker):
    start = text.index(marker)
    depth = 0
    for at in range(text.index("{", start), len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated: " + marker)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_panes.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_panes.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_panes.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_panes.cpp failed:\n" + r.stderr + r.stdout)

    glsl = (SH / "rt_lights_panes.glsl").read_text(encoding="utf-8")
    policy = (VK / "rt_emitters_policy.h").read_text(encoding="utf-8")
    grid = (VK / "rt_light_grid.h").read_text(encoding="utf-8")
    lights_glsl = (SH / "rt_lights.glsl").read_text(encoding="utf-8")
    need("rt_pane" not in lights_glsl and "kPatch" not in lights_glsl, "rt_lights.glsl is not changed: the shaders that include it and do not read the grid keep their headers")
    # 1. the shader reads what the grid writes
    need("const uint kPatchWords = 12u;" in glsl and "kPatchWords = 12;" in policy and "kPatchesMax = 8;" in policy and "const float kPaneFront = 0.05;" in glsl and "kPaneFront = 0.05f;" in policy,
         "the shader's constants are the policy's")
    need("rt_grid[7] + index * kPatchWords" in glsl and "out.head[7] = pane_region_word(p);" in grid, "the pane region starts at the header's word 7")
    need("floatBitsToUint(l.cone.y)" in glsl and "floatBitsToUint(l.cone.x)" in glsl and "std::memcpy(&g.cone[0], &first, 4), std::memcpy(&g.cone[1], &count, 4);" in grid,
         "a light's pane count and first pane are in its cone words, as bits")
    need("o[c] = pt.c[c], o[4 + c] = pt.u[c], o[8 + c] = pt.v[c];" in grid and "o[3] = pt.area;" in grid, "a pane's words are centre, area, u, v")
    need("k.centre = vec3(uintBitsToFloat(rt_grid[w]), uintBitsToFloat(rt_grid[w + 1u]), uintBitsToFloat(rt_grid[w + 2u]));" in glsl and "k.u = vec3(uintBitsToFloat(rt_grid[w + 4u])" in glsl
         and "k.v = vec3(uintBitsToFloat(rt_grid[w + 8u])" in glsl, "the shader reads the words in that order")
    need("const float s = uu > 1e-12 ? clamp(dot(d, k.u) / uu, -1.0, 1.0) : 0.0;" in glsl and "std::clamp((d[0] * k.u[0] + d[1] * k.u[1] + d[2] * k.u[2]) / uu, -1.0f, 1.0f) : 0.0f;" in policy,
         "the nearest point is the policy's")
    need("max(rt_pane(first + k).area, 1e-6)" in glsl and "std::max(k[i].area, 1e-6f)" in policy and "xi.z * total < run" in glsl and "pick * total < run" in policy, "the pick by area is the policy's")
    need("target += l.direction * kPaneFront;" in glsl and glsl.count("l.direction * kPaneFront") == 2, "a ray ends in front of the pane, along the light's normal")
    # 2. the cut and floor helpers are the deferred way's, written inline there
    deferred = (SH / "rt_di_def.comp").read_text(encoding="utf-8")
    need("bool rt_light_traces(float w, float wsum, float cut, bool heaviest) { return cut <= 0.0 || heaviest || w >= cut * wsum; }" in glsl and "cut <= 0.0 || j == heavy || w[j] >= cut * wsum" in deferred,
         "the shared rule to trace is the deferred way's")
    need("floor_value > 0.0 && scale * wsum < floor_value * own_luma" in glsl and "fl > 0.0 && pc.stop.w * wsum < fl * luma(imageLoad(scene, g).rgb)" in deferred, "the shared floor is the deferred way's")
    need("wtraced > 0.0 ? wvis / wtraced : 1.0" in glsl and "wtraced > 0.0 ? wvis / wtraced : 1.0" in deferred, "the shared mean visibility is the deferred way's")
    rt_pt = (SH / "rt_pt.comp").read_text(encoding="utf-8")
    need('#include "rt_lights_panes.glsl"' in rt_pt and "rt_pane_target_sample(" in rt_pt and "rt_pane_target_closest(" not in rt_pt, "rt_pt.comp (the path agent's) includes the panes' functions and takes the sampling one: the pass accumulates, so a random pane point a frame")
    # 3. the passes: the ray goes to a pane only under bit 8 of the mask, which the ray's own mask never sees
    lamps = (SH / "rt_show_lamps.comp").read_text(encoding="utf-8")
    injected = (SH / "rt_di.comp").read_text(encoding="utf-8")
    for name, text in (("rt_show_lamps.comp", lamps), ("rt_di_def.comp", deferred)):
        need('#include "rt_lights.glsl"\n#include "rt_lights_panes.glsl"' in text, name + ": the panes' functions after the lights'")
        need("rayQueryInitializeEXT(q, tlas, RAYS, pc.mask & 0xffu, from, start, dir, end);" in text, name + ": the ray's mask is its low 8 bits")
        need("if ((pc.mask & 0x100u) != 0u) {" in text and "rt_pane_target_closest(l, P, target)) return lamp_visible(P, target, 0.0);" in text and "return lamp_visible(P, l.position, stop_x);" in text,
             name + ": panes=point to the nearest point of the nearest pane, else the light's place as before")
    need(function(injected, "float lamp_visible(") == function(lamps, "float lamp_visible(") == function(deferred, "float lamp_visible("), "the three passes' rays are one function")
    need("rt_light_visible" not in injected and "rt_pane" not in injected, "the injected way's pass is as it was: only its ray's mask is read as 8 bits, like the others'")
    need("light_visible(l, P, stop_j)" in deferred and "light_visible(l, P, stop1)" in deferred and "lamp_visible(P, l.position" not in function(deferred, "void main() {"), "the deferred way's two loops use it")
    need("return e * light_visible(l, P, stop_x);" in lamps, "the Lamps picture uses it")
    show = (VK / "vk_rt_show.cpp").read_text(encoding="utf-8")
    defcpp = (VK / "vk_rt_di_def.cpp").read_text(encoding="utf-8")
    need("rules.mask | (emitters::panes_point() ? 0x100u : 0u)" in show and "rules.mask | (emitters::panes_point() ? 0x100u : 0u)" in defcpp, "both passes put panes=point in bit 8 of the mask")
    # 4. the live words: read once a frame from the lamp shadows' file by the lights' own code, applied where the lights are made and given
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    need('getenv("RX_VK_RT_LAMPS_CTL")' in function(em, "void poll_ctl(") and "rt_emitters::apply_live_text(text, now)" in function(em, "void poll_ctl("), "the words are read from the lamp shadows' file")
    frame = function(em, "void grid_frame(")
    need(frame.index("poll_ctl(S);") < frame.index("S.list.eligible(") < frame.index("apply_live(S, frame, eligible);") < frame.index("S.book.update("), "once a frame, before the lights are given")
    need("rt_emitters::relative_cutoff(S.live.relcut, S.scene_light)" in frame, "the relative cutoff reaches the grid's book")
    need("const bool panes = tuning().panes && g_pane_lights.load();" in function(em, "void draw("), "panelights= is live over RX_VK_RT_PANES")
    need("gap_now(S)" in function(em, "void pane_draw(") and "clear_islands(S);" in function(em, "void poll_ctl(") and "S.islands.clear(), S.evidence.clear();" in em and "drop_panes()" in function(em, "void poll_ctl("), "islandgap= is live: the panes are made again")
    need("S.live.keep >= 0 ? S.list.age(frame, S.live.keep > 0 ? rt_emitters::keep_gone(static_cast<uint32_t>(S.live.keep)) : 0u) : S.list.age(frame, tuning().keep)" in em, "keep= over the environment's")
    lights = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    need("if (emitters::wants_light_block()) emitters::note_light_block(s);" in function(lights, "void lights_note_draw("), "the light block is read for relcut= only when it is asked for")
    need("io.panes_changed && !io.panes.empty() && io.head.size() == 8" in lights and "update_words(cmd, S.grid_buffer, io.head[7], io.panes.data(), io.panes.size());" in lights, "the pane region is written when it changed")
    need("S.probes[p.key] = probe_of(" in em and "its draw the first time" in em, "the list tells how a program's draw looked")
    # 5. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for word in ("panes=point", "panes=centre", "panelights=", "islandgap=", "relcut=", "keep=", "paneflat=", "panemax=", "rt_lights_panes.glsl", "7b79f7353d5c033d", "its draw the first time"):
        need(word in doc, "docs/ray-tracing.md: " + word)


if __name__ == "__main__":
    main()
