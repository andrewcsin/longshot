"""The path-traced mode (RX_VK_RT bit 64; gpu/vk/rt_pt_policy.h, vk_rt_path.cpp, shaders/rt_pt.comp, rt_pt_median.comp, rt_pt_luma.comp): the pure rules built as C++ and run (tests/test_rt_pt.cpp), that
the shaders say what the policy says (bins, counters' words, flags), that the host's block and its descriptor writes fit, that the hooks outside our files are few, marked and where the design says, that the
headers are made by our script, and that the switches and the status line are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_pt.py [--cxx g++]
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

    build_and_run(args.cxx, ROOT / "tests" / "test_rt_pt.cpp")

    policy = read(VK / "rt_pt_policy.h")
    host = read(VK / "vk_rt_path.cpp")
    main_cs = read(SH / "rt_pt.comp")
    median = read(SH / "rt_pt_median.comp")
    luma = read(SH / "rt_pt_luma.comp")
    script = read(SH / "rt_pt_build.sh")

    # 1. the shaders say what the policy says
    need("const int kBins = 96, kClasses = 4;" in main_cs and "const int kBins = 96, kClasses = 4;" in median and "kBins = 96, kClasses = 4;" in policy, "the histograms' shape")
    need("const float kLo = -16.0, kStep = 0.25, kLitMin = 0.3, kLumaScale = 8.0, kLumaMax = 16.0;" in main_cs and "kLo = -16.0f, kStep = 0.25f, kLitMin = 0.3f;" in policy and "kLumaScale = 8.0f, kLumaMax = 16.0f;" in policy,
         "the bins' range, the lit threshold and the luminance's fixed point")
    need("const float kLo = -16.0, kStep = 0.25, kAverage = 0.9;" in median and "kAverage = 0.9f" in policy and "exp2(kAverage * log2(factor) + (1.0 - kAverage) * log2(measured))" in median, "the median pass's average is the policy's")
    need("kCntLightRays = 20u, kCntLightPicks = 21u, kCntLightNone = 22u, kCntEmissive = 23u, kCntBounceHit = 24u, kCntBounceSun = 25u, kCntBounceLight = 26u, kCntGameLuma = 27u, kCntGameN = 28u, kCntHitRecord = 29u, kCntHitTexture = 30u, kCntHitMean = 31u, kHistAt = 32u, kAmbHistAt = 416u, kCubeHistAt = 512u, kCntMoved = 608u, kCntNear = 609u, kCntLumaShort = 610u,\n                kCntBounceMore = 611u, kCntRouletteKilled = 612u, kCntRouletteKept = 613u, kCntSpecRays = 614u, kCntSpecMet = 615u, kCntDiffDist = 616u, kCntSpecDist = 617u, kCntEmitHits = 648u, kCntEmitSum = 649u, kCntEmitMax = 650u, kCntEmitPixels = 651u, kCntAlphaCand = 644u, kCntAlphaNoBits = 645u, kCntAlphaNoExact = 646u, kCntAlphaNoTex = 647u, kCntLightFloored = 630u, kCntLightGave = 631u, kCntLightCut = 632u, kCntLightPane = 633u, kCntProbe = 634u, kCntProbeEye = 655u, kCntEyeNone = 658u, kCntOcc = 766u, kCntEmitAnim = 762u, kCntEmitHist = 752u, kCntEmitSrc = 744u, kCntEmitFull = 735u, kCntSunReused = 731u, kCntKeptOnEmitter = 712u, kCntShadowKind = 716u, kCntProbeEye2 = 728u, kCntEmitSampleReceivers = 701u, kCntProbeRec = 670u, kCntProbeSun = 675u, kCntMotionOn = 618u, kCntMotionOk = 619u, kCntMotionMoved = 620u, kCntMotionShift = 621u;" in main_cs and
         "kCntFar3 = 14u, kCntFar4 = 15u" in main_cs, "the pass's counters' words")
    need("kCntLightRays = 20," in policy and "kCntGameLuma = 27, kCntGameN = 28," in policy and "kCntHitRecord = 29, kCntHitTexture = 30, kCntHitMean = 31," in policy and "kAmbHistAt = kHistAt + kClasses * kBins" in policy and "kCntWords == 797" in policy, "the policy's P2 words")
    for text in ("kCntPixels = 0,", "kCntSky,", "kCntNone,", "kCntShading,", "kCntFull,", "kCntClass0, kCntClass1, kCntClass2, kCntClass3,", "kCntLit,", "kCntShadowed,", "kCntWritten,", "kCntPaths,", "kCntSkyHit,",
                 "kCntFogBefore = 16", "kHistAt = 32,", "kCntMoved = kCubeHistAt + kBins,"):
        need(text in policy, "the policy's words: " + text)
    need("const uint kHistAt = 32u, kCntLit = 9u;" in median and "uint c[797]" in main_cs and "uint c[768]" in median and "uint c[768]" in luma and "kCountersBytes = 832 * 4" in host, "the median pass and the counters' size")
    need("cover = 6, cls = 3" in main_cs and "cover = 5, cls = 2" in main_cs and "cover = 4, cls = 1" in main_cs and "cover = 3, cls = 0" in main_cs and "(flags & 20u) == 0u" in main_cs,
         "the pass's classes are class_of_flags'")
    need("float luma(vec3 c)" in main_cs and "0.2126, 0.7152, 0.0722" in main_cs and "0.2126, 0.7152, 0.0722" in luma, "the luminance")
    for text in ("fresnel(vec3 f0, float v_dot_h) { return f0 + (1.0 - f0) * exp2(v_dot_h * (-5.55472994 * v_dot_h - 6.98316002)); }", "const float d = fma(fma(alpha * alpha, n_dot_h, -n_dot_h), n_dot_h, 1.0);",
                 "const float k = (0.5 * roughness + 0.5) * (0.5 * roughness + 0.5) * 0.5;"):
        need(text in main_cs and text in read(SH / "rt_di_def.comp"), "the game's sun highlight is rt_di_def.comp's: " + text)
    need("pow(abs(t.a), pt.decode.y) * pt.decode.x" in main_cs and "vec3(dir.x, dir.y, -dir.z)" in main_cs, "the cube's lookup and decode are the lit programs'")
    need("0x9fu" in main_cs, "the sun's and the sky's rays' mask is the inline reflection's sun ray's")

    # 2. the block and the writes
    block = main_cs[main_cs.index("uniform PtFrame {"):main_cs.index("} pt;")]
    need(block.count("mat4") == 2 and block.count("vec4") == 26 and block.count("ivec4") == 6, "the pass's block: two matrices, twenty vectors, six integer vectors (544 bytes: the fog volume's two)")
    need("static_assert(sizeof(Frame) == 544" in host and "float inv_view_proj[16];" in function(host, "struct Frame {") and "float eye[4], sun[4], sun_col[4], sky_col[4], decode[4];" in function(host, "struct Frame {") and
         "int32_t size[4], frame[4];" in function(host, "struct Frame {") and "float bias[4], stop[4], lunit[4];" in function(host, "struct Frame {") and "int32_t lights[4];" in function(host, "struct Frame {") and "float hit[4], bounce[4], more[4], mover[4];" in function(host, "struct Frame {"), "the host's block is the shader's")
    need("kMaxWrites = 24, kMaxBuffers = 16" in host and "bool overflow = false;" in host and "if (w.overflow) return;" in function(host, "void run(") and "if (!w.overflow)" in host, "a push past the writes' arrays is refused")
    # (the main pass: 11 writes, 13 with the cut-outs' tables; buffers 3 + 2; both under the arrays)
    pushed = function(host, "void at_fog(")
    pushed = pushed[:pushed.index("// D1: the two signals of this frame")] + pushed[pushed.index("k.dn_last_ran = true;"):]   # (the denoiser's own push: tests/test_rt_pd.py counts its 10)
    need(pushed.count("w.structure(") + pushed.count("w.sampled(") + pushed.count("w.stored(") + pushed.count("w.storage_buffer(") + pushed.count("w.uniform_buffer(") <= 42, "the main pass (13 with the cut-outs' tables) and the calibration (2) push at most 15 writes between them, each in its own push")
    need("std::vector<VkDescriptorType> b = {kStructure, kSampler, kSampler, kSampler, kSampler, kStorage, kStorage, kBuffer, kBuffer, kSampler, kUniform, kBuffer, kBuffer, kBuffer};" in host, "the main pass's binding types are the shader's order")
    need(re.search(r"binding = 0\) uniform accelerationStructureEXT", main_cs) and "binding = 9) uniform samplerCube" in main_cs and "binding = 10, std140, row_major) uniform PtFrame" in main_cs and "#define RT_LIGHTS_BINDING 11" in main_cs and "#define RT_GRID_BINDING 12" in main_cs and "binding = 13, std430) readonly buffer Materials" in main_cs and "binding = 14, std430" in main_cs, "the bindings")
    need("vk_stage != VK_SHADER_STAGE_FRAGMENT_BIT" in host and "Shader::TextureType::ColorCube" in host, "the cube is the fragment stage's cube descriptor")

    # 3. the headers: ours, by our script, from the sources named
    for src, header, var in (("rt_pt.comp", "rt_pt_comp", "RT_PT_COMP_SPV"), ("rt_pt.comp", "rt_pt_omm_comp", "RT_PT_OMM_COMP_SPV"), ("rt_pt.comp", "rt_pt_alpha_comp", "RT_PT_ALPHA_COMP_SPV"),
                             ("rt_pt_median.comp", "rt_pt_median_comp", "RT_PT_MEDIAN_COMP_SPV"), ("rt_pt_luma.comp", "rt_pt_luma_comp", "RT_PT_LUMA_COMP_SPV")):
        need("build %s %s %s" % (src, header, var) in script, "rt_pt_build.sh makes " + header)
        h = (SH / (header + "_spv.h")).read_bytes()
        need(chr(13).encode() not in h and var.encode() in h, header + "_spv.h: LF line ends, the variable named")
    for name in ("bounce", "bounce_full", "bounce_alpha", "bounce_alpha_fetch", "hit", "hit_full", "hit_alpha", "hit_alpha_fetch"):
        var = "RT_PT_%s_COMP_SPV" % name.upper()
        need("build rt_pt.comp rt_pt_%s_comp %s" % (name, var) in script, "rt_pt_build.sh makes the " + name + " build")
        h = (SH / ("rt_pt_%s_comp_spv.h" % name)).read_bytes()
        need(chr(13).encode() not in h and var.encode() in h, "the " + name + " header: LF line ends, the variable named")
    need("-DBOUNCE -DHIT -DALPHA -DFETCH" in script and "-DBOUNCE -DFULL" in script, "the bounce's builds")
    for other in re.findall(r"^build (\S+) (\S+) ", script, re.M):
        need(other[1].startswith("rt_pt"), "rt_pt_build.sh makes only the headers of the names it owns")
    need("-DOMM" in script and "-DALPHA" in script, "the cut-out builds")

    # 3b. P3: the bounce: marked blocks, one ray, the hit's colour from the reflection buffer's file, every object checked before the hit path
    hit_glsl = read(SH / "rt_refl_buf_hit.glsl")
    need(main_cs.count("#ifdef BOUNCE") >= 2 and "bounce_radiance(" in main_cs and "RAYS_NEAREST, (uint(pt.probe.w) & 0xffu), from, 0.0, dir, pt.bounce.z" in main_cs and "rt_refl_hit_albedo(inst, prim, bary, Hp, width, area, albedo, src)" in main_cs,
         "the bounce: a nearest-hit ray and the hit's colour")
    need("#define hx pt" in main_cs and '#include "rt_refl_buf_hit.glsl"' in main_cs and "binding = HB + 0, std430" in hit_glsl and "#define HB 16" in main_cs and "#define HB 14" in main_cs, "the hit's file is the reflection buffer's, its bindings follow the alpha tables'")
    need("if (l > 32.0) out_radiance *= 32.0 / l;" in main_cs and "lights_reservoir(Hp, Hn, -dir, 1.0, vec3(0.04), false, g, 16u + salt, factor, diffuse_l, highlight_l, rays, had, am, 0.0);" in main_cs, "a hit has the sun and one reservoir light, a fire fly's cap")
    body3 = function(host, "void at_fog(")
    for what in ("hrec::wanted()", "bindless::ready()", "bindless::usable()", "bindless::set()", "bindless::layout()", "hrec::table()", "hrec::resids()", "make_bounce_pipe(k, true)"):
        need(what in body3[body3.index("bool use_bounce = false"):body3.index("k.hit_in_use = use_hit;")], "the hit path is not taken until it exists: " + what)
    need("if (use_hit) w.storage_buffer(records, 0, VK_WHOLE_SIZE), w.storage_buffer(resids, 0, VK_WHOLE_SIZE);" in body3 and "use_hit ? bindless::set() : VK_NULL_HANDLE" in body3, "the records and the bindless set go with the hit pipeline only")
    need(host.count("PT_PICK(") >= 9, "the bounce's eight builds are picked")

    # 4. the hooks outside our files: few, marked, where the design says
    draw = read(VK / "vk_draw.cpp")
    need(draw.count("pt_note_draw") == 1 and "if (rt::pt_on()) rt::pt_note_draw(s, p);   // (ours, not #727's" in draw, "vk_draw.cpp: one hook line, marked")
    need(draw.index("rt::lights_note_draw(s, p,") < draw.index("rt::pt_note_draw(s, p)"), "vk_draw.cpp: beside the lamp list's note")
    h = read(VK / "vk_rt.h")
    need("kPath = 64" in h and "inline bool pt_on()" in h and "void pt_note_draw(const NvnState& s, const Program& p);" in h and h.count("ours, not #727's") >= 3, "vk_rt.h: the bit, pt_on, pt_note_draw, marked")
    scene = read(VK / "vk_rt_scene.cpp")
    need("rt_pt" not in scene.replace("opts.rt_pt", "") and "path::" not in scene and scene.count("opts.rt_pt") == 1 and "(opts.rt_pt ? kPath : 0);   // (ours, not #727's" in scene,
         "vk_rt_scene.cpp: the row's bit is one marked word in mode() (the gate is rt_di::gate's, which leaves bit 64 as it is)")
    need("vec3 sky_and_bounces(" in main_cs and "vec3 specular_ray(" in main_cs and "bool nearest_hit(" in main_cs and "square(g, 80u + uint(k)).x >= chance" in main_cs and "weight /= chance;" in main_cs and
         "k < int(pt.more.x)" in main_cs and "shared uint s_more[16];" in main_cs, "P4: the chain with its Russian roulette, the specular ray")
    need("kPlanes = 6" in policy and "static_cast<uint32_t>(pol::kPlanes) * width" in host and "g + ivec2(3 * pt.size.x, 0), vec4(diff, diff_t)" in main_cs and "g + ivec2(4 * pt.size.x, 0), vec4(spec / spec_albedo, spec_t)" in main_cs and
         "vec3 specular_albedo(" in main_cs and "const vec3 colour = albedo * diff + spec + own_emission;" in main_cs and "kPlaneDiffuse = 3, kPlaneSpecular = 4" in policy, "P5: the diffuse and specular signals, apart, in the accumulation image's planes 3 and 4")
    for view in ("diffuse", "specular", "distance", "specalbedo", "diffalbedo"):
        need('"%s"' % view in policy, "P5: the view " + view)
    need("pt.prev_view_proj * vec4(P, 1.0)" in main_cs and "float prev_view_proj[16];" in function(host, "struct Frame {") and "float prev_eye[4];" in function(host, "struct Frame {") and "std::memcpy(fr.prev_view_proj, v.prev_view_proj" in host and
         "view == 11" in main_cs and '"motion"' in policy, "D0: the frame before's matrix through the world place, the motion view, the stamps of both frames")
    at = function(host, "void at_fog(")
    need("if (hidden(mode(), opts.rt_shown)) {" in at and at.index("if (hidden(mode(), opts.rt_shown))") < at.index("scene_tlas(cmd)") < at.index("run(cmd, pipe, w, v.width, v.height") and
         '#include "rt_toggle.h"' in host and "k.was_hidden = true;" in at and "k.lights_picture = now" in at and at.index("if (hidden(mode(), opts.rt_shown))") < at.index("k.lights_picture = now"),
         "the Ray tracing: show row (and F8) hides the mode: before any of the pass, so no picture is written, no history is touched and the lantern lights' pass does not stand aside")
    need("(pt.frame.z & 8) == 0 ? 1 : 5" in main_cs and "((k.runs & 1) != 0 ? 8 : 0)" in host and "static_cast<int32_t>(k.runs & 1)" in host, "the stamps' and the history's parity follow the pass's own runs, so frames it stood aside for leave the last run the previous one")
    need("memory = pol::drift_cap(k.drift, memory)" in at and "fr.frame[1] = static_cast<int32_t>(memory)" in host and "pd::cap_for(k.camera_moved, static_cast<int>(memory), k.dn)" in host and
         "kSunJump = 0.0524f" in policy and "kColourJump = 0.34f" in policy and "kLightsKeep = 32" in policy, "a slow light shortens the memory (the trace pass's and the denoiser's), a jump restarts")
    need("RX_VK_RT_PT_LATE" in host and "late_log(k, now);" in host and "late_group(k, d);" in host and "k.late_left = k.live.late_probe" in host and "RX_VK_RT_PT_LATE" in read(ROOT / "docs" / "ray-tracing.md"), "the late probe: the draws before the fog that write colour and store no guide, named by program and state")
    need("bindless::stats()" in host and "bl_full" in policy and "bindless table of the hit records" in policy, "the status says how full the bindless table is")
    need("int32_t cuts[4];" in function(host, "struct Frame {") and "ivec4 cuts;" in main_cs and "fr.cuts[0] = static_cast<int32_t>(k.live.bounce_alpha)" in host and "k.live.reset = true;   // (the cost levers" in host, "the levers: bouncealpha, specalpha and flatfrom reach the pass in the block and restart the accumulation")
    need("uint am = uint(pt.cuts.x)" in main_cs and "uint am = uint(pt.cuts.y)" in main_cs and "depth >= uint(pt.cuts.z)" in main_cs and "#define PT_PROCEED(q, am)" in main_cs and "am == kAlphaNone ? RAYS_OPAQUE : RAYS" in main_cs and
         "sun_escapes(from, sun_dir, pt.lightx.w > 0.5 ? 1u : 0u)" in main_cs and "const vec3 sun_dir = normalize(L + t * (r * cos(phi)) + b * (r * sin(phi)));" in main_cs and "lights_reservoir(P, N, V, rough, f0, true, gseed, 8u, factor, diffuse_l, highlight_l, ray_l, had_l, pt.lightx.w > 0.5 ? 1u : 0u, own_luma)" in main_cs and "if (escapes(from, dir, 1u))" in main_cs,
         "the levers' rays: the bounce's and the specular ray's carry a mode, the primary sun, light and sky rays stay as they were")
    need("void scaled_pass(ivec2 gs)" in main_cs and "void indirect_light(" in main_cs and "if (pt.scaled.w == 1) {" in main_cs and "scaled_pass(g);" in main_cs and "const bool scaled_mode = pt.scaled.w == 2;" in main_cs and "ivec4 scaled;" in main_cs and
         "int32_t scaled[4];" in function(host, "struct Frame {") and "frame_offset(now, 1)" in host and "run(cmd, pipe, w, scaled_w, scaled_h, nullptr, 0, second)" in host and "fr_scaled.scaled[3] = 1;" in host and "fr.scaled[3] = split ? 2 : 0;" in host and "const bool split = use_nrd;" in host and "ni.sun_plane = split" in host and
         "kFrameSlots) * 2 * kFrameBytes" in host, "the scaled pass: its own block (kind 1) in the ring, its own dispatch at the scaled size, the indirect light one function for both sizes")
    need("const int scale = use_nrd ? scale_wanted : 1;" in host and "if (scale != k.scale_last || split != k.split_last) k.live.reset = true" in host and "ni.scale = scale" in host and "pol::offset_jitter(scale, sample_at, ni.sample_jitter);" in host and
         "ni.full_width = v.width" in host, "the scale applies only while the plug-in denoises, a change restarts, the plug-in is told the sample's place")
    need("rt_di::path_run_bits(asked_rows, getenv(\"RX_VK_RT_PT_ALSO\"))" in scene and "rt_di::path_asked_bits() = asked_rows" in scene and scene.index("path_run_bits") < scene.index("rt_di::refused(asked)"), "vk_rt_scene.cpp: one marked line makes the bits that run (the others stand aside under bit 64) before the gate's checks")
    need("inline int path_run_bits(int asked, const char* also) { return (asked & 64) != 0 && !path_also(also) ? 64 | (asked & 8) : asked; }" in read(VK / "rt_di_policy.h") and "RX_VK_RT bits asked for" in host and "bits_text(run)" in host, "with the mode on the other parts do not run, and the first status line says which bits were asked and which run")
    menu = read(VK / "vk_menu.cpp")
    late_cs = read(SH / "rt_pt_late.comp")
    need("path::before_late_draw(cmd, p, at);" in read(VK / "vk_rt_guides.cpp") and "void before_late_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at)" in host and "if (!k.late_dirty) k.late_dirty = true, k.late_dirty_frames++;" in host and
         "copy_scene(cmd, k, src, k.before.view" in host and "copy_scene(cmd, k, scene, k.after.view" in host and "const bool late_use = k.live.late_copy && show && k.late_frame == now && k.late_taken && (!k.late_stale || (k.live.late_guide && k.late_guide_copied))" in host and
         "run(cmd, k.late_pass, w, v.width, v.height, pc, sizeof pc)" in host and "build rt_pt_copy.comp rt_pt_copy_comp RT_PT_COPY_COMP_SPV" in read(SH / "rt_pt_build.sh") and "build rt_pt_late.comp rt_pt_late_comp RT_PT_LATE_COMP_SPV" in read(SH / "rt_pt_build.sh"),
         "the late layers: the scene's colour copied before the first late draw (the hook before the draw, ours), copied again at the fog's composite, the last pass takes the change over, off the frame a guided draw came after the copy")
    need("result[c] = m[c] * (after[c] / before[c]);" in late_cs and "result[c] = m[c] + (after[c] - before[c]);" in late_cs and "before != after" in late_cs and "const uint kCntLateSeen = 640u, kCntLateSurface = 743u, kCntLateReguided = 760u, kCntLateWriting = 761u;" in late_cs and "kCntLateSeen = 640," in policy and "uint c[768]" in late_cs,
         "the late rule: M x final / before where the late draw darkened, M + (final - before) where it added, continuous at final = before, only covered pixels, counted")
    need("const uint n = rt_pane_count(l);" in main_cs and "abs(dot(l.direction, dp)) > 0.06" in main_cs and "abs(s) <= 1.0 + 0.03 / max(sqrt(uu), 0.03)" in main_cs and "} else if (abs(dot(l.direction, d)) < 0.08 && length(d) < sqrt(max(l.quad.x, 0.0)) * 0.8 + 0.05) {" in main_cs and
         "min(cell.y, 32u)" in function(main_cs, "bool on_emitter(vec3 P, uvec2 cell) {"), "the emitter's own surface: inside one of the light's real panes and within centimetres of its plane; the disc about the centroid only for an area light that carries none")
    need("bool pt_sun_solid(" in main_cs and "bool sun_escapes(" in main_cs and "bool pt_solid_bits(" in main_cs and "#define HB 17" in main_cs and "layout(binding = 16, std430) readonly buffer AlphaExact" in main_cs and "#define RT_BINDLESS_DECLARED" in main_cs and
         "rt_alpha_dist = dist;" in main_cs and "kCntAlphaCand = 644u" in main_cs and main_cs.index("#include \"rt_refl_buf_hit.glsl\"") < main_cs.index("#include \"rt_alpha.glsl\"") and
         "make_exact_pipe(" in host and "const bool use_exact = use_hit && bits && k.live.sun_alpha == 0 && alphax::variants()" in host and "if (use_exact) w.storage_buffer(alphax::table(), 0, VK_WHOLE_SIZE);" in host and
         "build rt_pt.comp rt_pt_hit_alpha_exact_comp RT_PT_HIT_ALPHA_EXACT_COMP_SPV -DBOUNCE -DHIT -DALPHA -DEXACT" in read(SH / "rt_pt_build.sh") and "kCntAlphaCand = 644" in policy and "sunalpha" in policy,
         "sunalpha=exact: the sun's ray, the lights' primary ray and a pane's take the game's texture for the cut-outs' candidates (an EXACT build of the hit's pass, the rows between the tables and the records), counted; the bounce's and the specular ray's the bits")
    need("vec3 hit_emission(uint record)" in main_cs and "vec4 e = materials.m[4096u + min(record, 4095u)];" in main_cs and "out_radiance += hit_emission(record) * pt.emit.w;" in main_cs and "TEXTURED EMISSION (not built)" in main_cs and
         "atomicMax(s_emit[2]" in main_cs and "atomicMax(counts.c[kCntEmitHits + lid], s_emit[lid])" in main_cs and "vec4 emis;" in main_cs and "float emis[4];" in function(host, "struct Frame {") and "fr.emis[0] = k.live.emission" in host,
         "emission at a hit: a path that lands on a glowing surface takes the record's mean (the bounce hits and the specular ray's), clamped, counted; the textured emission's place is marked")
    need("vec3 pixel_emission(vec3 P, float dist, vec3 game, ivec2 gpx)" in main_cs and "dist * 1.003 + 0.02" in main_cs and "const vec3 own_emission = pixel_emission(P, dist, imageLoad(scene, g).rgb, g);" in main_cs and "const vec3 sun_rad = albedo * diff + spec + own_emission;" in main_cs and
         "if (pt.emis.x <= 0.0 && on_emitter(P, cell0))" in main_cs and "imageStore(accum, g, vec4(finite ? own_emission : vec3(0.0), 1.0));" in main_cs and "max(imageLoad(accum, g).rgb, vec3(0.0))" in read(SH / "rt_pd.comp") and
         "bool lights = false;" in policy, "the pixel's own emission: found by a ray from the eye (the instance's slot, no guide, no list), added outside the signals (the split's plane 0, the denoiser's composition, the mean), on_emitter only without the emission, the stand-in lights off")
    slots_cs = read(SH / "rt_pt_slots.comp")
    path_h = read(VK / "vk_rt_path.h")
    refl_cpp = read(VK / "vk_rt_refl.cpp")
    need("bool reflection_skipped(const NvnState& s, const Program& p, const DrawTargets& at) {" in host and "k.live.refl_skip" in host and "hidden(mode(), opts.rt_shown)" in function(host, "bool reflection_skipped(") and "now > k.shown_frame + 1" in host and "guides_store(s, p, at)" in host and
         "if (show) k.shown_frame = now;" in host and "!reflbuf::wanted() && path::reflection_skipped(s, p, at)" in host and "bool reflection_skipped(" in path_h and "offset = skip ? 0u : k.block_offset" in refl_cpp and "return reflbuf::bind_set(cmd, p, at);" in refl_cpp and
         "rt::refl_bind_set(cmd, p, rt_guard.at, rt::refl_draw_skipped(s, p, rt_guard.at))" in read(VK / "vk_draw.cpp") and "bool guides_store(const NvnState& s, const Program& p, const DrawTargets& at) {" in read(VK / "vk_rt_guides.cpp") and "l.refl_skip = std::atoi(v) != 0;" in policy,
         "reflskip: a guided, unblended lit draw of the inline way binds the frame's block slot 0 (off) while the picture is shown and not hidden; the buffer way is left as it is; the rows are told")
    need("k.live.sun_cards == 1 ? 0x8f : k.live.sun_cards == 2 ? 0x17 : k.live.sun_cards == 3 ? 0x117 : static_cast<int>(rt::temple::ray_mask(0x9f))" in host and "uint(pt.probe.w)" in function(main_cs, "bool escapes(") and "offscreen_blocks(from, dir, am)" in function(main_cs, "bool escapes(") and "rayQueryInitializeEXT(q, tlas, am == kAlphaNone ? RAYS_OPAQUE : RAYS, 0x88u, from, t0, dir, 100000.0);" in main_cs and "if (any(greaterThan(abs(ndc), vec2(0.95)))) return false;" in main_cs and "kCntOffRays = 713," in policy and main_cs.count("uint(pt.probe.w)") >= 4 and "glass::note_mask(in.mask);" in read(VK / "vk_rt_scene.cpp") and "uint(pt.probe.w)" in function(main_cs, "bool sun_escapes(") and "k.live.sun_cards != was_sun_cards" in host and "l.sun_cards = " in policy,
         "suncards: the sun's, the sky's and the lights' shadow rays' mask is the frame's word (0x9f both, 0x8f cascade, 0x17 visible: the mask without 0x88), a change restarts")
    need("shared uint s_eye[8];" in main_cs and "atomicAdd(counts.c[kCntEyeNone + lid], s_eye[lid]);" in main_cs and "atomicAdd(s_eye[e.a > 2.5 ? 6 : 5], 1u);" in main_cs and "atomicAdd(s_emit[1], uint(min(ll, 4.0) * 1024.0));" in main_cs and "counts.c[kCntProbeRec + 3u] = floatBitsToUint(prec.a)" in main_cs and
         "const uint kCntEmitCmpN = 652u, kCntWin = 666u, kMeans = 16384u, kBrightAt = 32768u, kReport = 49152u;" in slots_cs and "kCntEyeNone = 658," in policy and "kCntWinFlagged = 666," in policy and "kCntProbeRec = 670," in policy and "void rules_changed();" in read(VK / "vk_rt_glass.h"),
         "what the eye ray found at the covered pixels, the hits' kinds, the window slots' state and the probe's slot record are counted and told")
    need("vec3 emissive_direct(vec3 P, vec3 N, vec3 from, ivec2 g, uint salt, uint am, bool primary) {" in main_cs and "rt_emissive_sample(kept, vec4(square(g, salt + 40u), square(g, salt + 41u))" in main_cs and "const float scale = all_listed ? sum_target / kept_target : float(n_list) * sum_target / float(m) / kept_target;" in main_cs and "rt_emissive_cell_light(cell, all_listed ? uint(j)" in main_cs and
         "rt_emissive_target(em, e, P, N, pt.emit.z)" in main_cs and "pane_visible_own(from, point + np_end * 0.05, am, uint(pt.lights.z), kept_em, np, twins)" in main_cs and "pane_visible(from, point + np_end * end_out, am)" in main_cs and "if (!(depth > 0u && pt.emit.x > 0.0 && rt_emissive_cell_samples_slot((pt.lights.y & 1) != 0 ? rt_grid_cell(from) : uvec2(0u), min(record, 4095u)))) out_radiance += hit_emission(record) * pt.emit.w;" in main_cs and
         "radiance += emissive_direct(Hp, Hn, start, g, 1000u + salt, am, false);" in main_cs and "emissive_direct(P, N, from, gseed, 2000u," in main_cs and "vec4 emit;" in main_cs and "fr.emit[0] = k.live.emission && k.live.emit_sample" in host and "fr.emit[3] = k.live.emit_gain > 0.0f ? k.live.emit_gain : pol::glow_strength(opts.rt_pt_glow);" in host and "* scale * pt.emit.w * vis;" in main_cs and
         "k.live.emission && k.live.emit_sample) ? lights(cmd)" in host.replace("lights(cmd) : Lights{}", "lights(cmd) : Lights{}") and "kCntEmitSampleReceivers = 701," in policy and "kCntWords = kCntVolCheckEnd + 1" in policy and "l.emit_sample = std::atoi(v) != 0;" in policy,
         "emitsample: a reservoir over the cell's lights by rt_emissive_target, a point of the kept one's real triangles, one shadow ray, weighed by the reservoir; a diffuse bounce on a sampled slot adds no emission of its own, a specular ray's hit does; the grid is read with the lights off")
    need("(uint(pt.probe.w) & 0xffu)" in main_cs and "rayQueryInitializeEXT(q, tlas, RAYS_NEAREST, 0x17u, pt.eye.xyz, 0.0, dir, dist * 1.003 + 0.02);" in function(main_cs, "vec3 pixel_emission(") and "on_emitter(P, rt_grid_cell(P))" in function(main_cs, "vec3 pixel_emission(") and "(pt.probe.z & 2) == 0" in main_cs and main_cs.count("(pt.probe.z & 2) == 0") >= 3 and
         "kBrightAt + min(uint(rayQueryGetIntersectionInstanceIdEXT(q, true)), 16383u)" in main_cs and "kBrightAt = 32768u" in slots_cs and "weight *= 0.995" not in slots_cs and "kCalibBytes = 64 + (49152 + 32768) * 4" in host and "rt::describe_scene_instance(i, &si)" in host and "kCntShadowKind = 716," in policy and "kCntProbeEye2 = 728," in policy and "bool emis_tint = false;" in policy and "l.emit_cands = std::min(std::max(std::atoi(v), 1), 16)" in policy,
         "the pixel's own emission: the eye ray takes the camera's classes only, a pixel on a light's own surface with no record keeps the game's colour, a tinted record is no emission, the bright pixels without a record are counted by instance and told by program, the means do not age, the shadow rays are counted by kind")
    need("emitters::set_path_mode(pt_on());" in read(VK / "vk_rt_scene.cpp") and "casters::set_status(pt_on());" in read(VK / "vk_rt_scene.cpp") and read(VK / "vk_rt_scene.cpp").index("casters::set_status(pt_on());") < read(VK / "vk_rt_scene.cpp").index("emitters::set_path_mode(pt_on());") and "void set_path_mode(bool on);" in read(VK / "vk_rt_emitters.h"),
         "the path-traced mode announces itself to the emitters (set_path_mode follows pt_on() each frame, beside casters::set_status): a flame beside a game lamp is kept as an emitter")
    need("layout(binding = SH_BINDING, rgba16f) uniform image2DArray sun_hist;" in main_cs and "#define SH_BINDING 19" in main_cs and "bool escapes_classes(vec3 from, vec3 dir, uint classes) {" in main_cs and "escapes_classes(from, sun_dir, (uint(pt.probe.w) & 0xffu) & ~0x04u)" in main_cs and "imageStore(sun_hist, ivec3(g, cur_layer), hist_out);" in main_cs and "hist_read(taps, 1 - cur_layer, old, n);" in main_cs and
         "taps = hist_taps(uvp, expect, N.xy, luma(albedo), prev_plane);" in main_cs and "hist_same = taps.sum > 0.05, hist_shift = length(shift - pt.jit.xy);" in main_cs and "w.stored(k.sunh.view);" in host and host.count("b.push_back(kStorage);   // (the sun's history)") == 3 and "int sunacc = 0; " in policy and "kHistLayers = 12" in policy and "fr.cuts[3] = k.live.sunacc > 1 ? std::min(" in host and "kCntSunReused = 731," in policy,
         "the sun's history: a per-pixel image of two layers by parity, the last binding of every build, read where D0 says the surface was and is the same, none under a skinned caster's shadow (a second ray without the skinned class) nor right after one, held to 6 frames where the pixel moved a texel; sunacc 0 by default (the game's upscaler averages the raw sample), also while the camera moves when set")
    need("vec3 emissive_core(vec3 P, vec3 N, vec3 V, float rough, vec3 f0, bool full, vec3 from, ivec2 g, uint salt, uint am, bool primary, uint prev_light, float prev_boost, out uint kept_light_out, out bool kept_lit_out, out vec3 s_sum, out float g_sum, out vec3 highlight, out bool skinned_only) {" in main_cs and "vec3 ed = emissive_core(P, N, V, rough, sp.rgb, true, from, g, 3000u," in main_cs and "imageStore(sun_hist, ivec3(g, 2 + eb)," in main_cs and "imageStore(sun_hist, ivec3(g, 4 + eb)," in main_cs and
         "imageStore(accum, g, vec4(sun_out.rgb + emit_full_part, sun_out.a));" in main_cs and "emissive_direct(P, N, from, gseed, 2000u, pt.lightx.w > 0.5 ? 1u : 0u, true)" in main_cs and "pt.emit2.x > 0.0 && pt.scaled.w == 2 ? vec3(0.0)" in main_cs and "out_radiance += hit_emission(record) * pt.emit.w;" in main_cs and "float emit2[4];" in host and "kHistLayers = 12" in policy and
         "static const float v[8] = {0.5f, 1.0f, 2.0f, 4.0f, 6.0f, 8.0f, 12.0f, 16.0f};" in policy and '"Path tracing: glow strength", &opts.rt_pt_glow, 0, 7, 1, tx_pt_glow' in read(VK / "vk_menu.cpp") and "int rt_pt_glow = 1;" in read(VK / "vk_menu.h") and "kCntEmitFull = 735," in policy,
         "the emitters' direct light at the pixel, full size: the core with the pixel's normal and roughness gives a diffuse and a highlight of the same sample, kept in histories of their own by the stamps' motion, none under a skinned caster's shadow, in the plane with the sun's light; the half-size primary vertex samples none while it is on; the glow strength (menu row, emitgain over it) scales the sampled light and the hits' emission")
    need("layout(binding = 5, rgba8) uniform readonly image2D mark_surface;" in late_cs and "layer2 = pc.surface >= 2 && imageLoad(mark_writing, g).a > 0.0;" in late_cs and "const bool layer = layer1 || layer2 || mixed;" in late_cs and "result[c] = m[c] * clamp(after[c] / max(before[c], 1e-4), 0.0, 8.0);" in late_cs and "kCntLateSurface = 743u" in late_cs and
         "inline bool surface_layer(bool depth_test, bool depth_write, uint32_t src_rgb, uint32_t dst_rgb) { return depth_test && !depth_write && src_rgb == 5 && dst_rgb == 6; }" in read(VK / "rt_guide_policy.h") and "rt_guide::surface_class(s.ds.dt, s.ds.dw, s.blend[0].src_rgb, s.blend[0].dst_rgb)" in read(VK / "vk_rt_guides.cpp") and "k.programs[p.key][cls - 1]++;" in read(VK / "vk_rt_guides.cpp") and "inline uint32_t surface_class(bool depth_test, bool depth_write, uint32_t src_rgb, uint32_t dst_rgb)" in read(VK / "rt_guide_policy.h") and "w.stored(guides.mark_writing ? guides.mark_writing : scene);" in host and
         "w.stored(guides.mark_surface ? guides.mark_surface : scene);" in host and "int late_surface = 2; " in policy and "l.late_surface = std::min(std::max(std::atoi(v), 0), 2);" in policy and "kCntLateSurface = 743," in policy,
         "latesurface: a blended lit draw that tests depth, does not write it and blends by the standard alpha marks its pixels in a marker of its own, and the late rule takes the change at those pixels as a ratio in both directions, held to 0 .. 8")
    need("const float cos_e = rt_emissive_cos_emit(kept_em.flags, np, Lv);" in main_cs and "rt_emissive_cell_samples_slot((pt.lights.y & 1) != 0 ? rt_grid_cell(from) : uvec2(0u), min(record, 4095u))" in main_cs and "rt_emissive_slot_sampled(min(record" not in main_cs and "abs(dot(np, -Lv))" not in main_cs and "atomicAdd(s_src[cos_r > 0.0 ? 4 : 5], 1u);" in main_cs and
         "atomicAdd(s_src[(kept_em.flags & kEmissiveBulb) != 0u ? ((kept_em.flags & kEmissiveEstimate) != 0u ? 3 : 2) : (kept_kind == 1u ? 1 : 0)], add);" in main_cs and "uint(gm.r * 256.0)" in main_cs and "clamp(game, vec3(0.0), vec3(16.0))" in main_cs and "/ 256.0;" in slots_cs and "kReport = 49152u" in slots_cs and "kCalibBytes = 64 + (49152 + 32768) * 4" in host and "kCntEmitSrc = 744," in policy and "the records beside the game's picture" in policy,
         "the sampler's two lines (the emitter's cosine by the signed rt_emissive_cos_e (rt_emissive_cos_emit: 1 for a flame's quad), the hit rule by the cell's own candidates), the light added counted by what the kept light radiates by, the back faces refused counted, the measurement at a scale of 256 with a clamp of 16 and the records beside the game's picture told")
    need("HistTaps hist_taps(vec2 uvp, float expect, vec2 n_xy, float lum, int prev_plane) {" in main_cs and "void hist_read(HistTaps t, int layer, out vec3 rgb, out uint n) {" in main_cs and "hist_read(taps, 1 - cur_layer, old, n);" in main_cs and "hist_read(taps, 2 + 1 - eb, dold, dn);" in main_cs and "if (esk) dn = min(dn, 2u), hn = min(hn, 1u);" in main_cs and "if (sun_skinned) n = min(n, 2u);" in main_cs and "128.0" not in main_cs.split("imageStore(sun_hist")[-1][:200] and
         "const float wgt = light == prev_light ? target * prev_boost : target;" in main_cs and "imageStore(sun_hist, ivec3(g, 6 + eb)," in main_cs and "fr.jit[2] = k.live.hist_bilinear ? 1.0f : 0.0f" in host and "int emit_reuse = 20;" in policy and "bool hist_bilinear = true;" in policy and "kCntEmitHist = 752," in policy,
         "the full-size histories: fetched bilinearly at the exact place of the frame before with each tap weighed by its stamp's validity (histfetch=nearest the old), the motion measured with the jitter taken out, a skinned shadow gives a short history and no mark, the kept light of the frame before is a weighted candidate (emitreuse, 0 off), the lengths and the cap's share counted")
    need("const bool recopy = k.late_taken && k.late_stale && k.live.late_guide;" in host and "constexpr uint32_t kRecopyMax = 6;" in host and "run(cmd, k.copy_guide, wg, v.width, v.height, gsize, sizeof gsize);" in host and "wg.stored(gi.albedo);" in host and "w.stored(k.before_guide.view), w.stored(guides.albedo);" in host and
         "any(notEqual(imageLoad(before_guide, g), imageLoad(guide_now, g)))" in late_cs and "kCntLateReguided = 760u" in late_cs and "build rt_pt_copy_guide.comp rt_pt_copy_guide_comp RT_PT_COPY_GUIDE_COMP_SPV" in read(SH / "rt_pt_build.sh") and "bool late_guide = true;" in policy and "l.late_guide = std::atoi(v) != 0;" in policy and "kCntLateReguided = 760," in policy,
         "lateguide: a guided draw after the late copy no longer turns the frame's rule off: the copy is taken again at the next late draw (six a frame at most) and a pixel whose albedo guide differs from the copy's is left to the mode; 0 is the old rule")
    need("s_sum += e * geo, g_sum += geo;" in main_cs and "const vec3 ratio = clamp(s_now / max(s_old, vec3(1e-7)), vec3(0.05), vec3(20.0));" in main_cs and "dold *= ratio, hold *= ratio;" in main_cs and "if (rg < 0.8 || rg > 1.25) {" in main_cs and "imageStore(sun_hist, ivec3(g, 8 + eb), vec4(s_now, 1.0));" in main_cs and "imageStore(sun_hist, ivec3(g, 10 + eb), vec4(g_now, 0.0, 0.0, 1.0));" in main_cs and "if (have && pt.jit.w > 0.5 && (dn > 0u || hn > 0u)) {" in main_cs and
         "fr.jit[3] = k.live.emit_anim ? 1.0f : 0.0f;" in host and "bool emit_anim = true;" in policy and "kCntEmitAnim = 762," in policy and "l.emit_anim = std::atoi(v) != 0;" in policy,
         "emitanim: the emitters' history is scaled by the change of the lights' emission sum (per channel, held to 1/20 .. 20) before this frame's sample is blended in, cut short where the geometry sum changed by a fifth; counted")
    need("* pt.lunit.z;" in main_cs and "// (the light that arrives by a bounce: the bounce strength too, as the diffuse path's)" in main_cs and "fr.lunit[2] = k.live.bounce_gain >= 0.0f ? k.live.bounce_gain : pol::bounce_strength(opts.rt_pt_bounce)" in host and "pol::depth_of(k.live.depth, opts.rt_pt_depth)" in host and "if (depth_now != k.depth_last || bounce_now != k.bounce_last) k.live.reset = true" in host and
         '"Path tracing: bounces", &opts.rt_pt_depth, 0, 5, 1, tx_pt_depth' in read(VK / "vk_menu.cpp") and '"Path tracing: bounce light strength", &opts.rt_pt_bounce, 0, 5, 1, tx_pt_bounce' in read(VK / "vk_menu.cpp") and "int rt_pt_glow = 1;" in read(VK / "vk_menu.h") and "int rt_pt_bounce = 3;" in read(VK / "vk_menu.h") and "int rt_pt_depth = 1;" in read(VK / "vk_menu.h"),
         "the rows: bounce light strength (4) over the diffuse path's bounce and the specular ray's hit, bounces (2), glow strength (1), each live and restarting the picture; the words win")
    need("layout(binding = SH_BINDING + 1) uniform sampler2D game_mask;" in main_cs and "occ = clamp(texelFetch(game_mask, g_pixel, 0).r, 0.0, 1.0);" in main_cs and "diff += occ * (sky_and_bounces(from, dir, gseed, factor, dist, bounce_part, diff_t) + pt.lunit.z * bounce_part);" in main_cs and "g_pixel = g;" in main_cs and main_cs.count("g_pixel = g;") == 2 and
         host.count("b.push_back(kSampler);   // (the game's light mask: the occlusion, the last binding)") == 3 and "w.sampled(k.point, mask_view ? mask_view : guides.albedo);" in host and "rt::mask_target(&mt, &k.mask_level_tmp, &k.mask_layer_tmp)" in host and "| (mask_view ? 16 : 0) | (guides.emission && k.live.emit_guide ? 32 : 0)" in host and "k.pt_mask_tex = at.color[0]" in read(VK / "vk_rt_mask.cpp") and "bool mask_target(Texture** tex" in read(VK / "vk_rt.h") and "bool mat_occ = true;" in policy and "l.mat_occ = std::atoi(v) != 0;" in policy and "kCntOcc = 766," in policy,
         "matocc: the game's light mask (the combine's target, its red the game's ambient occlusion) is bound as the last binding and read at the pixel of the indirect light: it multiplies the sky's and the bounces' light, not the direct light nor the specular; the frame's bit 4 says it is valid; the word")
    need("kCntProbeEye = 655u" in main_cs and "counts.c[kCntProbeEye] = eye_word;" in main_cs and "rayQueryInitializeEXT(pq, tlas, gl_RayFlagsOpaqueEXT, 0xFFu" in main_cs and "kCntProbeEye = 655," in policy and "rt::describe_scene_instance(s.eye_instance, &si)" in host,
         "the probe's eye ray: the instance's number, the slot and the distance in three words, the instance described by the scene")
    need("vec3 measured_emission(uint slot, vec3 bound)" in main_cs and "if (e.a > 2.5)" in main_cs and "const uint kSlotMeans = 16384u, kBrightAt = 32768u;" in main_cs and "buffer Calib { float v[16]; uint s[]; } calib;" in main_cs and "if ((pt.probe.z & 1) != 0 && game_ok)" in main_cs and
         "const uint kCntEmitCmpN = 652u, kCntWin = 666u, kMeans = 16384u, kBrightAt = 32768u, kReport = 49152u;" in slots_cs and "mix(mean, now, 0.2)" in slots_cs and "kCalibBytes = 64 + (49152 + 32768) * 4" in host and "w.storage_buffer(k.calib, 0, VK_WHOLE_SIZE);" in host and
         "run(cmd, k.slots, w, 64, 64, nullptr, 0);" in host and "build rt_pt_slots.comp rt_pt_slots_comp RT_PT_SLOTS_COMP_SPV" in read(SH / "rt_pt_build.sh") and "kCntEmitCmpN = 652" in policy,
         "the measured emission: a slot's sums from the pixels, folded into a running mean by a pass of 4096 threads, the calibration buffer's words after its 16 floats, read by the hits of a slot of alpha 3, compared with #727's records")
    guides_cpp = read(VK / "vk_rt_guides.cpp")
    need("marked.image[2] = k.mark" in guides_cpp and "set = (cls == 1u && layer_real >= 1) || (cls == 2u && layer_real >= 2) ? k.set_real : k.set_mark_surface && cls == 1u ? k.set_mark_surface : k.set_mark_writing && cls == 2u && mode >= 2 ? k.set_mark_writing : k.set_mark;" in guides_cpp and "im.mark = k.mark.view" in guides_cpp and "vkCmdClearColorImage(cmd, k.mark.image" in guides_cpp and "k.live.late_keep && guides.mark" in host and
         "RT_PT_MARK_COMP_SPV" in host and "build rt_pt_mark.comp rt_pt_mark_comp RT_PT_MARK_COMP_SPV" in read(SH / "rt_pt_build.sh") and "imageStore(guide_specular, g, vec4(0.0))" in read(SH / "rt_pt_mark.comp"),
         "the late layers: a blended lit draw marks the pixels it touches (a set of its own), latekeep=1 takes the guide out under them before the pass")
    need("kCntProbe = 634u" in main_cs and "all(equal(g, pt.probe.xy))" in main_cs and "fr.probe[0] = probe_fx >= 0.0f" in host and "ivec4 probe;" in main_cs and "kCntProbe," in policy, "the pixel probe: the guides and the game's colour at a pixel, in the status")
    need('#include "rt_lights_panes.glsl"' in main_cs and "rt_pane_target_sample(l, vec3(square(g, salt + 20u), square(g, salt + 21u).x), pane_target)" in main_cs and "float pane_visible(" in main_cs and
         "const float est_sum = float(total) * (sum_target / float(m));" in main_cs and "est_sum < pt.lightx.z * own_luma" in main_cs and "pt.lightx.y * est_sum" in main_cs and "const float scale = est_sum / kept_target / chance;" in main_cs and
         "float lightx[4];" in function(host, "struct Frame {") and "fr.lightx[0] = emitters::panes_point()" in host and "kCntLightFloored = 630" in policy,
         "panes=point (the lamp agent's accessor into the block, a pane light's ray to a random pane point, no stop), the lights' relative cut (by chance) and floor, counted")
    need(menu.count("hn_pt_aside, ") == 5 and "const char* hn_pt_aside(int, int variant)" in menu and "do not run while this is On" in menu, "the other Ray tracing rows say they do not run while the path-traced row is On, and its own help says so")
    need('"Path tracing: indirect resolution", &opts.rt_pt_scale, 0, 2, 1, tx_pt_scale' in menu and "int rt_pt_scale = 1;" in read(VK / "vk_menu.h") and "Path tracing: indirect resolution" in read(ROOT / "README.md"), "the Graphics tab's row: Full, Half (the default), Quarter, applies at once")
    need("depth = 0; " in policy, "depth is 2 by default")
    row = re.search(r'\{TAB_GRAPHICS, "Ray tracing: path-traced \(preview\)", &opts\.rt_pt, 0, 1, 1, tx_onoff,.*?nullptr, (\w+), (\w+)\}', menu, re.S)
    need(row and row.group(1) == "true" and row.group(2) == "true" and menu.count("&opts.rt_pt,") == 1, "the row: Off / On, read once (a restart), the preset leaves it alone")
    need("int rt_pt = 0;" in read(VK / "vk_menu.h"), "opts.rt_pt is Off by default")
    hitrec = read(VK / "vk_rt_hitrec.cpp")
    need('getenv("RX_VK_RT_HIT")' in hitrec and "rt::pt_on()" in function(hitrec, "bool wanted() {"), "the hit records come on with the mode unless RX_VK_RT_HIT says otherwise")
    guides = read(VK / "vk_rt_guides.cpp")
    need(guides.count("path::at_fog(") == 1 and guides.count("path::after_draw(") == 1 and guides.index("path::at_fog(") < guides.index("di::deferred_at_fog(cmd, at, im)"), "vk_rt_guides.cpp: the path pass before the lantern lights'")
    need("(mode() & kPath) != 0" in function(guides, "bool on()"), "the guides are on for the path-traced mode")
    for name in ("vk_rt_refl.cpp", "vk_rt_gi.cpp", "vk_progcache.cpp", "vk_api.h"):
        need("rt_pt" not in read(VK / name) and "path::" not in read(VK / name), name + " is untouched")

    # 5. the order at the fog's composite, the mode's rules in the host
    body = function(host, "void at_fog(")
    need(body.index("end_pass(cmd);") < body.index("scene_tlas(cmd)") and body.index("clear_slot(") < body.index("run(cmd, pipe, w, v.width, v.height") < body.index("vkCmdDispatch(cmd, 1, 1, 1)"), "at_fog: the pass, then the calibration, outside a render pass")
    need("k.live.mode == pol::Mode::kSun && (dn_on || pol::shows(k.since_reset, k.live.settle))" in body and "pol::reset_between(k.cam, cam, k.live.reset, !dn_on)" in body, "the picture shows when the camera has stood, or always with the denoiser; a move resets, unless the denoiser carries the history")
    need("first_picture ? 0" in body, "the first frame of the picture starts the mean again (the image holds the frames before the reset)")
    need("RX_VK_RT_PT_CTL" in host and "pol::live_word(k.live, w)" in function(host, "void read_ctl("), "the control file")
    need("(mode() & pol::kBit) != 0" in function(host, "bool wanted()") and 'getenv("RX_VK_RT_PT")' in function(host, "bool wanted()"), "the bit and the switch, read once")

    need("k.unguided[p.key]++;" in host and "std::string unguided_report() {" in host and "s.unguided_report = unguided_report()" in host and "opaque draws into the scene of programs with no guide stores" in policy and "char buf[20000];" in policy,
         "the opaque draws of programs with no guide stores, by program, in the status (the terrain family without an environment cube has none: its triangles are the game's own colour)")
    need('value("pixhist")' in policy and "void pixhist_hook(VkCommandBuffer cmd, State& k, const Program& p, const DrawTargets& at, uint64_t now)" in host and "pixhist_hook(cmd, k, p, at, now);" in host and "build rt_pt_pixel.comp rt_pt_pixel_comp RT_PT_PIXEL_COMP_SPV" in (ROOT / "gpu" / "vk" / "shaders" / "rt_pt_build.sh").read_text(encoding="utf-8") and
         "o.v[pc.slot] = imageLoad(src, pc.px);" in (ROOT / "gpu" / "vk" / "shaders" / "rt_pt_pixel.comp").read_text(encoding="utf-8"), "the pixel history probe: the word, the hook before every draw, the one-texel copy into a host-visible buffer")
    need("void pixhist_off(State& k) {" in host and "return pixhist_off(k);" in host and "k.pix_left = 0, k.pix_n = 0, k.pix_frame = ~0ull, k.pix_dirty = false, k.pix_view = VK_NULL_HANDLE" in host and "k.main_area = std::max(k.main_area" in host and "a second, smaller scene" in host,
         "the pixel history probe puts everything back when its frames end, and a small pass of the frame is no scene for the late layers' images")
    need('value("terrainalb")' in policy and "int terrain_alb = 1;" in policy and "k.live.terrain_alb != 0 && show && guides.albedo && guides.specular" in host and "build rt_pt_albedo.comp rt_pt_albedo_comp RT_PT_ALBEDO_COMP_SPV" in (ROOT / "gpu" / "vk" / "shaders" / "rt_pt_build.sh").read_text(encoding="utf-8") and "(flags & 32u) == 0u" in (ROOT / "gpu" / "vk" / "shaders" / "rt_pt_albedo.comp").read_text(encoding="utf-8"),
         "terrainalb: the ground programs' albedo guide taken again before the pass, by the live word (0 as stored, 1 the game's hue, 2 grey)")
    need("dot(nm, nb) < 0.95" in late_cs and "result = have > 1e-5 ? after * (want / have) : result;" in late_cs and "result = after;" not in late_cs, "a layer over a surface whose colour has another hue than the game's before it takes the game's hue at the mode's brightness, not the game's lighting")
    need("if (k.big_area > 0 && area * 4 <= k.big_area) return;" in read(VK / "vk_rt_mask.cpp") and "std::string guides_sets_made() {" in read(VK / "vk_rt_guides.cpp") and "guide image sets made since the start, by scene size" in policy,
         "the game's small scene is never the view (the guides' images follow the main scene alone), and the status counts the guide image sets made by size")
    need('value("layerguides")' in policy and "int layer_guides = 2;" in policy and "(cls == 2u && layer_real >= 2) ? k.set_real" in read(VK / "vk_rt_guides.cpp") and "guides_layer_real" in host and "surface layers (class 1) that stored into the real guides" in policy,
         "a class-1 surface layer stores into the real guides (layerguides, default on), counted in the status")
    need("if (path::reflection_skipped(s, p, at)) {" in read(VK / "vk_rt_refl_buf.cpp") and "mode_covered" in read(VK / "rt_refl_buf_policy.h") and "the requests' sources" in read(VK / "vk_rt_refl_buf.cpp") and "if (blended && !water && !water_kind) {" in read(VK / "vk_rt_refl_buf.cpp"),
         "the reflection buffer stores no request for an opaque draw the path-traced mode lights, and the status counts the requests' sources")
    # 6. documented
    doc = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("## Path-traced mode", "RX_VK_RT_PT", "RX_VK_RT_PT_CTL", "vk: rt path:", "rt_pt_build.sh", "probe", "calibration", "the environment cube", "the fog"):
        need(word in doc, "docs/ray-tracing.md: " + word)


if __name__ == "__main__":
    main()
