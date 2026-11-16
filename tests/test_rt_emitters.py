"""The lantern lights (gpu/vk/vk_rt_emitters.cpp, gpu/vk/rt_emitters_policy.h): the rules built as C++ and run on invented numbers
(tests/test_rt_emitters.cpp: the family and its refusals, the light's place, colour, radius and range worked by hand, the list's dedupe, cap and
ageing, the pick, the share of the passes' list), and, read from the sources, that the family is told as vk_rt_scene.cpp's emission_note tells it,
that the object's matrix is read as the scene's instances take it, that the hook in #727's file is two lines (an include and one call behind the
switch), that the lights join rt::lights() as marked sphere records and the game's lamp path (vk_rt_lamps.cpp, rt_lamp_visibility.frag) knows
nothing of them, that the Lamps picture's shader has the policy's filter and stop, and that the switches and the log line are documented. No
game, GPU or Vulkan.

python -I -B tests/test_rt_emitters.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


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

    # 1. the rules, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_emitters.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_emitters.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_emitters.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_emitters.cpp failed:\n" + r.stderr + r.stdout)
    margin = float(re.search(r"margin ([\d.]+)", r.stdout).group(1))

    policy = (VK / "rt_emitters_policy.h").read_text(encoding="utf-8")
    part = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_rt_emitters.h").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    lights = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    shaders = VK / "shaders"
    glsl = (shaders / "rt_lights.glsl").read_text(encoding="utf-8")
    lamp_shader = (shaders / "rt_show_lamps.comp").read_text(encoding="utf-8")
    show = (VK / "vk_rt_show.cpp").read_text(encoding="utf-8")
    show_policy = (VK / "rt_show_policy.h").read_text(encoding="utf-8")

    # 2. the family is emission_note's: the same words of constant buffer 5, the same ranges, the same size and the same mask texture
    emission = function(scene, "void emission_note(")
    need("constant_buffer_used_sizes[5] < 65536" in emission and "const uint32_t used = fs.info.constant_buffer_used_sizes[5];" in part and
         "if (c5_used < 65536) return kNotFamily;" in policy, "emitters: the family is not told by constant buffer 5's used size of 65536 as emission_note tells it")
    need("const float kf = w(79), jf = w(78), intensity = w(106), radius = std::clamp(w(72), 0.01f, 1.0f), power = w(75);" in emission and
         "const float kf = word(79), jf = word(78), intensity = word(106), power = word(75);" in policy and "std::clamp(word(72), kRadiusMin, kRadiusMax)" in policy and
         "kRadiusMin = 0.01f, kRadiusMax = 1.0f" in policy, "emitters: the glow's words are not emission_note's (79, 78, 106, 75, 72 clamped to 0.01 to 1)")
    need("kf >= 0 && kf < 7 && jf >= 0 && jf < 64 && intensity > 0 && power > 0" in emission and "kf >= 0 && kf < 7 && jf >= 0 && jf < 64 && intensity > 0 && power > 0" in policy,
         "emitters: the glow's ranges are not emission_note's")
    need("g.colour[i] = word(4 * g.j + 32 + i), g.point[i] = word(56 + i);" in policy and "const float c[3] = {w(4 * j + 32), w(4 * j + 33), w(4 * j + 34)};" in emission and
         "const float point[3] = {w(56), w(57), w(58)};" in emission, "emitters: the colour table's row and the point are not emission_note's")
    need("td.cbuf_index == 2 && td.cbuf_offset == (k < 6 ? 0x20 + 8 * k : 0x68) && td.type == Shader::TextureType::Color2D" in emission and
         "td.cbuf_index == 2 && td.cbuf_offset == rt_emitters::mask_offset(k) && td.type == Shader::TextureType::Color2D" in part and
         "return k < 6 ? 0x20 + 8 * k : 0x68;" in policy, "emitters: the mask texture is not emission_note's (c2 + 0x20 + 8k, 0x68 for 6, Color2D)")
    need("stage_cbuf_word(s, fs, 5, i * 4)" in part and "stage_cbuf_word(s, fs, 5, i * 4)" in emission, "emitters: c5 words are read as emission_note reads them")

    # 3. the place is the scene's instance: no block of a draw is read for it (the height field's patches and other families fill the same bindings with
    # other numbers: the first runs put lights at 0 111 -20), the matrix is the one the top level's instance gets, in the scene's own place lambda
    need("ub_read" in part and "ub_read" in function(part, "void dump(") and part.count("ub_read") == 1, "emitters: a block is read outside the log's dump")
    start = scene.index("const auto place = [&](const Note& n, const float* m, uint64_t reference,")
    placing = scene[start:scene.index("S.st_masks[", start)]   # (the lambda's default argument has braces of its own)
    need("std::memcpy(in.transform.matrix, m, 48);" in placing and
         "if (emitters::wanted() && !n.terrain && !n.skinned) emitters::place(GeoHash{}(n.g), m);" in placing and
         placing.index("std::memcpy(in.transform.matrix, m, 48);") < placing.index("emitters::place("),
         "scene: the light's place is not the matrix of the instance the top level gets, for a static draw")
    need("rt_emitters::make(k.glow, m, tuning(), k.slot, k.last_scale, e)" in function(part, "void place("), "emitters: place() does not make the light from the instance's matrix")

    # 4. the hooks in the scene's file: an include and three lines behind the switch (the glow after emission_note, the placing, the draws the scene leaves)
    need(len(re.findall(r"(?<![\w])emitters::", scene)) == 6 and scene.count('#include "vk_rt_emitters.h"') == 1, "scene: more than the include and three hooks of the lantern lights")
    note = function(scene, "void material_note(")
    need("    if (m.slot && fs) emission_note(S, s, *fs, m, gh, g);\n    if (emitters::wanted() && m.slot && fs) {" in note and
         "emitters::glow(gh, s, p, *fs, m.slot, last != S.emission_last.end() ? last->second.scale : nullptr);" in note and "emitters::lit_draw" not in scene,
         "scene: the glow's hook is not the lines after emission_note's call, with the last emission job's scale")
    need("if (lit && why != R_TAKEN && emitters::wanted()) emitters::refused(s, p, reason_names[why], d.instances, d.count);" in function(scene, "const auto leave = [&](Reason why) {"),
         "scene: the draws the scene leaves out are not reported to the lantern lights")
    need("void glow(uint64_t geo, const NvnState& s, const Program& p, const Stage& fs, uint32_t slot, const float* last_scale);" in header and
         "inline bool wanted() { return tuning().on; }" in header, "emitters: wanted() is not one load of the switch")
    need('getenv("RX_VK_RT_EMITTERS")' in part and "static const rt_emitters::Tuning t" in part and "tuning_from(lights_on()," in part, "emitters: the switches are not read once, with the lamp list's")
    need('getenv("RX_VK_RT_EMITTERS_LOG")' in part and "S.told_dump < log_most()" in part and "ubo[0][%u]" in part, "emitters: the block dump behind RX_VK_RT_EMITTERS_LOG")

    # 5. into rt::lights(): marked sphere records, the game's lamps first, behind wanted(); no pass of the game's own lamp path knows them
    need(len(re.findall(r"(?<![\w])emitters::", lights)) == 3 and "if (emitters::wanted()) {" in lights and "rt_emitters::plan(game_n, emitters::held())" in lights, "lights: the emitters are not added behind wanted() through the plan")
    need("const uint32_t n = rt_lights::gpu_bytes_of(records, S.bytes);" in lights and "S.bytes != S.sent" in lights, "lights: the buffer is not sent when its bytes changed")
    need(re.search(r"vkCmdUpdateBuffer\(cmd, S\.buffer, 0, S\.bytes\.size\(\), S\.bytes\.data\(\)\);[^\n]*\n\s*full_barrier\(cmd,", lights), "lights: the upload is not followed by a full barrier")
    need("g.type = rt_lights::kTypeSphere" in policy and "g.origin = rt_lights::kOriginEmitter" in policy, "emitters: the record is not a sphere marked as ours")
    need("constexpr uint32_t kOriginGame = 0, kOriginEmitter = 1;" in (VK / "rt_lights_policy.h").read_text(encoding="utf-8") and
         "const uint RT_LIGHT_ORIGIN_GAME = 0u;" in glsl and "const uint RT_LIGHT_ORIGIN_EMITTER = 1u;" in glsl, "the origin's values are not the shader's")
    for name in ("vk_rt_lamps.cpp", "shaders/rt_lamp_visibility.frag"):
        text = (VK / name).read_text(encoding="utf-8")
        need("emitter" not in text, name + ": the lamp shadows' path knows nothing of the lantern lights")
    need("l.colour = rt_light_colour(l);" in lamp_shader and "#define RT_LIGHTS_MATERIALS_BINDING 4" in lamp_shader and "w.storage_buffer(materials);" in function(show, "void draw_lamps(") and
         "rt_light_materials[4096u + min(uint(l.quad.x + 0.5), 4095u)]" in glsl and "g.quad[0] = static_cast<float>(e.slot);" in policy,
         "the Lamps picture does not take a lantern light's colour times its material's emission record")
    need("emitters" not in (VK / "vk_rt_lamps.cpp").read_text(encoding="utf-8"), "the lamp shadows read the game's list in the game's buffer: no lantern lights there")

    # 6. the Lamps picture: the filter and the stop are the policy's
    need("static const rt_show::LampFilter which = rt_show::lamp_filter_from(getenv(\"RX_VK_RT_SHOW_LAMPS\"));" in show and
         "pc.flags = static_cast<int32_t>(rt_show::lamp_flags(rules.fairy, which));" in show, "show: RX_VK_RT_SHOW_LAMPS is not read once into the flags")
    need("const bool ours = l.origin == RT_LIGHT_ORIGIN_EMITTER;" in lamp_shader and "(uint(pc.flags) >> 1) & 3u" in lamp_shader and
         "if ((which == 1u && ours) || (which == 2u && !ours)) continue;" in lamp_shader and
         "return (filter == kShowGame && emitter) || (filter == kShowEmitters && !emitter);" in show_policy and
         "return (fairy == 1 ? 1u : 0u) | static_cast<uint32_t>(filter) << 1;" in show_policy and
         "kShowAll = 0, kShowGame = 1, kShowEmitters = 2" in show_policy, "the lamps shader's filter is not the policy's")
    need("max(pc.stop.x, 1.0 / l.inv_radius + kEmitterMargin) : pc.stop.x;" in lamp_shader and "std::max(stop_x, radius + kEmitterShadowMargin)" in show_policy and
         ("const float kEmitterMargin = %.1f;" % margin) in lamp_shader, "the lamps shader's stop for a lantern light is not the policy's, or the margin differs")
    need("const uint count = min(rt_lights_head.x, 64u);" in lamp_shader, "the lamps shader's loop bound is the list's 64")

    # 7. the status line and the switches are written down
    need('"vk: rt emitters: frame %llu:' in part and "kLogEvery = 600" in policy and "++S.frames >= rt_emitters::kLogEvery" in part, "emitters: the status line every 600 frames")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for name in ("RX_VK_RT_EMITTERS", "RX_VK_RT_EMITTER_GAIN", "RX_VK_RT_EMITTER_CUTOFF", "RX_VK_RT_EMITTER_RANGE", "RX_VK_RT_EMITTER_KEEP", "RX_VK_RT_EMITTER_MAX", "RX_VK_RT_EMITTERS_LOG", "RX_VK_RT_SHOW_LAMPS", "vk: rt emitters:"):
        need("`%s" % name in docs, "docs/ray-tracing.md does not list " + name)
    need("## Lantern lights" in docs, "docs/ray-tracing.md has no Lantern lights section")
    print("PASS rt emitters: the rules on worked numbers, the family and the matrix as the scene's, the two hook lines, the marked records, the Lamps filter and stop, the switches documented")


if __name__ == "__main__":
    main()
