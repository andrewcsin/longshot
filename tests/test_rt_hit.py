"""The ray tracing scene's alpha test in the rays (gpu/vk/rt_hit_math.h, vk_rt_hit.cpp, shaders/rt_alpha.glsl): the barycentric-to-micro-triangle
lookup proven by exhaustion (tests/test_rt_hit.cpp, built and run), the GLSL copy of it against the C++ one (the same constants and lines), the
record's layout, that the ALPHA shaders' bindings agree with the C++ side, that every shader still builds as it was without ALPHA (the
plain macros), that nothing runs without RX_VK_RT_ALPHA, and that the switches are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_hit.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, text):
    if not ok:
        raise SystemExit(text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_hit.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_hit.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_hit.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_hit.cpp failed:\n" + r.stderr + r.stdout)
    out = r.stdout
    need("size Rec 16" in out, "the record is not 16 bytes")
    cap = int(re.search(r"cap (\d+)", out).group(1))

    glsl = (VK / "shaders" / "rt_alpha.glsl").read_text(encoding="utf-8")
    math = (VK / "rt_hit_math.h").read_text(encoding="utf-8")
    # the GLSL lookup is the C++ one: the digit table's constants and the lines of the loop
    for const in ("0x800f0205u", "0x5020f008u"):
        need(const in glsl and const in math, "rt_alpha.glsl and rt_hit_math.h do not share the digit table %s" % const)
    for line in ("const uint iw = n - 1u - cx - cy - (up ? 0u : 1u);", "fxh ^= d & 1u;", "fyh ^= (d & ~(d >> 1)) & 1u;",
                 "index |= d << (2 * k);", "cx = min(cx, n - 1u - cy);",
                 "const uint sel = fxh | (fyh << 1) | (((cx >> k) & 1u) << 2) | (((cy >> k) & 1u) << 3) | (((iw >> k) & 1u) << 4);"):
        need(line in glsl, "rt_alpha.glsl: the lookup's line is missing or changed: " + line)
    need(re.search(r"kAlphaCap = %du;" % cap, glsl), "rt_alpha.glsl's candidate cap is not the C++ one (%d)" % cap)
    need("rt_alpha_table.rec.length()" in glsl, "no length check on the table")
    need("rt_alpha_bits.w.length()" in glsl and "prim >= r.z" in glsl, "rt_alpha.glsl does not bound its reads")

    # every ray loop confirms or passes over each candidate, once per Proceed
    need("rayQueryProceedEXT(q);) {" in glsl and "rayQueryConfirmIntersectionEXT(q)" in glsl, "the candidate loop is not a Proceed loop")

    # the shaders: the bindings declared under ALPHA, the plain macros otherwise, no other loop left
    shaders = {"rt_ao_trace.comp": (6, 7), "rt_gi_trace.comp": (9, 10), "rt_scene_debug.comp": (5, 6), "rt_refl_lookup.frag": (6, 7)}
    for name, (table, bits) in shaders.items():
        text = (VK / "shaders" / name).read_text(encoding="utf-8")
        need("binding = %d, std430) readonly buffer AlphaTable { uvec4 rec[]; } rt_alpha_table;" % table in text, name + ": the table's binding")
        need("binding = %d, std430) readonly buffer AlphaBits { uint w[]; } rt_alpha_bits;" % bits in text, name + ": the bits' binding")
        need("#define RT_PROCEED(q) while (rayQueryProceedEXT(q)) {}" in text and "#define RT_FLAGS(flags) (flags)" in text, name + ": the plain macros")
        need("while (rayQueryProceedEXT(" not in text.replace("#define RT_PROCEED(q) while (rayQueryProceedEXT(q)) {}", ""), name + ": a loop that takes no candidate")
    need("set = 7, binding = 6" in (VK / "shaders" / "rt_refl_lookup.frag").read_text(encoding="utf-8"), "the lookup's set")
    need("kBindings = 8;" in (VK / "rt_refl_spirv.h").read_text(encoding="utf-8"), "rt_refl_spirv.h: the lookup's set has 8 bindings")
    build = (VK / "shaders" / "rt_alpha_build.sh").read_text(encoding="utf-8")
    need(build.count("\nbuild ") == 9, "rt_alpha_build.sh builds 9 variants")
    for f in re.findall(r"^build \S+ (\S+) ", build, re.M):
        need((VK / "shaders" / (f + "_spv.h")).is_file(), "the header %s_spv.h is missing" % f)
        need(b"\r" not in (VK / "shaders" / (f + "_spv.h")).read_bytes(), "%s_spv.h has CRLF" % f)

    # nothing without the switch
    hit = (VK / "vk_rt_hit.cpp").read_text(encoding="utf-8")
    need('env_int("RX_VK_RT_ALPHA", 0, 0, 1)' in hit, "RX_VK_RT_ALPHA is not off by default")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("bool scene_alpha() { return scene_supported() && !omm_ok && dev.null_descriptor && dev.push_descriptor && hit::wanted(); }" in scene,
         "scene_alpha() is not behind the switch and a device with no micromaps")
    need("if (!n.c.format || n.c.format == kHoles || n.skinned || n.terrain || !scene_alpha()) return {};" in scene, "cut_bits runs without the switch")
    need("if (scene_alpha()) hit::begin(frame);" in scene, "begin is not behind scene_alpha()")
    need(scene.count("hit::flush(cmd, count);") == 1 and scene.count("FORCE_NO_OPAQUE_BIT_KHR") == 3 and scene.count("hit::place(") == 3, "the scene's hooks")
    includes = re.findall(r'#include "([^"]+)"', hit)
    need(includes[-1] == "vk_work.h", "vk_rt_hit.cpp: vk_work.h is not the last include")

    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for name in ("RX_VK_RT_ALPHA", "RX_VK_RT_ALPHA_LEVEL", "RX_VK_RT_ALPHA_MB", "RX_VK_RT_ALPHA_TRIS", "RX_VK_RT_ALPHA_REBAKE"):
        need("`%s" % name in docs, "docs/ray-tracing.md does not list %s" % name)
    print("PASS rt hit: the bird curve's inverse by exhaustion (levels 3-5), the shader's copy, the record, the bindings, the plain builds, nothing without RX_VK_RT_ALPHA")


if __name__ == "__main__":
    main()
