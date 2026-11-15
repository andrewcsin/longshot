"""Draws that depend on the provoking vertex, on a device without provokingVertexLast (gpu/vk/provoking.h;
reports/2026-11-14-provoking-first.md). No game or GPU required.

NVN, as OpenGL, takes a primitive's flat-interpolated values (and a layer or viewport a vertex stage writes) from its last vertex.
LS asks Vulkan for the same with VK_EXT_provoking_vertex; MoltenVK lacks provokingVertexLast (it needs the private Metal API), so
there every primitive takes them from its first vertex. On such a device draw() counts the draws whose pipeline depends on it, by
topology and kind, and the adjacency draws of any program, for the frame statistics (draw_provoking_report).

Runs tests/provoking_first_test.cpp (provoking.h's classes, needs, generic masks, lists and rotation on the CPU; and, with FanKey's
key cut from vk_draw.cpp (topology_class, pipeline_class) and draw()'s topology for a decided list, that on MoltenVK a converted draw
is drawn with a pipeline built as a list or strip, never as a fan, and a fan drawn as it was with one built as a fan), then checks the
source: the gates (a device with provokingVertexLast, and every device off macOS, counts and prints nothing), the counter at every
draw site of draw(), the list decided before the pipeline, its room taken in the stream after the admission (none: drawn as it was,
never left out) and written at the draw, in the recording's command buffer or the open mesh batch's segment, the report's wiring, and
that the SPIR-V back end decorates a fragment input Flat exactly as provoking_need reads it (Info::interpolation Flat, integer input
types never given to the fragment stage). tests/test_stream_room.py runs that path.

python -I -B tests/test_provoking_first.py --headers <Vulkan-Headers/include> [--cxx c++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def function(source, start, what):
    """A function from start to its closing brace at the start of a line"""
    at = source.find(start)
    if at < 0:
        raise SystemExit("%s is missing" % what)
    body = source[at:]
    return body[:body.index("\n}\n") + 3]


def first_statement(fn):
    return fn.split("{", 1)[1].lstrip().split("\n", 1)[0]


def compose_cut(draw_src):
    """(with FanKey) topology_class and pipeline_class (the key's class, vk_draw.cpp), and draw()'s topology for a draw provoking_list
    decided on, as drawn_topology(game topology, made)"""
    cut = function(draw_src, "int topology_class(VkPrimitiveTopology t) {", "topology_class (vk_draw.cpp)") + \
        function(draw_src, "int pipeline_class(VkPrimitiveTopology t) {", "pipeline_class (vk_draw.cpp: FanKey's key class)")
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    at = body.index("const ProvokingList pv = provoking_list(")
    switch = body[body.index("\n", at) + 1:body.index("    PipeEntry* pe;", at)]
    return cut + ("VkPrimitiveTopology drawn_topology(VkPrimitiveTopology topo, bool made) {\n"
                  "    const VkPrimitiveTopology game_topo = topo;\n    (void)game_topo;\n"
                  "    const struct { bool made; } pv{made};\n" + switch + "    return topo;\n}\n")


def run_fixture(cxx, headers, source, out):
    exe = out / Path(source).stem
    text = (ROOT / "tests" / source).read_text(encoding="utf-8")
    if text.count("/* CUT_COMPOSE */") != 1:
        raise SystemExit("%s: no /* CUT_COMPOSE */" % source)
    cpp = out / source
    cpp.write_text(text.replace("/* CUT_COMPOSE */", compose_cut((VK / "vk_draw.cpp").read_text(encoding="utf-8"))), encoding="utf-8")
    cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(VK), "-I", str(headers), str(cpp), "-o", str(exe)]
    if subprocess.run(cmd).returncode != 0:
        raise SystemExit("%s did not build" % source)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print(r.stdout.strip())
    if r.returncode != 0 or "ALL PASS" not in r.stdout:
        raise SystemExit("%s failed" % source)


def check_source():
    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_draw.h").read_text(encoding="utf-8")
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    emit = (VK / "eden" / "shader_recompiler" / "backend" / "spirv" / "spirv_emit_context.cpp").read_text(encoding="utf-8")

    note = function(draw_src, "void provoking_note(const NvnState& s, const Program& p, const DrawArgs& d, VkPrimitiveTopology topo) {",
                    "provoking_note (vk_draw.cpp)")
    report = function(draw_src, "void draw_provoking_report(const char* when, double frames) {", "draw_provoking_report (vk_draw.cpp)")
    need = function(draw_src, "uint8_t provoking_need(const Program& p) {", "provoking_need (vk_draw.cpp)")
    # the gate: a device without provokingVertexLast, on macOS only; Windows and Linux record and print as main does
    gate = function(draw_src, "bool provoking_first() {", "provoking_first (vk_draw.cpp)")
    if "#if defined(__APPLE__)" not in gate or "#else" not in gate:
        raise SystemExit("provoking_first: not macOS's alone")
    apple = gate[gate.index("#if defined(__APPLE__)"):gate.index("#else")]
    other = gate[gate.index("#else"):gate.index("#endif")]
    if "return !dev.provoking_vertex;" not in apple or "return false;" not in other or "dev." in other:
        raise SystemExit("provoking_first: not asked of provokingVertexLast on macOS, or not off elsewhere")
    if draw_src.count("if (dev.provoking_vertex) return") != 0:
        raise SystemExit("vk_draw.cpp: a ProvokingFirst gate asks the device alone, not provoking_first (every platform)")
    if first_statement(note) != "if (!provoking_first()) return;":
        raise SystemExit("provoking_note: its first statement is not the provokingVertexLast gate")
    if first_statement(report) != "if (!provoking_first()) return;":
        raise SystemExit("draw_provoking_report: it prints on a device with provokingVertexLast")
    for want in ("frag->info.interpolation[i] == Shader::Interpolation::Flat", "provoking::generics(frag->info.loads.mask)",
                 "provoking::generics(o.mask)", "Shader::IR::Attribute::Layer", "Shader::IR::Attribute::ViewportIndex",
                 "Shader::IR::Attribute::ViewportMask", "p.fallback ? st.info.is_mesh"):
        if want not in need:
            raise SystemExit("provoking_need does not read %s" % want)
    if "dev.provoking_vertex = dev.provoking_vertex && pv.provokingVertexLast;" not in (VK / "vk_main.cpp").read_text(encoding="utf-8"):
        raise SystemExit("vk_main.cpp: dev.provoking_vertex is no longer provokingVertexLast")

    # every draw draw() records is counted by the topology the game drew: each census_draw is followed by provoking_note, five sites
    # (IndirectQuads' indirect quads are a sixth: whichever of the two lands second adds provoking_note there and makes this six)
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    sites = body.count("census_draw(s, p.key)")
    noted = body.count("census_draw(s, p.key), provoking_note(s, p, d, game_topo);")
    if sites != 5 or noted != sites:
        raise SystemExit("draw(): %d census_draw sites, %d of them counted for the provoking vertex (expected 5 and 5)" % (sites, noted))

    # the fix: decided only without provokingVertexLast, before the pipeline is chosen (the list's); its room taken in the stream of the
    # recording the draw is recorded in after the memory admission (which may hand the draw to a new recording and stream), written at
    # the draw (in the recording's command buffer or the open mesh batch's segment) and drawn in its place; never left out
    lst = function(draw_src, "ProvokingList provoking_list(VkCommandBuffer cmd, const Program& p, const DrawArgs& d, VkPrimitiveTopology topo) {",
                   "provoking_list (vk_draw.cpp)")
    if first_statement(lst) != "if (!provoking_first()) return {};":
        raise SystemExit("provoking_list: its first statement is not the provokingVertexLast gate")
    for want in ("if (d.mesh || d.indirect || d.prim == NVN_DRAW_PRIMITIVE_QUADS || d.count <= 0) return {};",
                 "if (!provoking::convertible(t)) return {};", "if (st.vk_stage == VK_SHADER_STAGE_GEOMETRY_BIT) return {};",
                 "if (!provoking_need(p)) return {};", "if (!records_into_recording(cmd)) return provoking_kept(",
                 "if (!stream_reserve(provoking::list_bound((uint32_t)d.count) * 4, 4)) return provoking_kept(",
                 "memory_read_as_submitted(d.ibuf, l.raw.data(), l.raw.size())", "l.made = true;"):
        if want not in lst:
            raise SystemExit("provoking_list: missing %r" % want)
    if "stream_alloc(" in lst or "cur->mapped" in lst:
        raise SystemExit("provoking_list writes into the stream: before the admission, which may hand the draw to another recording")
    records = function(draw_src, "bool records_into_recording(VkCommandBuffer cmd) {", "records_into_recording (vk_draw.cpp)")
    for want in ("if (!cur || !cmd) return false;", "if (cmd == rec_cmd) return true;",
                 "return b.st.open && b.primary == rec_cmd && !b.segs.empty() && cmd == b.segs.back();"):
        if want not in records:
            raise SystemExit("records_into_recording: missing %r (the open mesh batch's segment is the recording's)" % want)
    room = function(draw_src, "ProvokingRoom provoking_room(VkCommandBuffer cmd, const DrawArgs& d) {", "provoking_room (vk_draw.cpp)")
    for want in ("const bool ours = records_into_recording(cmd) && cur->stream && cur->mapped;",
                 "ours ? stream_alloc(provoking::list_bound((uint32_t)d.count) * 4, 4) : UINT64_MAX;", "provoking_kept(d, ours ?",
                 "return {cur->stream, at, cur->mapped + at};"):
        if want not in room:
            raise SystemExit("provoking_room: missing %r" % want)
    wr = function(draw_src, "uint32_t provoking_write(const NvnState& s, const DrawArgs& d, VkPrimitiveTopology topo, const ProvokingList& l, "
                            "const ProvokingRoom& room) {", "provoking_write (vk_draw.cpp)")
    for want in ("uint32_t* out = reinterpret_cast<uint32_t*>(room.mapped);", "const uint8_t* idx = l.raw.data();",
                 "const bool restart = d.indexed && s.restart && topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;",
                 "provoking::convert(provoking::topo_of((uint32_t)topo, false), n, src, restart,",
                 "provoking::restart_value(d.itype), [&](uint32_t v) { *out++ = v; });", "provoking_tally.listed++;"):
        if want not in wr:
            raise SystemExit("provoking_write: missing %r" % want)
    if "stream_alloc(" in wr or "cur->" in wr or "lost" in wr:
        raise SystemExit("provoking_write takes room or can fail: the list is written into the room taken after the admission")
    if ("d.restart = !mesh && s.restart && topo != VK_PRIMITIVE_TOPOLOGY_POINT_LIST && topo != VK_PRIMITIVE_TOPOLOGY_LINE_LIST &&\n"
            "                topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && topo != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;") not in draw_src:
        raise SystemExit("dynamic_state's primitive restart rule changed: provoking_write's restart must follow it")
    made = body.find("const ProvokingList pv = provoking_list(cmd, plain, d, topo);")
    switched = body.find("if (pv.made) topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;")
    pipe = body.find("pe = graphics_pipeline(plain, s, at, topo, types);")
    if not (0 <= made < switched < pipe) or body.count("provoking_list(") != 1:
        raise SystemExit("draw(): the list is not decided once, its topology given to the pipeline")
    # (with FanKey) the pipeline chosen with that topology is keyed by pipeline_class: a converted fan by the triangles' class, so its
    # pipeline is never one MoltenVK builds as a fan (the fixture's compose())
    key = function(draw_src, "uint64_t pipeline_key(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo) {",
                   "pipeline_key (vk_draw.cpp)")
    graphics = function(draw_src, "PipeEntry* graphics_pipeline(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology "
                                  "topo, const uint8_t color_types[8]) {", "graphics_pipeline (vk_draw.cpp)")
    if "(uint64_t)pipeline_class(topo) << 8" not in key or "const int topo_c = pipeline_class(topo);" not in graphics:
        raise SystemExit("the pipeline a converted draw binds is not keyed by pipeline_class (FanKey)")
    branch = body[body.find("} else if (room) {"):body.find("} else if (d.indexed) {", body.find("} else if (room) {"))]
    for want in ("const uint32_t n = provoking_write(s, d, game_topo, pv, room);",
                 "bind_index(cmd, room.buffer, room.at, VK_INDEX_TYPE_UINT32);",
                 "drawid_direct::indexed(n, (uint32_t)std::max(1, d.instances), 0, d.indexed ? d.base_vertex : d.first,",
                 "if (!drawid_indirect(cmd, p, topo, rv)) vkCmdDrawIndexed(cmd, rv.w[0], rv.w[1], rv.w[2], (int32_t)rv.w[3], rv.w[4]);"):
        if not branch or want not in branch:
            raise SystemExit("draw(): the list's draw is missing %r" % want)
    if "SKIP_HERE()" in branch:
        raise SystemExit("draw(): the list's draw can be left out")
    if body.find("} else if (room) {") < body.find("if (d.indirect) {"):
        raise SystemExit("draw(): the list's draw is not among the direct draws")
    # (the draw's own admission, after its pipeline: the last place its recording can change; the one at draw()'s start admits the
    # mesh conversion's records). The list's room is taken right after it, before the segmented variant, the descriptors' uploads and
    # the open mesh batch's segment; none: the game's topology and its pipeline, drawn as it was
    admit = body.find("cmd = replay_admit(cmd, dl.data(), dl.size());")
    taken = body.find("const ProvokingRoom room = pv.made ? provoking_room(cmd, d) : ProvokingRoom{};")
    kept = body.find("    if (pv.made && !room) {\n        topo = game_topo;\n        pe = graphics_pipeline(plain, s, at, topo, types);\n"
                     "        if (!pe->ready.load(std::memory_order_acquire)) wait_for(pe->ready);\n        pl = pe->pipeline;\n")
    if (not (0 <= admit < taken < kept < body.find("if (seg_variants_on()) {") < body.find("build_descriptors(s, p);") <
             body.find("cmd = mesh_batch_cmd(cmd);") < body.find("provoking_write(")) or body.count("provoking_room(") != 1 or
            body.count("provoking_write(") != 1 or body.rfind("replay_admit(") != admit + len("cmd = ") or
            body.find("replay_handoff_cmd(", admit) >= 0):
        raise SystemExit("draw(): the list's room is not taken once, right after the memory admission, and written at the draw")
    if "if (d.indexed && d.itype == 0 && !d.mesh && !room && d.prim != NVN_DRAW_PRIMITIVE_QUADS)" not in body:
        raise SystemExit("draw(): a draw drawn as it was (no list) is not widened at the draw as other 8-bit draws are")
    if "left out, no room" in draw_src or "provoking_tally.lost" in draw_src:
        raise SystemExit("vk_draw.cpp: a provoking-vertex draw can still be left out for want of stream room")

    # the mesh fallback, with MeshCountDraws (MeshProvoking): decided in fallback_record after its buffers, only without
    # provokingVertexLast on macOS (provoking_first); its commands (a single draw's header, a count draw's maxDrawCount in the
    # arena) drawn indexed through the rotation list in draw()'s own loop at fallback_draw_offset; the list covers what the draw's
    # area holds, past the first area's corners only within the allowance, else the header carries what it covers
    # (tests/test_mesh_provoking.py runs that code)
    fb = function(draw_src, "FallbackRotation provoking_fallback(const Program& p, const DrawArgs& d, const FallbackBuffers& f) {",
                  "provoking_fallback (vk_draw.cpp)")
    if first_statement(fb) != "if (!provoking_first()) return FallbackRotation(f.area_words);":
        raise SystemExit("provoking_fallback: its first statement is not the provokingVertexLast gate")
    for want in ("if (p.fallback_topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || !provoking_need(p)) return r;",
                 "if (!d.count_addr && dev.features.drawIndirectFirstInstance != VK_TRUE) {",
                 "provoking_rotation(provoking::fallback_corners(f.area_words, words),",
                 "provoking::fallback_corners(Shader::Backend::SPIRV::MESH_FALLBACK_RECORD_WORDS, words));",
                 "r.area = provoking::fallback_area(f.area_words, l.n, words);"):
        if want not in fb:
            raise SystemExit("provoking_fallback: missing %r" % want)
    rotation = function(draw_src, "ProvokingRotation provoking_rotation(uint64_t want, uint64_t first) {", "provoking_rotation (vk_draw.cpp)")
    for want in ("if (n > first) {", "vram_usage(&used, &allowed)", "mesh_area::affordable(n * 4, used, allowed)", "n = first;",
                 "w[j] = provoking::rotation((uint32_t)j);"):
        if want not in rotation:
            raise SystemExit("provoking_rotation: missing %r" % want)
    record = function(draw_src, "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {", "fallback_record (vk_draw.cpp)")
    if "fallback_rotation = provoking_fallback(p, d, *f);" not in record or "fallback_draw_area" in draw_src:
        raise SystemExit("fallback_record: the rotation is not decided there (or Integration 37's interim area is still read)")
    counted = function(draw_src, "bool fallback_record_count(VkCommandBuffer cmd, Program& p, const DrawArgs& d, FallbackBuffers& f, "
                                 "const FallbackRotation& rot) {", "fallback_record_count (vk_draw.cpp)")
    for want in ("const uint64_t command_bytes = provoking::fallback_command_bytes(rot.list != VK_NULL_HANDLE);",
                 "seg_arena_take((uint64_t)m * command_bytes, 16)",
                 "if (rot.list) vkCmdFillBuffer(cmd, commands.buffer, commands.offset, (VkDeviceSize)m * command_bytes, 0);",
                 "commands.offset + (VkDeviceSize)i * command_bytes,\n                                   sizeof(VkDrawIndirectCommand)};"):
        if want not in counted:
            raise SystemExit("fallback_record_count: missing %r (a rotated count draw's commands)" % want)
    site = ("const FallbackRotation& rot = fallback_rotation;   // (ProvokingFirst: fallback_record's decision, counted here)\n"
            "            provoking_fallback_drawn(p, d, rot);\n"
            "            if (rot.list) {   // (ProvokingFirst: indexed through the rotation list, each primitive's last corner first)\n"
            "                bind_index(cmd, rot.list, 0, VK_INDEX_TYPE_UINT32);\n"
            "                for (uint32_t i = 0; i < fallback_draw_count; i += most)\n"
            "                    vkCmdDrawIndexedIndirect(cmd, fallback_draw_records,\n"
            "                                             fallback_draw_offset + (VkDeviceSize)i * sizeof(VkDrawIndexedIndirectCommand),\n"
            "                                             std::min(most, fallback_draw_count - i), sizeof(VkDrawIndexedIndirectCommand));\n"
            "            } else {\n")
    if body.count(site) != 1 or "provoking_fallback(" in body:
        raise SystemExit("draw(): the mesh fallback's draw is not the rotation list's in the commands' loop, decided by fallback_record")
    # (the header as an indexed record: {count, 1, first, 0} then the allocator, words 0-4; the epilogue takes whole primitives, so a
    # count draw's record starts at a multiple of 3; its fit is the header's area word over a record's words; the generated vertex
    # stage reads its vertex index only and the fallback's pipeline has no vertex input, so the first instance is read by nothing)
    mesh = (VK / "eden" / "shader_recompiler" / "backend" / "spirv" / "emit_spirv_mesh.cpp").read_text(encoding="utf-8")
    for want, where, text in (
            ("const uint32_t header[16] = {0, 1, 0, 0, 0, 0, 1, 1, (uint32_t)census, (uint32_t)(census >> 32), (uint32_t)rot.area, 0, 0, 0, 0, 0};",
             "vk_draw.cpp", draw_src),
            ("const Id taken{ctx.OpIMul(ctx.U32[1], count, ctx.Const(corners))};", "emit_spirv_mesh.cpp", mesh),
            ("p.fallback_record_words = 1 + static_cast<u32>(mi.vertex_lines.size()) +", "vk_shader.cpp", shader),
            ("return 1 + static_cast<u32>(mesh.vertex_lines.size()) +\n           static_cast<u32>(mesh.primitive_lines.size());", "emit_spirv_mesh.cpp", mesh),
            ("ctx.Const(MESH_FALLBACK_AREA_WORD))),\n                                    ctx.Const(words))};", "emit_spirv_mesh.cpp", mesh),
            ("constexpr uint64_t kFirstWords = 16ull << 20;", "mesh_area.h", (VK / "mesh_area.h").read_text(encoding="utf-8")),
            ("constexpr u32 MESH_FALLBACK_RECORD_WORDS = 16u << 20;", "emit_spirv.h",
             (VK / "eden" / "shader_recompiler" / "backend" / "spirv" / "emit_spirv.h").read_text(encoding="utf-8")),
            ("if (runtime_info.mesh_fallback_vertex) {\n        vertex_index = DefineInput(*this, U32[1], true, spv::BuiltIn::VertexIndex);", "spirv_emit_context.cpp", emit),
            ("    if (!p.mesh && !p.fallback)\n", "vk_draw.cpp", draw_src)):
        if want not in text:
            raise SystemExit("%s: missing %r (the fallback's indexed record rests on it)" % (where, want))
    vbody = function(mesh, "void EmitMeshFallbackVertexBody(EmitContext& ctx) {", "EmitMeshFallbackVertexBody")
    if "nstance" in vbody:
        raise SystemExit("EmitMeshFallbackVertexBody reads an instance value: the fallback's first instance would matter")

    if "void draw_provoking_report(const char* when, double frames);" not in header:
        raise SystemExit("vk_draw.h does not declare draw_provoking_report")
    if "draw_provoking_report(when, 120.0);" not in replay:
        raise SystemExit("vk_replay.cpp does not print draw_provoking_report with the frame statistics")

    # the back end's Flat decoration of fragment inputs: integers always, otherwise Info::interpolation Flat (and per-primitive
    # integers): with the fragment stage's input types all float, interpolation alone says which
    for want in ("if (is_integer) {\n            Decorate(id, spv::Decoration::Flat);", "case Interpolation::Flat:\n                Decorate(id, spv::Decoration::Flat);"):
        if want not in emit:
            raise SystemExit("spirv_emit_context.cpp: the fragment inputs' Flat decoration is not as provoking_need reads it")
    if "frt.generic_input_types" in shader:
        raise SystemExit("vk_shader.cpp gives the fragment stage input types: integer inputs are Flat without Info::interpolation")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        run_fixture(args.cxx, args.headers, "provoking_first_test.cpp", Path(tmp))
    check_source()
    print("source checks pass")


if __name__ == "__main__":
    main()
