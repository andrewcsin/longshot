"""Draws that depend on the provoking vertex, on a device without provokingVertexLast (gpu/vk/provoking.h;
reports/2026-11-14-provoking-first.md). No game or GPU required.

NVN, as OpenGL, takes a primitive's flat-interpolated values (and a layer or viewport a vertex stage writes) from its last vertex.
LS asks Vulkan for the same with VK_EXT_provoking_vertex; MoltenVK lacks provokingVertexLast (it needs the private Metal API), so
there every primitive takes them from its first vertex. On such a device draw() counts the draws whose pipeline depends on it, by
topology and kind, and the adjacency draws of any program, for the frame statistics (draw_provoking_report).

Runs tests/provoking_first_test.cpp (provoking.h's classes, needs and generic masks on the CPU), then checks the source: the gates
(a device with provokingVertexLast counts and prints nothing), the counter at every draw site of draw(), the report's wiring, and
that the SPIR-V back end decorates a fragment input Flat exactly as provoking_need reads it (Info::interpolation Flat, integer
input types never given to the fragment stage).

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


def run_fixture(cxx, headers, source, out):
    exe = out / Path(source).stem
    cmd = [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(VK), "-I", str(headers), str(ROOT / "tests" / source),
           "-o", str(exe)]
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
    if first_statement(note) != "if (dev.provoking_vertex) return;":
        raise SystemExit("provoking_note: its first statement is not the provokingVertexLast gate")
    if first_statement(report) != "if (dev.provoking_vertex) return;":
        raise SystemExit("draw_provoking_report: it prints on a device with provokingVertexLast")
    for want in ("frag->info.interpolation[i] == Shader::Interpolation::Flat", "provoking::generics(frag->info.loads.mask)",
                 "provoking::generics(o.mask)", "Shader::IR::Attribute::Layer", "Shader::IR::Attribute::ViewportIndex",
                 "Shader::IR::Attribute::ViewportMask", "p.fallback ? st.info.is_mesh"):
        if want not in need:
            raise SystemExit("provoking_need does not read %s" % want)
    if "dev.provoking_vertex = dev.provoking_vertex && pv.provokingVertexLast;" not in (VK / "vk_main.cpp").read_text(encoding="utf-8"):
        raise SystemExit("vk_main.cpp: dev.provoking_vertex is no longer provokingVertexLast")

    # every draw draw() records is counted by the topology the game drew: each census_draw is followed by provoking_note, five sites
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    sites = body.count("census_draw(s, p.key)")
    noted = body.count("census_draw(s, p.key), provoking_note(s, p, d, game_topo);")
    if sites != 5 or noted != sites:
        raise SystemExit("draw(): %d census_draw sites, %d of them counted for the provoking vertex (expected 5 and 5)" % (sites, noted))

    # the fix: made only without provokingVertexLast, before the pipeline is chosen (the list's), drawn from the stream in its place
    lst = function(draw_src, "ProvokingList provoking_list(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, "
                             "VkPrimitiveTopology topo) {", "provoking_list (vk_draw.cpp)")
    if first_statement(lst) != "if (dev.provoking_vertex) return {};":
        raise SystemExit("provoking_list: its first statement is not the provokingVertexLast gate")
    for want in ("if (d.mesh || d.indirect || d.prim == NVN_DRAW_PRIMITIVE_QUADS || d.count <= 0) return {};",
                 "if (!provoking::convertible(t)) return {};", "if (st.vk_stage == VK_SHADER_STAGE_GEOMETRY_BIT) return {};",
                 "if (!provoking_need(p)) return {};", "if (cmd != rec_cmd || !cur) return provoking_kept(",
                 "memory_read_as_submitted(d.ibuf, raw.data(), raw.size())", "stream_alloc(provoking::list_bound(n) * 4, 4)",
                 "const bool restart = d.indexed && s.restart && topo != VK_PRIMITIVE_TOPOLOGY_LINE_LIST && "
                 "topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;",
                 "l.made = true, l.buffer = cur->stream, l.at = at;"):
        if want not in lst:
            raise SystemExit("provoking_list: missing %r" % want)
    if ("d.restart = !mesh && s.restart && topo != VK_PRIMITIVE_TOPOLOGY_POINT_LIST && topo != VK_PRIMITIVE_TOPOLOGY_LINE_LIST &&\n"
            "                topo != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && topo != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;") not in draw_src:
        raise SystemExit("dynamic_state's primitive restart rule changed: provoking_list's restart must follow it")
    made = body.find("const ProvokingList pv = provoking_list(cmd, s, plain, d, topo);")
    switched = body.find("if (pv.made) topo = (VkPrimitiveTopology)provoking::list_topology(provoking::topo_of((uint32_t)game_topo, false));")
    pipe = body.find("pe = graphics_pipeline(plain, s, at, topo, types);")
    if not (0 <= made < switched < pipe) or body.count("provoking_list(") != 1:
        raise SystemExit("draw(): the list is not made once, its topology given to the pipeline")
    branch = body[body.find("} else if (pv.made) {"):body.find("} else if (d.indexed) {", body.find("} else if (pv.made) {"))]
    for want in ("bind_index(cmd, pv.buffer, pv.at, VK_INDEX_TYPE_UINT32);",
                 "drawid_direct::indexed(pv.n, (uint32_t)std::max(1, d.instances), 0, d.indexed ? d.base_vertex : d.first,",
                 "if (!drawid_indirect(cmd, p, topo, rv)) vkCmdDrawIndexed(cmd, rv.w[0], rv.w[1], rv.w[2], (int32_t)rv.w[3], rv.w[4]);"):
        if not branch or want not in branch:
            raise SystemExit("draw(): the list's draw is missing %r" % want)
    if body.find("} else if (pv.made) {") < body.find("if (d.indirect) {"):
        raise SystemExit("draw(): the list's draw is not among the direct draws")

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
