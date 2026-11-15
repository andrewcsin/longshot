"""Indirect triangle fans of more than one record on MoltenVK (gpu/vk/fan_indirect.h; reports/2026-11-14-fan-indirect.md). No game or
GPU required.

MoltenVK 1.4.2 converts all of a fan draw's indirect records into one temporary index buffer, each record's 3(n-2) triangle indices
from its own first index (first vertex), with one thread a record (MVKCmdDraw.mm:731, :1052, :1122-1211;
MVKCommandPipelineStateFactoryShaderSource.h:227-332): records closer than that write over each other's indices (PV-01's
raw_fan_ind, raw_fan_indi16). vk_draw.cpp counts these draws on MoltenVK for the frame statistics, log-only.

Runs tests/fan_indirect_test.cpp, which cuts the census and its report (CUT_FAN_INDIRECT) and DrawIdDirect's
program_reads_draw_index (CUT_DRAWINDEX) out of vk_draw.cpp: every draw over four drivers against a model of what is counted, the
report's line word for word, nothing off MoltenVK, eight threads. Then checks the source: the MoltenVK gates, the one call at
draw()'s common end after the draw calls, the report's wiring and declaration.

python -I -B tests/test_fan_indirect.py --headers <Vulkan-Headers/include> [--cxx c++]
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
    return fn.split("{", 1)[1].lstrip().split("\n", 1)[0].strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()

    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_draw.h").read_text(encoding="utf-8")

    # the cut: the census, its note and the report
    start = draw_src.find("// ---- (longshot, FanIndirect: fan_indirect.h")
    if start < 0:
        raise SystemExit("the census (vk_draw.cpp) is missing")
    report = function(draw_src, "void draw_fan_indirect_report(const char* when, double frames) {", "draw_fan_indirect_report")
    cut = draw_src[start:draw_src.index(report) + len(report)]
    note = function(cut, "void fan_indirect_note(const Program& p, VkPrimitiveTopology topo, const DrawArgs& d) {", "fan_indirect_note")
    for fn, what in ((note, "fan_indirect_note"), (report, "draw_fan_indirect_report")):
        if first_statement(fn) not in ("if (dev.driver_id != VK_DRIVER_ID_MOLTENVK) return;",):
            raise SystemExit("%s: its first statement is not MoltenVK's driver id" % what)
    if "static_assert(fan_indirect::kTriangleFan == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN," not in cut:
        raise SystemExit("vk_draw.cpp: fan_indirect.h's fan is not checked against Vulkan's")
    reads = function(draw_src, "bool program_reads_draw_index(const Program& p) {", "program_reads_draw_index")

    # draw(): the note once, at the common end, after the draw calls and FanKey's census
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    call = "fan_indirect_note(p, topo, d);"
    if draw_src.count(call) != 1 or body.count(call) != 1:
        raise SystemExit("draw(): the census is not noted exactly once")
    tail = "    census_fan_draw(*pe, pl, topo, d.prim);   // (FanKey's census, MoltenVK)\n    " + call
    if tail not in body or not body[body.index(tail) + len(tail):].lstrip().split("\n", 1)[1].startswith("}"):
        raise SystemExit("draw(): the census is not the last statement, after FanKey's at the common end")
    for site in ("vkCmdDrawIndexedIndirect(cmd, args.buffer, args.offset, std::max(d.max, 1), ind_stride);",
                 "vkCmdDrawIndirect(cmd, args.buffer, args.offset, std::max(d.max, 1), ind_stride);"):
        if body.find(site) < 0 or body.find(site) > body.index(tail):
            raise SystemExit("draw(): an indirect draw call (%s) is not before the census" % site)

    # the report: with the frame statistics, declared
    stats = function(replay, "void log_frame_stats() {", "log_frame_stats (vk_replay.cpp)")
    if "draw_fan_indirect_report(when, 120.0);" not in stats:
        raise SystemExit("log_frame_stats does not report the indirect fans")
    if "void draw_fan_indirect_report(const char* when, double frames);" not in header:
        raise SystemExit("vk_draw.h: draw_fan_indirect_report is not declared")
    if '#include "fan_indirect.h"' not in draw_src:
        raise SystemExit("vk_draw.cpp does not include fan_indirect.h")
    print("PASS: the source counts draw()'s indirect fans on MoltenVK alone, after the draw, and reports them")

    fixture = (ROOT / "tests" / "fan_indirect_test.cpp").read_text(encoding="utf-8")
    for mark in ("/* CUT_FAN_INDIRECT */", "/* CUT_DRAWINDEX */"):
        if mark not in fixture:
            raise SystemExit("fan_indirect_test.cpp: no %s" % mark)
    fixture = fixture.replace("/* CUT_FAN_INDIRECT */", cut).replace("/* CUT_DRAWINDEX */", reads)
    with tempfile.TemporaryDirectory(prefix="fan-indirect-") as temp:
        cpp = Path(temp) / "fan_indirect_test.cpp"
        exe = Path(temp) / "fan_indirect_test"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I" + str(args.headers),
                        "-I" + str(VK), str(cpp), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
        print(r.stdout, end="")
        if r.returncode or "ALL PASS" not in r.stdout:
            raise SystemExit("fan_indirect_test failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
