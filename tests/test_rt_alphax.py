"""The exact alpha test of the scene's rays (gpu/vk/rt_alpha_exact_math.h, vk_rt_alphax.cpp, shaders/rt_alpha.glsl's EXACT part; RX_VK_RT_ALPHA_EXACT): the arithmetic built as C++ and run on
invented memory and an invented texture (tests/test_rt_alphax.cpp: the run-time rule against the bake's at every cell's centre, a clear cell never opaque, the cards' rule, the reasons, the
level of detail, the control words), the record's layout against the GLSL's reads, the bake's and the run-time rule's lines side by side, the passes' bindings against the C++ side's, the
builds of the plain ALPHA shaders left as they were, nothing without RX_VK_RT_ALPHA, and the switches documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_alphax.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_alphax.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_alphax.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_alphax.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_alphax.cpp failed:\n" + r.stderr + r.stdout)
    out = r.stdout
    off = {k: int(v) for k, v in re.findall(r"offset (\w+) (\d+)", out)}
    need("size Rec 80" in out and "stride 5 header 2 kinds 1 3" in out, "the record is not five uvec4s, or the table's constants changed")
    cells = int(re.search(r"cells (\d+) margin (\d+)", out).group(1))
    need(cells == 2 * (64 + 256 + 1024) * 1, "the agreement was not checked at every cell of levels 3 to 5 of two triangles (%d)" % cells)

    glsl = read(SH / "rt_alpha.glsl")
    # the GLSL reads the record where C++ puts it: a = (index, vertex), b = (stride, vertices, prims, base_vertex), c = (flags, slot, threshold), d, e = the matrix
    need((off["index"], off["vertex"], off["stride"], off["vertices"], off["prims"], off["base_vertex"], off["flags"], off["slot"], off["threshold"], off["m"]) ==
         (0, 8, 16, 20, 24, 28, 32, 36, 40, 48), "the record's offsets")
    for text in ("const uint at = 2u + instance * 5u;", "at + 5u > uint(rt_alpha_exact.rec.length())", "packUint2x32(a.xy)", "packUint2x32(a.zw)", "uint64_t(b.w) + uint64_t(index)",
                 "v >= uint64_t(b.y)", "prim >= b.z", "if (b.x == 0u) return true;", "c.y >= 0xffffu", "uintBitsToFloat(c.z)", "uint64_t(prim) * 32ul", "soup.w[7] == 0u", "soup.w[6]",
                 "rt_alpha_exact.rec[at + 3u]", "rt_alpha_exact.rec[at + 4u]", "(head.x & 1u) == 0u", "nonuniformEXT(c.y)", "const uint64_t base = address & ~3ul;"):
        need(text in glsl, "rt_alpha.glsl: " + text)
    # the run-time rule is the bake's: the same threshold test on the alpha, the matrix as the bake applies it, the card's open unit square
    cut = read(SH / "rt_scene_cut.comp")
    omm = read(SH / "rt_scene_omm.comp")
    need("textureLod(alpha, at, 0.0).a >= pc.threshold" in cut and ".a >= uintBitsToFloat(c.z)" in glsl, "the static rule: the alpha (a) against the threshold, at or over is opaque")
    need("uv = vec2(uv.x * pc.m0.x + uv.y * pc.m0.z + pc.m1.x, uv.x * pc.m0.y + uv.y * pc.m0.w + pc.m1.y);" in cut and
         "uv = vec2(uintBitsToFloat(d.x) * p.x + uintBitsToFloat(d.z) * p.y + uintBitsToFloat(e.x), uintBitsToFloat(d.y) * p.x + uintBitsToFloat(d.w) * p.y + uintBitsToFloat(e.y));" in glsl,
         "the coordinate's matrix is not the bake's")
    need("if (at.x <= 0.0 || at.x >= 1.0 || at.y <= 0.0 || at.y >= 1.0) continue;" in omm and "if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0) return false;" in glsl,
         "the cards' unit square is not the bake's")
    need("textureLod(alpha, vec3(at, layer), pc.lod).a >= pc.threshold" in omm and "layer = floor(" in omm, "the card bake's rule")
    need("log2(1.0 + (rt_alpha_dist + t) / max(uintBitsToFloat(head.z), 0.001)) + uintBitsToFloat(head.y), 0.0, uintBitsToFloat(head.w)" in glsl, "the level of detail line")
    math = read(VK / "rt_alpha_exact_math.h")
    need("std::log2(1.0f + (camera_distance + along) / std::fmax(t.lod_near, 0.001f)) + t.lod_bias" in math, "the C++ level of detail line")
    # the exact test runs only where the bits cover the cell (a clear bit returns before it), and only in an EXACT build
    body = glsl[glsl.index("bool rt_alpha_solid("):]
    need(body.index("== 0u) return false;") < body.index("rt_alpha_texel(instance"), "the exact test runs before the bits are looked at")
    need("#ifdef EXACT" in body and "(r.w & 1u) != 0u" in body, "the exact test is not behind EXACT and the record's flag")
    need("rayQueryProceedEXT(q);) {" in glsl and "rayQueryConfirmIntersectionEXT(q)" in glsl and "kAlphaCap = 64u;" in glsl, "the candidate loop and its cap are as they were")

    # the passes: the binding the EXACT build declares is the one the C++ side writes (AO 8 of 0..8, GI 11 of 0..11), the table's set is 1, and the plain builds are as they were
    ao, gi = read(SH / "rt_ao_trace.comp"), read(SH / "rt_gi_trace.comp")
    need("layout(binding = 8, std430) readonly buffer AlphaExact { uvec4 rec[]; } rt_alpha_exact;" in ao, "AO's binding")
    need("layout(binding = 11, std430) readonly buffer AlphaExact { uvec4 rec[]; } rt_alpha_exact;" in gi, "GI's binding")
    need("rt_alpha_dist = z;" in ao and "rt_alpha_dist = vd;" in gi, "the passes do not give the texture's level the distance")
    need("layout(set = 1, binding = 0) uniform texture2DArray rt_tex[];" in glsl and "layout(set = 1, binding = 1) uniform sampler rt_smp;" in glsl, "the table's set in the shader")
    mask = read(VK / "vk_rt_mask.cpp")
    need("types, 9, 0, \"ray query, cut-outs by their bits and the texture\", true)" in mask and "VkDescriptorSetLayoutBinding b[10]{};" in mask and "VkWriteDescriptorSet w[10]{};" in mask,
         "vk_rt_mask.cpp: the build's nine bindings and the table's set")
    need("if (traced && p.textures) b.exact(alphax::table());" in mask and "if (traced && p.textures) alphax::bind_textures(cmd, p.layout);" in mask, "vk_rt_mask.cpp: the records and the set are bound")
    gic = read(VK / "vk_rt_gi.cpp")
    need("exact_code ? 3 : 2" in gic and "if (p.textures) alphax::bind_textures(cmd, p.layout);" in gic and "w.exact(alphax::table())" in gic, "vk_rt_gi.cpp: the build's twelve bindings and the table's set")
    need("VkWriteDescriptorSet w[kWrites]{};" in gic and "constexpr uint32_t kWrites = 24;" in gic and "static_assert(9 + 2 + 1 + gihit::Frame::kBindings <= kWrites" in gic,
         "GI's writes have room for the twelve of the exact build and the six of the hit pass (24)")
    alphax = read(VK / "vk_rt_alphax.cpp")
    need("vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 1, 1, &set, 0, nullptr);" in alphax, "the table is set 1")
    # nothing without the switches
    need("if (!hit::wanted() || (!asked && !S.ctl && S.tune.blocker_near <= 0.0f)) return false;" in alphax and 'env_int("RX_VK_RT_ALPHA_EXACT", 1, 0, 1)' in alphax, "the exact test is not behind RX_VK_RT_ALPHA, or its default is not on")
    need("if (!S.active || !instances) return;" in alphax and "if (!S.active) return;" in alphax, "a part of alphax runs without it being active")
    need("bool exact_wanted() { return wanted() && alphax::variants(); }" in read(VK / "vk_rt_hit.cpp"), "exact_wanted is not behind RX_VK_RT_ALPHA")
    need("bool cards_wanted() { return wanted() || hit::exact_wanted(); }" in read(VK / "vk_rt_hitrec.cpp"), "the cards' coordinates are kept without a reason")
    # the status line and the control words are in the code as documented
    need("vk: rt alpha exact:" in alphax and "% 600 == 0" in alphax and "exact=0|1, on, off, lod=, lodnear=, lodmax=, blockernear=" in alphax, "the log")
    # the blockers: a near receiver's sun mask is without kBlocker (the ray's own mask, no candidate loop, no flag in the record); the falling leaves are kBlocker | kCascade and stay in it
    scene = read(VK / "vk_rt_scene.cpp")
    need("rt_alpha_near" not in glsl and "rt_alpha_near" not in ao and "& 2u" not in glsl and "kFarOnly" not in math and "far_only" not in scene, "what the candidate way of the blocker rule had is gone")
    need("(r.w & 1u) != 0u) return rt_alpha_texel(" in glsl, "the exact record's flag is bit 0")
    need("const uint sun_drop = u.extra3.x > 0.0 && distance(P, u.eye.xyz) <= u.extra3.x ? 0x40u : 0u;" in ao and "#if defined(EXACT) || defined(SUNDROP)" in ao[ao.index("sun_drop") - 700:ao.index("sun_drop")] and
         "const uint sun_mask = ((uint(u.mode.z) >> 8) & 0xffu) SUN_DROP;" in ao and ao.index("sun_drop") > ao.index("kFlagShadow"), "the sun ray's mask in rt_ao_trace.comp")
    need("sun_drop" not in gi, "only the mask part's sun rays hold the rule: GI leaves it")
    need("q.extra3[0] = scene_alpha() ? alphax::blocker_near() : 0.0f," in mask, "R does not reach the mask pass's block")
    need("if (in.mask == kBlocker && scene_alpha()) hit::note_blocker();" in scene and "hit::place(row, alpha);" in scene and
         "(alpha ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR)" in scene, "a blocker is opaque again, and counted")
    need("from_static" not in scene and "is_shadow_model" not in math and "blockerbig" not in math, "what the blocker rule dropped is gone")
    need('env_float("RX_VK_RT_BLOCKER_NEAR", 50.0f)' in alphax and "S.tune.blocker_near <= 0.0f" in alphax, "RX_VK_RT_BLOCKER_NEAR's default or its part in choosing the EXACT builds")
    # the build script and its headers; the committed ALPHA builds' script is not changed
    build = read(SH / "rt_alpha_exact_build.sh")
    need(build.count("\nbuild ") == 4 and build.count("-DEXACT") == 3 and build.count("-DSUNDROP") == 1, "rt_alpha_exact_build.sh builds the three EXACT headers and the blocker rule\'s plain one")
    for f in re.findall(r"^build \S+ (\S+) ", build, re.M):
        need((SH / (f + "_spv.h")).is_file() and b"\r" not in (SH / (f + "_spv.h")).read_bytes(), "the header %s_spv.h is missing or has CRLF" % f)
    need(read(SH / "rt_alpha_build.sh").count("\nbuild ") == 10, "rt_alpha_build.sh changed")

    # the static shadow map's mesh draws (the pine's fronds as casters) get bits and the exact record without changing their class or mask
    scene = read(VK / "vk_rt_scene.cpp")
    need("if (scene_alpha() && !e.cards) e.alpha = static_cards_alpha(S, cmd, key, records, p.fallback_record_words, frame, &e.alpha_why);" in scene, "the pool's cards get no bits")
    need("hit::mesh_bake(cmd, key, mb, frame, why)" in scene and "hrec::card_capture(cmd, key, records, words, S.mesh_uv, kStaticCardTris, S.mesh_tex, frame)" in scene, "the pool's cards: bits and soup")
    need(scene.count("in.mask = e.leaf ? kBlocker | kCascade : e.cascade ? (e.cards ? kCascade | kCaster : cascut_blocks(e) ? kBlocker : kCaster) : e.cards ? kFoliage : kOpaque;") == 1 and
         scene.count("in.mask = e.leaf ? kBlocker | kCascade : e.cascade ? (md.cards ? kCascade | kCaster : cascut_blocks(e) ? kBlocker : kCaster) : md.cards ? kFoliage : kOpaque;") == 1, "#727's masks of the mesh draws changed")
    need("hit::note_unread_discard();" in scene, "the unread discards are not counted")
    hit = read(VK / "vk_rt_hit.cpp")
    need("m->second.used = S.frame;" in hit and "c == 3 || c == 6 || c == 7" in hit, "a placed static draw's bits are kept in use / the copies are counted")

    docs = read(ROOT / "docs" / "ray-tracing.md")
    for name in ("RX_VK_RT_ALPHA_EXACT", "RX_VK_RT_ALPHA_CTL", "RX_VK_RT_ALPHA_LOD", "RX_VK_RT_ALPHA_LOD_NEAR", "RX_VK_RT_ALPHA_LOD_MAX", "RX_VK_RT_BLOCKER_NEAR"):
        need("`%s" % name in docs, "docs/ray-tracing.md does not list %s" % name)
    print("PASS rt alpha exact: the run-time rule against the bake's at every cell's centre (levels 3-5), a clear cell never opaque, the cards, the reasons, the bindings, the plain builds, nothing without RX_VK_RT_ALPHA")


if __name__ == "__main__":
    main()
