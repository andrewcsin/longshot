"""Quad draws (gpu/vk/vk_draw.cpp, gpu/vk/quad_draws.h, gpu/vk/shaders/quad_draws.comp; IndirectQuads). No game or GPU required.

Quads have no Vulkan topology: draw() makes a direct quad draw's triangles in the stream, {v0, v1, v2, v0, v2, v3} a quad, and
rewrites an indirect one's records on the GPU into indexed triangle-list records over a pattern (not indexed) or over triangles made
from its indices (indexed), drawn with one vkCmdDrawIndexedIndirect, with or without a count, on every driver. Where the device has
no VK_EXT_provoking_vertex the first vertex of a triangle provokes, not the last; on Apple each triangle is then rotated
({v2, v0, v1, v3, v0, v2}) so the same corners provoke as on the other devices. tests/quad_draws_test.cpp runs quad_draws.h and the
shader's own code (quad_draws_record.glsl) on the CPU: the same triangles, winding and provoking corners; each indirect record
drawing what the direct path draws. Then the shader: its push block is quad_draws::Push, its SPIR-V header made from it as it is now
(when glslangValidator is here). Then the renderer's source: the triangles from quad_draws.h, the rotation's gate, the rewrite at
draw()'s pre-pass point (after the segment gathers, before the pass) between full barriers, its records drawn, the census and its
report with the frame statistics, silent until a quad is drawn.

python -I -B tests/test_quad_draws.py [--cxx c++]
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def function(source, start):
    """A function's body from its first line to its closing brace at the start of a line"""
    at = source.find(start)
    if at < 0:
        raise SystemExit("%s is missing" % start.rstrip(" {("))
    body = source[at:]
    return body[:body.index("\n}\n")]


def before(text, first, then, what):
    a, b = text.find(first), text.find(then)
    if a < 0 or b < 0 or a > b:
        raise SystemExit("%s: %r is not before %r" % (what, first, then))


def quad_branch(draw_src):
    draw = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    branch = draw[draw.index("if (d.prim == NVN_DRAW_PRIMITIVE_QUADS) {   // (quads as two triangles each"):]
    return draw, branch[:branch.index("\n    }\n")]


def census_checks(draw_src):
    _, branch = quad_branch(draw_src)
    indirect = branch[branch.index("if (d.indirect) {"):branch.index("if (d.count < 4) SKIP_HERE();")]
    before(indirect, "quad_lost(d, ", "SKIP_HERE();", "draw: an indirect quad draw counted before it is left out")
    before(indirect, "vkCmdDrawIndexedIndirect(cmd, quad_records.records.buffer, quad_records.records.offset, std::max(d.max, 1),",
           "quad_drawn(p, true);", "draw: an indirect quad draw counted after it is recorded")
    direct = branch[branch.index("if (d.count < 4) SKIP_HERE();"):]
    # (DrawIdDirect: the direct quad draw is built as drawid_direct::indexed's record and drawn from its words, or as that one record
    # indirectly on MoltenVK; FanKey's census follows the count, then this one)
    before(direct, "drawid_direct::indexed(quads * 6,", "vkCmdDrawIndexed(cmd, rq.w[0], rq.w[1], rq.w[2], (int32_t)rq.w[3], rq.w[4]);",
           "draw: a direct quad draw recorded from its record")
    count = "st_draws++, ps.draws++, census_draw(s, p.key), provoking_note(s, p, d, game_topo);"   # (ProvokingFirst's count on it)
    before(direct, "vkCmdDrawIndexed(cmd, rq.w[0],", count, "draw: a direct quad draw counted after it is recorded")
    before(direct, count, "quad_drawn(p, false);", "draw: a direct quad draw counted after it is recorded")
    reads = function(draw_src, "uint32_t quad_split_reads(const Program& p) {")
    for part in ("VK_SHADER_STAGE_FRAGMENT_BIT", "Shader::Interpolation::Flat", "st.info.loads.Generic(i)",
                 "Shader::IR::Attribute::PrimitiveId"):
        if part not in reads:
            raise SystemExit("quad_split_reads: %s is gone" % part)
    report = function(draw_src, "void draw_quad_report(const char* when, double frames) {")
    for part in ("if (!direct && !indirect) return;", "quad_census_word(q, w)", "quad_draws::kPastPattern", "quad_draws::kPastExtent"):
        if part not in report:
            raise SystemExit("draw_quad_report: %s is gone (it prints before any quad draw, or not the census)" % part)
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    if "draw_quad_report(when, 120.0);" not in function(replay, "void log_frame_stats() {"):
        raise SystemExit("vk_replay.cpp: the quad draws are not reported with the frame statistics")
    if "void draw_quad_report(const char* when, double frames);" not in (VK / "vk_draw.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_draw.h: draw_quad_report is not declared")


def rewrite_checks(draw_src):
    """The indirect path: the rewrite at draw()'s pre-pass point, its stages between full barriers, its records drawn"""
    draw, branch = quad_branch(draw_src)
    call = "if (!quad_rewrite(cmd, s, p, d, args, cnt, ib, quad_records)) SKIP_HERE();"
    if call not in draw:
        raise SystemExit("draw: the quad rewrite is not made (or a draw it could not rewrite is not left out)")
    gate = draw[draw.index("QuadDraw quad_records{};\n"):draw.index(call)]
    for part in ("d.prim == NVN_DRAW_PRIMITIVE_QUADS && d.indirect && d.max >= 0 && d.stride >= 0",
                 "gpu_buffer_bind(d.indirect, indirect_bytes(d), false)", "seg_args ?", "seg_ib", "index_extent(d)"):
        if part not in gate:
            raise SystemExit("draw: the quad rewrite's binds lack %s" % part)
    before(draw, 'full_barrier(cmd, "barrier (after segment gathers)");', call, "draw: the quad rewrite reads the gathered records")
    before(draw, call, "begin_pass(cmd, at);", "draw: the quad rewrite is outside the pass")
    if "if (d.prim == NVN_DRAW_PRIMITIVE_QUADS && !d.indirect) {   // (its indices are read on the CPU" not in draw:
        raise SystemExit("draw: an indirect quad draw's records and index extent are not gathered across a segment's cut")
    if "if (d.prim == NVN_DRAW_PRIMITIVE_QUADS && !d.indirect) return;" not in function(draw_src, "void draw_demands("):
        raise SystemExit("draw_demands: an indirect quad draw's records, count and index extent are not admitted")
    if "if (d.indirect || d.count < 4) SKIP_HERE();" in branch:
        raise SystemExit("draw: indirect quad draws are still left out")
    if "bind_index(cmd, quad_records.index, 0, quad_records.type);" not in branch:
        raise SystemExit("draw: an indirect quad draw does not bind its pattern or triangles")
    rw = function(draw_src, "bool quad_rewrite(VkCommandBuffer cmd,")
    order = ['end_pass(cmd);', 'full_barrier(cmd, "barrier (before a quad draw\'s records)");',
             'full_barrier(cmd, "barrier (after a quad draw\'s state is set)");', "records(quad_draws::kIndexedSpans);",
             'full_barrier(cmd, "barrier (after a quad draw\'s spans)");', "records(quad_draws::kIndexedRecords);",
             'full_barrier(cmd, "barrier (after a quad draw\'s dispatch sizes)");', "vkCmdDispatchIndirect(",
             "descriptors_disturbed();", 'full_barrier(cmd, "barrier (after a quad draw\'s records)");']
    for a, b in zip(order, order[1:]):
        before(rw, a, b, "quad_rewrite")
    before(rw, "seg_arena_take(", "end_pass(cmd);", "quad_rewrite: the arena taken before the pass ends")
    before(rw, "quad_draws::each_chunk(args.offset, stride, max_draws, read, quad_draws::kRecordOut, 0, align, range, gx,",
           "end_pass(cmd);", "quad_rewrite: planned before anything is recorded")
    for part in ("quad_draws::expansion(ib.size, unit, max_draws, align, range, gx, gy, e)", "quad_triangles(q, e.out_bytes)",
                 "quad_draws::pattern_quads(quad_stream_vertices(s, p), quad_census_word(q, quad_draws::kMostAsked))",
                 "quad_draws::corners(quad_rotated())", "dev.props.limits.maxStorageBufferRange",
                 "dev.props.limits.minStorageBufferOffsetAlignment",
                 "vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, qp.layout, 0, 5, w);"):
        if part not in rw:
            raise SystemExit("quad_rewrite: %s is gone" % part)
    if "vk_retirement_value()" not in function(draw_src, "void quad_retire(QuadDevice& q, QuadBuffer& b) {"):
        raise SystemExit("quad_retire: a replaced buffer is not kept until the recordings that may hold it are done")


def shader_checks():
    """quad_draws.comp's push constants are quad_draws::Push's, word for word; its work is the shared record code"""
    shader = (VK / "shaders" / "quad_draws.comp").read_text(encoding="utf-8")
    header = (VK / "quad_draws.h").read_text(encoding="utf-8")
    block = shader[shader.index("uniform P {"):shader.index("} pc;")]
    fields = [f.strip() for f in block[block.index("{") + 1:].replace("uint", "", 1).strip().rstrip(";").split(",")]
    push = header[header.index("struct Push {"):header.index("};", header.index("struct Push {"))]
    members = re.findall(r"^\s*uint32_t (\w+);", push, re.M)
    if fields != members:
        raise SystemExit("quad_draws.comp's push constants %s are not quad_draws::Push's %s" % (fields, members))
    if "static_assert(sizeof(Push) == %d," % (4 * len(members)) not in header:
        raise SystemExit("quad_draws.h: Push's size is not asserted as its words")
    if '#include "quad_draws_record.glsl"' not in shader or "layout(local_size_x = 64) in;" not in shader or \
            "constexpr uint32_t kGroup = 64;" not in header:
        raise SystemExit("quad_draws.comp does not run quad_draws_record.glsl, the code the CPU test runs, in groups of kGroup")
    for mode, fn in (("kPlainRecords", "quad_plain_record"), ("kIndexedSpans", "quad_indexed_span"),
                     ("kIndexedRecords", "quad_indexed_record"), ("kExpand", "quad_expand")):
        if fn + "(t)" not in shader or mode not in header:
            raise SystemExit("quad_draws.comp: mode %s does not run %s" % (mode, fn))


def spirv_words(text):
    return re.findall(r"0x[0-9a-f]{8}", text)


def pattern_checks(draw_src):
    """The direct path's triangles come from quad_draws.h, rotated on Apple only, where the first vertex provokes"""
    build = function(draw_src, "VkPipeline build_graphics(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology "
                               "topo, int part, bool* cold) {")
    if "pvs.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;" not in build or \
            "if (dev.provoking_vertex) rs.pNext = &pvs;" not in build:
        raise SystemExit("build_graphics: the pipelines no longer provoke the last vertex where the device has the extension "
                         "(the rotation's premise)")
    gate = function(draw_src, "bool quad_rotated() {")
    apple = gate[gate.index("#if defined(__APPLE__)"):gate.index("#else")]
    other = gate[gate.index("#else"):gate.index("#endif")]
    if "quad_draws::rotated(true, dev.provoking_vertex)" not in apple or "quad_draws::rotated(false, dev.provoking_vertex)" not in other:
        raise SystemExit("quad_rotated: not Apple's alone, or not asked of the device's provoking vertex")
    draw = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    branch = draw[draw.index("if (d.prim == NVN_DRAW_PRIMITIVE_QUADS) {   // (quads as two triangles each"):]
    branch = branch[:branch.index("\n    }\n")]
    if "quad_draws::triangles(quads, quad_draws::corners(quad_rotated())," not in branch:
        raise SystemExit("draw: a direct quad draw's triangles are not quad_draws.h's")
    if "v[0], v[1], v[2], v[0], v[2], v[3]" in draw_src:
        raise SystemExit("vk_draw.cpp: a quad's triangles made outside quad_draws.h")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    census_checks(draw_src)
    pattern_checks(draw_src)
    rewrite_checks(draw_src)
    shader_checks()
    with tempfile.TemporaryDirectory(prefix="quad-draws-") as tmp:
        glslang = shutil.which("glslangValidator")
        if glslang:
            out = Path(tmp) / "quad_draws_comp_spv.h"
            subprocess.run([glslang, "-V", "--target-env", "vulkan1.3", "--vn", "QUAD_DRAWS_COMP_SPV", "-o", str(out),
                            str(VK / "shaders" / "quad_draws.comp")], check=True, capture_output=True)
            if spirv_words(out.read_text()) != spirv_words((VK / "shaders" / out.name).read_text()):
                raise SystemExit("shaders/%s is not made from quad_draws.comp as it is now (glslangValidator -V --target-env "
                                 "vulkan1.3 --vn QUAD_DRAWS_COMP_SPV -o %s quad_draws.comp)" % (out.name, out.name))
        else:
            print("glslangValidator not found: the SPIR-V header not checked")
        exe = Path(tmp) / "quad-draws"
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "quad_draws_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("quad draws: source checks passed")


if __name__ == "__main__":
    main()
