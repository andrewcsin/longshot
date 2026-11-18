"""The scene's biggest instances (RX_VK_RT_SCENE_BIG, RX_VK_RT_SCENE_LEAVE, RX_VK_RT_SCENE_CTL; gpu/vk/rt_scene_big_policy.h, vk_rt_scene_big.cpp): the pure rules built as C++ and run
(tests/test_rt_scene_big.cpp: the passes, the boxes, the ranking, the leave list's words, the lines), that the hooks in #727's vk_rt_scene.cpp are few,
marked and where the design says (every draw noted, the instance placed or left out, the frame's list begun, the present), that the sun probes' ray is the mask part's,
that nothing here makes a Vulkan call, and that the switches are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_scene_big.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_scene_big.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_scene_big.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_scene_big.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_scene_big.cpp failed:\n" + r.stderr + r.stdout)

    # 2. the hooks in #727's file: few, marked, where the design says
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    note = function(scene, "void scene_note_draw(")
    need(note.count("big::drew(") == 3, "scene_note_draw tells every kind of draw: a mesh-shader draw, an indexed one, the terrain's strip")
    need(note.index("big::drew(GeoHash{}(n.g)") < note.index("if (lit) cost::timed(cost::kMaterial, [&] { material_note(S, s, p, n.g); });"), "an indexed draw is told before the lit draws and the late ones return (a lit draw has a signature too)")
    need(note.index("big::drew(p.key, p.key") < note.index("static const bool meshes"), "a mesh-shader draw is told before its capture decides")
    tlas = function(scene, "VkAccelerationStructureKHR scene_tlas(")
    need(tlas.count("big::frame(S.cam.eye, S.cam.valid);") == 1 and tlas.index("big::frame(") < tlas.index("const auto place = "), "the frame's list begins with the top level")
    place = tlas[tlas.index("const auto place = "):tlas.index("constexpr uint64_t kPalettes")]
    need(place.index("big::place(bp)") < place.index("hit::note_blocker();") and place.index("big::place(bp)") < place.index("instances.push_back(in);"),
         "an instance is told or left out before its flags are chosen and before it is pushed")
    need("verdict == big::Verdict::kLeft) return;" in place and "kLate" not in place[place.index("big::place(bp)"):place.index("instances.push_back(in);")], "left out: no instance, and no other change to what is kept")
    need(tlas.count("mesh_big(md, e, in)) continue;") == 2, "both of the mesh draws' instances go through the same hook")
    present = function(scene, "void scene_present()")
    need(present.count("big::present(S.presents);") == 1, "the present hook")
    for line in scene.splitlines():
        if "big::" in line and "ours, not #727's" not in line:
            need(any(w in line for w in ("big::Placed bp;", "big::Verdict", "bp.", "if (verdict", "return verdict", "const auto verdict", "if (!big::wanted())", "if (!big::active())")), "an unmarked line with a hook: " + line.strip())

    # 2b. the sun probes: one hook in the mask part after its rays' dispatch, one in the present; the pass is the mask part's ray on the mask part's own parameters
    mask = (VK / "vk_rt_mask.cpp").read_text(encoding="utf-8")
    need(mask.count("who::run(") == 1 and "ours, not #727's" in [l for l in mask.splitlines() if "who::run(" in l][0], "one marked hook in the mask part")
    rays = mask[mask.index('GprofSpan span(cmd, "rt mask: rays");'):]
    need(rays.index("vkCmdDispatch(cmd, gx, gy, 1);") < rays.index("who::run(") < rays.index('full_barrier(cmd, "rt mask");'), "the probes follow the rays' dispatch, before the next pass")
    need("who::present();" in present, "the probes' answers are told at the present")
    who = (VK / "vk_rt_scene_who.cpp").read_text(encoding="utf-8")
    comp = (VK / "shaders" / "rt_scene_who.comp").read_text(encoding="utf-8")
    trace = (VK / "shaders" / "rt_ao_trace.comp").read_text(encoding="utf-8")
    need('#include "rt_ao_common.glsl"' in comp, "the probe shader has the mask part's parameters block")
    # (each rule written in the probe is the mask part's, line for line, but for the name of the surface's place)
    for mine, theirs in (("const float bias = max(0.002, z * u.ao2.y);", "const float bias = max(0.002, z * u.ao2.y);"),
                         ("const vec3 Os = P0 + N * (bias * u.shadow.w * (1.0 + u.shadow2.w * (1.0 - clamp(ndl, 0.0, 1.0))));", "const vec3 Os = P + N * (bias * u.shadow.w * (1.0 + u.shadow2.w * (1.0 - clamp(ndl, 0.0, 1.0))));"),
                         ("const uint sun_drop = u.extra3.x > 0.0 && distance(P0, u.eye.xyz) <= u.extra3.x ? 0x40u : 0u;", "const uint sun_drop = u.extra3.x > 0.0 && distance(P, u.eye.xyz) <= u.extra3.x ? 0x40u : 0u;"),
                         ("const uint sun_mask = ((uint(u.mode.z) >> 8) & 0xffu) & ~sun_drop;", "const uint sun_mask = ((uint(u.mode.z) >> 8) & 0xffu) & ~sun_drop;"),
                         ("if (front || t > u.extra.w", "if (rayQueryGetIntersectionFrontFaceEXT(q, true) || t > u.extra.w"),
                         ("u.extra2.x + u.extra2.y * z", "u.extra2.x + u.extra2.y * z"), ("sun_mask & ~0x1au", "sun_mask & ~0x1au"), ("sun_mask & 0x1au", "sun_mask & 0x1au"),
                         ("t0 = t + 0.002;", "t0 = t + 0.002;")):
        need(mine in comp and theirs in trace, "the probe's ray has the mask part's rule: " + mine)
    need("Os + N * u.extra.x" in trace and "const vec3 from = Os + N * u.extra.x;" in comp, "the ray starts lifted off the surface by the same word")
    need("gl_RayFlagsOpaqueEXT" in comp and "vkCmd" in who and "rt_scene_who_comp_spv.h" in who, "every candidate is solid; the pass has its own header")
    build = (VK / "shaders" / "rt_scene_who_build.sh").read_text(encoding="utf-8")
    need("RT_SCENE_WHO_COMP_SPV" in build and "rt_scene_who.comp" in build and "rt_ao_build" not in build, "our script makes our header")
    need("RT_SCENE_WHO_COMP_SPV[]" in (VK / "shaders" / "rt_scene_who_comp_spv.h").read_text(encoding="utf-8"), "the header is the variable")

    # 3. no rule: the instances kept are as they were
    policy = (VK / "rt_scene_big_policy.h").read_text(encoding="utf-8")
    cpp = (VK / "vk_rt_scene_big.cpp").read_text(encoding="utf-8")
    need("must_not_cast" not in policy + cpp and "rule_written" not in policy + cpp and "kUncast" not in (VK / "vk_rt_scene_big.h").read_text(encoding="utf-8"), "no rule is written: nothing here reclassifies an instance")

    # 4. it reads and tells only: no Vulkan call, no GPU
    need("vulkan" not in cpp.lower() and "vkCmd" not in cpp and "VkCommandBuffer" not in cpp, "vk_rt_scene_big.cpp makes no Vulkan call")
    need("RX_VK_RT_SCENE_BIG" in cpp and "RX_VK_RT_SCENE_LEAVE" in cpp and "RX_VK_RT_SCENE_CTL" in cpp, "the three switches")
    need("ub_read(" in cpp, "the box is read from the game's memory on the CPU")

    # 5. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for word in ("RX_VK_RT_SCENE_BIG", "RX_VK_RT_SCENE_LEAVE", "RX_VK_RT_SCENE_CTL", "`leave=`", "vk: rt scene big:", "largest above the camera", "prog:<key>", "RX_VK_RT_SCENE_WHO", "`who=`", "vk: rt scene who:", "`nobox`", "`class:<mask>`", "`mesh`"):
        need(word in doc, "docs/ray-tracing.md: " + word)


if __name__ == "__main__":
    main()
