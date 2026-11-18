"""The emitter lights (gpu/vk/vk_rt_emitters.cpp, gpu/vk/rt_emitters_policy.h): the rules built as C++ and run on numbers read from the census logs
(tests/test_rt_emitters.cpp: which unlit draws are bulbs and why others are not, the blend's weight, the light's colour, radius and range worked by hand,
a game lamp near a bulb, the list's dedupe, cap, ageing and the area's end, the pick, the share of the passes' list), and, read from the sources, that a
bulb's place is its own vertices through the object block's matrix with no origin added (the lit programs' vertex stages add words 16 to 18, the bulb's
does not), that the census still adds it, that the hooks in #727's file are an include and two lines behind the switch, that the lights join rt::lights()
as marked sphere records and the game's lamp path (vk_rt_lamps.cpp, rt_lamp_visibility.frag) knows nothing of them, that the Lamps picture's shader has the
policy's filter and stop, and that the switches and the log lines are documented. No game, GPU or Vulkan.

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
    census = (VK / "vk_rt_emit.cpp").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    lights = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    shaders = VK / "shaders"
    glsl = (shaders / "rt_lights.glsl").read_text(encoding="utf-8")
    lamp_shader = (shaders / "rt_show_lamps.comp").read_text(encoding="utf-8")
    show = (VK / "vk_rt_show.cpp").read_text(encoding="utf-8")
    show_policy = (VK / "rt_show_policy.h").read_text(encoding="utf-8")

    # 2. the bulb: blended draws only, a program with nothing but draw words in its colour, the matrix of the object block without its origin
    draw = function(part, "void draw(")
    bulb = function(part, "void bulb_draw(")
    need("draw_plan(skinned, (s.color.blend_en & 1) != 0" in draw and "bulb_draw(s, p, d, v);" in draw and "emit::unlit_of(s, p, u)" in bulb and "emit::bounds_of(s, d, false)" in bulb and
         "bounds_of(s, d, true)" in census, "emitters: a bulb's place is the bounds through the object block's matrix with no origin added (the census adds it)")
    need("Bounds bounds_of(const NvnState& s, const DrawArgs& d, bool add_origin)" in census and "if (add_origin) b.m[3] += block[16], b.m[7] += block[17], b.m[11] += block[18];" in census and
         "const nvn_p_bind_buf& object = s.ubo[0][1];" in census, "census: the object block is ubo[0][1], its words 16 to 18 added only when asked")
    unlit = function(census, "bool unlit_of(")
    need("pg.e.verdict != re::Verdict::kUnlit || pg.e.dep != re::Dep::kSolid" in unlit and "fs->info.texture_descriptors.empty()" in unlit and
         "constant_buffer_used_sizes[5]" in unlit and "out.alpha = f.alpha" in unlit and "s.blend[0].src_rgb" in unlit, "emitters: the program test or what it reads of the draw changed")
    need("alpha" in function(function(census, "bool unlit_of("), "bool unlit_of("), "census: the alpha is read")
    need("if (e.alpha != kNone)" in (VK / "rt_emit_eval.h").read_text(encoding="utf-8") and "out.alpha = simplify.go(alpha_raw)" in (VK / "rt_emit_spirv.h").read_text(encoding="utf-8"),
         "the analysis does not keep the output's alpha")
    need("kBlendOne = 0x2, kBlendSrcAlpha = 0x5, kBlendOneMinusSrcAlpha = 0x6" in policy, "emitters: the blend factors are NVN's (gpu/render/nvn_api.h)")
    nvn = (ROOT / "gpu" / "render" / "nvn_api.h").read_text(encoding="utf-8")
    need("NVN_BLEND_FUNC_ONE = 0x2" in nvn and "NVN_BLEND_FUNC_SRC_ALPHA = 0x5" in nvn and "NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA = 0x6" in nvn, "nvn_api.h's blend factors are not the policy's")
    need("inline bool wanted() { return tuning().on; }" in header, "emitters: wanted() is not one load of the switch")
    need("tuning_from(lights_on()," in part and "static const rt_emitters::Tuning t" in part, "emitters: the switches are not read once, with the lamp list's")
    for name in ("RX_VK_RT_EMITTERS", "RX_VK_RT_EMITTER_GAIN", "RX_VK_RT_EMITTER_CUTOFF", "RX_VK_RT_EMITTER_RANGE", "RX_VK_RT_EMITTER_KEEP", "RX_VK_RT_EMITTER_MAX", "RX_VK_RT_BULB_RADIUS"):
        need('getenv("%s")' % name in part, "emitters: " + name + " is not read")

    # 2b. the panes: a lit program whose emission is draw words and textures with nothing per pixel, switched by a draw word; the lit programs' origin added
    lit = function(census, "LitAnswer lit_of(")
    need("pg.e.verdict != re::Verdict::kEmits" in lit and "pg.e.cls == re::Cls::kSolid && pg.e.dep == re::Dep::kSolid" in lit and "pg.e.cls == re::Cls::kPixel && (pg.e.dep == re::Dep::kView || front_only)" in lit and "rt_emit::front_only_screen(" in lit and
         "pg.e.cls == re::Cls::kResidue && pg.e.dep == re::Dep::kSolid" in lit and "constant_buffer_used_sizes[5]" in lit and "kReadsAFrame" in lit and "kReadsAFrame = 3" in census,
         "census: lit_of's program classes (solid; view; residue only on request), or its budget of reads a frame, changed")
    need("emit::lit_of(s, p, lit, accept & ~static_cast<uint32_t>(emit::kGlowFamily))" in function(part, "void pane_draw(") and "emit::glow_family_of(s, p, d, lit)" in function(part, "void pane_draw(") and 'getenv("RX_VK_RT_GLOW")' in part, "emitters: the glow classes are not the switch's")
    pane = function(part, "void pane_draw(")
    need("emit::triangles_of(s, d, true, rt_emitters::kDrawTrisMax, world)" in pane and "rt_emitters::island_shapes(world, s.poly.front == NVN_FRONT_FACE_CCW, gap)" in pane and "gap = gap_now(S);" in pane and "emit::geometry_key(s, d)" in pane and
         "S.list.drop(e.key)" in pane and "S.list.drop(e.key)" in function(part, "void bulb_draw("), "emitters: a pane is made of the draw's triangles with the origin, by the winding, and a dim draw drops the light")
    need("if (add_origin) m[3] += block[16], m[7] += block[17], m[11] += block[18];" in function(census, "bool triangles_of("), "census: triangles_of adds the origin only when asked")
    need('getenv("RX_VK_RT_PANE_SHARE")' in part and 'getenv("RX_VK_RT_PANES")' in part, "emitters: the panes' switches are not read")
    need("constexpr uint32_t kTypeArea = 200;" in (VK / "rt_lights_policy.h").read_text(encoding="utf-8") and "const uint RT_LIGHT_AREA = 200u;" in glsl and
         "return cone_cos > 0.0f && area > 0.0f ? win * cone_cos * area / (d * d + area) : 0.0f;" in (VK / "rt_lights_policy.h").read_text(encoding="utf-8") and
         "return cone_cos > 0.0 && area > 0.0 ? win * cone_cos * area / (d * d + area) : 0.0;" in glsl and "type == RT_LIGHT_AREA" in lamp_shader,
         "the area light's attenuation is not the policy's in the shader, or the Lamps picture does not show it")
    need(glsl.index("l.type == RT_LIGHT_AREA") < glsl.index("l.type >= RT_LIGHT_VOLUME"), "the area branch is after the volume types' (200 is above 100)")

    # 3. the hooks in the scene's file: an include and two lines behind the switch (the draw, the camera)
    need(len(re.findall(r"(?<![\w])emitters::", scene)) == 25 and scene.count('#include "vk_rt_emitters.h"') == 1, "scene: more than the include, two hooks of the emitter lights and the windows state and status (window_emission, window_report) and the slot of a draw lights (note_draw_slot) and the path mode announcement (set_path_mode) and the flip-book flame sprites' jobs (flame_sprite_note: sprite_pool_wanted, set_sprite_pool, sprite_jobs, SpriteJob) and a named flame drawn into a particle layer (measure_wanted, draw_offscreen) and the intake's refusals told to the census (note_not_scene, two lines)")
    need("    if (scene && emit::on()) cost::timed(cost::kEmit, [&] { emit::draw(s, p, d, at); });" in scene and
         "    if (scene && emitters::wanted()) cost::timed(cost::kEmitters, [&] { emitters::draw(s, p, d, skinned(s) >= 0); });" in scene and
         scene.index("emit::draw(s, p, d, at);") < scene.index("emitters::draw(s, p, d, skinned(s) >= 0);") < scene.index("if (!s.ds.dw && !lit) return;"),
         "scene: the draw hook is not behind the scene's colour target test, after the census' and before the scene's own work")
    need("        std::memcpy(S.remembered_eye, S.cam.eye, sizeof S.remembered_eye);\n        if (emitters::wanted()) emitters::camera(S.cam.eye, frame);" in scene,
         "scene: the camera hook is not the line after the camera's last place is kept")
    for gone in ("emitters::glow", "emitters::place", "emitters::refused"):
        need(gone not in scene, "scene: the glow family's hook " + gone + " is back")

    # 4. into rt::lights(): marked sphere records, the game's lamps first, behind wanted(); no pass of the game's own lamp path knows them
    need("if (S.grid_buffer && emitters::wanted()) {" in lights and "emitters::grid_frame(S.lamps, io);" in lights and "rt_emitters::plan(" not in lights and "emitters::pick(" not in lights,
         "lights: the lights we make are not in the grid's buffer behind wanted(), with the game's lamps for the match, and out of the game's list")
    need("const uint32_t n = rt_lights::gpu_bytes_of(records, S.bytes);" in lights and "S.bytes != S.sent" in lights, "lights: the buffer is not sent when its bytes changed")
    need(re.search(r"vkCmdUpdateBuffer\(cmd, S\.buffer, 0, S\.bytes\.size\(\), S\.bytes\.data\(\)\);[^\n]*\n\s*full_barrier\(cmd,", lights), "lights: the upload is not followed by a full barrier")
    need("rt_lights::kTypeArea : rt_lights::kTypeSphere;" in policy and "g.origin = rt_lights::kOriginEmitter" in policy, "emitters: the record is not a sphere or an area marked as ours")
    need("constexpr uint32_t kOriginGame = 0, kOriginEmitter = 1;" in (VK / "rt_lights_policy.h").read_text(encoding="utf-8") and
         "const uint RT_LIGHT_ORIGIN_GAME = 0u;" in glsl and "const uint RT_LIGHT_ORIGIN_EMITTER = 1u;" in glsl, "the origin's values are not the shader's")
    for name in ("vk_rt_lamps.cpp", "shaders/rt_lamp_visibility.frag"):
        text = (VK / name).read_text(encoding="utf-8")
        # (the control file's two words, `marks=` and `list=`, are ours, marked: the lamp shadows' rays and records know nothing of our lights)
        need("emitter" not in "\n".join(l for l in text.splitlines() if "ours, not #727's" not in l), name + ": the lamp shadows' path knows nothing of our lights")

    # 5. the Lamps picture: the filter and the stop are the policy's
    need("static const rt_show::LampFilter which = rt_show::lamp_filter_from(getenv(\"RX_VK_RT_SHOW_LAMPS\"));" in show and
         "pc.flags = static_cast<int32_t>(rt_show::lamp_flags(rules.fairy, which, rules.marks != 0));" in show, "show: RX_VK_RT_SHOW_LAMPS is not read once into the flags")
    need("const bool ours = l.origin == RT_LIGHT_ORIGIN_EMITTER;" in lamp_shader and "(uint(pc.flags) >> 1) & 3u" in lamp_shader and
         "if ((which == 1u && ours) || (which == 2u && !ours)) return vec3(0.0);" in lamp_shader and
         "return (filter == kShowGame && emitter) || (filter == kShowEmitters && !emitter);" in show_policy and
         "return (fairy == 1 ? 1u : 0u) | static_cast<uint32_t>(filter) << 1 | (marks ? 8u : 0u);" in show_policy and
         "kShowAll = 0, kShowGame = 1, kShowEmitters = 2" in show_policy, "the lamps shader's filter is not the policy's")
    need("max(pc.stop.x, max(1.0 / l.inv_radius, l.quad.y) + kEmitterMargin) : pc.stop.x;" in lamp_shader and "std::max(stop_x, std::max(radius, outside) + kEmitterShadowMargin)" in show_policy and
         ("const float kEmitterMargin = %.1f;" % margin) in lamp_shader, "the lamps shader's stop for our light is not the policy's, or the margin differs")
    need("const uint count = min(rt_lights_head.x, 64u);" in lamp_shader, "the lamps shader's loop bound is the list's 64")
    need("rt_light_colour" not in lamp_shader + glsl and "RT_LIGHTS_MATERIALS_BINDING" not in lamp_shader + glsl, "the glow family's mask machinery is back in the shaders")

    # 5b. the lights can be inspected: the full list, the programs' table, the marks; the glass and its stop
    report = (VK / "rt_emitters_report.h").read_text(encoding="utf-8")
    pick = function(part, "void grid_frame(")
    need("S.list.rank(lamps, rows)" in pick and "rt_emitters::format_list_head(" in pick and "rt_emitters::format_light(i++, r)" in pick and "list_due(list_every().load(), frame)" in pick and
         'getenv("RX_VK_RT_EMITTER_LIST")' in part and "void set_list_every(" in part, "emitters: the full list is not told from the pick's ranking, every n-th frame")
    need("rt_emitters::format_program(row)" in part and "S.table.add(" in part and "S.last_rank" in part, "emitters: the status line's table of programs or the passes' list line is gone")
    need('"vk: rt emitters: list frame' in report and '"vk: rt emitters: light %u kind=%s' in report and '"vk: rt emitters: program %016llx' in report, "emitters: the report's lines changed")
    need("kind == kGlass" in policy and "merge_glass(rows);" in policy and "void eligible(" in policy and "Rank rank(const std::vector<rt_lights::Lamp>& lamps, std::vector<Row>& rows) const" in policy, "emitters: glass merging or the eligible lights changed")
    need("g.quad[1] = e.stop, g.quad[2] = static_cast<float>(marker_kind(e));" in policy and "const uint kind = ours ? uint(l.quad.z + 0.5) : 0u;" in lamp_shader and
         "if ((pc.flags & 8) != 0) {" in lamp_shader and "const float kMarkPixels = 5.0;" in lamp_shader and "const float kMarkValue = 4.0;" in lamp_shader and
         "constexpr float kMarkPixels = 5.0f, kMarkValue = 4.0f;" in show_policy, "the marks: the record's kind and stop, the shader's disc and values are not the policy's")
    need("(kMarkPixels * pixel_angle * t) * (kMarkPixels * pixel_angle * t)" in lamp_shader and "(kMarkPixels * pixel_angle * t) * (kMarkPixels * pixel_angle * t)" in show_policy, "the mark's test is not the policy's")
    lamps_cpp = (VK / "vk_rt_lamps.cpp").read_text(encoding="utf-8")
    need('int marks = env_int("RX_VK_RT_SHOW_MARKS", 0, 0, 1);' in lamps_cpp and 'value("marks")' in lamps_cpp and 'value("list")' in lamps_cpp and "emitters::set_list_every(" in lamps_cpp and
         "r.marks = t.marks;" in lamps_cpp, "lamps: the marks' and the list's switches are not in the control file")
    need(sum(1 for l in lamps_cpp.splitlines() if "emitters::" in l) == 1, "lamps: more than one line of ours calls the emitters")

    # 6. the status line and the switches are written down
    need('"vk: rt emitters: frame %llu:' in part and "kLogEvery = 600" in policy and "++S.frames >= rt_emitters::kLogEvery" in part and "kLogNew = 1024;" in policy and
         "S.told_new >= rt_emitters::kLogNew" in part, "emitters: the status line every 600 frames and the new lights told up to 1024")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for name in ("RX_VK_RT_EMITTERS", "RX_VK_RT_EMITTER_GAIN", "RX_VK_RT_EMITTER_CUTOFF", "RX_VK_RT_EMITTER_RANGE", "RX_VK_RT_EMITTER_KEEP", "RX_VK_RT_EMITTER_MAX", "RX_VK_RT_BULB_RADIUS",
                 "RX_VK_RT_PANE_SHARE", "RX_VK_RT_PANES", "RX_VK_RT_SHOW_LAMPS", "vk: rt emitters:", "RX_VK_RT_EMITTER_LIST", "RX_VK_RT_SHOW_MARKS", "RX_VK_RT_GLOW", "RX_VK_RT_ISLAND_GAP", "list=<n>", "marks=<0|1>"):
        need("`%s" % name in docs, "docs/ray-tracing.md does not list " + name)
    need("## Lantern lights" in docs or "## Emitter lights" in docs, "docs/ray-tracing.md has no section on the emitter lights")
    print("PASS rt emitters: the rules on worked numbers, the bulb's place without an origin, the two hook lines, the marked records, the Lamps filter and stop, the switches documented")


if __name__ == "__main__":
    main()
