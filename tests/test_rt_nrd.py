"""The path-traced mode's denoiser plug-in (gpu/vk/rt_nrd_policy.h, rt_nrd_shim.h, vk_rt_nrd.cpp, shaders/rt_nrd_front.comp and rt_nrd_back.comp, the hand-over in vk_rt_path.cpp): the pure rules built as C++ and run
(tests/test_rt_nrd.cpp), the two shaders' blocks, bindings and the host's writes the same, the push the host makes counted against its arrays, the licence rule (nothing of the denoiser library in this tree), the hand-over's
lines, the build script and the switches documented. No game, GPU, Vulkan or plug-in.

python -I -B tests/test_rt_nrd.py [--cxx g++]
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


def function_body(text, marker):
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
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "t.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_nrd.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_nrd.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_nrd.cpp failed:\n" + r.stderr + r.stdout)

    front = read(SH / "rt_nrd_front.comp")
    back = read(SH / "rt_nrd_back.comp")
    host = read(VK / "vk_rt_nrd.cpp")
    header = read(VK / "vk_rt_nrd.h")
    policy = read(VK / "rt_nrd_policy.h")
    shim = read(VK / "rt_nrd_shim.h")
    path = read(VK / "vk_rt_path.cpp")
    pd = read(VK / "rt_pd_policy.h")
    script = read(SH / "rt_nrd_build.sh")
    docs = read(ROOT / "docs" / "ray-tracing.md")

    # the licence rule: nothing of the denoiser library (its headers, its namespace, its notice, its shaders) in the files of ours, and the interface is plain C
    ours = {"rt_nrd_policy.h": policy, "rt_nrd_shim.h": shim, "vk_rt_nrd.cpp": host, "vk_rt_nrd.h": header, "rt_nrd_front.comp": front, "rt_nrd_back.comp": back}
    for name, text in ours.items():
        for banned in ('#include "NRD', "NRDDescs", "NRDSettings", "nrd::", "NVIDIA CORPORATION", "NRD.hlsli", "REBLUR_FrontEnd", "REBLUR_BackEnd", "NRD_FrontEnd"):
            need(banned not in text, name + " has " + banned + ": nothing of the library may be in this tree")
    need("extern \"C\"" in shim and "#include <stdint.h>" in shim and "namespace" not in shim and "class " not in shim, "the shim's header is plain C")
    for line in shim.splitlines():
        need(not line.startswith("#include") or line.strip() == "#include <stdint.h>", "the shim's header includes only stdint.h")
    need("LSNRD_ABI 1u" in shim and "LSNRD_ABI" in host, "the interface's version is checked by the host")

    # the shaders' blocks are the same, field for field (the host fills one block for both)
    block = lambda text: re.sub(r"[ \t]+\n", "\n", re.sub(r"//[^\n]*", "", text[text.index("uniform NrdFrame {"):text.index("} nf;")]))   # (the comments differ)
    need(block(front) == block(back), "rt_nrd_front.comp's block is rt_nrd_back.comp's, field for field")
    need("static_assert(sizeof(Block) == 288 && sizeof(Block) <= kBlockSlot" in host, "the host's block is 288 bytes (3 matrices, 5 vectors and the scale)")
    fields = re.findall(r"^\s*(mat4|vec4|ivec4) (\w+);", block(front), re.M)
    need([f[1] for f in fields] == ["inv_view_proj", "vp", "vp_prev", "vz", "vz_prev", "eye", "size", "hit", "scale"], "the block's fields")
    need("float inv_view_proj[16], vp[16], vp_prev[16];" in host and "float vz[4], vz_prev[4], eye[4];" in host and "int32_t size[4];" in host and "float hit[4];" in host and "int32_t scale[4];" in host, "the host's block has the shader's fields in order")
    need("std140, row_major" in front and "std140, row_major" in back, "row major blocks")

    # the bindings are the host's, in order
    need(re.findall(r"layout\(binding = (\d+)", front) == [str(i) for i in range(9)], "the front pass has bindings 0 to 8")
    need(re.findall(r"layout\(binding = (\d+)", back) == [str(i) for i in range(9)], "the back pass has bindings 0 to 8")
    for text in ("binding = 0) uniform sampler2D scene_depth", "binding = 1) uniform sampler2D guide_normal", "binding = 2, rgba32f) uniform image2D accum", "binding = 4, rgba16f) uniform writeonly image2D out_motion",
                 "binding = 5, r32ui) uniform writeonly uimage2D out_normal", "binding = 6, r32f) uniform writeonly image2D out_view_z", "binding = 7, rgba16f) uniform writeonly image2D out_diffuse",
                 "binding = 8, rgba16f) uniform writeonly image2D out_specular"):
        need(text in front, "rt_nrd_front.comp binding: " + text)
    for text in ("binding = 0) uniform sampler2D guide_normal", "binding = 3) uniform sampler2D den_diffuse", "binding = 4) uniform sampler2D den_specular", "binding = 5, rgba32f) uniform image2D accum",
                 "binding = 6, r11f_g11f_b10f) uniform writeonly image2D scene", "binding = 8) uniform sampler2D debug_layer"):
        need(text in back, "rt_nrd_back.comp binding: " + text)
    need("own_bindings({s, s, w, u, w, w, w, w, w})" in host and "own_bindings({s, s, s, s, s, w, w, u, s})" in host, "the host's two passes have the shaders' binding types in order")
    # their pushes: 9 writes each, under OwnWrites::kMax
    need("static constexpr uint32_t kMax = 12;" in host, "the writer's room")
    fr = host[host.index("GprofSpan timed(cmd, \"rt path nrd: the front pass"):]
    pushes = host[host.index("OwnWrites w;"):host.index("full_barrier(cmd, \"barrier (rt path nrd: the inputs)\")")]
    need(pushes.count(".sampled(") == 2 and pushes.count(".stored(") == 6 and pushes.count(".uniform(") == 1, "the front pass's push is 9 writes: 2 sampled, 6 stored, the block")
    backp = host[host.index("w.sampled(k.point, in.guide_normal), w.sampled(k.point, in.guide_albedo)"):host.index("dispatch_own(cmd, k.back")]
    need(backp.count(".sampled(") == 6 and backp.count(".stored(") == 2 and backp.count(".uniform(") == 1, "the back pass's push is 9 writes: 6 sampled (5 and the debug layer), 2 stored, the block")
    need(fr and "VkWriteDescriptorSet w[pol::kMaxDescriptors]{};" in host and "VkDescriptorImageInfo info[pol::kMaxDescriptors]{};" in host, "the plug-in's writes are in arrays of the policy's limit")
    need("kMaxDescriptors = 40" in policy and "if (l.max_descriptors > dev.max_push_descriptors)" in host and "max_descriptors > kMaxDescriptors" in policy and "d.resources_n > kMaxDescriptors" in policy, "the writes are checked against the arrays and the device before anything is recorded")
    need("pol::dispatch_refusal(l, d[i], k.with_validation)" in host and host.index("pol::dispatch_refusal(l, d[i]") < host.index("GprofSpan timed(cmd, \"rt path nrd: the front pass"), "every dispatch is checked before the first is recorded")
    need("if (dn > k.constant_slots)" in host, "the dispatches of a frame are counted against the ring")

    # the front pass's arithmetic is the policy's (the shader has the same lines written the same way)
    for text in ("(1.0 - exp2(-200.0 * r * r)) * sqrt(clamp(r, 0.0, 1.0))", "(nf.hit.x + abs(view_z) * nf.hit.y) * mix(nf.hit.z, 1.0, spec_curve(roughness))", "dot(c, vec3(0.25, 0.5, 0.25)), 0.5 * (c.r - c.b), dot(c, vec3(-0.25, 0.5, -0.25))",
                 "(m.x + m.y) * 0.5 + 0.5, c1 = (m.y - m.x) * 0.5 + 0.5", "max(clamp(roughness, 0.0, 1.0), 1.5 / 512.0)", "(n.z < 0.0 ? -r : r) * 0.5 + 0.5", "view_z_prev - view_z", "uv_of(c_prev) - uv_of(c_now)"):
        need(text in front, "rt_nrd_front.comp: " + text)
    for text in ("(1.0f - std::exp2(-200.0f * roughness * roughness)) * std::sqrt(saturate(roughness))", "(a + std::fabs(view_z) * b) * (c + (1.0f - c) * t)", "0.25f * rgb[0] + 0.5f * rgb[1] + 0.25f * rgb[2]", "(x + y) * 0.5f + 0.5f, c1 = (y - x) * 0.5f + 0.5f",
                 "std::max(saturate(roughness), 1.5f / 512.0f)", "(z < 0.0f ? -r : r) * 0.5f + 0.5f"):
        need(text in policy, "rt_nrd_policy.h: " + text)
    need("const float t = y.x - y.z;" in back and "max(vec3(t + y.y, y.x + y.z, t - y.y), vec3(0.0))" in back, "the back pass makes Y, Co, Cg linear")
    need("albedo * diffuse + specular * spec_albedo" in back, "the back pass puts the albedos back")
    need("imageLoad(accum, g + ivec2(nf.size.z * nf.size.x, 0)).x <= 0.0) return;" in back and "st.x <= 0.0" in front, "both passes' coverage is the trace pass's surface stamp")
    need("const float kFar = 1.0e7;" in front and "imageStore(out_view_z, gs, vec4(kFar));" in front and "vec3(0.0, 0.0, 1.0), 1.0" in front, "a pixel with no guide has a far depth and a normal that is not NaN")
    need("b.size[3] = k.with_validation && in.view == 0 ? 20 : in.view;" in host and "view == 20" in back, "the debug layer is view 20 of the back pass")

    # the host: the DLL is looked for, refused when it is not ours, nothing recorded when it is refused, the objects kept across a size change and let go when idle
    for text in ("RX_VK_RT_NRD_DLL", "longshot_nrd.dll", "lsnrd_abi", "lsnrd_run_frame", "game_module_path", "LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR"):
        need(text in host, "vk_rt_nrd.cpp: " + text)
    need("teardown(k, false);" in host and "teardown(k, true);" in host and "bool full" in host and "k.idle == 300" in host, "a size change lets go the instance and the images, 300 idle frames everything")
    need("!k.statics" in host and "k.statics = true;" in host, "the pipelines, samplers and rings are made once")
    need("constexpr uint32_t kSlots = 8" in host and "in.frame % kSlots" in host, "a ring of frames for the blocks and the constants")
    need("k.made++, k.bytes_live += im.bytes" in host and "k.freed++" in host and "allocation_size(im.memory)" in host, "the plug-in's images are counted, by what the allocations take")
    need("GprofSpan timed(cmd, x.name" in host and "GprofSpan timed(cmd, \"rt path nrd: the front pass" in host and "GprofSpan timed(cmd, \"rt path nrd: the back pass" in host, "the passes are named in the profiler")
    need("A2B10G10R10_UNORM_PACK32" in host and "VK_IMAGE_USAGE_SAMPLED_BIT;   // (the other format cannot be stored to" in host, "the normal is stored as 32-bit words and read as 10-10-10-2 through a read-only view")

    # everything let go waits the frames the images wait: the statics go to a dead list, a failed plug-in is idle, nrdretry forgets a refusal and keeps a loaded library
    need("std::vector<std::pair<Statics, uint64_t>> dead_statics;" in host and "k.dead_statics.push_back({std::move(d), texture_frame_no()})" in host and host.count("pol::dead_due(now,") == 2, "the statics are freed after the images' frames")
    teardown = function_body(host, "void teardown(State& k, bool full)")
    need("destroy_pipe(" not in teardown and "vkDestroy" not in teardown and "destroy_buffer(" not in teardown, "a teardown destroys nothing at once")
    need("pol::counts_in_use(in_use, k.failed)" in host, "a failed plug-in counts as idle")
    retry = function_body(host, "bool word(const char* w)")
    need("teardown(k, true)" in retry and "k.failed = false" in retry and "if (!k.loaded) k.tried_load = false;" in retry and "k.retries++" in retry and "logf(" in retry, "nrdretry lets go, forgets and keeps a loaded library")
    need("nrd::retries() != k.nrd_retries" in path and "k.nrd_told = false" in path, "a retry makes the mode say a refusal again")
    # the hand-over: a few lines in the trace pass's file
    for text in ('#include "vk_rt_nrd.h"', "|| nrd::word(w)", "nrd::prepare(cmd, pol::scaled_extent(v.width, scale_wanted), pol::scaled_extent(v.height, scale_wanted))", "nrd::run(ni)", "nrd::tick(now,", "nrd::release();", "nrd::stats()", "nrd::status_text()",
                 "use_nrd || (make_denoiser_images(cmd, k) && make_denoise_pipes(k))", "denoise=2 (the plug-in) cannot run: denoise=1 (the mode's own denoiser) takes its place", "k.dn_engine == 2", "k.dn_engine == 1"):
        need(text in path, "vk_rt_path.cpp: " + text)
    need("ni.stamp_plane = (k.runs & 1) != 0 ? 5 : 1" in path, "the stamp plane is the trace pass's (frame.z bit 8: the run's parity)")
    need("if (dn_on && !use_nrd) {" in path and "if (dn_on && use_nrd) {" in path, "the plug-in and the mode's own denoiser are two branches")
    need("s.plugin = std::atoi(v) == 2" in pd and "bool plugin = false;" in pd, "denoise=2 is the plug-in's word")
    hand = path[path.index("if (dn_on && use_nrd) {"):path.index("if (dn_on && !use_nrd) {")]
    need(hand.count("\n") < 14, "the hand-over to the plug-in is a few lines")

    # the shaders' headers and their script
    need("rt_nrd_front.comp" in script and "rt_nrd_back.comp" in script and "RT_NRD_FRONT_COMP_SPV" in script and "RT_NRD_BACK_COMP_SPV" in script and "--target-env vulkan1.3" in script, "the script builds both")
    for name, var in (("rt_nrd_front_comp_spv.h", "RT_NRD_FRONT_COMP_SPV"), ("rt_nrd_back_comp_spv.h", "RT_NRD_BACK_COMP_SPV")):
        data = (SH / name).read_bytes()
        need(b"\r" not in data and (b"const uint32_t " + var.encode() + b"[]") in data, name + ": LF line ends, the array's name")
        need(("#include \"shaders/" + name + "\"") in host, "the host includes " + name)
    need(b"\r" not in (VK / "rt_nrd_shim.h").read_bytes(), "LF in the interface header")

    # documented
    for text in ("denoise=2", "RX_VK_RT_NRD_DLL", "longshot_nrd.dll", "nrdvalidate", "nrdaccum", "RX_VK_RT_PT_NRD_", "rt_nrd_shim.h", "RTX SDKs", "GPL"):
        need(text in docs, "docs/ray-tracing.md: " + text)
    print("ok")


if __name__ == "__main__":
    main()
