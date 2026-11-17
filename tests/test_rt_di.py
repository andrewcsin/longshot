"""The lantern lights in the final picture (RX_VK_RT bit 32; gpu/vk/rt_di_policy.h, vk_rt_di.cpp, shaders/rt_di.comp and rt_di_up.comp): the pure rules built as C++ and run
(tests/test_rt_di.cpp: the bit's gating, the lamp list, the calibration against the Lamps view, the size, the way, the control file's words, the highlight's arithmetic, the status line), that the passes' shaders
have the Lamps picture's ray rules and loop over the light grid alone (the game's own lamps are lit by the game's programs), that the hooks in #727's files are few and marked
and sit where the design says (after global illumination's upsample, before the lit draws), that the shaders' headers are made by our script from the sources named, and that the
bit, the row, the control words and the switches are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_di.py [--cxx g++]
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

    # 1. the rules, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_di.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_di.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_di.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_di.cpp failed:\n" + r.stderr + r.stdout)

    policy = (VK / "rt_di_policy.h").read_text(encoding="utf-8")
    shown = (VK / "rt_show_policy.h").read_text(encoding="utf-8")
    need("constexpr float kInjectScale = rt_show::kLampScale * kUnitsOfAdded;" in policy and "constexpr float kLampScale = 3.14159265f;" in shown,
         "the term's strength is the Lamps view's scale (pi) times the added term's unit, with the derivation beside it")

    # 2. the shaders: the Lamps picture's ray rules, the grid alone, the scale from the push constants
    trace = (SH / "rt_di.comp").read_text(encoding="utf-8")
    lamps = (SH / "rt_show_lamps.comp").read_text(encoding="utf-8")
    need(function(trace, "float lamp_visible(") == function(lamps, "float lamp_visible("), "rt_di.comp's ray is the Lamps picture's ray, line for line")
    need(function(trace, "vec3 world_of(") == function(lamps, "vec3 world_of("), "the place from the depth is the Lamps picture's")
    need("const float kEmitterMargin = 0.1;" in trace and "const float kEmitterMargin = 0.1;" in lamps, "the stop's margin is the Lamps picture's")
    need("#define RAYS RT_FLAGS(gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT)" in trace and "gl_RayFlagsForceOpacityMicromap2StateEXT" in trace, "the ray's flags are the Lamps picture's")
    need("rt_lights[" not in trace and "rt_lights_head" not in trace, "the pass loops over the grid alone: the game's own lamps are lit by the game's programs")
    need("rt_grid_cell(P)" in trace and "rt_grid_light(rt_grid[cell.x + j])" in trace, "the lights are those of the cell the pixel's world position is in")
    need("total * pc.stop.w" in trace, "the term's scale comes from the push constants (vk_rt_di.cpp: rt_di::kInjectScale)")
    need("marks" not in trace.lower() or "there are no marks" in trace, "no marks in the pass")
    cpp = (VK / "vk_rt_di.cpp").read_text(encoding="utf-8")
    need("pc.stop[3] = rt_di::kInjectScale;" in cpp and "rules.bias" in cpp and "rules.stop" in cpp and "rules.mask" in cpp and "lamp_rules()" in cpp, "the pass gets the lamp shadows' rules and the calibrated scale")
    need("rt_lights_head" not in cpp, "the host does not loop the game's lamps either")
    up = (SH / "rt_di_up.comp").read_text(encoding="utf-8")
    gi_up = (SH / "rt_gi_upsample.comp").read_text(encoding="utf-8")
    need("((i & 1) != 0 ? fr.x : 1.0 - fr.x) * ((i >> 1) != 0 ? fr.y : 1.0 - fr.y) * (exp(-off * off) + 0.02)" in up and "((i & 1) != 0 ? fr.x : 1.0 - fr.x) * ((i >> 1) != 0 ? fr.y : 1.0 - fr.y) * (exp(-off * off) + 0.02)" in gi_up,
         "the upsample's weights are global illumination's")
    need("imageLoad(added, f)" in up and "pc.gi_added" in up, "the term is added to the added image's light when global illumination wrote it, and stands alone when not")

    # 3. the headers: ours, by our script, from the sources named
    build = (SH / "rt_di_build.sh").read_text(encoding="utf-8")
    for name, var, defines in (("rt_di_comp", "RT_DI_COMP_SPV", ""), ("rt_di_omm_comp", "RT_DI_OMM_COMP_SPV", "-DOMM"), ("rt_di_alpha_comp", "RT_DI_ALPHA_COMP_SPV", "-DALPHA")):
        need(re.search(r"build rt_di\.comp %s %s%s$" % (name, var, " " + defines if defines else ""), build, re.M), "rt_di_build.sh makes " + name)
        header = (SH / (name + "_spv.h")).read_text(encoding="utf-8")
        need("const uint32_t %s[]" % var in header or "%s[]" % var in header, name + "_spv.h is the variable " + var)
        need('#include "shaders/%s_spv.h"' % name in cpp, "vk_rt_di.cpp includes " + name)
    need(re.search(r"build rt_di_up\.comp rt_di_up_comp RT_DI_UP_COMP_SPV$", build, re.M) and '#include "shaders/rt_di_up_comp_spv.h"' in cpp, "the upsample's header")
    need("rt_gi_build.sh" not in build.replace("rt_gi_build.sh, rt_alpha_build.sh", ""), "our script does not touch #727's headers")
    for name in ("rt_di_alpha_comp", "rt_di_comp", "rt_di_omm_comp"):
        need("RT_DI_ALPHA_COMP_SPV" in cpp and "RT_DI_OMM_COMP_SPV" in cpp and "RT_DI_COMP_SPV" in cpp, "the three builds are picked")
    pick = function(cpp, "bool make_pipes(")
    need(pick.index("scene_alpha()") < pick.index("scene_cuts()"), "the build is picked as the Lamps picture's: the bits, then the micromaps, then the plain one")

    # 4. the hooks in #727's files: few, marked, where the design says
    gi = (VK / "vk_rt_gi.cpp").read_text(encoding="utf-8")
    comp = function(gi, "bool compute(VkCommandBuffer cmd, State& k)")
    up_at = comp.index("w.run(cmd, k.upsample, v.width, v.height);")
    hook_at = comp.index("di::inject(cmd,")
    final = comp.index("full_barrier(cmd);   // (before the lit draws sample it)")
    need(up_at < hook_at < final, "the term is added after global illumination's upsample and before the lit draws sample the image")
    need("(t.add > 0.0f || di::wants_added()) && !k.added.image" in comp, "the added image exists when the lantern lights need it, whatever RX_VK_RT_GI_ADD is")
    need("fb.more[0] > 0.0f && k.added.image != VK_NULL_HANDLE" in comp, "the pass is told whether global illumination wrote the image this frame")
    need("void gi_present() { di::present(); }" in gi, "the present hook")
    need(gi.count("ours, not #727's") >= 4, "the hook lines in vk_rt_gi.cpp are marked")
    need(gi.count("di::") == 4 and gi.count('#include "vk_rt_di.h"') == 1, "vk_rt_gi.cpp has four uses of the lantern lights' and the include, no more (the image's creation, the check, inject, present)")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    mode = function(scene, "int mode() {")
    need("(opts.rt_di ? kDI : 0)" in mode and "return rt_di::gate(asked);" in mode and "rt_di::refused(asked)" in mode, "mode(): the row's bit, bit 32 only with bit 4, and why it is dropped is logged")
    lights = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    need("r.on = rt_di::lamp_list_wanted(r.on, mode());" in lights, "bit 32 reads the game's lamp list on its own")
    h = (VK / "vk_rt.h").read_text(encoding="utf-8")
    need("enum : int { kDI = 32 };" in h, "vk_rt.h names the bit")
    api = (VK / "vk_api.h").read_text(encoding="utf-8")
    need("rt_di" not in api and "kDI" not in api, "vk_api.h is untouched by the lantern lights")

    # 5. the row: saved with the others, a restart row beside the lamp shadows' (the bit is read once)
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    row = re.search(r'\{TAB_GRAPHICS, "Ray-traced lantern lights", &opts\.rt_di, 0, 4, 1, tx_ao_quality,.*?, (?:nullptr|hn_pt_aside), (\w+), (\w+)\}', menu, re.S)
    need(row and row.group(1) == "true" and row.group(2) == "true", "the row has the AO row's steps (Off, Low, Medium, High, Ultra) and Off / on applies after a restart")
    rows = menu[menu.index("Row rows[] = {"):]
    need(rows.index('"Ray-traced lamp shadows"') < rows.index('"Ray-traced lantern lights"') < rows.index('"Ray tracing: show"'), "the row follows the lamp shadows' and the other bits' rows")
    need("int rt_di = 0;" in (VK / "vk_menu.h").read_text(encoding="utf-8"), "opts.rt_di is Off by default")
    need("r.value != &opts.rt_di" not in function(menu, "void save() {"), "the row is saved like the other bits' rows")

    # 6. the control words, the switch, the status line: read, applied and logged as the file says
    need('getenv("RX_VK_RT_LAMPS_CTL")' in cpp and "rt_di::apply_text(last, k.live)" in cpp and '"vk: rt di: switches now: %s, %s way, %s size, highlights x%.2f"' in cpp, "the control file's words are read once a frame and a change is logged")
    need('getenv("RX_VK_RT_DI_SIZE")' in cpp, "the size's switch")
    need('GprofSpan timed(cmd, "rt di: the lights\' term");' in cpp and 'GprofSpan timed(cmd, "rt di: to the scene\'s size");' in cpp, "both passes have a profile span")
    need("kLogEvery = 600" in cpp and "rt_di::status_line(" in cpp, "the status line comes every 600 frames")
    lamps_cpp = (VK / "vk_rt_lamps.cpp").read_text(encoding="utf-8")
    need("di=" not in lamps_cpp and "rt_di" not in lamps_cpp, "the lamp shadows' file is left as it is: its reader ignores words it does not know and ours reads its own")

    # 6b. the deferred way's relative cut and floor: the shader's arithmetic is the policy's (the codes' squares, the rule, the mean visibility), nothing is traced for a cut light
    dsh = (SH / "rt_di_def.comp").read_text(encoding="utf-8")
    need("x * x * 0.25;" in function(dsh, "float cut_value()") and "(uint(pc.div) >> 24) & 255u" in dsh and "(uint(pc.div) >> 10) & 63u" in dsh and "x * x * 0.1;" in dsh,
         "rt_di_def.comp decodes the cut (bits 24..31) and the floor (bits 10..15) as rt_di_policy.h's codes")
    need("kCutMost = 0.25f" in policy and "kFloorMost = 0.1f" in policy and "<< 24" in policy and "<< 10" in policy, "the policy's codes are the same")
    need("!(cut <= 0.0 || j == heavy || w[j] >= cut * wsum)" in dsh, "the shader's rule is rt_di_policy.h traces")
    need("const float mean_vis = wtraced > 0.0 ? wvis / wtraced : 1.0;" in dsh and "* mean_vis" in dsh, "the left-out lights take the traced lights' weighted mean visibility")
    need("floored = fl > 0.0 && pc.stop.w * wsum < fl * luma(imageLoad(scene, g).rgb);" in dsh and "const float fl = floor_value();" in dsh and "layout(binding = 11, r11f_g11f_b10f) uniform readonly image2D scene;" in dsh, "the floor is in both builds: the half-size build binds the scene's colour read-only at 11")
    loop = dsh[dsh.index("for (uint j = 0u; j < n && !floored; j++) {"):dsh.index("const float mean_vis")]
    need(loop.index("light_visible(") > loop.index("w[j] >= cut * wsum"), "a ray is set up only for a light that traces")
    need("lamp_visible" not in function(dsh, "bool lamp_terms("), "the unshadowed terms trace nothing")
    deff = (VK / "vk_rt_di_def.cpp").read_text(encoding="utf-8")
    need("rt_di::pack_div(half ? div : 1, fallback, mid, cut, floor)" in deff and "kCountBytes = 32" in deff, "the two values travel in pc.div's free bits; the counters are 32 bytes")
    need('getenv("RX_VK_RT_DI_CUT")' in cpp and '"RX_VK_RT_DI_FLOOR"' in cpp, "the two switches")

    need(dsh.count("lamp_terms(") == 4 and "vec3 dj[" not in dsh and "float w[kMaxLights];" in dsh, "the shader keeps one small array (the weights): the definition, the full walk, the traced lights again, the lights past the array")
    need("if (cut > 0.0 && !floored) {" in dsh and "max(total_d - traced_d, vec3(0.0))" in dsh, "the lights left out are the totals less the traced ones, clamped, and not at all at cut 0")
    need("rt_di::quality_now(k.live, opts.rt_di)" in cpp and cpp.count("rt_di::quality_now(k.live, opts.rt_di)") >= 2, "the row's step is read every frame, the control file's words over it")
    need("rt_di::cut_from(getenv(\"RX_VK_RT_DI_CUT\"), -1.0f)" in cpp, "the environment's words are asks over the step")
    need("if (r.value == &opts.rt_di) return rt_di::restart_value(*r.value, getenv(\"RX_VK_RT\"));" in function(menu, "int row_restart_value("), "only Off against on of the lantern lights row takes a restart (menu text in tests/test_audio_output_menu.py)")
    # 7. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    for word in ("dicut=", "difloor=", "RX_VK_RT_DI_CUT", "RX_VK_RT_DI_FLOOR", "rays traced a lit pixel", "32 the lantern lights", "Ray-traced lantern lights", "`di=0|1`", "RX_VK_RT_DI_SIZE", "disize=", "vk: rt di:", "Lantern lights in the picture", "normal maps", "specular", "baked glow"):
        need(word in doc, "docs/ray-tracing.md: " + word)
    need("32 lantern lights" in readme and "Ray-traced lantern lights" in readme, "README.md: the bit and the row")


if __name__ == "__main__":
    main()
