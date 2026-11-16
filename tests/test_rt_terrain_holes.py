"""A terrain patch open where the game's map says hole (gpu/vk/rt_terrain_holes_math.h, vk_rt_holes.cpp, shaders/rt_terrain_holes.comp, shaders/rt_alpha.glsl's kind 4; RX_VK_RT_TERRAIN_HOLES): the
arithmetic built as C++ and run on invented maps (tests/test_rt_terrain_holes.cpp: the rule on sample texels, the map coordinate of a grid triangle's points, the four places of a micro-triangle, the
bake's bit against a reference, the exact rule, the record), the push constants and record layout against the shaders', the builds of the shaders without EXACT left as they were, the hooks in
the scene (each behind the switch), the switches and the status line documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_terrain_holes.py [--cxx g++]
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


def need(ok, text):
    if not ok:
        raise SystemExit(text)


def read(path):
    return path.read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_terrain_holes.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_terrain_holes.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_terrain_holes.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_terrain_holes.cpp failed:\n" + r.stderr + r.stdout)
    out = r.stdout

    # 1. the threshold: the same float in the shader's push (vk_rt_holes.cpp sends kThreshold) and the exact record
    math = read(VK / "rt_terrain_holes_math.h")
    need("0.501860797405242919921875f" in math and "0.501860797405242919921875f" in read(VK / "vk_rt_scene.cpp"), "the hole threshold is not the scene's holes_note's")

    # 2. the bake's push constants: C++ against the GLSL block (std430: a vec4 starts at a multiple of 16)
    comp = read(SH / "rt_terrain_holes.comp")
    holes = read(VK / "vk_rt_holes.cpp")
    block = re.search(r"layout\(push_constant\) uniform P \{(.*?)\} pc;", comp, re.S).group(1)
    names = re.findall(r"^\s*(uint64_t|vec4|vec2|float|uint)\s+(\w+);", block, re.M)
    need([n for _, n in names] == ["vertices", "indices", "data", "m0", "m1", "threshold", "count", "vertex_count", "level"], "the shader's push constants changed")
    off = 0
    where = {}
    for ty, name in names:
        size, align = {"uint64_t": (8, 8), "vec4": (16, 16), "vec2": (8, 8), "float": (4, 4), "uint": (4, 4)}[ty]
        off = (off + align - 1) // align * align
        where[name] = off
        off += size
    need(where["m0"] == 32 and where["m1"] == 48 and where["threshold"] == 56 and where["count"] == 60 and where["vertex_count"] == 64 and where["level"] == 68, "the shader's offsets: %r" % where)
    need("offsetof(Push, m) == 32 && offsetof(Push, threshold) == 56 && offsetof(Push, level) == 68" in holes and "sizeof(Push) == 72" in holes, "vk_rt_holes.cpp's Push is not the shader's block")
    need("float pad[2];" in holes and "uint32_t count, vertex_count, level;" in holes and "uint64_t vertices, indices, data;" in holes, "vk_rt_holes.cpp's Push members")
    # the bake's rule lines: nearest texel, red or green over the threshold is a hole, four places, any solid sets the bit, a triangle that does not read is solid whole
    for text in ("return max(t.r, t.g) <= pc.threshold;", "const vec2 p[4] = vec2[4]((a + b + c) / 3.0, a, b, c);", "solid = solid_at(w0 * corner[0] + p[k].x * corner[1] + p[k].y * corner[2]);",
                 "uint bits = 0xffffffffu;", "ok = ok && i < pc.vertex_count;", "if (solid) bits |= 1u << i;", "if (t >= pc.count) return;"):
        need(text in comp, "rt_terrain_holes.comp: " + text)
    cut = read(SH / "rt_scene_cut.comp")
    need(re.search(r"corners_of", comp) and all(line in comp for line in re.findall(r"^    (?:uint iu|uint iv|const uint iw|const bool upright|if \(!upright\)|const float s =|const float d =).*$", cut, re.M)),
         "rt_terrain_holes.comp's micro-triangle is not rt_scene_cut.comp's centre_of")
    need("addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE" in holes and "VK_FILTER_NEAREST" in holes, "the bake's sampler is the nearest texel")

    # 3. the exact record against the shader's reads (kind 4: the map's slot in c.y, the threshold in c.z, the matrix in the records 3 and 4 as the static draws have it)
    rec = re.search(r"rec kind (\d+) offsets m (\d+) threshold (\d+) slot (\d+) prims (\d+)", out)
    need(rec and rec.groups() == ("4", "48", "40", "36", "24"), "the exact record's layout: %r" % ((rec.groups() if rec else None),))
    glsl = read(SH / "rt_alpha.glsl")
    for text in ("kind != 1u && kind != 3u && kind != 4u", "if (kind == 4u) {", "uintBitsToFloat(md.x) * world.x + uintBitsToFloat(md.z) * world.z + uintBitsToFloat(me.x)",
                 "uintBitsToFloat(md.y) * world.x + uintBitsToFloat(md.w) * world.z + uintBitsToFloat(me.y)", "return max(texel.r, texel.g) <= uintBitsToFloat(c.z);",
                 "clamp(floor(mu * size), vec2(0.0), size - 1.0) + 0.5) / size", "rayQueryGetWorldRayOriginEXT(q) + rayQueryGetWorldRayDirectionEXT(q) * (t)"):
        need(text in glsl, "rt_alpha.glsl: " + text)
    # (the matrix: m0 x + m2 z + m4, m1 x + m3 z + m5: the same words the static draws' record keeps, rt_alpha_exact_math.h's Rec::m at byte 48)
    need("RT_WORLD_PARAM\n#define RT_WORLD_ARG(q, t)\n#endif" in glsl.replace("\r\n", "\n"), "the shaders without EXACT take no world argument")
    # the builds without EXACT are what they were: their headers carry no text of the world argument (nothing made them again); the three EXACT headers were
    build = read(SH / "rt_hit_build.sh")
    need("build rt_terrain_holes.comp rt_terrain_holes_comp RT_TERRAIN_HOLES_COMP_SPV" in build and (SH / "rt_terrain_holes_comp_spv.h").is_file(), "the bake's header and its build line")
    need(b"\r" not in (SH / "rt_terrain_holes_comp_spv.h").read_bytes(), "rt_terrain_holes_comp_spv.h has CRLF")

    # 4. the hooks in the scene, each behind the switch, and the pure header has no Vulkan
    scene = read(VK / "vk_rt_scene.cpp")
    need(len(re.findall(r"holes::", scene)) == 10 and scene.count("(scene_alpha() && holes::wanted())") == 5, "the scene's holes hooks changed: %d lines" % len(re.findall(r"holes::", scene)))
    need("if (!on || (!omm_ok && !(scene_alpha() && holes::wanted()))) return;" in scene, "holes_note is read for the bits only behind the switch, and unchanged where there are micromaps")
    for inc in re.findall(r'#include [<"]([^>"]+)[>"]', math):
        need(not inc.startswith("vk") and "vulkan" not in inc, "rt_terrain_holes_math.h includes " + inc)
    includes = re.findall(r'#include "([^"]+)"', holes)
    need(includes[-1] == "vk_work.h", "vk_rt_holes.cpp: vk_work.h is not the last include")
    need('env_int("RX_VK_RT_TERRAIN_HOLES", 1, 0, 1)' in holes and 'env_int("RX_VK_RT_TERRAIN_HOLES", 1, 0, 1)' in read(VK / "vk_rt_alphax.cpp"), "RX_VK_RT_TERRAIN_HOLES is not on by default")
    need("hit::wanted() &&" in holes, "the bits are not behind RX_VK_RT_ALPHA")
    hit = read(VK / "vk_rt_hit.cpp")
    need("alphax::place_holes(instance, r.key)" in hit and "kKindHoles = 3" in read(VK / "vk_rt_hit.h"), "hit::place does not give a patch's instance its exact record")

    # 5. documented
    docs = read(ROOT / "docs" / "ray-tracing.md")
    for name in ("RX_VK_RT_TERRAIN_HOLES", "holes=0|1", "The ground's holes"):
        need(name in docs, "docs/ray-tracing.md does not mention " + name)
    print("PASS rt terrain holes: the rule on sample texels, the map coordinate of a grid triangle, the four places of a micro-triangle, the bake against a reference, the exact rule, the record against the shader, the hooks behind the switch")


if __name__ == "__main__":
    main()
