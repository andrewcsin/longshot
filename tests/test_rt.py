"""Ray-traced ambient occlusion (gpu/vk/vk_rt.cpp, gpu/vk/rt_policy.h): its rules built as C++ and run (tests/test_rt.cpp),
that nothing of it is asked of the device or done in the draw path without RX_VK_RTAO, that the push-constant layouts
match their shaders, that the scene hook runs once a frame at the first draw that samples the scene, that the vertex draws'
capture is transform feedback around the draw call alone with a part of the capture for each draw, that every build is
followed by a barrier that is made, that the occlusion is traced, blended with its history, smoothed and written into the
game's own occlusion image in that order (and a frame that traces an earlier frame's structure captures and builds
nothing), that the game's own occlusion is left out only with the switch and only once the ray-traced one is in its image
(one occlusion, never two and never none), that the sun's shadows are traced and written only when asked for, into the
game's shadow mask and never brighter than the game's own, and the SPIR-V headers made from the shaders as they are now
(when glslangValidator is here). No game or GPU required.

python -I -B tests/test_rt.py [--cxx g++]
"""
import argparse
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SHADERS = VK / "shaders"


def function(source, start):
    """A function's body from its first line to its closing brace at the start of a line"""
    at = source.find(start)
    if at < 0:
        raise SystemExit("%s is missing" % start.rstrip(" {("))
    body = source[at:]
    return body[:body.index("\n}\n")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # the device: the extensions and their features only with the switch, and ray queries only with the structures
    main_cpp = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    device = function(main_cpp, "bool create_device() {")
    ext = device[device.index("if (rt_wanted()) {"):]
    ext = ext[:ext.index("\n    }\n")]
    for name in ("VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME", "VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME", "VK_KHR_RAY_QUERY_EXTENSION_NAME",
                 "VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME"):
        if name not in ext:
            raise SystemExit("vk_main.cpp: %s is not asked for under rt_wanted()" % name)
    if main_cpp.count("VK_KHR_RAY_QUERY_EXTENSION_NAME") != 1 or main_cpp.count("VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME") != 1:
        raise SystemExit("vk_main.cpp: the ray query or the transform feedback extension is named outside the switch's block")
    for part in ("if (dev.accel_struct) *tail = &accel", "if (dev.ray_query) *tail = &rq", "if (dev.transform_feedback) *tail = &xfb",
                 "dev.transform_feedback = dev.transform_feedback && dev.ray_query && xfb.transformFeedback;",
                 "dev.ray_query = dev.ray_query && dev.accel_struct && rq.rayQuery;",
                 "dev.accel_struct = dev.accel_struct && accel.accelerationStructure && f12.bufferDeviceAddress && f12.descriptorIndexing;"):
        if part not in device:
            raise SystemExit("vk_main.cpp: %s is missing" % part)

    # the draw path: the geometry only for the depth prepass's fallback mesh draws with the switch; the occlusion once a frame
    # at the lighting's first draw that reads the game's occlusion image; the debug view only with its switch
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    if "if (d.mesh && p.fallback && rt_wanted()) rt_note_geometry(cmd, s, p, d, at);" not in draw:
        raise SystemExit("vk_draw.cpp: the geometry hook is not gated on d.mesh && p.fallback && rt_wanted()")
    note = function(draw, "static void rt_note_geometry(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const Targets& at) {")
    for part in ("if (target_write_mask(p, s, 0) != 0 || !s.ds.dw) return;", "g.records = fallback_records_address;", "p.fallback_position_lines",
                 "VK_FORMAT_B10G11R11_UFLOAT_PACK32"):
        if part not in note:
            raise SystemExit("vk_draw.cpp rt_note_geometry: %s is missing" % part)
    game = function(draw, "static void rt_game_ao_draw(VkCommandBuffer cmd, const Targets& at) {")
    if game.index("if (!rt_wanted()) return;") > game.index("texture_frame_no()"):
        raise SystemExit("rt_game_ao_draw: work is done before RX_VK_RTAO is asked")
    for part in ("static thread_local uint64_t done", "rt::game_ao_sampled(gfx_sampled().data(), gfx_sampled().size());", "end_pass(cmd);",
                 "rt::occlusion_break(cmd, game_ao, at.n ? at.color[0] : nullptr, at.n ? at.color_level[0] : 0, at.n ? at.color_layer[0] : 0);"):
        if part not in game:
            raise SystemExit("rt_game_ao_draw: %s is missing" % part)
    view = function(draw, "static void rt_scene_draw(VkCommandBuffer cmd) {")
    if view.index("if (!rt::debug_view_wanted() && !rt::bounce_wanted()) return;") > view.index("texture_frame_no()"):
        raise SystemExit("rt_scene_draw: the hook does work without RX_VK_RTAO_DEBUG or RX_VK_RTGI")
    for part in ("static thread_local uint64_t done", "rt::scene_target();", "gfx_sampled()", "end_pass(cmd);", "rt::bounce_apply(cmd);",
                 "rt::debug_view(cmd);"):
        if part not in view:
            raise SystemExit("rt_scene_draw: %s is missing" % part)
    if "reactive_scene_draw(cmd, p, s, at);\n    rt_game_ao_draw(cmd, at);" not in draw:
        raise SystemExit("vk_draw.cpp: the occlusion's hook is not beside the reactive mask's, before the pass")
    # the sun's shadows: the mask's hook and the shadow maps' only when they were asked for
    mask = function(draw, "static void rt_mask_draw(VkCommandBuffer cmd) {")
    if mask.index("if (!rt::mask_wanted()) return;") > mask.index("texture_frame_no()"):
        raise SystemExit("rt_mask_draw: work is done before the sun's shadows are asked for")
    for part in ("rt::mask_sampled(gfx_sampled().data(), gfx_sampled().size())", "end_pass(cmd);", "rt::shadow_break(cmd);"):
        if part not in mask:
            raise SystemExit("rt_mask_draw: %s is missing" % part)
    if "if (at.n || !at.depth || !rt::sun_wanted()) return;" not in function(draw, "static void rt_light_draw(const NvnState& s, const Program& p, const Targets& at) {"):
        raise SystemExit("rt_light_draw: a draw that is no shadow map's is looked at, or one without the sun's shadows asked for")
    # (RX_VK_RT_BLANK, a look at the lit passes' inputs: nothing of it without its switch and the occlusion's)
    blank = function(draw, "static void rt_blank_draw(VkCommandBuffer cmd, const Targets& at) {")
    if blank.index("if (!asked || !rt_wanted()") > blank.index("texture_frame_no()") or "rt::blank(cmd, const_cast<Texture*>(t));" not in blank:
        raise SystemExit("rt_blank_draw: a texture is cleared without RX_VK_RT_BLANK")
    # (a dispatch of the game's own occlusion is left out only with the switch, and after its descriptors were built: the
    # image it writes is still noted as written, and nothing of the dispatch itself is recorded)
    disp = function(draw, "void dispatch(VkCommandBuffer cmd, NvnState& s, uint32_t x, uint32_t y, uint32_t z, uint64_t indirect) {")
    order = [disp.index(x) for x in ("build_descriptors(s, p);", "if (rt_wanted() && rt_game_ao_dispatch(p)) return void(st_dispatches++);",
                                     "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, optimized ? optimized : p.compute_pipeline);")]
    if order != sorted(order):
        raise SystemExit("dispatch: the game's occlusion programs are not left out between the descriptors and the pipeline's bind")
    if "(dump_on() || probe_on() || rt_wanted())) dump_written().push_back({tex, level});" not in draw:
        raise SystemExit("vk_draw.cpp: the image a program writes is not noted for the game's occlusion with RX_VK_RTAO")

    # the vertex draws: a vertex program's vertex stage alone is made to capture, only with the switch and the device's
    # transform feedback; the draw hook is beside the scene's, and transform feedback is around the draw call alone
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    module = function(shader, "VkShaderModule make_vertex_module(Program& p, const std::vector<uint32_t>& spirv, uint64_t program, bool* busy) {")
    captures = "inline bool rt_captures() { return rt_wanted() && dev.transform_feedback; }"
    if ("if (!rt_captures() || p.fallback || p.mesh || p.compute) return make_module(spirv, program, busy);" not in module or
            captures not in (VK / "vk_rt.h").read_text(encoding="utf-8")):
        raise SystemExit("make_vertex_module: a module captures without RX_VK_RTAO, or one that is no vertex program's")
    # the shader preparation: the driver's part is made for the capturing modules or for the plain ones, and the stamp
    # without the capture is the one it was (a folder prepared before is not prepared again)
    warmed = function(draw, "uint64_t warmed_stamp(bool libraries) {")
    if 'if (rt_captures()) add("captures", 8);' not in warmed or warmed.index("add(v, sizeof v);") > warmed.index("rt_captures()"):
        raise SystemExit("warmed_stamp: the driver's part made with ray tracing off reads as made with it on, or the stamp "
                         "without the capture is no longer the one of before")
    if shader.count("make_vertex_module(p, vspirv)") != 1 or "rt_policy::capture_position(captured)" not in module:
        raise SystemExit("vk_shader.cpp: the vertex stage's module is not made by make_vertex_module, once")
    cache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    if "st.vk_stage == VK_SHADER_STAGE_VERTEX_BIT ? make_vertex_module(*p, spirv, key, nullptr) : make_module(spirv, key, nullptr);" not in cache:
        raise SystemExit("vk_progcache.cpp: a program read from the cache does not capture as a translated one does")
    vertex = function(draw, "static bool rt_vertex_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const Targets& at,")
    for part in ("if (!rt_wanted() || d.mesh || p.mesh || p.fallback) return false;", "v.prepass = target_write_mask(p, s, 0) == 0;",
                 "v.captures = p.captures_position;", "d.prim != NVN_DRAW_PRIMITIVE_QUADS", "rt_policy::captured_triangles(",
                 "v.most_triangles = d.indirect || !v.triangles"):
        if part not in vertex:
            raise SystemExit("vk_draw.cpp rt_vertex_draw: %s is missing" % part)
    if vertex.index("if (!rt_wanted()") > vertex.index("rt::VertexDraw v;"):
        raise SystemExit("rt_vertex_draw: work is done before RX_VK_RTAO is asked")
    if "    rt_scene_draw(cmd);     // (RX_VK_RTGI's bounce light and RX_VK_RTAO_DEBUG's view, at the first draw that samples the scene)\n    rt::Capture rt_where;\n" \
            "    const bool rt_captured = rt_vertex_draw(cmd, s, p, d, at, topo, rt_where);" not in draw:
        raise SystemExit("vk_draw.cpp: the vertex draws' hook is not after the occlusion's, before the pass")
    wrap = draw[draw.index("    struct RtCapture {"):]
    wrap = wrap[:wrap.index("    st_draws++, ps.draws++;\n}")]
    if "if (on) rt::capture_end(cmd);" not in wrap or "if (rt_captured) rt::capture_begin(cmd, rt_where);\n    if (d.indirect) {" not in wrap:
        raise SystemExit("vk_draw.cpp: transform feedback is not begun right before the draw call and ended however the draw leaves")
    if "vkCmdBindPipeline" in wrap or "end_pass(" in wrap or "begin_pass(" in wrap:
        raise SystemExit("vk_draw.cpp: a pipeline is bound or a pass ended while transform feedback is active")

    # the pass: the push constants as the shaders lay them out, the structures built before the AO, once a frame
    rt = (VK / "vk_rt.cpp").read_text(encoding="utf-8")
    for pin in ("static_assert(sizeof(ExtractPush) == 128 && offsetof(ExtractPush, inv_vp) == 48 && offsetof(ExtractPush, eye) == 112",
                "static_assert(sizeof(CapturePush) == 128 && offsetof(CapturePush, inv_vp) == 48 && offsetof(CapturePush, eye) == 112",
                "static_assert(sizeof(AoParams) == 320 && offsetof(AoParams, shade_look) == 304 && offsetof(AoParams, gi_size) == 288 && offsetof(AoParams, gi_scale) == 296 &&",
                "offsetof(AoParams, prev_vp) == 64 && offsetof(AoParams, size) == 128 &&",
                "offsetof(AoParams, rays) == 144 && offsetof(AoParams, history) == 172 && offsetof(AoParams, sun) == 176 &&"):
        if pin not in rt:
            raise SystemExit("vk_rt.cpp: the push constant layouts are not pinned (%s)" % pin)
    extract = (SHADERS / "rt_extract.comp").read_text(encoding="utf-8")
    if "layout(offset = 48) mat4 inv_vp;" not in extract or "uint64_t records;" not in extract or "layout(offset = 112) vec3 eye;" not in extract:
        raise SystemExit("rt_extract.comp: its push constants are not laid out as ExtractPush")
    capture = (SHADERS / "rt_capture.comp").read_text(encoding="utf-8")
    fields = re.findall(r"^\s+(?:layout\(offset = \d+\) )?(uint64_t|mat4|vec3|uint|float) (\w+);", capture[capture.index("layout(push_constant)"):capture.index("} pc;")], re.M)
    if [f[1] for f in fields] != ["captured", "vertices", "counter", "capacity", "triangles", "flags", "pad", "inv_vp", "eye", "reach"]:
        raise SystemExit("rt_capture.comp: its push constants are not CapturePush's fields: %s" % fields)
    for name, text in (("rt_extract.comp", extract), ("rt_capture.comp", capture)):
        # (a triangle is inactive to a build only when every corner's x is NaN: one corner rejected alone is undefined to it)
        if "whole = whole && !isnan(world[c].x);" not in text or "const vec3 p = whole ? world[c] : vec3(kNaN);" not in text:
            raise SystemExit("%s: a triangle with one corner rejected is not rejected whole" % name)
        if "if (pc.reach > 0.0 && !(distance(world, pc.eye) <= pc.reach)) return vec3(kNaN);" not in text:
            raise SystemExit("%s: a corner past the reach is kept" % name)
    # a triangle is placed from its clip x, y and w where the camera is a perspective one (rt_policy.h exact_unprojection: the
    # depth's share of the whole inverse all but cancels, and a far triangle was elsewhere each frame), by the mesh draws'
    # extraction, the vertex draws' capture and the kept world's measuring alike; RX_VK_RTAO_EXACT=0 is the whole inverse
    keep = (SHADERS / "rt_keep.comp").read_text(encoding="utf-8")
    for name, text in (("rt_extract.comp", extract), ("rt_capture.comp", capture), ("rt_keep.comp", keep)):
        if "world = (pc.inv_vp * vec4(clip.x, clip.y, clip.w, 1.0)).xyz;" not in text or "if ((pc.flags & 2u) != 0u) {" not in text or \
                "world = h.xyz / h.w;" not in text:
            raise SystemExit("%s: a corner is not placed from x, y and w when asked, or the whole inverse is gone" % name)
    for part in ("c.is_exact = rt_policy::exact_now(s.exact, s.exact_check, texture_frame_no()) && rt_policy::exact_unprojection(vp, c.exact);",
                 "if (cam->is_exact) std::memcpy(pc.inv_vp, cam->exact, sizeof pc.inv_vp), pc.flags = 2u;",
                 "if (cam->is_exact) std::memcpy(cp.inv_vp, cam->exact, sizeof cp.inv_vp), cp.flags |= 2u;",
                 "if (cam.is_exact) std::memcpy(kp.inv_vp, cam.exact, sizeof kp.inv_vp), kp.flags |= 2u;",
                 "static const bool exact = rt_policy::exact_from(getenv(\"RX_VK_RTAO_EXACT\"));"):
        if part not in rt:
            raise SystemExit("vk_rt.cpp: the exact unprojection is not the camera's, or not handed to a shader: " + part)
    # the kept world's measuring (RX_VK_RT_KEEP): its push constants as the shader lays them out; it reads the capture and
    # writes its own pool and counts, never the frame's vertices, and without the switch it has no pipeline and no buffers
    if "static_assert(sizeof(KeepPush) == 128 && offsetof(KeepPush, inv_vp) == 48 && offsetof(KeepPush, eye) == 112" not in rt:
        raise SystemExit("vk_rt.cpp: KeepPush's layout is not pinned")
    fields = re.findall(r"^\s+(?:layout\(offset = \d+\) )?(uint64_t|mat4|vec3|uint|float) (\w+);", keep[keep.index("layout(push_constant)"):keep.index("} pc;")], re.M)
    if [f[1] for f in fields] != ["captured", "pool", "table", "results", "draws", "triangles", "flags", "pad", "inv_vp", "eye", "reach"]:
        raise SystemExit("rt_keep.comp: its push constants are not KeepPush's fields: %s" % fields)
    if "vertices" in keep[keep.index("layout(push_constant)"):] or "readonly buffer Floats" not in keep:
        raise SystemExit("rt_keep.comp: the measuring writes the capture or the frame's vertices")
    if "if (s.keep) make(RT_KEEP_COMP_SPV, sizeof RT_KEEP_COMP_SPV, s.extract_layout, s.keep_pipe, \"rt_keep.comp\");" not in rt or \
            "if (s.keep && s.capture_made && s.keep_pipe) {" not in rt:
        raise SystemExit("vk_rt.cpp: the measuring's pipeline or buffers are made without RX_VK_RT_KEEP")
    measured = function(rt, "void keep_pass(State& s, Slot& sl, VkCommandBuffer cmd, const Camera& cam, uint64_t now) {")
    if "if (!s.keep_made || !sl.keep_n || !sl.keep_triangles) return;" not in measured or "sl.vertices" in measured or \
            "full_barrier(cmd, " not in measured:
        raise SystemExit("keep_pass: it runs without its buffers, touches the frame's vertices, or has no barrier after it")
    for switch in ("RX_VK_RTAO_EXACT=0", "RX_VK_RT_KEEP=measure"):
        if switch not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
            raise SystemExit("docs/development.md does not describe " + switch)
    # (transform feedback into a part of the capture given out on the CPU: no counter buffer, which needs a barrier a draw)
    begin = function(rt, "void capture_begin(VkCommandBuffer cmd, const Capture& where) {")
    if "vkCmdBindTransformFeedbackBuffersEXT(cmd, 0, 1, &s.capture.buffer, &offset, &size);" not in begin or \
            "vkCmdBeginTransformFeedbackEXT(cmd, 0, 0, nullptr, nullptr);" not in begin or "direct();" not in begin:
        raise SystemExit("capture_begin: the draw's own part of the capture is not bound, or a counter buffer is used")
    if "vkCmdEndTransformFeedbackEXT(cmd, 0, 0, nullptr, nullptr);" not in function(rt, "void capture_end(VkCommandBuffer cmd) {"):
        raise SystemExit("capture_end: transform feedback is not ended without a counter buffer")
    noted = function(rt, "bool note_vertex_draw(VkCommandBuffer cmd, const VertexDraw& v, Capture& where) {")
    order = [noted.index(x) for x in ("if (!rt_wanted()) return false;", "end_pass(cmd);", "begin_frame(s, sl, cmd, now);", "if (!v.prepass) {",
                                      "if (!v.depth_write) return false;", "if (!v.opaque) return left(",
                                      "if (!cam || !same_camera(sl, *cam, v)) return left(", "if (!v.most_triangles) return left(",
                                      "sl.capture_used += v.most_triangles;")]
    if order != sorted(order):
        raise SystemExit("note_vertex_draw: the draw's checks and its part of the capture are not in that order")
    # a cutout (its fragment stage can discard: grass and leaf cards, a thing faded out near the camera) is left out of the
    # structure, vertex draw or mesh draw: a ray would meet the whole card. The flag is read from the stage's SPIR-V as its
    # module is made, by the translation and by the program cache's loader, and only with ray tracing asked for
    if "if (v.cutout && !rt_policy::cutouts_kept_now(s.cutouts, s.cutouts_check, now)) return left(kLeftCutout);" not in noted:
        raise SystemExit("note_vertex_draw: a cutout's triangles are captured for the structure")
    geometry = function(rt, "void note_geometry(VkCommandBuffer cmd, const Geometry& g) {")
    if geometry.index("if (g.cutout && !rt_policy::cutouts_kept_now(s.cutouts, s.cutouts_check, now)) {") > geometry.index("vkCmdDispatch(cmd, rt_policy::extraction_groups(most), 1, 1);"):
        raise SystemExit("note_geometry: a cutout mesh draw's records are extracted for the structure")
    draw_text = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    if "v.cutout = p.discards;" not in draw_text or "g.cutout = p.discards;" not in draw_text:
        raise SystemExit("vk_draw.cpp: a draw is not told to the ray tracing as a cutout")
    shader_text = (ROOT / "gpu" / "vk" / "vk_shader.cpp").read_text(encoding="utf-8")
    if "if (rt_wanted()) p.discards = rt_policy::spirv_discards(spirv);" not in shader_text or \
            shader_text.count("note_fragment_stage(p, fspirv);") != 2:
        raise SystemExit("vk_shader.cpp: a translated fragment stage is not looked at for a discard, or is without ray tracing asked for")
    if "if (st.vk_stage == VK_SHADER_STAGE_FRAGMENT_BIT) note_fragment_stage(*p, spirv);" not in \
            (ROOT / "gpu" / "vk" / "vk_progcache.cpp").read_text(encoding="utf-8"):
        raise SystemExit("vk_progcache.cpp: a fragment stage loaded from the program cache is not looked at for a discard")
    # the occlusion's shaders share one uniform block, laid out as AoParams
    # (the bounce's shaders declare the block's bounce fields too; the others stop before them)
    base = ["inv_vp", "prev_vp", "size", "ao_size", "rays", "frame", "radius", "strength", "bias", "flags", "scale", "history",
            "sun", "shadow_reach", "shadow_bias", "shadow_rays", "shadow_strength"]
    tail = ["gi_reach", "gi_gain", "gi_rays", "gi_history", "gi_shade", "gi_side", "gi_bias", "gi_most", "vertices", "gi_view", "gi_seen",
            "eye", "sunlit", "gi_size", "gi_scale"]
    for name, want in (("rt_ao.comp", base + tail), ("rt_ao_filter.comp", base), ("rt_ao_game.comp", base), ("rt_ao_view.comp", base),
                       ("rt_shadow_mask.comp", base),
                       ("rt_lamp.comp", base),
                       ("rt_gi_filter.comp", base + tail), ("rt_radiance.comp", base + tail),
                       ("rt_gi_apply.comp", base + tail + ["gi_reflects", "shade_look"])):
        text = (SHADERS / name).read_text(encoding="utf-8")
        block = text[text.index("layout(binding = 0, std140) uniform Params {"):text.index("} pc;")]
        fields = re.findall(r"^\s+(mat4|ivec2|uvec2|vec4|int|uint|float) (\w+);", block, re.M)
        if [f[1] for f in fields] != want:
            raise SystemExit("%s: its Params block is not AoParams's fields: %s" % (name, fields))
    if "sizeof(AoParams) == 320 && offsetof(AoParams, shade_look) == 304 && offsetof(AoParams, gi_size) == 288 && offsetof(AoParams, gi_scale) == 296" not in rt or \
            "offsetof(AoParams, gi_reach) == 208" not in rt or "offsetof(AoParams, sunlit) == 272" not in rt:
        raise SystemExit("vk_rt.cpp: AoParams's layout is not checked against the shaders' block")
    ao = (SHADERS / "rt_ao.comp").read_text(encoding="utf-8")
    # (the history is this point's only where its depth then is the point's: another surface's occlusion is not blended in)
    for part in ("const vec4 was = pc.prev_vp * vec4(p, 1.0);", "if (!(h.g > 0.0) || abs(h.g - was.w) > 0.05 * was.w) continue;",
                 "frames = min(count / weight + 1.0, float(pc.history));", "if (pc.history > 0 || blends) {",
                 "if (weight > 1e-3 && pc.history > 0) {"):
        if part not in ao:
            raise SystemExit("rt_ao.comp: %s is missing (the last frames' occlusion blended where the point was)" % part)
    # (a ray toward the sun only when its shadows were asked for and it is known, and only from a surface turned toward it;
    # its history is short, so a moving shadow does not trail)
    for part in ("if (traced && pc.shadow_rays > 0 && dot(n, pc.sun.xyz) > 0.0) {", "lit = mix(shade / shade_weight, lit, max(1.0 / frames, 0.25));",
                 "imageStore(now, g, vec4(ao, pw.w, frames, lit));"):
        if part not in ao:
            raise SystemExit("rt_ao.comp: %s is missing (the ray toward the sun)" % part)
    # the bounce light (RX_VK_RTGI): a ray a pixel only when asked, its light from the last lit scene only where that scene
    # shows the surface the ray met (its depth there, from the side the ray met), nothing from outside the picture unless
    # asked, and its picture written only with it
    for part in ("if (traced && bouncing) {", "const bool same = faces && abs(z - was.w) <= 0.05 * was.w + 0.05;",
                 "const bool faces = pc.eye.w == 0.0 || dot(side, pc.eye.xyz - hit) > 0.0;",
                 # (the far side of a thin thing takes its near side's light, not the guess of a sunlit surface)
                 "const float kThin = 0.5;", "const bool behind = was.w > z && was.w - z <= kThin + 0.05 * was.w;",
                 "if (z > 0.0 && (same || behind)) {",
                 "if (!seen && trust > 0.0 && pc.sunlit.w > 0.0 && pc.shadow_rays > 0) {",
                 "light = min(pc.sunlit.rgb * (facing * pc.sunlit.w * trust), vec3(pc.gi_most));",
                 # (the guess for a hit outside the picture is trusted the less the farther out it is, never behind the eye)
                 "const float kGuessEdge = 1.0;", "if (!(was.w > 1e-6)) trust = 0.0;   // (behind the eye)",
                 "trust = clamp(1.0 - (max(abs(ndc.x), abs(ndc.y)) - 1.0) / kGuessEdge, 0.0, 1.0);",
                 "if (bouncing) imageStore(bounce_now, gb, vec4(bounce, bounce_frames));"):
        if part not in ao:
            raise SystemExit("rt_ao.comp: %s is missing (the bounce ray)" % part)
    # the bounce's pictures have a size of their own (rt_policy.h bounce_scale: half the scene's unless asked, the
    # occlusion's at most). Its ray goes from the occlusion pixels that stand for a bounce pixel's scene pixel, and from no
    # other; its last frames are found among its own pixels, each one's surface told by the occlusion pixel that stands for
    # the same scene pixel; the smoothing, the kept scene and the adding go by the bounce's size, not the occlusion's
    for part in ("const int every = max(pc.gi_scale / pc.scale, 1);", "const bool bouncing = pc.gi_rays > 0 && all(equal(g % every, ivec2(0)));",
                 "const ivec2 gb = g / every;", "if (bouncing) imageStore(bounce_now, gb, vec4(0.0));",
                 "const bool blends = bouncing && pc.gi_history > 0;",
                 "if (blends && every == 1) light += w * texelFetch(bounce_before, q, 0), light_weight += w;",
                 "if (blends && every > 1) {", "const float z = texelFetch(before, min(q * every, pc.ao_size - 1), 0).g;",
                 "const ivec2 rq = clamp(ivec2(floor(at / float(pc.gi_scale))), ivec2(0), pc.gi_size - 1);"):
        if part not in ao:
            raise SystemExit("rt_ao.comp: %s is missing (the bounce's picture has its own size)" % part)
    if "bounce_now, g," in ao or "pc.gi_rays > 0) imageStore" in ao:
        raise SystemExit("rt_ao.comp: the bounce's picture is written at an occlusion pixel's place, or by a pixel that is none of its own")
    smooth = (SHADERS / "rt_gi_filter.comp").read_text(encoding="utf-8")
    kept_comp = (SHADERS / "rt_radiance.comp").read_text(encoding="utf-8")
    for name, text, parts in (("rt_gi_filter.comp", smooth, ("if (any(greaterThanEqual(g, pc.gi_size))) return;",
                                                             "const float zc = texelFetch(picture, min(g * every, pc.ao_size - 1), 0).g;",
                                                             "const float z = texelFetch(picture, min(q * every, pc.ao_size - 1), 0).g;",
                                                             "if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, pc.gi_size))) continue;")),
                              ("rt_radiance.comp", kept_comp, ("if (any(greaterThanEqual(g, pc.gi_size))) return;",
                                                               "min(g * pc.gi_scale + ivec2(x, y), pc.size - 1)",
                                                               "sum /= float(pc.gi_scale * pc.gi_scale);"))):
        for part in parts:
            if part not in text:
                raise SystemExit("%s: %s is missing (the bounce's picture has its own size)" % (name, part))
        if "pc.ao_size))" in text:
            raise SystemExit("%s: it goes by the occlusion's size, which is not the bounce's" % name)
    gi_text = (SHADERS / "rt_gi_apply.comp").read_text(encoding="utf-8")
    for part in ("if (pc.scale <= 1) here = texelFetch(occlusion, min(g, pc.ao_size - 1), 0);",
                 "light = texelFetch(bounce, min(g, pc.gi_size - 1), 0).rgb;", "const vec2 at = vec2(g) / float(pc.gi_scale);",
                 "const vec4 t = texelFetch(occlusion, min(q * every, pc.ao_size - 1), 0);",
                 "if (pc.scale > 1) here = weight > 1e-4 ? sum / weight : plain / plain_weight;"):
        if part not in gi_text:
            raise SystemExit("rt_gi_apply.comp: %s is missing (the bounce's picture has its own size)" % part)
    for part in ("const int gi_scale = rt_policy::bounce_scale(s.bounce, s.shape.scale);",
                 "const uint32_t gi_width = rt_policy::occlusion_size(width, gi_scale), gi_height = rt_policy::occlusion_size(height, gi_scale);",
                 "if (!make_images(s, cmd, ao_width, ao_height, gi_width, gi_height, now, fresh))",
                 "pr.gi_size[0] = (int32_t)gi_width, pr.gi_size[1] = (int32_t)gi_height, pr.gi_scale = gi_scale;",
                 "vkCmdDispatch(cmd, (gi_width + 7) / 8, (gi_height + 7) / 8, 1);\n            full_barrier(cmd, \"rtgi: the bounce smoothed\");",
                 "const bool bounces = s.bounce.on && k >= n_occlusion && k < 9;",
                 "const uint32_t width = bounces ? gi_width : ao_width, height = bounces ? gi_height : ao_height;",
                 'getenv("RX_VK_RTGI_INDOOR"), getenv("RX_VK_RTGI_SCALE"),'):
        if part not in rt:
            raise SystemExit("vk_rt.cpp: %s is missing (the bounce's pictures have their own size)" % part)
    # a surface's own colour is the lit pixel's taken against what the place's surfaces look like in the light it is in
    # (rt_policy.h Bounce::tint): the shaded pixels' colour is counted beside their brightness, read back with it, and
    # given to the adding pass; the brightness of what a surface reflects is not changed by it
    for part in ("atomicAdd(c.shade_red, v.r), atomicAdd(c.shade_green, v.g), atomicAdd(c.shade_blue, v.b);",
                 "const vec3 look = brightness(pc.sunlit.rgb) * facing * free > pc.gi_shade ? pc.sunlit.rgb : pc.shade_look.rgb;",
                 "const vec3 against = hue / pow(max(look / look_seen, vec3(0.2)), vec3(pc.shade_look.w));",
                 "hue = against / max(brightness(against), 1e-4);", "const vec3 surface = min(hue * reflects, vec3(1.0));"):
        if part not in gi_text:
            raise SystemExit("rt_gi_apply.comp: %s is missing (a surface's colour taken against the place's look)" % part)
    for part in ("pr.shade_look[3] = s.bounce.tint;", "if (s.looks.has_shade) std::memcpy(pr.shade_look, s.looks.shade_colour, sizeof s.looks.shade_colour);",
                 "invalidate_mapped(sl.trust.memory, 64);", 'getenv("RX_VK_RTGI_TINT"), getenv("RX_VK_RTGI_REFLECTS"));'):
        if part not in rt:
            raise SystemExit("vk_rt.cpp: %s is missing (a surface's colour taken against the place's look)" % part)
    looks_text = (ROOT / "gpu" / "vk" / "rt_policy.h").read_text(encoding="utf-8")
    if "constexpr int kLooksWords = 10;" not in looks_text or "l.shade_colour[i] = l.has_shade ?" not in looks_text:
        raise SystemExit("rt_policy.h: the shaded pixels' colour is not read from the count")
    # the most a surface is taken to reflect is the run's to say (rt_policy.h Bounce::reflects), beside the block's bounce size
    for part in ("float gi_reflects;", "const float most = max(pc.gi_reflects, 0.08);",
                 "clamp(kMiddle * seen / expected, 0.08, most) : min(kMiddle, most);"):
        if part not in gi_text:
            raise SystemExit("rt_gi_apply.comp: %s is missing (the most a surface is taken to reflect)" % part)
    if "pr.gi_reflects = s.bounce.reflects;" not in rt or "offsetof(AoParams, gi_reflects) == 300" not in rt:
        raise SystemExit("vk_rt.cpp: the most a surface is taken to reflect is not given to the adding pass")
    # whether a pixel is in the sun is the game's own shadow mask's to say as well as the rays' (the mask has what is out
    # of view): read only when this frame's mask is drawn and the rays' shadows are in it, at a binding of its own
    for part in ("layout(binding = 5) uniform sampler2D shadows;",
                 "if (tp.sun_channel != 0u) free = min(free, texelFetch(shadows, min(g, pc.size - 1), 0)[tp.sun_channel - 1u]);"):
        if part not in gi_text:
            raise SystemExit("rt_gi_apply.comp: %s is missing (the game's own shadow, for whether a pixel is in the sun)" % part)
    for part in ("const VkDescriptorType adding[] = {ubo, sampled, sampled, sampled, stored, sampled};",
                 "Texture* mask = s.shadows && s.mask && s.mask_frame == now && s.mask_done ? s.mask : nullptr;",
                 "const uint32_t sun_channel = mv ? (uint32_t)s.sun_set.channel + 1u : 0u;",
                 "const VkDescriptorImageInfo mask_info{s.point, mv ? mv : s.shown->view, VK_IMAGE_LAYOUT_GENERAL};"):
        if part not in rt:
            raise SystemExit("vk_rt.cpp: %s is missing (the game's shadow mask given to the pass that adds the bounce)" % part)
    if "RX_VK_RTGI_REFLECTS" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md: RX_VK_RTGI_REFLECTS is not documented")
    if "RX_VK_RTGI_TINT" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md: RX_VK_RTGI_TINT is not documented")
    if "RX_VK_RTGI_SCALE" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md: RX_VK_RTGI_SCALE is not documented")
    apply_comp = (SHADERS / "rt_gi_apply.comp").read_text(encoding="utf-8")
    # (the scene is only ever made brighter, by the bounce times what the surface reflects, and not at all without the bounce;
    # what a surface reflects and what a sunlit one outside the picture sends back are taken from the lit scene's own
    # pixels, counted before anything is added: the scene's colour is not in the lighting constants' units)
    for part in ("if (any(greaterThanEqual(g, pc.size)) || pc.gi_rays <= 0) return;",
                 "if (facing > 0.3) atomicAdd(c.faced, 1u);", "if (facing > 0.3 && free > 0.75) {", "} else if (facing * free < 0.1) {",
                 "const float expected = max(pc.gi_shade, brightness(pc.sunlit.rgb) * facing * free);",
                 "const float reflects = expected > 0.0 ? clamp(kMiddle * seen / expected, 0.08, most) : min(kMiddle, most);",
                 "imageStore(scene, g, uvec4(pack_scene(lit + tp.gain * surface * light), 0u, 0u, 0u));"):
        if part not in apply_comp:
            raise SystemExit("rt_gi_apply.comp: %s is missing (the bounce added to the lit scene)" % part)
    if apply_comp.index("atomicAdd(c.sunlit, 1u)") > apply_comp.index("imageStore(scene, g, uvec4(pack_scene(lit + tp.gain * surface * light)"):
        raise SystemExit("rt_gi_apply.comp: the scene's pixels are counted after the bounce is added to them")
    if "imageStore(scene" in (SHADERS / "rt_radiance.comp").read_text(encoding="utf-8") or \
            "imageStore(scene" in (SHADERS / "rt_gi_filter.comp").read_text(encoding="utf-8"):
        raise SystemExit("the bounce's smoothing or its kept scene writes the scene's colour (rt_gi_apply.comp's alone)")
    applied = function(rt, "bool bounce_apply(VkCommandBuffer cmd) {")
    order = [applied.index(x) for x in ("if (!s.bounce.on || s.applied_frame == now) return false;",
                                        "if (s.game_ao_frame != now || !s.shown || !s.shown_gi", "color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32",
                                        "s.applied_frame = now;", "if (counted) vkCmdFillBuffer(cmd, sl.trust.buffer, 0, 64, 0);",
                                        "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.apply_pipe);",
                                        "s.radiance_frame = now;")]
    if order != sorted(order):
        raise SystemExit("bounce_apply: the scene is written before the bounce is known to be asked for, traced this frame and fit for it")
    # (no more than the bounce's own share is in the scene the next frame's rays read: the rest of a gain over 1 is added
    # after the scene is kept, and without the count)
    order = [applied.index(x) for x in ("add(kept, counted);", "        if (!s.bounce.view) {\n            keep();", "add(s.gain_now - kept, false);")]
    if order != sorted(order) or "const float kept = s.bounce.view ? s.gain_now : rt_policy::kept_gain(s.gain_now);" not in applied:
        raise SystemExit("bounce_apply: a gain over 1 is fed back whole into the scene the next frame's bounce rays read")
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    seen = function(draw, "static void rt_lighting_seen(const NvnState& s, const VkDescriptorBufferInfo& bi) {")
    # (the game's lighting block is read, once a frame, and only with the bounce asked for; never written)
    if "if (!rt::bounce_wanted() || !cur) return;" not in seen or "u.size != rt_policy::kLightingBytes" not in seen or \
            "memcpy(cur->mapped" in seen or "scale_ambient" in draw:
        raise SystemExit("vk_draw.cpp rt_lighting_seen: the lighting block is not only read, or is read without the bounce asked for")
    if "if (!rt::debug_view_wanted() && !rt::bounce_wanted()) return;" not in function(draw, "static void rt_scene_draw(VkCommandBuffer cmd) {"):
        raise SystemExit("vk_draw.cpp rt_scene_draw: a pass is broken at the scene's first read without the bounce or a debug view asked for")
    shadow_comp = (SHADERS / "rt_shadow_mask.comp").read_text(encoding="utf-8")
    # (the game's own shadow stays: the mask's channel is only ever made darker)
    if "if (lit >= m[sh.channel]) return;" not in shadow_comp or "layout(binding = 3, rgba8) uniform image2D mask;" not in shadow_comp:
        raise SystemExit("rt_shadow_mask.comp: the mask's sun channel can be made brighter than the game left it")
    breaks = function(rt, "bool shadow_break(VkCommandBuffer cmd) {")
    order = [breaks.index(x) for x in ("if ((!s.shadows && !s.lamp_set.on) || !s.mask || s.mask_frame != now || s.mask_done) return false;",
                                       "mask->format != VK_FORMAT_R8G8B8A8_UNORM", "if (!checked && !rt_policy::sun_known(s.sun_frame, now)) return false;",
                                       "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_pipe);")]
    if order != sorted(order):
        raise SystemExit("shadow_break: the mask is written before the sun's shadows are known to be asked for, traced and fit for it")
    # (the rays' shadows are written once a frame, at the mask's first read, before the game's blur of it: the blur makes their
    # edge the game's own. A sun shadow with an edge of the rays' own was built and taken out again: no gain the eye found)
    asked = function(rt, "Texture* mask_sampled(const Texture* const* sampled, size_t n_sampled) {")
    if "if ((!s.shadows && !s.lamp_set.on) || !s.mask || s.mask_frame != texture_frame_no() || s.mask_done) return nullptr;" not in asked or \
            "s.mask_done = true;" not in breaks:
        raise SystemExit("mask_sampled: the mask is looked for without its shadows asked for, or after the frame's were written")
    for gone in ("rt_shadow_only.comp", "rt_shadow_edge.comp", "rt_sun.comp"):
        if (SHADERS / gone).exists() or gone in rt:
            raise SystemExit(gone + ": the sun shadow's own edge is back, which was taken out")
    # (a pixel no ray went toward the sun from, a surface turned from it, is written under 0: no "lit" to blend, to smooth
    # into its neighbours or to darken with)
    rays_comp = (SHADERS / "rt_ao.comp").read_text(encoding="utf-8")
    filter_comp = (SHADERS / "rt_ao_filter.comp").read_text(encoding="utf-8")
    for name, text, part in (("rt_ao.comp", rays_comp, "float ao = 1.0, lit = -1.0;"),
                             ("rt_ao.comp", rays_comp, "if (h.a >= 0.0) shade += w * h.a, shade_weight += w;"),
                             ("rt_ao_filter.comp", filter_comp, "if (t.a >= 0.0) shade += w * t.a, shade_weight += w;"),
                             ("rt_ao_filter.comp", filter_comp, "c.a < 0.0 ? -1.0 : shade / shade_weight"),
                             ("rt_shadow_mask.comp", shadow_comp, "if (lit < 0.0) return;"),
                             ("rt_shadow_mask.comp", shadow_comp, "if (!(t.g > 0.0) || t.a < 0.0) continue;"),
                             ("rt_gi_apply.comp", (SHADERS / "rt_gi_apply.comp").read_text(encoding="utf-8"), "here.a < 0.0 ? 1.0 : clamp(here.a, 0.0, 1.0)")):
        if part not in text:
            raise SystemExit("%s: a pixel no ray went toward the sun from is taken for a lit one (%s)" % (name, part))
    # (one ray a pixel toward the sun, blended over four frames at most: the game's own shadow is there the frame its caster
    # moves, and the rays' only adds to it)
    if "if (lit >= 0.0 && shade_weight > 1e-3) lit = mix(shade / shade_weight, lit, max(1.0 / frames, 0.25));" not in rays_comp or \
            "const Image* to = &s.smooth[pass];" not in rt:
        raise SystemExit("rt_ao.comp: the sun's visibility is not blended over the last frames' as it was")
    # ray-traced lamp shadows (rt_policy.h LampSet): off unless RX_VK_RT_LAMPS asks; the game's list of lamps is read, never
    # written; a ray stops short of its lamp, whose housing is around it; and the mask's lamp channel is only ever darkened,
    # by the pass the sun's shadows go through, before the game's blur
    lamp_comp = (SHADERS / "rt_lamp.comp").read_text(encoding="utf-8")
    for part in ("const float away = length(to) - lamps.lamp[which[k]].light.y;", "if (!(away > 0.05)) continue;",
                 "gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsCullNoOpaqueEXT, 0xffu, from, 0.0, normalize(to), away);",
                 "float visible = -1.0;", "visible = 1.0 - hidden / total;", "imageStore(lit, g, vec4(0.0, pw.w, 0.0, visible));",
                 "if (away2 >= reach * reach || away2 < 1e-4) continue;", "if (facing <= 0.0) continue;",
                 # (a lamp's share: over the distance squared, nothing at its reach, which is the range the game gives it;
                 # a shadow's depth down to nothing over the outer half of the reach: no line where a shadow ends, and
                 # nothing changes when the game's list gains or drops a lamp; one that points lights its side)
                 "const float fade = 1.0 - away2 / (reach * reach);",
                 "float s = lamps.lamp[i].light.x * facing * fade * fade / max(away2, 0.05);",
                 "if (lamps.lamp[i].way.w > 0.0) s *= smoothstep(-0.2, 0.1, dot(-dir, lamps.lamp[i].way.xyz));",
                 "depth[least] = smoothstep(0.0, 0.5, 1.0 - away / reach) * lamps.lamp[i].light.z", "hidden += share[k] * depth[k];"):
        if part not in lamp_comp:
            raise SystemExit("rt_lamp.comp: " + part + " is missing")
    if "cone" in lamp_comp:
        raise SystemExit("rt_lamp.comp: a lamp's light is confined to a cone again (measured: it lights the whole side it points to)")
    policy_text = (ROOT / "gpu" / "vk" / "rt_policy.h").read_text(encoding="utf-8")
    for part in ("bool on = false, fairy = false;", "float reach = 3.0f, housing = 0.6f;",
                 "const float range = 1.0f / f[7];", "if (range < kLampSmall) return false;",
                 "const float reach = w[0] == kFairyNumber ? range : clamp_float(range * set.reach, kLampLeast, kLampFar);",
                 "out.bright = kLampFaint * range * range, out.housing = housing, out.strength = 1.0f, out.number = w[0];",
                 "if (w[0] == kFairyNumber && !set.fairy) return false;",
                 # (a ray stops well short of a lamp: the game's lamps sit in their fittings, which would hide them)
                 "set.housing > kLampHousing * range ? set.housing : kLampHousing * range;"):
        if part not in policy_text:
            raise SystemExit("rt_policy.h: " + part + " is missing (the fairy casts no shadow unless asked; a lamp's reach and "
                             "brightness from the range its record gives, never from its colour)")
    if lamp_comp.count("imageStore(") != 2 or "imageStore(mask" in lamp_comp:
        raise SystemExit("rt_lamp.comp: it writes more than its own picture")
    lamp_rays = function(rt, "void lamp_pass(State& s, Slot& sl, VkCommandBuffer cmd, const Slot& structures, const Camera& cam, VkImageView depth_view, uint32_t width,")
    if "if (!rt_policy::lamps_now(s.lamp_set, now) || s.lamps_frame != now || !s.lamp_pipe || !sl.lamps.map) return;" not in lamp_rays or \
            "if (s.lamps.empty()) return;" not in lamp_rays or \
            lamp_rays.index("if (!block.count[0]) return;") > lamp_rays.index("vkCmdDispatch("):
        raise SystemExit("lamp_pass: rays are traced without the switch, the frame's list or a lamp near")
    lamp_mask = function(rt, "bool lamp_write(State& s, Slot& sl, VkCommandBuffer cmd, uint64_t now) {")
    if "if (s.lamp_frame != now || !s.lamp.view || !s.shadow_pipe || sl.frame != now) return false;" not in lamp_mask or \
            "const int32_t push[2] = {s.lamp_set.channel, 0};" not in lamp_mask or \
            "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_pipe);" not in lamp_mask:
        raise SystemExit("lamp_write: the lamps' shadows are written without this frame's rays, or not by the pass that only darkens")
    if "const bool lamps_written = lamp_write(s, sl, cmd, now);" not in breaks:
        raise SystemExit("shadow_break: the lamps' shadows are not written at the mask's first read, before the game's blur")
    lights = function(rt, "bool note_lights(uint64_t address, uint64_t bytes) {")
    # (the game's list follows the view: a torch's shadows must not go when the camera turns from the torch)
    if "rt_policy::lamps_follow(s.lamps, s.listed," not in lamp_rays or lamp_rays.index("rt_policy::lamps_follow(") > lamp_rays.index("vkCmdDispatch("):
        raise SystemExit("lamp_pass: a lamp's shadows go and come at once with the game's list again (seen when the camera turns)")
    if "view_outside(vp, kept[k].place) > kLampOutOfView * kept[k].range" not in policy_text:
        raise SystemExit("rt_policy.h lamps_follow: a lamp out of view is no longer kept (a torch's shadows go when the camera turns from it)")
    if "if (!s.lamp_set.on) return false;" not in lights or "rt_policy::lamp_records(head, bytes)" not in lights or "memory_read_as_submitted" not in lights:
        raise SystemExit("note_lights: the list is read without the switch, or not checked to be the list")
    if "if (v.prepass && rt::lamps_wanted()) {" not in draw_text or "bool lamps_wanted() { return rt_wanted() && st().lamp_set.on; }" not in rt:
        raise SystemExit("vk_draw.cpp: the game's list of lamps is looked at without the lamps' shadows asked for")
    if "RX_VK_RT_LAMPS=1" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md does not describe RX_VK_RT_LAMPS")
    if "RX_VK_RT_SHADOWS_EDGE" in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md still describes RX_VK_RT_SHADOWS_EDGE, which was taken out")
    # (the occlusion reaches the picture through the game's image alone: the scene's colour is written by the debug view and
    # the bounce's adding only, and those do nothing without a debug flag or the bounce)
    game_comp = (SHADERS / "rt_ao_game.comp").read_text(encoding="utf-8")
    for name, text in (("rt_ao.comp", ao), ("rt_ao_filter.comp", (SHADERS / "rt_ao_filter.comp").read_text(encoding="utf-8")),
                       ("rt_ao_game.comp", game_comp)):
        if "uimage2D scene" in text or "imageStore(scene" in text:
            raise SystemExit("%s: it writes the scene's colour (the debug view's alone)" % name)
    if "layout(binding = 2, r8) uniform writeonly image2D game;" not in game_comp or "imageStore(game, g, vec4(ao, 0.0, 0.0, 1.0));" not in game_comp or \
            "if ((pc.flags & 64) == 0) {" not in game_comp:
        raise SystemExit("rt_ao_game.comp: the game's R8 image is not written with the occlusion, or as unoccluded when asked")
    if "(pc.flags & (1 | 2 | 16)) == 0) return;" not in (SHADERS / "rt_ao_view.comp").read_text(encoding="utf-8"):
        raise SystemExit("rt_ao_view.comp: the scene is written without a debug flag")
    # the game's own occlusion: its programs known by the first one's key and the images they pass on, left out only once
    # the ray-traced occlusion was written into the image; a frame that leaves them out and cannot trace writes it unoccluded
    known = function(rt, "bool game_ao_dispatch(uint64_t program, const Texture* const* sampled, size_t n_sampled, Texture* written) {")
    for part in ("if (!rt_wanted() || !written) return false;", "if (program == rt_policy::kGameAoProgram) {",
                 "const bool replaced = device_ready() && rt_policy::game_ao_replaced(s.game_ao_frame, now);", "return replaced;"):
        if part not in known:
            raise SystemExit("game_ao_dispatch: %s is missing" % part)
    outer = function(rt, "bool occlusion_break(VkCommandBuffer cmd, Texture* game_ao, Texture* mask, uint32_t mask_level, uint32_t mask_layer) {")
    for part in ("if (!rt_wanted() || !game_ao) return false;", "if (s.consumer_frame == now) return false;", "if (written) s.game_ao_frame = now;",
                 "else if (s.chain_skipped && s.chain_frame == now) blank_game_ao(s, cmd, game_ao);"):
        if part not in outer:
            raise SystemExit("occlusion_break: %s is missing" % part)
    shown = function(rt, "bool debug_view(VkCommandBuffer cmd) {")
    if shown.index("if (!(s.set.debug & (1 | 2 | 16))") > shown.index("vkCmdBindPipeline"):
        raise SystemExit("debug_view: the scene is written without RX_VK_RTAO_DEBUG")
    brk = function(rt, "bool occlusion_pass(State& s, VkCommandBuffer cmd, Texture* game_ao) {")
    if brk.index("if (sl.built) return false;") > brk.index("vkCmdBuildAccelerationStructuresKHR"):
        raise SystemExit("occlusion_pass: the structures are built again in a frame")
    order = [brk.index(x) for x in ("vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.capture_pipe);",
                                    "vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bi, &pr);", "vkCmdBuildAccelerationStructuresKHR(cmd, 1, &ti, &ptr);",
                                    "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.ao_pipe);",
                                    "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.filter_pipe);",
                                    "if (!write_game_ao(s, sl, cmd, game_ao, *result)) return fail(",
                                    "s.latest ^= 1, s.history_frame = now;")]
    if order != sorted(order):
        raise SystemExit("occlusion_pass: the capture's unprojection, the bottom level, the top level, the rays, the smoothing and the "
                         "write into the game's image are not in that order")
    if brk.count("full_barrier(cmd") < 8 or "full_barrier(cmd" not in function(rt, "bool write_game_ao(State& s, Slot& sl, VkCommandBuffer cmd, Texture* game_ao, const Image& from) {"):
        raise SystemExit("occlusion_pass: the unprojection, the builds and the occlusion's passes are not separated by barriers")
    # (the rays trace the structures an earlier frame built when this one builds none: nothing is captured or built then)
    for part in ("Slot& structures = sl.reuse ? s.slots[s.structure] : sl;", "as.pAccelerationStructures = &structures.tlas;",
                 "s.structure = rt_policy::slot(now), s.structure_frame = now;", "rt_policy::history_usable(s.shape.denoise, !fresh, s.history_frame, now)",
                 "if (rt_policy::sun_known(s.sun_frame, now)) {",
                 "if (s.shape.denoise) {"):
        if part not in brk:
            raise SystemExit("occlusion_pass: %s is missing" % part)
    if brk.index("if (s.shadows || s.bounce.on) {") > brk.index("pr.shadow_rays = 1;"):
        raise SystemExit("occlusion_pass: rays go toward the sun without its shadows asked for")
    if brk.index("if (!sl.reuse) {") > brk.index("vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.capture_pipe);") or \
            brk.index("}   // (!sl.reuse)") < brk.index("vkCmdBuildAccelerationStructuresKHR(cmd, 1, &ti, &ptr);"):
        raise SystemExit("occlusion_pass: the unprojection and the builds are not all left out of a frame that traces an earlier structure")
    # (vk_work.h does not count a build: full_barrier leaves out a barrier with no counted work before it, and the rays then
    # read a structure still being built, which lost the device. Each build says it was work, before its barrier)
    for build in ("vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bi, &pr);\n    }\n", "vkCmdBuildAccelerationStructuresKHR(cmd, 1, &ti, &ptr);\n"):
        after = brk[brk.index(build) + len(build):]
        if "note_work();" not in after[:after.index("full_barrier(cmd")]:
            raise SystemExit("occlusion_pass: a build is not counted as work before the barrier after it")
    if "const VkAccelerationStructureBuildRangeInfoKHR r[2] = {{sl.built_over, 0, 0, 0}, {sl.side_used, 0, 0, 0}};" not in brk or \
            "rt_policy::build_triangles(" not in brk:
        raise SystemExit("occlusion_pass: the bottom level is not built over the frame's own triangles and its side's")
    # what blocks a ray toward the sun is what the game lets cast a shadow (rt_policy.h shadow_map_target): the casters are
    # learned from the shadow maps' draws, a prepass draw of none of them goes into the part of the structure that is not
    # opaque, and only the rays toward the sun and the lamps leave it out. The side holds the smaller of the two parts
    # (rt_policy.h casters_in_side), so the opaque part is the casters' in every place: a lamp's shadows are cast by what the
    # game lets cast one, whatever share of the scene that is; a ray toward the sun meets everything while the casters are
    # not trusted, by a flag of the rays'
    lights = function(rt, "void note_light_draw(const LightDraw& l) {")
    if "if (l.vertices && rt_policy::shadow_map_target(l.width, l.height)) {" not in lights or "s.casters[l.vertices] = now;" not in lights:
        raise SystemExit("note_light_draw: what a shadow map's draw draws is not remembered as a caster")
    vertex_draw = function(rt, "bool note_vertex_draw(VkCommandBuffer cmd, const VertexDraw& v, Capture& where) {")
    for part in ("const bool caster = !v.vertices || s.casters.find(v.vertices) != s.casters.end();",
                 "if (s.follow && (s.shadows || s.bounce.on || s.lamp_set.on) && rt_policy::goes_to_side(caster, sl.side_casters) &&",
                 "v.most_triangles <= side_room - sl.side_used) {",
                 "where.offset = ((uint64_t)s.set.triangles + sl.side_used) * triangle, where.bytes = v.most_triangles * triangle;"):
        if part not in vertex_draw:
            raise SystemExit("note_vertex_draw: a draw of nothing the game lets cast a shadow is not given a part of the side: " + part)
    # (whether the casters known are the scene's is kept from frame to frame: a share about a half does not flip the side on and off)
    begin = function(rt, "void begin_frame(State& s, Slot& sl, VkCommandBuffer cmd, uint64_t now) {")
    if ("s.trusted = rt_policy::casters_trusted(s.last_would_side, s.last_would_all, s.trusted && now - sl.frame < rt_policy::kCastersGap);"
            not in begin):
        raise SystemExit("begin_frame: whether the casters known are the scene's is not kept steady from frame to frame")
    if "sl.side_casters = rt_policy::casters_in_side(s.follow, s.trusted);" not in begin:
        raise SystemExit("begin_frame: which part the frame's side holds is not settled before its draws")
    if "if (!s.shadows && !s.bounce.on && !s.lamp_set.on) return;" not in lights or \
            "bool sun_wanted() { return rt_wanted() && (st().shadows || st().bounce.on || st().lamp_set.on); }" not in rt:
        raise SystemExit("note_light_draw: the casters are not learned with the lamps' shadows alone asked for")
    side = function(rt, "VkAccelerationStructureGeometryKHR blas_side_geometry(const Slot& sl, uint32_t capacity) {")
    if "g.flags = 0;" not in side or "sl.vertices.address + (uint64_t)capacity * 36;" not in side:
        raise SystemExit("blas_side_geometry: the side is opaque, or not after the capacity's vertices")
    if "if (sl.side_casters) bg[0].flags = 0, bg[1].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;" not in brk or \
            "if (structures.side_casters) pr.flags |= rt_policy::kSunMeetsAll;" not in brk:
        raise SystemExit("occlusion_pass: the opaque part is not the casters' in a frame whose side holds them, or the rays toward "
                         "the sun are not told to meet everything in it")
    if "cp.counter = sl.counter.address + 16;" not in brk or "bi.geometryCount = 2, bi.pGeometries = bg;" not in brk:
        raise SystemExit("occlusion_pass: the side is not unprojected with a count of its own, or not built as the second geometry")
    rays = (SHADERS / "rt_ao.comp").read_text(encoding="utf-8")
    if "return gl_RayFlagsTerminateOnFirstHitEXT | ((pc.flags & 128) != 0 ? gl_RayFlagsOpaqueEXT : gl_RayFlagsCullNoOpaqueEXT);" not in rays or \
            rays.count(", sun_flags(), 0xffu, ") != 2 or rays.count("gl_RayFlagsCullNoOpaqueEXT") != 1 or \
            rays.count("gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT") != 1 or rays.count("rayQueryInitializeEXT(") != 4 or \
            "rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xffu, from, 0.0, dir, pc.gi_reach);" not in rays or \
            "(rayQueryGetIntersectionGeometryIndexEXT(q, true) != 0 ? pc.gi_side : 0u)) * 9u;" not in rays:
        raise SystemExit("rt_ao.comp: the two rays toward the sun do not leave out what is not opaque (or meet everything when told), "
                         "the occlusion's and the bounce's do not take it as opaque, or a bounce ray's triangle of the side is not found "
                         "among the vertices")
    # (a lamp's rays have no such flag: the casters alone, in every place)
    lamp_rays_comp = (SHADERS / "rt_lamp.comp").read_text(encoding="utf-8")
    if "gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsCullNoOpaqueEXT, 0xffu, from, 0.0, normalize(to), away);" not in lamp_rays_comp or \
            "gl_RayFlagsOpaqueEXT" in lamp_rays_comp or "& 128" in lamp_rays_comp:
        raise SystemExit("rt_lamp.comp: a lamp's rays meet what the game lets cast no shadow")
    for switch in ("RX_VK_RT_SHADOWS_CASTERS=0", "RX_VK_RTAO_SCAN="):
        if switch not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
            raise SystemExit("docs/development.md does not describe " + switch)
    geometry = function(rt, "void note_geometry(VkCommandBuffer cmd, const Geometry& g) {")
    if geometry.index("if (!rt_wanted()") > geometry.index("st()"):
        raise SystemExit("note_geometry: work is done before RX_VK_RTAO is asked")
    if geometry.index("if (sl.reuse) return;") > geometry.index("vkCmdDispatch(") or "if (!s.capture_made || sl.reuse || !scene) return false;" not in noted:
        raise SystemExit("vk_rt.cpp: a frame that traces an earlier structure still extracts or captures its triangles")
    if "if (sl.frame != now) begin_frame(s, sl, cmd, now);" not in geometry:
        raise SystemExit("note_geometry: the slot's frame is not begun at its first draw")
    frame = function(rt, "void begin_frame(State& s, Slot& sl, VkCommandBuffer cmd, uint64_t now) {")
    if frame.index("sl.reuse = rt_policy::structure_reused(s.shape.every, s.structure_frame, now);") > frame.index("vkCmdFillBuffer("):
        raise SystemExit("begin_frame: a slot is cleared before it is known whether its frame builds")
    for part in ("vkCmdFillBuffer(cmd, sl.counter.buffer, 0, 32, 0);", "vkCmdFillBuffer(cmd, sl.vertices.buffer, 0, clear, 0x7fc00000u);",
                 "vkCmdFillBuffer(cmd, s.capture.buffer, 0, std::min<uint64_t>(s.capture_dirty, s.capture.bytes), 0x7fc00000u)",
                 "sl.dirty = 0xFFFFFFFFu;"):
        if part not in frame:
            raise SystemExit("begin_frame: %s is missing (a slot's count, vertices and the capture cleared at its frame's start)" % part)

    # the opt-in: the menu's row, Off by default and read at the start, or the switch for a run; nothing else turns it on
    option = rt[rt.index("int rt_option() {"):]
    option = option[:option.index("\n}\n")]
    for part in ('rt_policy::option_step(getenv("RX_VK_RTAO"), option_row("ray_traced_ao="));', "static const int step"):
        if part not in option:
            raise SystemExit("rt_option: %s is missing" % part)
    if "inline bool rt_wanted() { return rt_option() > 0; }" not in (VK / "vk_rt.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_rt.h: rt_wanted is not the opt-in alone")
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    if '{TAB_DEBUG, "Ray traced AO", &opts.ray_traced_ao, 0, 4, 1, tx_rtao,' not in menu or "int ray_traced_ao = 0;" not in (VK / "vk_menu.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_menu.cpp: the Ray traced AO row is missing, or it is not Off by default")
    row = menu[menu.index('{TAB_DEBUG, "Ray traced AO"'):]
    if "nullptr, true, true}" not in row[:row.index("\n    {TAB_")]:
        raise SystemExit("vk_menu.cpp: the Ray traced AO row is not one that applies after a restart")
    # the sun's shadows: their own row, Off by default, or the switch; and only with the occlusion on
    if 'rt_policy::shadows_from(getenv("RX_VK_RT_SHADOWS"), option_row("ray_traced_shadows="));' not in rt or \
            "bool shadows_wanted() { return rt_wanted() && st().shadows; }" not in rt:
        raise SystemExit("vk_rt.cpp: the sun's shadows are not the row's or the switch's alone, with the occlusion on")
    if '{TAB_DEBUG, "Ray traced shadows", &opts.ray_traced_shadows, 0, 1, 1, tx_onoff,' not in menu or \
            "int ray_traced_shadows = 0;" not in (VK / "vk_menu.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_menu.cpp: the Ray traced shadows row is missing, or it is not Off by default")
    # the bounce light: its own row, Off by default, after a restart, or the switch; and only with the occlusion on
    if 'rt_policy::bounce_from(getenv("RX_VK_RTGI"), option_row("ray_traced_gi="),' not in rt or \
            "bool bounce_wanted() { return rt_wanted() && st().bounce.on; }" not in rt:
        raise SystemExit("vk_rt.cpp: the bounce light is not the row's or the switch's alone, with the occlusion on")
    if '{TAB_DEBUG, "Ray traced GI", &opts.ray_traced_gi, 0, 1, 1, tx_onoff,' not in menu or \
            "int ray_traced_gi = 0;" not in (VK / "vk_menu.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_menu.cpp: the Ray traced GI row is missing, or it is not Off by default")
    gi_row = menu[menu.index('{TAB_DEBUG, "Ray traced GI"'):]
    if "nullptr, true, true}" not in gi_row[:gi_row.index("\n    {TAB_")]:
        raise SystemExit("vk_menu.cpp: the Ray traced GI row is not one that applies after a restart")
    if "Ray traced GI" not in (ROOT / "readme.md").read_text(encoding="utf-8"):
        raise SystemExit("readme.md does not list the Ray traced GI row")
    if "RX_VK_RT_SHADOWS=1" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md does not describe RX_VK_RT_SHADOWS")
    if "RX_VK_RTGI=1" not in (ROOT / "docs" / "development.md").read_text(encoding="utf-8"):
        raise SystemExit("docs/development.md does not describe RX_VK_RTGI")

    # the switch is documented
    docs = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    if "RX_VK_RTAO=1" not in docs:
        raise SystemExit("docs/development.md does not describe RX_VK_RTAO")

    with tempfile.TemporaryDirectory(prefix="rt-") as tmp:
        glslang = shutil.which("glslangValidator")
        if glslang:
            for src in ("rt_extract.comp", "rt_capture.comp", "rt_ao.comp", "rt_ao_filter.comp", "rt_ao_game.comp", "rt_ao_view.comp",
                        "rt_shadow_mask.comp", "rt_gi_filter.comp", "rt_radiance.comp", "rt_gi_apply.comp", "rt_keep.comp",
                        "rt_lamp.comp"):
                var = src.replace(".", "_").upper() + "_SPV"
                out = Path(tmp) / (src.replace(".", "_") + "_spv.h")
                subprocess.run([glslang, "-V", "--target-env", "vulkan1.3", "--vn", var, "-o", str(out), str(SHADERS / src)],
                               check=True, capture_output=True)
                words = lambda t: re.findall(r"0x[0-9a-f]{8}", t)
                if words(out.read_text()) != words((SHADERS / out.name).read_text()):
                    raise SystemExit("shaders/%s is not made from %s as it is now (glslangValidator -V --target-env vulkan1.3 "
                                     "--vn %s -o %s %s)" % (out.name, src, var, out.name, src))
        else:
            print("glslangValidator not found: the SPIR-V headers not checked")
        exe = Path(tmp) / "rt"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "test_rt.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("test_rt: ok")


if __name__ == "__main__":
    main()
