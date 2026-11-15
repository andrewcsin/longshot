"""Fans on MoltenVK (gpu/vk/fan_key.h; reports/2026-11-14-fan-key.md). No game or GPU required.

LS keys a graphics pipeline by its topology's class, builds a class's pipeline with the topology of the draw that first asked for
it, and sets the topology per draw. MoltenVK 1.4.2 converts a fan by the pipeline's static topology (MVKCmdDraw.mm:183, :456,
:731, :1052) and draws a dynamic TRIANGLE_FAN as a triangle list (mvk_datatypes.mm:507): a fan drawn with a pipeline a list or
strip made is drawn as a list, and a list or strip drawn with a pipeline a fan made is converted as a fan. So on MoltenVK a fan has
a key of its own (pipeline_class, fan_key::key_class), and program_cache_stamp takes a word there so that what was kept under the
class key is not used; every other driver keys and stamps as before. The census counts the draws against their pipelines on
MoltenVK, log-only.

Runs tests/fan_key_test.cpp, which cuts topology, topology_class and pipeline_class (CUT_TOPOLOGY), mix, vertex_info and
pipeline_key (CUT_KEY), the census's hooks (CUT_CENSUS) and its report (CUT_REPORT) out of vk_draw.cpp and program_cache_stamp
(CUT_STAMP, its value computed at every call) out of vk_progcache.cpp: the key's class over every topology and driver; the key over
every topology, driver and a grid of states against the key before the fix (byte for byte off MoltenVK and for MoltenVK's other
topologies; a fan's apart); the stamp against the one before the fix; LS's entries over every ordered pair and triple of NVN
primitives on four drivers against a model of MoltenVK 1.4.2's static-topology decision, with the key (every draw as asked) and
with the class key before it (the defect shown), the census counting both; quick pipelines replaced by full builds; handles the
driver reuses; the per-thread answer; eight threads at once; the report's line. Then checks the source: every key site through
pipeline_class and topology_class nowhere else, the files that hold keys stamped, the census's gates, where pipelines are
registered and draws counted, that every pipeline with a static topology other than a triangle list is built where it is
registered, and the report's wiring.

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
    progcache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")

    # the cuts: NVN's topologies, their classes and the key's; the key; the stamp; the census's hooks; its report
    pclass = function(draw_src, "int pipeline_class(VkPrimitiveTopology t) {", "pipeline_class (vk_draw.cpp)")
    cut_topology = function(draw_src, "bool topology(int prim, VkPrimitiveTopology& t) {", "topology (vk_draw.cpp)") + \
        function(draw_src, "int topology_class(VkPrimitiveTopology t) {", "topology_class (vk_draw.cpp)") + pclass
    key = function(draw_src, "uint64_t pipeline_key(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo) {",
                   "pipeline_key (vk_draw.cpp)")
    cut_key = function(draw_src, "inline uint64_t mix(uint64_t h, uint64_t v) {", "mix (vk_draw.cpp)") + \
        function(draw_src, "const Shader::Info* vertex_info(const Program& p) {", "vertex_info (vk_draw.cpp)") + key
    stamp = function(progcache, "uint64_t program_cache_stamp() {", "program_cache_stamp (vk_progcache.cpp)")
    if stamp.count("static const uint64_t stamp = [] {") != 1:
        raise SystemExit("program_cache_stamp: not one value made once")
    cut_stamp = re.search(r"\nconstexpr uint32_t kProgramCacheFormat = \d+;\n", progcache).group(0) + \
        stamp.replace("static const uint64_t stamp = [] {", "const uint64_t stamp = [] {   // (the test's: made at every call)")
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

    # the fix: every key through pipeline_class, and topology_class nowhere else
    if pclass.split("{", 1)[1].strip() != ("return fan_key::key_class(topology_class(t), dev.driver_id == VK_DRIVER_ID_MOLTENVK, "
                                           "t == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN);\n}"):
        raise SystemExit("pipeline_class: not key_class of topology_class, MoltenVK's driver id and a fan")
    if "(uint64_t)pipeline_class(topo) << 8 | (uint64_t)at.samples" not in key:
        raise SystemExit("pipeline_key: not keyed by pipeline_class")
    graphics = function(draw_src, "PipeEntry* graphics_pipeline(const Program& p, const NvnState& s, const Targets& at, "
                                  "VkPrimitiveTopology topo, const uint8_t color_types[8]) {", "graphics_pipeline (vk_draw.cpp)")
    if "    const int topo_c = pipeline_class(topo);" not in graphics or "pipeline_key(p, s, at, topo)" not in graphics:
        raise SystemExit("graphics_pipeline: its last two not compared by pipeline_class, or its entry not by pipeline_key")
    if "    uint64_t input = (uint64_t)pipeline_class(topo) + 1;" not in link:
        raise SystemExit("gpl_link: its vertex input library not keyed by pipeline_class")
    for path in sorted(VK.glob("*.cpp")) + sorted(VK.glob("*.h")):
        text = path.read_text(encoding="utf-8")
        n = len(re.findall(r"\btopology_class\(", text))
        if n != (2 if path.name == "vk_draw.cpp" else 0):
            raise SystemExit("%s: topology_class called %d times (only pipeline_class may)" % (path.name, n))
    if not re.search(r"\btopology_class\(", pclass):
        raise SystemExit("pipeline_class does not call topology_class")
    # the files that hold pipeline keys or the notes (the class key's before the fix) are stamped with program_cache_stamp
    # (main's #713 moved the predicted keys' read, stamp check included, into predicted_keys_read: checked there where it is)
    keys_reader = (("predicted_keys_read", "bool predicted_keys_read(std::vector<uint64_t>& keys) {",
                    "head[0] == program_cache_stamp()") if "bool predicted_keys_read(std::vector<uint64_t>& keys) {" in draw_src
                   else ("predicted_keys", "const std::vector<uint64_t>& predicted_keys() {", "head[0] == program_cache_stamp()"))
    for name, start, text in (
            ("pipe_notes_read", "std::vector<std::unique_ptr<PipeNote>> pipe_notes_read() {", "head[0] == program_cache_stamp()"),
            ("notes_open_locked", "void notes_open_locked(const std::vector<std::unique_ptr<PipeNote>>* known) {",
             "static const uint64_t stamp = program_cache_stamp();"),
            ("precompile_built_write", "void precompile_built_write(size_t notes) {", "{program_cache_stamp(), (uint64_t)notes}"),
            ("precompile_covers_notes", "bool precompile_covers_notes() {", "rec[0] == program_cache_stamp()"),
            ("predicted_sample_write", "void predicted_sample_write(const std::vector<std::unique_ptr<PipeNote>>& predicted) {",
             "{program_cache_stamp(), sizeof(PipeNote), pick.size()}"),
            ("predicted_keys_write", "void predicted_keys_write(std::vector<uint64_t> keys) {", "{program_cache_stamp(), keys.size()}"),
            keys_reader):
        if text not in function(draw_src, start, name + " (vk_draw.cpp)"):
            raise SystemExit("%s: not stamped with program_cache_stamp" % name)
    if "        if (dev.driver_id == VK_DRIVER_ID_MOLTENVK) {\n            const uint32_t fans = fan_key::kStampWord;\n" not in stamp:
        raise SystemExit("program_cache_stamp: no fan word on MoltenVK alone")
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

    # draws counted: the three non-mesh sites (the indirect quads' (IndirectQuads), the direct quads', the rest), each right after its
    # count; the mesh sites not (no fans there). (ProvokingFirst's provoking_note shares the count line, test_provoking_first.py)
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    count = "st_draws++, ps.draws++, census_draw(s, p.key), provoking_note(s, p, d, game_topo);"
    sites = re.findall(r"\n( *)" + re.escape(count) + r"\n\1census_fan_draw\(\*pe, pl, topo, d\.prim\);", body)
    if len(sites) != 3 or body.count("census_fan_draw(") != 3 or body.count(count) != 6:
        raise SystemExit("draw(): census_fan_draw is not right after the three non-mesh draws' counts")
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
    print("PASS: the source keys every pipeline by pipeline_class and stamps its keys, registers every whole pipeline and counts the "
          "non-mesh draws, MoltenVK-gated")

    fixture = (ROOT / "tests" / "fan_key_test.cpp").read_text(encoding="utf-8")
    for mark, text in (("/* CUT_TOPOLOGY */", cut_topology), ("/* CUT_KEY */", cut_key), ("/* CUT_STAMP */", cut_stamp),
                       ("/* CUT_CENSUS */", cut_census), ("/* CUT_REPORT */", report)):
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
