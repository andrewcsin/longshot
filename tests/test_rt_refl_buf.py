"""The reflection buffer (RX_VK_RT_REFL_WAY=buffer; gpu/vk/rt_refl_buf_policy.h, vk_rt_refl_buf.cpp, shaders/rt_refl_buf_lookup.frag, rt_refl_buf_count.comp): the pure rules built as C++ and run
(tests/test_rt_refl_buf.cpp, which also has #727's linker read our lookup's module), that the shaders say what the policy says, that the lookup's frame block is #727's, that the hooks in #727's
files are few, marked and where the design says, that the headers are made by our script, and that the switches and the status line are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_refl_buf.py [--cxx g++]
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


def read(path):
    return path.read_text(encoding="utf-8")


def function(text, marker):
    start = text.index(marker)
    depth = 0
    for at in range(text.index("{", start), len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated: " + marker)


def block(text, marker):
    """The members of the uniform block named by marker, comments kept, from its `{` to the matching `}`"""
    start = text.index(marker)
    return text[text.index("{", start):text.index("} rf;", start)]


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

    # 1. the rules, and the lookup read by the linker
    build_and_run(args.cxx, ROOT / "tests" / "test_rt_refl_buf.cpp", ["-Wno-unused-variable"])   # (#727's linker header, read by the test, has one)

    policy = read(VK / "rt_refl_buf_policy.h")
    lookup = read(SH / "rt_refl_buf_lookup.frag")
    count = read(SH / "rt_refl_buf_count.comp")
    host = read(VK / "vk_rt_refl_buf.cpp")
    inline = read(SH / "rt_refl_lookup.frag")
    refl = read(VK / "vk_rt_refl.cpp")

    # 2. the shaders say what the policy says
    for name, value in (("kFlagMetal", 1), ("kFlagNormal", 16), ("kFlagValid", 128)):
        need(re.search(r"\b%s = %du" % (name, value), lookup) and re.search(r"%s = %d,\s" % (name, value), policy), "the lookup's flag %s is the policy's (%d)" % (name, value))
    for name, value in (("kFlagMetal", 1), ("kFlagBlended", 2), ("kFlagWater", 4), ("kFlagDepthWrite", 8), ("kFlagValid", 128)):
        need(re.search(r"\b%s = %du" % (name, value), count) and re.search(r"%s = %d,\s" % (name, value), policy), "the counting pass's flag %s is the policy's (%d)" % (name, value))
    for name, value in (("kCntRequests", 0), ("kCntMetal", 1), ("kCntBlended", 2), ("kCntWater", 3), ("kCntDepthWrite", 4), ("kOutcomeAt", 16)):
        need(re.search(r"\b%s = %du" % (name, value), count), "the counting pass's word %s (%d)" % (name, value))
    need(re.search(r"kCntRequests = 0,", policy) and re.search(r"kOutcomeAt = 16,", policy) and re.search(r"kOutcomes = 9;", policy), "the policy's counter words")
    need("kOutcomes = 9u" in count and "kOutGate = 1, kOutNoBuffer = 2" in lookup, "the outcomes' numbers")
    need(re.search(r"kOutGate = 1,", policy) and re.search(r"kOutNoBuffer = 2,", policy), "the policy's outcome numbers")
    need("rgba32ui) uniform writeonly uimage2D rt_refl_req0" in lookup and "rgba8) uniform writeonly image2D rt_refl_req1" in lookup, "the request images' formats")

    # 3. the frame block is #727's: the same members, the same words
    a, b = block(inline, "uniform ReflFrame"), block(lookup, "uniform ReflFrame")
    need(a == b, "rt_refl_buf_lookup.frag's ReflFrame is rt_refl_lookup.frag's, member for member")
    need("rf.eye.w == 0.0" in function(lookup, "void rt_refl_main()") and function(lookup, "void rt_refl_main()").index("rf.eye.w == 0.0") < function(lookup, "void rt_refl_main()").index("imageStore(rt_refl_req0"),
         "the lookup returns before any store for a draw that is not into the scene")
    # the first part of rt_refl_main is the inline lookup's own: the same arithmetic, line for line
    for line in ("const vec2 uv = gl_FragCoord.xy * rf.size.zw;", "const vec3 face = cross(dFdx(p), dFdy(p));", "const float limit = metal ? max(rf.decode.z, rf.tune.y) : rf.tune.y;",
                 "const float share = rf.tune.x * (1.0 - smoothstep(0.6 * limit, limit, rough));", "if (below < 0.02) r = normalize(r + n * (0.02 - below));",
                 "const vec3 o = p + n * (0.002 * far + 0.005);", "if (share <= 0.0 || !(h.w != 0.0)) {"):
        need(line in lookup and line in inline, "the lookup's line is the inline lookup's: " + line)

    # 4. the headers: ours, by our script, from the sources named; none of #727's changed
    script = read(SH / "rt_refl_buf_build.sh")
    for src, header, var in (("rt_refl_buf_lookup.frag", "rt_refl_buf_lookup_frag", "RT_REFL_BUF_LOOKUP_FRAG_SPV"), ("rt_refl_buf_count.comp", "rt_refl_buf_count_comp", "RT_REFL_BUF_COUNT_COMP_SPV")):
        need("build %s %s %s" % (src, header, var) in script, "rt_refl_buf_build.sh makes " + header)
        h = (SH / (header + "_spv.h")).read_bytes()
        need(b"\r" not in h and var.encode() in h, header + "_spv.h: LF line ends, the variable named")
    for other in re.findall(r"^build (\S+) (\S+) ", script, re.M):
        need(other[1].startswith("rt_refl_buf"), "rt_refl_buf_build.sh makes only the headers of the names it owns")
    need("#version 460" in lookup and "#version 460" in count, "the shaders' version")

    # 5. the hooks in #727's file: four places, each marked, where the design says; the other files of #727's are as they were
    need(refl.count("reflbuf::") == 9 and refl.count("ours, not #727's") >= 5, "vk_rt_refl.cpp: the hooks are few and marked (patch, set layout, bind, the frame's hand-over)")
    need(refl.index("if (reflbuf::wanted()) return reflbuf::patch_fragment(") > refl.index("uint32_t refl_patch_fragment(") and refl.index("if (reflbuf::wanted()) return reflbuf::patch_fragment(") < refl.index("static const bool quads"),
         "vk_rt_refl.cpp: the buffer's patch before the quad-operations test (it needs none)")
    need("reflbuf::set_layout()" in function(refl, "VkDescriptorSetLayout refl_set_layout()") and "reflbuf::bind_set(" in function(refl, "void refl_bind_set("), "the set's layout and bind")
    need(function(refl, "void refl_before_draw(").rstrip().endswith("}") and "reflbuf::after_draw(cmd, s, p, at, fr);" in function(refl, "void refl_before_draw("), "the frame's hook at the end of refl_before_draw")
    need("rt_refl_buf" not in read(VK / "rt_refl_spirv.h") and "reflbuf" not in read(VK / "vk_draw.cpp") and "reflbuf" not in read(VK / "vk_progcache.cpp") and "reflbuf" not in read(VK / "vk_rt.h"),
         "nothing of #727's but vk_rt_refl.cpp knows the buffer way")
    need("MKWVK_API_VERSION" not in host and "reflbuf" not in read(VK / "vk_api.h"), "vk_api.h is untouched")

    # 6. the way's rules in the host: read once, off unless asked, the lookup linked by #727's linker, early tests, the off set
    need("rt_refl_spirv::patch(spirv, out, lk, set, &why)" in function(host, "uint32_t patch_fragment("), "the lookup is linked by #727's linker")
    need("RT_REFL_BUF_LOOKUP_FRAG_SPV, sizeof RT_REFL_BUF_LOOKUP_FRAG_SPV / 4, true)" in host, "the lookup is linked with early fragment tests")
    need("fragmentStoresAndAtomics" in function(host, "uint32_t patch_fragment("), "a device with no fragment stores is left as it is")
    need('getenv("RX_VK_RT_REFL_WAY")' in function(host, "bool wanted()") and "static const bool" in function(host, "bool wanted()"), "the way is read once")
    need("vkCmdClearColorImage" in function(host, "void clear_image(") and "end_pass(cmd);" in function(host, "void begin_frame("), "the requests are cleared outside a render pass, every frame")
    need("k.draw_scene && k.set_real" in function(host, "void bind_set("), "only a draw the frame's work was done for binds the real set")

    # 7. documented
    doc = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("## Reflection buffer", "RX_VK_RT_REFL_WAY", "RX_VK_RT_REFL_SIZE", "RX_VK_RT_REFL_BUF_VECTOR", "vk: rt refl buffer:", "rt_refl_buf_build.sh", "request", "kept picture"):
        need(word in doc, "docs/ray-tracing.md: " + word)
    need(re.search(r"## Reflection buffer.*## Local lights", doc, re.S) or re.search(r"## Local lights.*## Reflection buffer", doc, re.S), "the section is in the document")


if __name__ == "__main__":
    main()
