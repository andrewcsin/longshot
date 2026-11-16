"""The lantern lights' deferred way (RX_VK_RT_DI_WAY, shaders/rt_di_def.comp and rt_di_def_up.comp, vk_rt_di_def.cpp, vk_rt_di.cpp's way): that the shaders have the injected way's ray and the game's
specular as rt_di_policy.h has them, that the pass is told what the shaders take, that the headers are made by our script from the sources named and none of #727's is changed, that the hooks sit
where the design says (at the fog's composite from the guide buffers' hook), and that the ways, the switches and the status line are documented. The rules themselves are tests/test_rt_di.cpp. No game, GPU or Vulkan.

python -I -B tests/test_rt_di_def.py
"""
import re
from pathlib import Path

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


def read(path):
    return path.read_text(encoding="utf-8")


def main():
    cpp = read(VK / "vk_rt_guides.cpp")
    trace = read(SH / "rt_di_def.comp")
    inject = read(SH / "rt_di.comp")
    lamps = read(SH / "rt_show_lamps.comp")
    need(function(trace, "float lamp_visible(") == function(lamps, "float lamp_visible(") and function(trace, "float lamp_visible(") == function(inject, "float lamp_visible("),
         "the deferred pass's ray is the Lamps picture's and the injected way's, line for line")
    need(function(trace, "vec3 world_of(") == function(lamps, "vec3 world_of("), "the place from the depth is the Lamps picture's")
    need("rt_grid_cell(P)" in trace and "rt_grid_light(rt_grid[cell.x + j])" in trace and "rt_lights[" not in trace, "the lights are the grid's cell of the pixel's world position, never the game's list")
    need("const float kEmitterMargin = 0.1;" in trace, "the stop's margin is the Lamps picture's")
    for text in ("-5.55472994 * v_dot_h - 6.98316002", "(0.5 * roughness + 0.5) * (0.5 * roughness + 0.5) * 0.5", "alpha = rough * rough", "radius_over_distance / 3.0", "(alpha / wide) * (alpha / wide)"):
        need(text in trace, "the deferred pass has the game's specular: " + text)
    need("-5.55472994f * v_dot_h - 6.98316002f" in read(VK / "rt_di_policy.h") and "0.5f * roughness + 0.5f" in read(VK / "rt_di_policy.h"), "the policy's specular is the shader's")
    need("pc.stop.w * (albedo * diffuse + pc.eye.w * spec)" in trace and "pc.scale * (albedo * max(ed, vec3(0.0)) + (guided ? pc.spec * max(es, vec3(0.0)) : vec3(0.0)))" in read(SH / "rt_di_def_up.comp"),
         "both passes add the diffuse sum times the albedo and the highlight times its strength, at kInjectScale")
    need("(flags & 3u) == 3u" in trace and "(flags & 3u) == 3u" in read(SH / "rt_di_def_up.comp"), "a pixel without the normal, roughness and albedo gets nothing")
    need("if (cell.y > 0u) {" in trace and "dot(added, added) > 0.0" in trace, "a pixel with no light in its cell reads no more and writes nothing")
    need("fallback_mode()" in trace and "hue_albedo(" in trace and "if (kind == 1u) spec = vec3(0.0);" in trace and "depth_normal(g, d, P, V)" in trace, "the fallback: the depth's normal, the hue's albedo, diffuse only")
    need("barrier();" in trace and "atomicAdd(counts.cnt[0], s_with)" in trace, "the counts are made a workgroup at a time")
    cpp_di = read(VK / "vk_rt_di_def.cpp")
    need("pc.stop[3] = rt_di::kInjectScale;" in cpp_di and "pc.eye[3] = spec;" in cpp_di and "rules.bias" in cpp_di and "lamp_rules()" in cpp_di, "the pass gets the lamp shadows' rules, the scale and the highlights' strength")
    need("static_assert(sizeof pc == 128" in cpp_di and "static_assert(sizeof pc == 96" in cpp_di, "the push constants are as the shaders have them")
    need("rt_lights[" not in cpp_di and "rt_lights_head" not in cpp_di, "the host does not loop the game's lamps either")

    build = read(SH / "rt_di_def_build.sh")
    for name, var, defines in (("rt_di_def_comp", "RT_DI_DEF_COMP_SPV", "-DFULL"), ("rt_di_def_omm_comp", "RT_DI_DEF_OMM_COMP_SPV", "-DFULL -DOMM"), ("rt_di_def_alpha_comp", "RT_DI_DEF_ALPHA_COMP_SPV", "-DFULL -DALPHA"),
                               ("rt_di_def_half_comp", "RT_DI_DEF_HALF_COMP_SPV", ""), ("rt_di_def_half_omm_comp", "RT_DI_DEF_HALF_OMM_COMP_SPV", "-DOMM"),
                               ("rt_di_def_half_alpha_comp", "RT_DI_DEF_HALF_ALPHA_COMP_SPV", "-DALPHA")):
        need(re.search(r"build rt_di_def\.comp %s %s%s$" % (name, var, " " + defines if defines else ""), build, re.M), "rt_di_def_build.sh makes " + name)
        need("%s[]" % var in read(SH / (name + "_spv.h")), name + "_spv.h is the variable " + var)
        need('#include "shaders/%s_spv.h"' % name in cpp_di, "vk_rt_di_def.cpp includes " + name)
    need(re.search(r"build rt_di_def_up\.comp rt_di_def_up_comp RT_DI_DEF_UP_COMP_SPV$", build, re.M), "the upsample's header")

    need(function(read(VK / "vk_rt_di.cpp"), "void present() {").index("guides_present();") < function(read(VK / "vk_rt_di.cpp"), "void present() {").index("if (!wanted()) return;"), "the guides' status line comes whatever the lantern lights do")
    need("fog" in function(cpp, "void guides_before_draw(") and "di::deferred_at_fog(cmd, at, im);" in cpp, "the deferred pass is called at the fog's composite from the guides' hook")

    need("kFog = 0x1a7482c0ec9991eaull" in cpp, "the fog's composite is the game's program the other parts name")

    # the headers' script owns only its names
    text = read(SH / "rt_di_def_build.sh")
    for other in re.findall(r"^build (\S+) (\S+) ", text, re.M):
        need(other[1].startswith("rt_di_def"), "rt_di_def_build.sh makes only headers of the names it owns")
    for text in (trace, read(SH / "rt_di_def_up.comp")):
        need("#version 460" in text, "a shader's version")

    # the doc
    doc = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("RX_VK_RT_DI_WAY", "RX_VK_RT_DI_SPECULAR", "diway=", "dispec=", "kInjectScale", "deferred way", "injected way", "rt_di_def_build.sh", "highlight", "Karis", "scratch set"):
        need(word in doc, "docs/ray-tracing.md: " + word)
    need("needs bit 4 only in the injected way" in doc, "the doc says what lifted the need for bit 4")


if __name__ == "__main__":
    main()
