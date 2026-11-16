"""The guide buffers (RX_VK_RT_GUIDES; gpu/vk/rt_guide_policy.h, rt_guide_spirv.h, vk_rt_guides.cpp, shaders/rt_guide_view.comp): the pure rules built as C++ and run (tests/test_rt_guides.cpp),
the patch on modules the test makes (gpu/vk/tests/rt_guide_spirv_test.cpp is run by run_all.py's C++ checks; here it is built and run too), that the view's table is the policy's, that the hooks in
the project's and #727's files are few, marked and where the design says, that the header is made by our script and none of #727's is changed, and that the switch, the views and the status
line are documented. The lantern lights' deferred way, the first consumer, is tests/test_rt_di_def.py. No game, GPU or Vulkan.

python -I -B tests/test_rt_guides.py [--cxx g++]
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


def read(path):
    return path.read_text(encoding="utf-8")


def build_and_run(cxx, source, extra=()):
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", *extra, str(source), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "%s did not build:\n%s" % (source.name, r.stdout))
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "%s failed:\n%s%s" % (source.name, r.stderr, r.stdout))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the rules and the patch, built and run
    build_and_run(args.cxx, ROOT / "tests" / "test_rt_guides.cpp")
    build_and_run(args.cxx, VK / "tests" / "rt_guide_spirv_test.cpp", ["-I" + str(VK)])

    policy = read(VK / "rt_guide_policy.h")
    spirv = read(VK / "rt_guide_spirv.h")
    cpp = read(VK / "vk_rt_guides.cpp")

    # 2. the view's shader: its table is the policy's
    view = read(SH / "rt_guide_view.comp")
    for name, value in (("kFlagShading", 1), ("kFlagAlbedo", 2), ("kFlagF0Fixed", 4), ("kFlagOrderGuess", 8), ("kFlagF0Read", 16)):
        need(re.search(r"\b%s = %du" % (name, value), view) and re.search(r"%s = %d,\s" % (name, value), policy), "the view's flag %s is the policy's (%d)" % (name, value))
    colours = re.findall(r"return (?:\(flags & kFlagOrderGuess\) != 0u \? )?vec3\(([^)]*)\)", function(view, "vec3 cover_colour("))
    colours += re.findall(r": vec3\(([^)]*)\);", function(view, "vec3 cover_colour("))
    need(len(colours) == 7, "the coverage's seven colours (%d found)" % len(colours))
    table = re.search(r"static const float t\[7\]\[3\] = \{(.*?)\};", policy, re.S).group(1)
    policy_colours = [[float(x.strip().rstrip("f")) for x in m.split(",")] for m in re.findall(r"\{([0-9., f]+)\}", table)]
    need(len(policy_colours) == 7, "the policy has seven colours")
    # (the shader's order of return: sky, none, shading only, material not found, material read, then everything with the channels a guess and not)
    shader_order = [0, 1, 2, 6, 5, 4, 3]
    for got, want in zip(colours, shader_order):
        got = [float(x) for x in got.split(",")] if "," in got else [float(got)] * 3
        need(all(abs(a - b) < 1e-6 for a, b in zip(got, policy_colours[want])), "the view's colour %d is the policy's" % want)
    need("kF0ViewScale = 10.0f" in policy and "rt_guide::kF0ViewScale" in read(VK / "vk_rt_show.cpp"), "the F0 view's scale is the policy's")


    # 3. the headers: ours, by our scripts, from the sources named; none of #727's changed
    need("build rt_guide_view.comp rt_guide_view_comp RT_GUIDE_VIEW_COMP_SPV" in read(SH / "rt_guide_build.sh") and '#include "shaders/rt_guide_view_comp_spv.h"' in read(VK / "vk_rt_show.cpp"), "the view's header")
    for other in re.findall(r"^build (\S+) (\S+) ", read(SH / "rt_guide_build.sh"), re.M):
        need(other[1].startswith("rt_guide"), "rt_guide_build.sh makes only the header of the name it owns")
    need("#version 460" in view, "the view's shader's version")

    # 4. the patch's source: what it places, where, and that it leaves a module no worse than it found it
    for text in ("kEarly = 9", "OpImageWrite", "OpImageQuerySize", "kSMin = 39", "kNormalize = 69", "OpFNegate", "kDepthReplacing = 12", "in[1] < 0x10400"):
        need(text in spirv, "rt_guide_spirv.h: " + text)
    need("rt_gi_spirv.h" in spirv and "rt_roles_spirv.h" in spirv, "the patch names the family it is of")
    need("rt_gi_spirv::" not in spirv.replace("rt_gi_spirv.h", "") and "rt_refl_spirv::patch" not in spirv, "the patch changes nothing of the other patches")
    need("#include" in spirv and '"rt_roles_spirv.h"' in spirv, "the patch reads the accumulators with the roles' finder")

    # 5. the hooks in the project's and #727's files: few, marked, where the design says
    prog = read(VK / "vk_progcache.cpp")
    need(prog.count("guides_patch_fragment") == 2 and prog.count("ours, not #727's") >= 2, "vk_progcache.cpp: the patch at both places a module is made, marked")
    need(prog.index("rt::lamps_patch_fragment(spirv, p->rt_gi, p->rt_refl)") < prog.index("rt::guides_patch_fragment(spirv"), "vk_progcache.cpp: the guides' patch after the lamps' (a module carries all four)")
    need(prog.index("rt::lamps_patch_fragment(patched, gi, refl)") < prog.index("rt::guides_patch_fragment(patched"), "vk_progcache.cpp: the same where a program is translated in play")
    draw = read(VK / "vk_draw.cpp")
    need(draw.count("guides_") == 3, "vk_draw.cpp: three hook calls (layout, before, bind) and no more")
    ensure = draw[draw.index("VkDescriptorSetLayout rt_sets[5]"):draw.index("pi.pushConstantRangeCount = 1")]
    need("if (p.rt_guide) rt_sets[rt_set_count++] = rt::guides_set_layout();" in ensure and ensure.index("rt::lamps_set_layout()") < ensure.index("rt::guides_set_layout()"), "vk_draw.cpp: the guides' set after the lamps'")
    need(draw.index("rt::guides_before_draw(cmd, p, rt_guard.at); }), rt_cost::timed(rt_cost::kGiBefore, [&] { rt::gi_before_draw(") > 0, "vk_draw.cpp: the guides' before-draw hook goes first (the lantern lights' deferred pass at the fog's composite is in the lit colour GI keeps)")
    need("if (p.rt_guide) rt::guides_bind_set(cmd, s, p, rt_guard.at);" in draw and draw.index("rt::lamps_bind_set(cmd, p, rt_guard.at)") < draw.index("rt::guides_bind_set("), "vk_draw.cpp: the guides' set bound after the others'")
    need("uint8_t rt_guide = 0;" in read(VK / "vk_shader.h"), "Program::rt_guide")
    gi = read(VK / "vk_rt_gi.cpp")
    need("guides" not in gi, "vk_rt_gi.cpp is untouched by the guides")
    api = read(VK / "vk_api.h")
    need("rt_guide" not in api and "guides_" not in api and "rt_di" not in api, "vk_api.h is untouched")
    h = read(VK / "vk_rt.h")
    for text in ("uint32_t guides_patch_fragment(", "VkDescriptorSetLayout guides_set_layout();", "void guides_before_draw(", "void guides_bind_set(", "void guides_present();", "bool guides_on();"):
        need(text in h, "vk_rt.h: " + text)

    # 6. the frame: the images cleared before the first patched draw into the scene, a draw that blends binds the scratch set, nothing of last frame's
    need("vkCmdClearColorImage(cmd, im.image" in function(cpp, "bool prepare(") and "end_pass(cmd);" in function(cpp, "bool prepare("), "the images are cleared outside a render pass, every frame")
    need("!(s.color.blend_en & 1u)" in function(cpp, "void guides_bind_set("), "a draw that blends binds the scratch set")
    need("k.cleared_frame != now" in function(cpp, "void guides_before_draw("), "the clear is once a frame, at the first patched draw into the scene")
    need("make_image(cmd, k.none.image[i], kFormats[i], 1, 1)" in cpp, "the scratch images are one texel")

    # 7. documented
    doc = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("## Guide buffers", "RX_VK_RT_GUIDES", "vk: rt guides:", "Guide coverage", "Roughness", "RX_VK_RT_VIEW=", "no guide", "scratch set", "Why storage images and not extra colour attachments",
                 "rt_guide_build.sh"):
        need(word in doc, "docs/ray-tracing.md: " + word)
    need(re.search(r"## Guide buffers.*## Lantern lights in the picture", doc, re.S), "the guide buffers come before the lantern lights, which take them")


if __name__ == "__main__":
    main()
