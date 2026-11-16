"""The live Ray tracing: view selector (gpu/vk/rt_views.h, the Graphics tab's row, the F7 key): its rules built as C++ and run
(tests/test_rt_views.cpp), that each part asks it where it reads its debug setting (and that those hook lines stay few and
where the selector's frame needs them), that the table's bits and names are the parts' own, that the reflections' picture build
is linked by RX_VK_RT_VIEWS as well as by a reflection view at the start, that the row is not saved and is Off at every start, that
the key is read as the menu's keys are and cannot be bound, and that the row, key and switch are documented. Also our own
pictures (AO, Sun shadows, Lamps: gpu/vk/vk_rt_show.cpp, rt_show_policy.h, shaders/rt_show_*.comp): the three hook lines in the mask
part, that the pass records nothing unless one of them is shown, that its descriptors and push constants are the shaders', that
the shaders' rules are the policy's, and that the headers are made by the build script. No game, GPU or Vulkan.

python -I -B tests/test_rt_views.py [--cxx g++]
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


def names_of(text, marker):
    """The quoted names of the string table that follows marker, in order"""
    start = text.index(marker)
    return re.findall(r'"([^"]*)"', text[start:text.index("};", start)])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the rules, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_views.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_views.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_views.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_views.cpp failed:\n" + r.stderr + r.stdout)

    header = (VK / "rt_views.h").read_text(encoding="utf-8")
    need("Vk" not in header and "vulkan" not in header.lower().replace("nothing of vulkan here", ""), "rt_views.h stays free of Vulkan")

    # 2. the table is the parts' own: their bits, and the names their debug settings know
    rt_h = (VK / "vk_rt.h").read_text(encoding="utf-8")
    mask = (VK / "vk_rt_mask.cpp").read_text(encoding="utf-8")
    gi = (VK / "vk_rt_gi.cpp").read_text(encoding="utf-8")
    refl = (VK / "vk_rt_refl.cpp").read_text(encoding="utf-8")
    need("kAO = 1, kShadow = 2, kGI = 4" in rt_h and "kRefl = 8" in rt_h, "the table's RX_VK_RT bits (1, 2, 4, 8) are the parts'")
    table = re.search(r'kViews\[kViewCount\] = \{(.*?)\};', header, re.S).group(1)
    rows = re.findall(r'\{"([^"]*)", "([^"]*)", (\w+), (\w+), (\w+)\}', table)
    ours = ["Normal", "Normal-map detail", "Roughness", "Albedo", "F0", "Guide coverage"]   # (the guide buffers' views, ours: vk_rt_guides.cpp, drawn by our pass)
    need([r[0] for r in rows] == ["Off", "AO", "Sun shadows", "Lamps", "GI", "Reflections"] + ours, "the views, in the order the key steps")
    need([r[2] for r in rows] == ["0", "1", "2", "kViewListed", "4", "8"] + ["kViewGuideBuffers"] * 6, "the views' bits (the lamps': the game's lamp list being read; the guides': the guide buffers on)")
    need([r[3] for r in rows] == ["kViewPartNone", "kViewPartShow", "kViewPartShow", "kViewPartShow", "kViewPartGI", "kViewPartRefl"] + ["kViewPartShow"] * 6,
         "each view's part (AO, Sun shadows, Lamps and the guides' are drawn by our pass)")
    need([r[4] for r in rows] == ["kViewPartNone", "kViewPartMask", "kViewPartMask", "kViewPartNone", "kViewPartGI", "kViewPartRefl"] + ["kViewPartNone"] * 6,
         "the part that draws what RX_VK_RT_DEBUG names (the mask part's own pictures of ao and shadow stand at the start)")
    need("kViewListed = 32" in header and "kLamp = 16" in rt_h, "the lamp list's bit is above the RX_VK_RT bits")
    mask_names = names_of(mask, "static const char* const names[] = {\"\", \"worldpos\"")
    need("ao" in mask_names and "shadow" in mask_names, "the mask part knows the debug names ao and shadow")
    need("gi" in names_of(gi, "static const char* const names[] = {\"gi\""), "GI knows the debug name gi")
    refl_names = names_of(refl, "static const char* const names[] = {\"refl\"")
    need("refl" in refl_names and all(n.startswith("refl") for n in refl_names),
         "every reflection view begins with refl (rt_views.h refl_views_linked takes a debug name by that)")

    # 3. the parts ask the selector: one line each, where they read their debug setting
    hook_gi = "if (const char* v = view_name(kViewPartGI)) tune_now().debug = Tune::view_of(v);"
    hook_refl = "if (const char* v = view_name(kViewPartRefl)) tune_now().debug = Tune::view_of(v);"
    hook_mask = "if (const char* v = view_name(kViewPartMask)) k.tune.debug = debug_of(v);"
    need(re.search(r"\n    read_ctl\(\);\n    " + re.escape(hook_gi) + r"[^\n]*\n\}", gi), "gi: the selector's view after the control file, in new_frame (once a frame)")
    need(re.search(r"\n    apply_menu\(\);\n    read_ctl\(\);\n    " + re.escape(hook_refl), refl), "refl: the selector's view after the control file, in new_frame (once a frame)")
    run_pass = function(mask, "void run_pass(")
    at = run_pass.index(hook_mask)
    need(run_pass.index("const Tune& t = k.tune;") < at < run_pass.index("hidden(mode(), opts.rt_shown)") and at < run_pass.index("t.bits"),
         "mask: the selector's view over k.tune.debug after the tune is read (the tune file resets it every 20 frames) and before the pass reads it")
    need(function(mask, "void mask_present()").count("views_present();") == 1, "mask: the selector's frame is ticked at the present")
    need(mask.count("view_name(") == 1 and gi.count("view_name(") == 1 and refl.count("view_name(") == 1, "each part asks once")
    need("static const bool views = Tune::view_of(debug_view()) != 0 || views_switch();" in function(refl, "const rt_refl_spirv::Lookup& lookup()"),
         "refl: RX_VK_RT_VIEWS links the picture-storing build as a reflection debug view at the start does")
    for text, name in ((mask, "mask"), (gi, "gi"), (refl, "refl")):
        need(text.count('#include "rt_views.h"') == 1, name + ": includes rt_views.h")
    # (nothing else of the parts is changed for the selector: the one reading of the debug setting at a start stays as it was)
    need("t.debug = debug_of(debug_view());" in function(mask, "void tune_env(") and "Tune() { debug = view_of(debug_view()); }" in gi + refl,
         "RX_VK_RT_DEBUG is still read at the start as before")

    # 4. the row: not saved, Off at every start, applied at once; the key: read as the menu's keys, a free key, never bindable
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    h = (VK / "vk_menu.h").read_text(encoding="utf-8")
    need("int rt_view = 0;" in h, "opts.rt_view starts Off")
    row = re.search(r'\{TAB_GRAPHICS, "Ray tracing: view", &opts\.rt_view, 0, rt::kViewCount - 1, 1, tx_rt_view,.*?, nullptr, (\w+), (\w+)\}', menu, re.S)
    need(row and row.group(1) == "false" and row.group(2) == "true", "the row is applied at once and preset-exempt")
    table_text = menu[menu.index("Row rows[] = {"):]
    need(table_text.index('"Ray tracing: show"') < table_text.index('"Ray tracing: view"') < table_text.index('"GPU and memory"'),
         "the row follows the Ray tracing: show row")
    need("return rt::view_info(v).label;" in function(menu, "const char* tx_rt_view("), "the row's texts are the views' labels")
    need("r.value != &opts.rt_view" in function(menu, "void save() {"), "the row is not saved: it is Off at every start")
    tick = function(menu, "void menu_tick() {")
    need(re.search(r"VK_F8,\s*//[^\n]*\n\s*VK_F7,\s*//", tick) and "K_N = 21" in tick, "F7 is read with the menu's keys, after F8's place")
    need("if (press[18]) opts.rt_view = rt::next_view(opts.rt_view, rt::view_parts(rt::mode(), rt::lights_on(), rt::guides_on()), rt::refl_views_linked());" in tick,
         "the key steps the row, with the lamp list's bit")
    need("c != VK_F8 && c != VK_F7" in function(menu, "const std::vector<int>& bindable_keys()"), "F7 cannot be bound to a game button")
    present = function(menu, "void rt::views_present()")
    need('logf("vk: rt: view now %s", rt::view_info(r.view).label)' in present and "opts.rt_view = r.view;" in present and "RX_VK_RT_VIEWS" in present,
         "each change is logged as vk: rt: view now <name>, the row is the settled value, the skipped reflections are explained")
    need("rt::debug_view()" in present and "opts.rt_shown != 0" in present, "the tick gets RX_VK_RT_DEBUG and the show row")
    need('rt::view_from_switch(getenv("RX_VK_RT_VIEW"))' in present and present.index("RX_VK_RT_VIEW\"") < present.index(".tick("),
         "RX_VK_RT_VIEW moves the row once, before the first tick")
    need("rt::view_parts(rt::mode(), rt::lights_on(), rt::guides_on())" in present and "r.skipped_lamps" in present and "RX_VK_RT_LIGHTS" in present,
         "the tick gets the lamp list's bit, and the skipped lamps are explained once")
    for path in (ROOT / "gpu" / "vk" / "vk_replay.cpp", ROOT / "host" / "display.c", ROOT / "host" / "posix" / "display_sdl.c"):
        need("VK_F7" not in path.read_text(encoding="utf-8", errors="replace").replace("VK_F1 + i", ""), "F7 is used by " + path.name)

    # 5. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    need("Ray tracing: view" in doc and "F7" in doc and "vk: rt: view now" in doc and "RX_VK_RT_VIEWS" in doc,
         "docs/ray-tracing.md: the row, the key, the log line and the start switch")
    need("| `RX_VK_RT_VIEWS=1` |" in doc, "docs/ray-tracing.md: the switch table has RX_VK_RT_VIEWS")
    need("| `RX_VK_RT_VIEW=<view>` |" in doc, "docs/ray-tracing.md: the switch table has RX_VK_RT_VIEW")
    need("| | Ray tracing: view |" in readme and "F7" in readme, "README.md: the option table's line and the key")
    need("Lamps" in readme and "RX_VK_RT_LIGHTS" in readme.split("| | Ray tracing: view |")[1].split("\n")[0], "README.md: the row's line names the Lamps and what they need")

    # 6. our own pictures: AO, Sun shadows, Lamps (vk_rt_show.cpp)
    show = (VK / "vk_rt_show.cpp").read_text(encoding="utf-8")
    show_h = (VK / "vk_rt_show.h").read_text(encoding="utf-8")
    policy = (VK / "rt_show_policy.h").read_text(encoding="utf-8")
    lamps_cpp = (VK / "vk_rt_lamps.cpp").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    shaders = VK / "shaders"
    term = (shaders / "rt_show_term.comp").read_text(encoding="utf-8")
    lamp_shader = (shaders / "rt_show_lamps.comp").read_text(encoding="utf-8")
    build = (shaders / "rt_show_build.sh").read_text(encoding="utf-8")

    # (the hooks in #727's mask part: three lines, the first and the last of mask_after_draw's reach)
    need(mask.count("show_after_draw(") == 1 and mask.count("show_note_mask(") == 1 and mask.count('#include "vk_rt_show.h"') == 1,
         "mask: one include and two hook lines for our pictures")
    after_draw = function(mask, "void mask_after_draw(")
    need(after_draw.index("show_after_draw(cmd, p, at);") < after_draw.index("if (at.n < 1") and
         after_draw.index("k.view.sun_shadows = (s.chmask.mask & 2) != 0;") < after_draw.index("show_note_mask(at, k.depth_gen);") <
         after_draw.index("run_pass(cmd, at, k.view.sun_shadows, false);"),
         "mask: the picture is asked for before the draw is checked to be the combine, and the mask noted where the combine is found, before the pass")
    # (free unless shown: the hooks look at the selector before anything else, and the pass draws at the scene part's own point)
    need(function(show, "void show_note_mask(").index("view_drawn() == kViewOff") < function(show, "void show_note_mask(").index("st()"),
         "show: the note asks the selector before it takes the state")
    draw_hook = function(show, "void show_after_draw(")
    need(draw_hook.index("view_drawn()") < draw_hook.index("st()") and "p.key != kFog" in draw_hook and "hidden(mode(), opts.rt_shown)" in draw_hook,
         "show: nothing unless a picture is asked for, the world's composite is drawn, and the game's own picture is not asked for")
    need("constexpr uint64_t kFog = 0x1a7482c0ec9991eaull;" in show and "p.key != 0x1a7482c0ec9991eaull" in scene,
         "show: the scene part's debug picture follows the same draw")
    need("view_name(" not in show and "kViewPartShow" not in mask, "show: asks drawn() through view_drawn(), not a part's name")
    need(show.count("end_pass(cmd);") == 3 and show.count("descriptors_disturbed();") == 3 and show.count("texture_written(color);") == 3,
         "show: each of the three passes (the term's, the lamps', and the guide buffers' of ours) ends the render pass, disturbs the descriptors and notes the colour written, as gi's and refl's do")
    need(re.search(r'#include "vk_work.h"[^\n]*\n\nnamespace', show), "show: vk_work.h is the last include")
    need(show.count("full_barrier(cmd") == 6, "show: a barrier before and after each picture (the three passes')")
    need("getenv(\"RX_VK_RT_DEBUG_GAIN\")" in show and "RX_VK_RT_DEBUG_GAIN" in scene, "show: the gain is the scene part's debug picture's switch")

    # (descriptors and push constants are the shaders')
    need(re.findall(r"binding = (\d+)", term) == ["0", "1", "2"] and "{kSampler, kSampler, kStorage}, 16," in show and
         "int32_t mode; float gain; } pc{" in show and 'static_assert(sizeof pc == 16, "rt_show_term.comp' in show,
         "show: the AO and sun pass's bindings (depth, mask, colour) and 16 bytes of push constants are the shader's")
    need(re.findall(r"binding = (\d+)", lamp_shader) == ["0", "1", "2", "5", "6"] and "RT_LIGHTS_BINDING 3" in lamp_shader and "RT_GRID_BINDING 4" in lamp_shader,
         "show: the lamps shader's bindings: top level, depth, colour, the lamp list at 3, the light grid at 4, the cut-outs' table and bits at 5 and 6")
    need("{kStructure, kSampler, kStorage, kBuffer, kBuffer}" in show and show.count("b.push_back(kBuffer)") == 2 and 'static_assert(sizeof pc == 128, "rt_show_lamps.comp' in show,
         "show: the lamps pass's bindings and 128 bytes of push constants are the shader's")
    order = ["w.structure(tlas);", "w.sampled(k.point, depth);", "w.stored(scene);", "w.storage_buffer(list.buffer);", "w.storage_buffer(hit::table())"]
    lamps_draw = function(show, "void draw_lamps(")
    need([lamps_draw.index(x) for x in order] == sorted(lamps_draw.index(x) for x in order), "show: the lamps pass writes its descriptors in the shader's order")
    need("scene_alpha()" in function(show, "bool make_lamps(") and "scene_cuts()" in function(show, "bool make_lamps(") and
         function(show, "bool make_lamps(").index("scene_alpha()") < function(show, "bool make_lamps(").index("scene_cuts()"),
         "show: the lamps build is picked as the AO's rays' is: the bits where the device has no micromaps and RX_VK_RT_ALPHA, micromaps, else plain")
    need("-DOMM" in build and "-DALPHA" in build and "RT_SHOW_LAMPS_ALPHA_COMP_SPV" in show and "RT_SHOW_LAMPS_OMM_COMP_SPV" in show,
         "show: the three builds of the lamps shader are made and picked")
    need("#ifdef OMM" in lamp_shader and "#ifdef ALPHA" in lamp_shader and '#include "rt_alpha.glsl"' in lamp_shader and "RT_PROCEED(q);" in lamp_shader and
         "gl_RayFlagsTerminateOnFirstHitEXT" in lamp_shader, "lamps shader: the cut-outs are tested as the other passes' rays do")
    for name, var in (("rt_show_term_comp", "RT_SHOW_TERM_COMP_SPV"), ("rt_show_lamps_comp", "RT_SHOW_LAMPS_COMP_SPV"),
                      ("rt_show_lamps_omm_comp", "RT_SHOW_LAMPS_OMM_COMP_SPV"), ("rt_show_lamps_alpha_comp", "RT_SHOW_LAMPS_ALPHA_COMP_SPV")):
        text = (shaders / (name + "_spv.h")).read_text(encoding="utf-8")
        need("const uint32_t " + var + "[] = {" in text and "\r" not in text, name + "_spv.h is the build script's header, LF")
        need(var in build and name + " " in build, "rt_show_build.sh makes " + name + "_spv.h")
        need('#include "shaders/' + name + '_spv.h"' in show, "show: includes " + name + "_spv.h")

    # (the shaders' rules are the policy's, which the C++ test above runs)
    need("const float kScale = 3.14159265;" in lamp_shader and "constexpr float kLampScale = 3.14159265f;" in policy, "the lamps' scale: pi, in the shader and the policy")
    need("bool lamp_shown(uint type) { return type <= RT_LIGHT_SPHERE || type == RT_LIGHT_AREA || (type == 100u && (pc.flags & 1) == 1); }" in lamp_shader and
         "return type <= kTypeSphere || type == kTypeArea || (type == kTypeFairy && fairy == 1);" in policy and "kTypeSphere = 2, kTypeFairy = 100, kTypeArea = 200" in policy,
         "the lamps shown: the policy's rule is the shader's (points, spots, spheres, the fairy when she is shadowed too)")
    need("term = pc.mode == 0 ? m.r : m.g * m.b * m.a;" in term and "return std::min(std::max(mask_g * mask_b * mask_a, 0.0f), 1.0f);" in policy,
         "AO is the mask's r and the sun the product of g, b and a, in the shader and the policy")
    need("if (texelFetch(scene_depth, px, 0).r < 1.0)" in term and "float term = 1.0;" in term and "kSkyTerm = 1.0f" in policy,
         "the sky is white in the AO and sun pictures, in the shader and the policy")
    need("total * (kScale * pc.stop.w)" in lamp_shader and "if (d < 1.0) {" in lamp_shader,
         "the lamps picture: the sum times the scale and the gain, the sky black")
    # (the normal and the position are the mask part's way: rt_ao_trace.comp's lines, copied)
    ao_trace = (shaders / "rt_ao_trace.comp").read_text(encoding="utf-8")
    for line in ("const vec3 ex = abs(dl - d) < abs(dr - d) ? P - world_of(vec2(g - ivec2(1, 0)), dl) : world_of(vec2(g + ivec2(1, 0)), dr) - P;",
                 "const vec3 ey = abs(du - d) < abs(dd - d) ? P - world_of(vec2(g - ivec2(0, 1)), du) : world_of(vec2(g + ivec2(0, 1)), dd) - P;",
                 "N = nl > 1e-12 ? N / nl : V;", "if (dot(N, V) < 0.0) N = -N;", "vec3 N = cross(ey, ex);"):
        need(line in ao_trace and line in lamp_shader, "the lamps picture's normal is rt_ao_trace.comp's: " + line)
    # (the lamp shadows' ray, copied from rt_lamp_visibility.frag)
    lamp_frag = (shaders / "rt_lamp_visibility.frag").read_text(encoding="utf-8")
    for line in ("const float start = min(lf.bias.x + lf.bias.y * from_camera + lf.bias.z * len, lf.bias.w);",
                 "const float end = min(len - lf.stop.x - lf.stop.y * len, lf.stop.z);", "if (!(end > start)) return;"):
        # (the stop's metres are an argument: our lights' is their radius and margin, a game lamp's pc.stop.x as it was: tests/test_rt_emitters.py)
        mine = line.replace("lf.stop.x", "stop_x").replace("lf.", "pc.").replace("from_camera", "distance(from, pc.eye.xyz)")
        need(line in lamp_frag and (mine in lamp_shader or line.replace("return;", "return 1.0;") in lamp_shader or mine.replace("return;", "return 1.0;") in lamp_shader),
             "the lamps picture's ray is the lamp shadows': " + line)
    need("const LampRules rules = lamp_rules();" in show and "LampRules lamp_rules() {" in function(lamps_cpp, "LampRules lamp_rules() {") and
         "r.mask = ray_mask(t.mask);" in lamps_cpp and "r.fairy = t.fairy;" in lamps_cpp and "LampRules lamp_rules();" in show_h,
         "the lamps picture traces with the lamp shadows' own start, stop, mask and fairy rule")
    print("ok: test_rt_views")


if __name__ == "__main__":
    main()
