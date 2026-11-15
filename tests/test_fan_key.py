"""Fans on MoltenVK (gpu/vk/fan_key.h; reports/2026-11-14-fan-key.md). No game or GPU required.

LS keys a graphics pipeline by its topology's class, builds a class's pipeline with the topology of the draw that first asked for
it, and sets the topology per draw. MoltenVK 1.4.2 converts a fan by the pipeline's static topology (MVKCmdDraw.mm:183, :456,
:731, :1052) and draws a dynamic TRIANGLE_FAN as a triangle list (mvk_datatypes.mm:507): a fan drawn with a pipeline a list or
strip made is drawn as a list, and a list or strip drawn with a pipeline a fan made is converted as a fan. The census counts that
on MoltenVK, log-only.

Runs tests/fan_key_test.cpp, which cuts topology, topology_class (CUT_TOPOLOGY) and the census's hooks (CUT_CENSUS) and its report
(CUT_REPORT) out of vk_draw.cpp: the census against a model of MoltenVK 1.4.2's static-topology decision over every ordered pair
and triple of topologies (NVN's polygons among the fans) drawn with one pipeline entry as LS makes it, on four drivers; quick
pipelines replaced by full builds; handles the driver reuses; the per-thread answer; eight threads at once; the report's line.
Then checks the source: the gates, where pipelines are registered and draws counted, that every pipeline with a static topology
other than a triangle list is built where it is registered, and the report's wiring.

python -I -B tests/test_fan_key.py --headers <Vulkan-Headers/include> [--cxx c++]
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


def first_statement(body):
    return body.split("{", 1)[1].lstrip().split("\n", 1)[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()

    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    main_src = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_draw.h").read_text(encoding="utf-8")

    # the cuts: NVN's topologies and their classes; the census's hooks; its report
    cut_topology = function(draw_src, "bool topology(int prim, VkPrimitiveTopology& t) {", "topology (vk_draw.cpp)") + \
        function(draw_src, "int topology_class(VkPrimitiveTopology t) {", "topology_class (vk_draw.cpp)")
    start = draw_src.find("// ---- (longshot, FanKey: fan_key.h")
    if start < 0:
        raise SystemExit("the census (vk_draw.cpp) is missing")
    end = draw_src.index('"fan_key.h\'s topologies are VkPrimitiveTopology\'s");\n', start)
    cut_census = draw_src[start:draw_src.index("\n", end) + 1]
    made = function(cut_census, "void census_fan_made(VkPipeline pl, VkPrimitiveTopology topo) {", "census_fan_made")
    drawn = function(cut_census, "void census_fan_draw(PipeEntry& e, VkPipeline pl, VkPrimitiveTopology topo, int prim) {", "census_fan_draw")
    report = function(draw_src, "void draw_fan_census_report(const char* when) {", "draw_fan_census_report (vk_draw.cpp)")
    gate = "if (dev.driver_id != VK_DRIVER_ID_MOLTENVK) return;"
    for name, body in (("census_fan_made", made), ("census_fan_draw", drawn), ("draw_fan_census_report", report)):
        if first_statement(body) != gate:
            raise SystemExit("%s: its first statement is not MoltenVK's driver id" % name)

    # the entry's bits
    at = draw_src.find("struct PipeEntry {")
    if at < 0 or "std::atomic<uint8_t> fan_drawn{0};" not in draw_src[at:draw_src.index("\n};\n", at)]:
        raise SystemExit("PipeEntry: no fan_drawn bits")

    # every whole pipeline registered where it is made: build_graphics's last statement, gpl_link's after its link
    build = function(draw_src, "VkPipeline build_graphics(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology "
                               "topo, int part, bool* cold) {", "build_graphics (vk_draw.cpp)")
    if not build.rstrip().endswith("census_fan_made(pl, topo);   // (FanKey: whole pipelines, quick ones too; a null one is not counted)\n"
                                   "    return pl;\n}"):
        raise SystemExit("build_graphics: a whole pipeline is not registered with the census before it is returned")
    if "if (part >= 0) {" not in build or build.index("if (part >= 0) {") > build.index("census_fan_made(pl, topo);"):
        raise SystemExit("build_graphics: the libraries' return is not before the census")
    link = function(draw_src, "VkPipeline gpl_link(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo, "
                              "uint64_t cold[2]) {", "gpl_link (vk_draw.cpp)")
    if "!= VK_SUCCESS) return VK_NULL_HANDLE;\n    census_fan_made(pl, topo);" not in link:
        raise SystemExit("gpl_link: a linked pipeline is not registered with the census")
    if draw_src.count("census_fan_made(") != 4:   # (its declaration, its definition, build_graphics, gpl_link)
        raise SystemExit("census_fan_made: not exactly at build_graphics and gpl_link")
    # every pipeline whose static topology is not a triangle list is made by build_graphics (registered): the renderer's own are lists
    sets = []
    for path in sorted(VK.glob("*.cpp")):
        for m in re.finditer(r"\bia\.topology = ([^;]*);", path.read_text(encoding="utf-8")):
            sets.append((path.name, m.group(1)))
    if sorted(sets) != sorted([("vk_draw.cpp", "topo"), ("vk_draw.cpp", "VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST"),
                               ("vk_temporal.cpp", "VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST")]):
        raise SystemExit("input assembly topologies set elsewhere than build_graphics (and the renderer's own lists): %s" % sets)
    if "    ia.topology = topo;\n" not in build:
        raise SystemExit("build_graphics: its pipeline's topology is not the one asked for")

    # draws counted: the two non-mesh sites, each right after its count; the mesh sites not (no fans there)
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    sites = re.findall(r"\n( *)st_draws\+\+, ps\.draws\+\+, census_draw\(s, p\.key\);\n\1census_fan_draw\(\*pe, pl, topo, d\.prim\);",
                       body)
    if len(sites) != 2 or body.count("census_fan_draw(") != 2 or body.count("st_draws++, ps.draws++, census_draw(s, p.key);") != 5:
        raise SystemExit("draw(): census_fan_draw is not right after the two non-mesh draws' counts")
    mesh_end = body.index("    if (d.mesh) {")
    mesh_end = body.index("\n    }\n", mesh_end)
    if "census_fan_draw(" in body[:mesh_end]:
        raise SystemExit("draw(): mesh draws counted by the fan census")
    for assign in re.findall(r"\bpl = ([^;]*);", body):
        if assign != "pe->pipeline":
            raise SystemExit("draw(): the pipeline bound is not its entry's: pl = %s" % assign)

    # the report: with the frame statistics, at close, declared
    if "draw_fan_census_report(when);" not in function(replay, "void log_frame_stats() {", "log_frame_stats (vk_replay.cpp)"):
        raise SystemExit("log_frame_stats does not report the fan census")
    if 'draw_fan_census_report("at close");' not in function(main_src, "void mkwvk_close_asked(void) {", "mkwvk_close_asked"):
        raise SystemExit("mkwvk_close_asked does not report the fan census")
    if "void draw_fan_census_report(const char* when);" not in header:
        raise SystemExit("vk_draw.h: draw_fan_census_report is not declared")
    print("PASS: the source registers every whole pipeline and counts the non-mesh draws, MoltenVK-gated")

    fixture = (ROOT / "tests" / "fan_key_test.cpp").read_text(encoding="utf-8")
    for mark, text in (("/* CUT_TOPOLOGY */", cut_topology), ("/* CUT_CENSUS */", cut_census), ("/* CUT_REPORT */", report)):
        if mark not in fixture:
            raise SystemExit("fan_key_test.cpp: no %s" % mark)
        fixture = fixture.replace(mark, text)
    with tempfile.TemporaryDirectory(prefix="fan-key-") as temp:
        cpp = Path(temp) / "fan_key_test.cpp"
        exe = Path(temp) / "fan_key_test"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I" + str(args.headers),
                        "-I" + str(VK), str(cpp), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
        print(r.stdout, end="")
        if r.returncode or "ALL PASS" not in r.stdout:
            raise SystemExit("fan_key_test failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
