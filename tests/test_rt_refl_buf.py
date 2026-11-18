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
    trace = read(SH / "rt_refl_buf_trace.comp")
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
    need(re.search(r"kCntRequests = 0,", policy) and re.search(r"kOutcomeAt = 16,", policy) and re.search(r"kOutcomes = 11;", policy), "the policy's counter words")
    need("kOutcomes = 11u" in count and "kOutGate = 1, kOutNoBuffer = 2" in lookup, "the outcomes' numbers")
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

    # 3b. the trace pass: #727's block, #727's functions line for line (the like-for-like comparison of inline against buffer), its own sharing and its own writes
    need(block(trace, "uniform ReflFrame") == block(inline, "uniform ReflFrame").replace("set = 7, ", ""), "the trace pass's ReflFrame is rt_refl_lookup.frag's, member for member")
    def strip_hit(text):
        """The text without our `#ifdef HIT` blocks (the `#else` part of one kept): what a build without the hit's colour compiles, and #727's lookup has"""
        out, stack = [], []   # (per open #if: [is a HIT one, its lines are dropped now])
        for line in text.splitlines():
            word = line.split("//")[0].strip()
            if word.startswith("#if"):
                stack.append([word == "#ifdef HIT", word == "#ifdef HIT"])
                if stack[-1][0]:
                    continue
            elif word.startswith("#else") and stack and stack[-1][0]:
                stack[-1][1] = False
                continue
            elif word.startswith("#endif") and stack:
                if stack.pop()[0]:
                    continue
            if any(hit and dropped for hit, dropped in stack):
                continue
            out.append(line)
        return chr(10).join(out)

    def functions_of(text):
        start = text.index("// (interleaved gradient noise")
        end = text.index("vec4 rt_refl_trace(")
        return strip_hit(text[start:end] + function(text[end:], "vec4 rt_refl_trace(")).strip()
    need(functions_of(trace) == functions_of(inline), "the trace pass's rt_refl_noise, rt_refl_screen, rt_refl_level, rt_refl_march and rt_refl_trace are rt_refl_lookup.frag's, line for line")
    for line in ("const int rays = clamp(metal && rough >= rf.decode.w ? max(rf.count.x, rf.count.y) : rf.count.x, 1, 16);", "const bool wide = rf.count.w == 3;",
                 "ok_h = mh.y == me.y && abs(mh.x - far) < near && dot(rh, r) > 0.95;", "if (share_mode == 1) ok_v = ok_d = false;",
                 "found = rt_refl_trace(start, r, rough, dither, kind, hit_t);", "found.rgb *= found.a;",
                 "const float out_by = sqrt((float(i) + 0.5) / float(rays)) * rough * rough * rf.tune.w;", "const vec4 f = rt_refl_trace(start, ri, rough * 0.7, dither, ki, ti);"):
        need(line in trace, "the trace pass's line: " + line)
    for line in ("const bool wide = rf.count.w == 3;", "const int rays = clamp(metal && rough >= rf.decode.w ? max(rf.count.x, rf.count.y) : rf.count.x, 1, 16);", "if (share_mode == 1) ok_v = ok_d = false;"):
        need(line in inline, "the inline lookup still has: " + line)
    # stage 4: the hit's colour and the lights: the HIT blocks are marked, the hit file is the branch's with this pass's names, the counters are the policy's
    hit = read(SH / "rt_refl_buf_hit.glsl")
    need(trace.count("#ifdef HIT") >= 9 and "rt_refl_hit_albedo(hit_instance, hit_prim, hit_bary, at," in trace and "rt_buf_hit_lights(at, face, albedo," in trace, "the trace pass's hit blocks")
    need("hx.hit." in hit and "rf.hit" not in hit and "set = 7" not in hit and "set = 12" not in hit and "set = 1, binding = 0) uniform texture2DArray rt_tex[]" in hit and "binding = HB + 0, std430" in hit and "binding = HB + 1, std430" in hit,
         "the hit file reads the records at HB and HB + 1, the bindless table at set 1, its mode and limits from hx")
    need("#define HB 12" in trace and "#define HB 10" in trace and "binding = HB + 2, std140) uniform HitExtra" in trace and "RT_LIGHTS_BINDING (HB + 3)" in trace and "RT_GRID_BINDING (HB + 4)" in trace, "the hit's bindings follow the alpha tables'")
    need(re.search(r"kCntSrc = 8,", policy) and re.search(r"kCntLightRays = 27,", policy) and "atomicAdd(s_count[8u + rt_refl_src], 1u)" in trace and "lid == 3u ? 27u : lid == 4u ? 28u : lid >= 5u && lid <= 7u ? 24u + lid : lid" in trace, "the hit counters' words are the policy's")
    need("lamp_visible(at + face * 0.01, l.position, stop_x)" in trace and "n_top == rays_at_most" in trace and "sum * hx.lights.z" in trace and "rough < hx.gate.x" in trace and "w * albedo_l < floor_w" in trace and "min(cell.y, uint(hx.gate.z))" in trace, "the lights at a hit: the heaviest get a shadow ray, the rest are left out")
    need(host.count("make_pipe(k.trace_hit,") == 4 and "bindless::set()" in function(host, "void begin_frame(") and "w.storage_buffer(records), w.storage_buffer(resids);" in function(host, "void begin_frame("), "the hit pass's four builds, the bindless table as set 1")
    need("hrec::wanted()" in function(host, "void begin_frame(") and "VkBuffer table();" in read(VK / "vk_rt_hitrec.h") and "VkBuffer resids();" in read(VK / "vk_rt_hitrec.h"), "the records are read through hitrec's accessors")
    begin = function(host, "void begin_frame(")
    need("w.storage_buffer(list.buffer ? list.buffer : k.dummy, 0, list.buffer ? VK_WHOLE_SIZE : kDummyBytes)" in begin and "w.storage_buffer(list.grid ? list.grid : k.dummy, 0, list.grid ? VK_WHOLE_SIZE : kDummyBytes)" in begin,
         "a lights' list or grid the frame has none of is the zeroed stand-in with an explicit range, never a null buffer (AMD's driver read 0x18 from a null one in a push descriptor write)")
    for what in ("hrec::table()", "hrec::resids()", "bindless::set()", "bindless::layout()", "k.hit_extra", "k.dummy", "f.materials", "make_hit_pipe(k)"):
        need(what in begin[begin.index("const char* missing = nullptr;"):begin.index("if (want_hit && !missing)")], "the hit pass is not taken until it exists: " + what)
    need("storage_buffer(VK_NULL_HANDLE" not in host and "w.storage_buffer(list.buffer), w.storage_buffer(list.grid)" not in host, "nothing is pushed null")
    for name, var in (("hit", "RT_REFL_BUF_TRACE_HIT_COMP_SPV"), ("hit_full", "RT_REFL_BUF_TRACE_HIT_FULL_COMP_SPV"), ("hit_alpha", "RT_REFL_BUF_TRACE_HIT_ALPHA_COMP_SPV"), ("hit_alpha_fetch", "RT_REFL_BUF_TRACE_HIT_ALPHA_FETCH_COMP_SPV")):
        need("build rt_refl_buf_trace.comp rt_refl_buf_trace_%s_comp %s" % (name, var) in read(SH / "rt_refl_buf_build.sh"), "rt_refl_buf_build.sh makes the " + name + " build")
        h = (SH / ("rt_refl_buf_trace_%s_comp_spv.h" % name)).read_bytes()
        need(chr(13).encode() not in h and var.encode() in h, "the " + name + " header: LF line ends, the variable named")
    need("layout(push_constant) uniform P {" in trace and "static_assert(sizeof pc == 96" in host and "mat4 req_view_proj;" in trace, "the trace pass's push constants are 96 bytes")
    need(re.search(r"kCntRays = 5,", policy) and "lid < 3u ? 5u + lid" in trace and "kCntTaken = 6," in policy and "kCntMissed = 7," in policy, "the trace pass's counter words are the policy's")
    need("if (valid && !take)" in trace and "take" in trace, "a request that takes its leader's answer does not trace")
    need("imageStore(rt_refl_out_b2, t, b2);" in trace and "max(depth, 1e-3)" in trace, "a request's reflecting depth is above 0 (0 is no request)")
    need(host.count("make_pipe(k.trace,") == 4 and "scene_alpha()" in function(host, "bool make_trace_pipe(") and "scene_cuts() && scene_position_fetch()" in function(host, "bool make_trace_pipe("), "the four builds, picked as the inline lookup picks")
    need("mat4 req_view_proj;" in lookup and "rb.req_view_proj * vec4(p, 1.0)" in lookup and "write_extras(k, now, traced, sampled)" in function(host, "void begin_frame("), "the lookup puts the surface's world place through the requests' camera (the clip of this frame's pixel through a matrix product is the same clip, w 1: that was the depth test failing for every lookup)")
    # the virtual position and the search (stage 3): the lookup's arithmetic is the policy's, the block carries the requests' camera
    need("kOutcomes = 11u" in count and "kOutSearched = 9, kOutPlane = 10;" in lookup and "kOutSearched = 9," in policy and "kOutPlane = 10," in policy, "the outcomes' numbers, with the search and the plane")
    need("return (b.x * c13 + b.y * c30 + b.z * c01) / dot(r0, c13);" in lookup and "tt != t0 && !plane_ok(" in lookup and  "abs(dot(n, req_place(uvt, w1) - p)) <= 0.03 * far + 0.05 + 1.5 * foot" in lookup and "0.03f * far + 0.05f + 1.5f * footprint" in policy and "min(max(rb.kind.z, 2.0 * rough * rough * rf.tune.w), 1.0)" in lookup and "std::min(std::max(base_chord, 2.0f * rough * rough * cone), 1.0f)" in policy, "the plane test is the policy's")
    need("rf.eye.xyz + ray / max(d1, 1e-6) * (d1 + b20.x)" in lookup and "rb.spare.z != 0.0" in lookup and "rb.spare.y + 0.5" in lookup, "the virtual position: the eye along the view ray for the distance to the surface plus the hit's distance")
    need("req_inv_view_proj" in host and "req_eye" in host and "pol::live_word(k.live, w)" in function(host, "void read_ctl("), "the host keeps the requests' camera and reads its own control words")
    need("bool overflow = false;" in host and "if (overflow) return;" in host and "kMaxWrites = 24, kMaxBuffers = 16" in host, "a push past the writes' arrays is refused, not written over the acceleration structure's write (the crash)")
    need("depth_agrees" in policy and "abs(b20.y - c0.w) > 0.05 * c0.w + 0.02" in lookup, "the lookup's depth test is the policy's")
    need("x * x * (3.0 - 2.0 * x)" in lookup and "t * t * (3.0f - 2.0f * t)" in policy, "the lookup's vector weight is the policy's")
    need("rt_refl_out = vec4((own * (1.0 - w) + got.rgb * (share * weight)) / s, 1.0);" in lookup and "rt_refl_out = vec4((own * (1.0 - w) + found.rgb * share) / s, 1.0);" in inline, "the lookup ends as the inline one")

    # 4. the headers: ours, by our script, from the sources named; none of #727's changed
    script = read(SH / "rt_refl_buf_build.sh")
    for src, header, var in (("rt_refl_buf_lookup.frag", "rt_refl_buf_lookup_frag", "RT_REFL_BUF_LOOKUP_FRAG_SPV"), ("rt_refl_buf_count.comp", "rt_refl_buf_count_comp", "RT_REFL_BUF_COUNT_COMP_SPV"),
                             ("rt_refl_buf_trace.comp", "rt_refl_buf_trace_comp", "RT_REFL_BUF_TRACE_COMP_SPV"), ("rt_refl_buf_trace.comp", "rt_refl_buf_trace_full_comp", "RT_REFL_BUF_TRACE_FULL_COMP_SPV"),
                             ("rt_refl_buf_trace.comp", "rt_refl_buf_trace_alpha_comp", "RT_REFL_BUF_TRACE_ALPHA_COMP_SPV"), ("rt_refl_buf_trace.comp", "rt_refl_buf_trace_alpha_fetch_comp", "RT_REFL_BUF_TRACE_ALPHA_FETCH_COMP_SPV")):
        need("build %s %s %s" % (src, header, var) in script, "rt_refl_buf_build.sh makes " + header)
        h = (SH / (header + "_spv.h")).read_bytes()
        need(b"\r" not in h and var.encode() in h, header + "_spv.h: LF line ends, the variable named")
    for other in re.findall(r"^build (\S+) (\S+) ", script, re.M):
        need(other[1].startswith("rt_refl_buf"), "rt_refl_buf_build.sh makes only the headers of the names it owns")
    need("#version 460" in lookup and "#version 460" in count and "#version 460" in trace, "the shaders' version")

    # 5. the hooks in #727's file: four places, each marked, where the design says; the other files of #727's are as they were
    need(refl.count("reflbuf::") == 19 and refl.count("ours, not #727's") >= 5, "vk_rt_refl.cpp: the hooks are few and marked (patch, set layout, bind, the frame's hand-over)")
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
