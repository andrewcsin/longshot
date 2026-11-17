"""The path-traced mode's denoiser (gpu/vk/rt_pd_policy.h, shaders/rt_pd.comp, the passes in vk_rt_path.cpp): the pure rules built as C++ and run (tests/test_rt_pd.cpp), the shader's block the trace pass's, its bindings
and push constants the host's, the counters' words, the build script, and the switches and the passes documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_pd.py [--cxx g++]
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
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_pd.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_pd.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_pd.cpp failed:\n" + r.stderr + r.stdout)

    pd = read(SH / "rt_pd.comp")
    pt = read(SH / "rt_pt.comp")
    host = read(VK / "vk_rt_path.cpp")
    policy = read(VK / "rt_pt_policy.h")
    script = read(SH / "rt_pd_build.sh")
    docs = read(ROOT / "docs" / "ray-tracing.md")

    # the block is the trace pass's, field for field, but for its binding and its comments
    block = lambda text: re.sub(r"//[^\n]*", "", text[text.index("uniform PtFrame {"):text.index("} pt;")])   # (the comments differ)
    need(block(pd) == block(pt), "rt_pd.comp's block is rt_pt.comp's, field for field")
    need("layout(binding = 8, std140, row_major) uniform PtFrame" in pd and "layout(binding = 10, std140, row_major) uniform PtFrame" in pt, "the block's bindings")
    need("float prev_view_proj[16];" in host and "float prev_eye[4];" in host, "the host's block has the previous matrix")

    # the bindings are the host's, in order: three samplers, five storage images, the block, the counters
    order = [("binding = 0) uniform sampler2D", "kSampler"), ("binding = 1) uniform sampler2D", "kSampler"), ("binding = 2) uniform sampler2D", "kSampler"), ("binding = 3, rgba32f) uniform image2D accum", "kStorage"),
             ("binding = 4, rgba32f) uniform image2DArray hist", "kStorage"), ("binding = 5, rgba16f) uniform image2DArray mom", "kStorage"), ("binding = 6, rgba16f) uniform image2DArray filt", "kStorage"),
             ("binding = 7, r11f_g11f_b10f) uniform image2D scene", "kStorage"), ("binding = 9, std430) buffer Counts", "kBuffer")]
    for text, _ in order:
        need(text in pd, "rt_pd.comp binding: " + text)
    need("{kSampler, kSampler, kSampler, kStorage, kStorage, kStorage, kStorage, kStorage, kUniform, kBuffer}" in host, "the host's pipelines have the shader's binding types in its order")
    # descriptor writes of the denoiser's push: 3 sampled + 5 stored + 1 uniform + 1 buffer = 10, under kMaxWrites (24) and its 2 buffers under kMaxBuffers (16)
    run = host[host.index("// D1: the two signals of this frame, to a picture"):host.index("k.dn_last_ran = true;")]
    need(run.count("w.sampled(") == 3 and run.count("w.stored(") == 5 and run.count("w.uniform_buffer(") == 1 and run.count("w.storage_buffer(") == 1, "the denoiser's push is 10 descriptor writes, 2 of them buffers")
    need("static_assert(sizeof(Push) == 64" in host and "layout(push_constant) uniform Push {" in pd and "float sigma_n, virtual_rough, no_hit, dist_tol;" in pd and "int32_t iter, step_width, par, cap, keep, reset, view, flags;" in host, "the push constants are the shader's")
    need("push, \"denoiser's" not in host and host.count(", b, 64, \"denoiser's") == 3, "three pipelines, 64 bytes of push constants")
    # the images
    need("make_image(cmd, k.hist, VK_FORMAT_R32G32B32A32_SFLOAT, k.width, k.height, 4, false)" in host and "make_image(cmd, k.mom, VK_FORMAT_R16G16B16A16_SFLOAT, k.width, k.height, 2, false)" in host and
         "make_image(cmd, k.filt, VK_FORMAT_R16G16B16A16_SFLOAT, k.width, k.height, 4, false)" in host and "VK_IMAGE_VIEW_TYPE_2D_ARRAY" in host, "the history, moments and filter images: formats and layers (array views)")
    # what is made when, and let go when: the denoiser's images only when it is wanted, every image counted, the idle ones let go
    need("bool make_denoiser_images(" in host and "dn_wanted && (use_nrd || (make_denoiser_images(cmd, k) && make_denoise_pipes(k)))" in host and "k.dn_idle == 300" in host and "k.off_idle == 300" in host and "held.imgs_made++" in host and "k.imgs_freed++" in host and
         "make_image(cmd, k.hist" not in function_body(host, "bool make_sized("), "the denoiser's images are made when wanted and let go when idle, and counted")
    # the passes' order and their profiler spans
    for span in ("rt path denoiser: the temporal pass", "rt path denoiser: the filter", "rt path denoiser: the composition"):
        need('"%s"' % span in host, "the profiler's span: " + span)
    need(host.index("run(cmd, k.pd_temporal") < host.index("run(cmd, k.pd_atrous") < host.index("run(cmd, k.pd_compose"), "temporal pass, filter, composition, in that order")
    need("reset_between(k.cam, cam, k.live.reset, !dn_on)" in host and "pol::shows(k.since_reset, k.live.settle)" in host and "(dn_on ||" in host, "the denoiser carries the history through a moved camera and shows at once; without it the old way")
    # the three builds, our own script
    for line in ("build rt_pd_temporal_comp RT_PD_TEMPORAL_COMP_SPV -DTEMPORAL", "build rt_pd_atrous_comp RT_PD_ATROUS_COMP_SPV -DATROUS", "build rt_pd_compose_comp RT_PD_COMPOSE_COMP_SPV -DCOMPOSE"):
        need(line in script, "rt_pd_build.sh: " + line)
    for name in ("temporal", "atrous", "compose"):
        need((SH / ("rt_pd_%s_comp_spv.h" % name)).exists() and "\r" not in read(SH / ("rt_pd_%s_comp_spv.h" % name)), "the committed header %s, LF" % name)
        need('#include "shaders/rt_pd_%s_comp_spv.h"' % name in host, "the host includes " + name)
    # counters: the shader's words are the policy's
    need("const uint kCntPd = 622u;" in pd and "kCntPdCovered," in policy and "kCntPdCovered == 622" in policy and policy.index("kCntPdCovered,") < policy.index("kCntPdReused,") < policy.index("kCntPdSpecVirtual,") < policy.index("kCntPdSpecSurface,") <
         policy.index("kCntPdClamped,") < policy.index("kCntPdDiffLength,") < policy.index("kCntPdSpecLength,") < policy.index("kCntPdSpecNone,"), "the denoiser's counters, in the order the shader's shared array flushes them")
    # the filter's rules are in the shader: the edge-stopping terms, the clamp, the virtual place
    for needle in ("pow(max(dot(Nc, Nq), 0.0), pc.sigma_n)", "exp(-abs(sq.x - dc) / (pc.sigma_z * dc * max(1.0, length(vec2(o))) + 1e-5))", "sqrt(max(cd.a, 0.0))", "pt.eye.xyz + dir * (dist + rs.a)",
                   "pc.clamp_k * sqrt(", "mix(fd.rgb, hd.rgb, td * td * (3.0 - 2.0 * td))", "albedo * diffuse + specular * spec_albedo"):
        need(needle in pd, "rt_pd.comp: " + needle)
    # docs: the switches and the passes
    need("D1" in docs and all(w in docs for w in ("denoise=", "dnpasses=", "dncap=", "dnkeep=", "dnfade=", "dnclamp=", "history", "fdiffuse")), "the denoiser's switches and views are documented")
    print("ok")


if __name__ == "__main__":
    main()
