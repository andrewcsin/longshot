"""Direct draws that read the draw index, on MoltenVK (gpu/vk/drawid_direct.h; reports/2026-11-14-drawid-direct.md). No game or GPU
required.

MoltenVK (1.4.2, its newest release) takes a 4-byte temporary for a direct draw's draw index (vkCmdDraw, vkCmdDrawIndexed of a
pipeline that reads gl_DrawID) and zeroes the first word of the temporary's whole MTLBuffer instead of that word (MVKCmdDraw.mm:212,
:495; fixed upstream after the release in bc0d5bf733): the draw reads a stale draw index. Its indirect draws write each record's.
So on MoltenVK draw() records such a draw as a one-record vkCmdDraw(Indexed)Indirect from the recording's stream, the record
holding the direct draw's own parameters; tessellated draws, fans and a first instance without drawIndirectFirstInstance stay
direct, counted. Every other driver records the direct draw as before.

Runs tests/drawid_direct_test.cpp, which cuts drawid_indirect and draw_drawid_report (CUT_DRAWID), records_into_recording
(CUT_RECORDS) and draw()'s three direct-draw sites (CUT_SITE_QUADS, CUT_SITE_INDEXED, CUT_SITE_PLAIN) out of vk_draw.cpp: the choice
and the records over every input; every site on five drivers, five programs, six topologies and 640 draws against the call draw()
made before, on a model of the stream and of MoltenVK's draw index; 400 draws in one recording moving through four streams, run after
the recording; draws in an open mesh batch's segments drawn from the recording's stream as in its command buffer; the record not made
(no room, another command buffer, a segment of no batch of the recording, no recording); the report's counts. Then checks the source:
the gates, the sites, the stream's usage, the report's wiring, that the SPIR-V back end declares DrawIndex only for a stage whose Info
loads DrawID (or the native mesh-first task stage), and that the renderer's other direct draws use its own shaders, none of which
reads gl_DrawID.

python -I -B tests/test_drawid_direct.py --headers <Vulkan-Headers/include> [--cxx c++]
"""
import argparse
import re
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


def statement(body, start, call, what):
    """From start to the end of the line holding call (the direct call after the record's drawid_indirect)"""
    at = body.find(start)
    if at < 0 or body.find(start, at + 1) >= 0:
        raise SystemExit("draw(): %s is not there exactly once" % what)
    end = body.find(call, at)
    if end < 0:
        raise SystemExit("draw(): %s's direct call does not follow its record" % what)
    return body[at:body.index("\n", end) + 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()

    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_draw.h").read_text(encoding="utf-8")
    emit = (VK / "eden" / "shader_recompiler" / "backend" / "spirv" / "spirv_emit_context.cpp").read_text(encoding="utf-8")

    # the cut: the tallies, the program's question, drawid_indirect and the report
    start = draw_src.find("// ---- (longshot, DrawIdDirect: drawid_direct.h")
    if start < 0:
        raise SystemExit("drawid_indirect (vk_draw.cpp) is missing")
    report = function(draw_src, "void draw_drawid_report(const char* when, double frames) {", "draw_drawid_report (vk_draw.cpp)")
    end = draw_src.index(report) + len(report)
    cut = draw_src[start:end]
    indirect = function(cut, "bool drawid_indirect(VkCommandBuffer cmd, const Program& p, VkPrimitiveTopology topo, "
                             "const drawid_direct::Record& r) {", "drawid_indirect")
    if not indirect.split("{", 1)[1].lstrip().startswith("if (dev.driver_id != VK_DRIVER_ID_MOLTENVK) return false;"):
        raise SystemExit("drawid_indirect: its first statement is not MoltenVK's driver id")
    if not report.split("{", 1)[1].lstrip().startswith("if (dev.driver_id != VK_DRIVER_ID_MOLTENVK) return;"):
        raise SystemExit("draw_drawid_report: it prints on other drivers")
    if "if (st.info.loads[Shader::IR::Attribute::DrawID]) return true;" not in function(
            cut, "bool program_reads_draw_index(const Program& p) {", "program_reads_draw_index"):
        raise SystemExit("program_reads_draw_index does not ask its stages' Info for DrawID")
    if "ours && cur->stream && cur->mapped ? stream_alloc(r.bytes, drawid_direct::kAlign) : UINT64_MAX" not in indirect or \
            "const bool ours = records_into_recording(cmd);" not in indirect:
        raise SystemExit("drawid_indirect: the record is not taken from the stream of the recording cmd records into")
    records = function(draw_src, "bool records_into_recording(VkCommandBuffer cmd) {", "records_into_recording (vk_draw.cpp)")

    # draw()'s direct draws: exactly the three sites, each its record, then the direct call made from the record's words
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    sites = {
        "QUADS": statement(body, "const drawid_direct::Record rq = drawid_direct::indexed(quads * 6,",
                           "if (!drawid_indirect(cmd, p, topo, rq)) vkCmdDrawIndexed(cmd, rq.w[0], rq.w[1], rq.w[2], (int32_t)rq.w[3], rq.w[4]);",
                           "the quads' draw"),
        "INDEXED": statement(body, "const drawid_direct::Record ri = drawid_direct::indexed((uint32_t)d.count,",
                             "if (!drawid_indirect(cmd, p, topo, ri)) vkCmdDrawIndexed(cmd, ri.w[0], ri.w[1], ri.w[2], (int32_t)ri.w[3], ri.w[4]);",
                             "the indexed direct draw"),
        "PLAIN": statement(body, "const drawid_direct::Record rp = drawid_direct::plain((uint32_t)d.count,",
                           "if (!drawid_indirect(cmd, p, topo, rp)) vkCmdDraw(cmd, rp.w[0], rp.w[1], rp.w[2], rp.w[3]);",
                           "the plain direct draw"),
    }
    direct = re.findall(r"\bvkCmdDraw(?:Indexed)?\(", body)
    # (and ProvokingFirst's list, test_provoking_first.py: a fourth, behind drawid_indirect the same way)
    if len(direct) != 4:
        raise SystemExit("draw(): %d direct draw calls, expected the three sites and ProvokingFirst's list" % len(direct))
    for line in body.splitlines():
        if re.search(r"\bvkCmdDraw(?:Indexed)?\(", line) and "if (!drawid_indirect(cmd, p, topo, r" not in line:
            raise SystemExit("draw(): a direct draw not behind drawid_indirect: " + line.strip())

    # the renderer's other direct draws: its own clear and the temporal upscalers' actor motion, whose shaders never read gl_DrawID
    others = []
    for path in sorted(VK.glob("*.cpp")):
        text = path.read_text(encoding="utf-8")
        for m in re.finditer(r"\bvkCmdDraw(?:Indexed)?\(cmd, [^;]*;", text):
            if path.name == "vk_draw.cpp" and body.find(m.group(0)) >= 0:
                continue
            others.append("%s %s" % (path.name, m.group(0)))
    if sorted(others) != ["vk_draw.cpp vkCmdDraw(cmd, 3, 1, 0, 0);", "vk_temporal.cpp vkCmdDraw(cmd, counts[i], 1, 0, 0);"]:
        raise SystemExit("direct draws outside draw(): %s (expected the clear's and the actor motion's)" % others)
    for shader in sorted((VK / "shaders").glob("*")):
        if shader.suffix in (".vert", ".tesc", ".tese", ".geom", ".glsl") and "gl_DrawID" in shader.read_text(encoding="utf-8"):
            raise SystemExit("%s reads gl_DrawID" % shader.name)

    # the SPIR-V back end: DrawIndex for a stage whose Info loads DrawID, but for a mesh fallback's task or mesh stage (MeshCountDraws:
    # a GLCompute stage, its draw index pushed; draw() records no direct draw of those), and the native mesh-first task stage's
    decl = [m.start() for m in re.finditer(r"spv::BuiltIn::DrawIndex\)", emit)]
    declared = ("if (loads[IR::Attribute::DrawID] && !(runtime_info.mesh_fallback && (stage == Stage::Task || stage == Stage::Mesh))) {\n"
                "        draw_index = DefineInput(*this, U32[1], true, spv::BuiltIn::DrawIndex);")
    loads = emit.find(declared)
    mesh_first = emit.find("if (stage == Stage::Task && !runtime_info.mesh_fallback && env_on(\"RX_VK_MESH_FIRST\")")
    if len(decl) != 2 or loads < 0 or mesh_first < 0 or not (mesh_first < decl[0] < emit.find("\n    }\n", mesh_first)) or \
            not loads < decl[1] < loads + len(declared):
        raise SystemExit("spirv_emit_context.cpp declares DrawIndex other than for a stage loading DrawID and the mesh-first task stage")

    # the stream: indirect on MoltenVK only; the report with the frame statistics, declared
    usage = function(draw_src, "VkBufferUsageFlags stream_usage() {", "stream_usage (vk_draw.cpp)")
    if "return kStreamUse | (dev.driver_id == VK_DRIVER_ID_MOLTENVK ? VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT : 0);" not in usage:
        raise SystemExit("stream_usage: not kStreamUse with the indirect usage on MoltenVK alone")
    if draw_src.count("kStreamUse") != 2 or "create_buffer(bytes, stream_usage(), true," not in function(
            draw_src, "bool stream_insert(RecordingRes& r, size_t index, uint64_t bytes) {", "stream_insert"):
        raise SystemExit("the streams are not made with stream_usage()")
    if "draw_drawid_report(when, 120.0);" not in function(replay, "void log_frame_stats() {", "log_frame_stats (vk_replay.cpp)"):
        raise SystemExit("log_frame_stats does not report the direct draws reading the draw index")
    if "void draw_drawid_report(const char* when, double frames);" not in header:
        raise SystemExit("vk_draw.h: draw_drawid_report is not declared")
    print("PASS: the source records draw()'s three direct draws through drawid_indirect, MoltenVK-gated")

    fixture = (ROOT / "tests" / "drawid_direct_test.cpp").read_text(encoding="utf-8")
    for mark in ["/* CUT_DRAWID */", "/* CUT_RECORDS */"] + ["/* CUT_SITE_%s */" % k for k in sites]:
        if mark not in fixture:
            raise SystemExit("drawid_direct_test.cpp: no %s" % mark)
    fixture = fixture.replace("/* CUT_DRAWID */", cut).replace("/* CUT_RECORDS */", records)
    for k, text in sites.items():
        fixture = fixture.replace("/* CUT_SITE_%s */" % k, text)
    with tempfile.TemporaryDirectory(prefix="drawid-direct-") as temp:
        cpp = Path(temp) / "drawid_direct_test.cpp"
        exe = Path(temp) / "drawid_direct_test"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(args.headers), "-I" + str(VK),
                        str(cpp), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
        print(r.stdout, end="")
        if r.returncode or "ALL PASS" not in r.stdout:
            raise SystemExit("drawid_direct_test failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
