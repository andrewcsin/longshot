"""Indirect triangle fans of more than one record on MoltenVK (gpu/vk/fan_indirect.h; reports/2026-11-14-fan-indirect.md). No game or
GPU required.

MoltenVK 1.4.2 converts all of a fan draw's indirect records into one temporary index buffer, each record's 3(n-2) triangle indices
from its own first index (first vertex), with one thread a record (MVKCmdDraw.mm:731, :1052, :1122-1211;
MVKCommandPipelineStateFactoryShaderSource.h:227-332): records closer than that write over each other's indices (PV-01's
raw_fan_ind, raw_fan_indi16). So on MoltenVK draw() records such a draw as one vkCmdDraw(Indexed)Indirect a record, record i from its
own address (a count draw's records rewritten first, also where the device has drawIndirectCount); a program reading the draw index
keeps its one call, counted and logged. Every other driver, topology and one-record draw is recorded as before. Counted for the frame
statistics, log-only.

Runs tests/fan_indirect_test.cpp, which cuts the FanIndirect block (CUT_FAN_INDIRECT), DrawIdDirect's program_reads_draw_index
(CUT_DRAWINDEX) and draw()'s four sites (the way, the count rewrite's gate, the indirect draw, the census: CUT_SITE_WAY,
CUT_SITE_GATE, CUT_SITE_INDIRECT, CUT_SITE_NOTE) out of vk_draw.cpp and runs them on models of the GPU's memory, CountDraws' rewrite
and MoltenVK 1.4.2's indirect fan path (three thread orders): every draw over four drivers, three topologies, five record counts, five
layouts, four index forms, five count modes, two programs and two strides, against the base's commands, and every split record against
the record drawn alone; the census and its line word for word; eight threads. Then checks the source: the MoltenVK gates, the sites
and their order, the split's two calls, the report's wiring and declaration.

python -I -B tests/test_fan_indirect.py --headers <Vulkan-Headers/include> [--cxx c++]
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


def first_statement(fn):
    return fn.split("{", 1)[1].lstrip().split("\n", 1)[0].strip()


def once(body, text, what):
    at = body.find(text)
    if at < 0 or body.find(text, at + 1) >= 0:
        raise SystemExit("draw(): %s is not there exactly once" % what)
    return at


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()

    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_draw.h").read_text(encoding="utf-8")

    # the cut: the way, the split, the census and the report
    start = draw_src.find("// ---- (longshot, FanIndirect: fan_indirect.h")
    if start < 0:
        raise SystemExit("the FanIndirect block (vk_draw.cpp) is missing")
    report = function(draw_src, "void draw_fan_indirect_report(const char* when, double frames) {", "draw_fan_indirect_report")
    cut = draw_src[start:draw_src.index(report) + len(report)]
    way = function(cut, "fan_indirect::Way fan_indirect_way(const Program& p, VkPrimitiveTopology topo, const DrawArgs& d) {",
                   "fan_indirect_way")
    for part in ("dev.driver_id == VK_DRIVER_ID_MOLTENVK", "indirect = d.indirect != 0 && !d.mesh",
                 "return fan_indirect::choose(moltenvk, indirect, (int)topo, d.max, fan && program_reads_draw_index(p));"):
        if part not in way:
            raise SystemExit("fan_indirect_way: %s is gone" % part)
    split = function(cut, "void fan_indirect_split(VkCommandBuffer cmd, bool indexed, const BufferRef& records, uint32_t stride, int max) {",
                     "fan_indirect_split")
    for part in ("const uint32_t n = fan_indirect::records(max);", "fan_indirect::record_at(records.offset, stride, i);",
                 "if (indexed) vkCmdDrawIndexedIndirect(cmd, records.buffer, at, 1, stride);",
                 "else vkCmdDrawIndirect(cmd, records.buffer, at, 1, stride);"):
        if part not in split:
            raise SystemExit("fan_indirect_split: %s is gone" % part)
    note = function(cut, "void fan_indirect_note(fan_indirect::Way w, const Program& p, const DrawArgs& d, bool rewrote) {",
                    "fan_indirect_note")
    for fn, what in ((note, "fan_indirect_note"), (report, "draw_fan_indirect_report")):
        if first_statement(fn) != "if (dev.driver_id != VK_DRIVER_ID_MOLTENVK) return;":
            raise SystemExit("%s: its first statement is not MoltenVK's driver id" % what)
    if "static_assert(fan_indirect::kTriangleFan == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN," not in cut:
        raise SystemExit("vk_draw.cpp: fan_indirect.h's fan is not checked against Vulkan's")
    reads = function(draw_src, "bool program_reads_draw_index(const Program& p) {", "program_reads_draw_index")
    if draw_src.count("fan_indirect_split(") != 3 or draw_src.count("fan_indirect_way(") != 2 or draw_src.count("fan_indirect_note(") != 2:
        raise SystemExit("vk_draw.cpp: the split, the way or the census is called other than at draw()'s sites")

    # draw(): the way, the count rewrite's gate, the indirect draw and the census, in that order
    body = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {", "draw (vk_draw.cpp)")
    way_line = "    const fan_indirect::Way fan_way = fan_indirect_way(p, topo, d);\n"
    w_at = once(body, way_line, "the way")
    g_at = once(body, "    BufferRef count_records{};\n", "the count rewrite")
    call = "if (args && cnt && !count_rewrite(cmd, d, args, cnt, topo, count_records)) SKIP_HERE();"
    g_end = body.index("\n    }\n", once(body, call, "the rewrite's call")) + 7
    gate = body[g_at:g_end]
    if "fan_indirect::rewrite_count(count_rewrite_on(), fan_way)) {" not in gate:
        raise SystemExit("draw(): the count rewrite's gate is not rewrite_count(count_rewrite_on(), fan_way)")
    i_at = once(body, "\n    if (d.indirect) {\n", "the indirect draw") + 1
    i_end = body.index("\n    } else if (", i_at) + 1   # (to draw()'s next branch: ProvokingFirst's list, then the indexed draw)
    indirect = body[i_at:i_end] + "    }\n"
    for indexed, rec in (("true", "count_draws::record_bytes(true)"), ("false", "count_draws::record_bytes(false)")):
        site = ("if (fan_way == fan_indirect::Way::Split)", "fan_indirect_split(cmd, %s, count_records ? count_records : args," % indexed,
                "count_records ? %s : (uint32_t)ind_stride, d.max);" % rec)
        at = indirect.find(site[0] + ("   // (FanIndirect: a call a record, from the rewrite where there is one)" if indexed == "true" else "   // (FanIndirect)"))
        if at < 0 or indirect.find(site[1], at) < 0 or indirect.find(site[2], at) < 0:
            raise SystemExit("draw(): the %s split is not there" % ("indexed" if indexed == "true" else "plain"))
        if not indirect[indirect.index(site[2], at) + len(site[2]):].lstrip().startswith("else if (count_records)"):
            raise SystemExit("draw(): the split does not come first, before the rewritten records' and the driver's calls")
    n_line = "    fan_indirect_note(fan_way, p, d, (bool)count_records);   // (FanIndirect's census, MoltenVK: indirect fans and their records)\n"
    n_at = once(body, n_line, "the census")
    tail = "    census_fan_draw(*pe, pl, topo, d.prim);   // (FanKey's census, MoltenVK)\n" + n_line
    if tail not in body or "return" in body[body.index(tail) + len(tail):]:
        raise SystemExit("draw(): the census is not right after FanKey's at the common end (with no return after it)")
    if not w_at < g_at < i_at < n_at:
        raise SystemExit("draw(): the way, the rewrite, the indirect draw and the census are out of order")
    if len(re.findall(r"\bvkCmdDraw(?:Indexed)?Indirect\(", indirect)) != 4:
        raise SystemExit("draw(): the indirect block's own calls are not the four it had")

    # the report: with the frame statistics, declared
    stats = function(replay, "void log_frame_stats() {", "log_frame_stats (vk_replay.cpp)")
    if "draw_fan_indirect_report(when, 120.0);" not in stats:
        raise SystemExit("log_frame_stats does not report the indirect fans")
    if "void draw_fan_indirect_report(const char* when, double frames);" not in header:
        raise SystemExit("vk_draw.h: draw_fan_indirect_report is not declared")
    if '#include "fan_indirect.h"' not in draw_src:
        raise SystemExit("vk_draw.cpp does not include fan_indirect.h")
    print("PASS: the source draws an indirect fan of more than one record a call a record on MoltenVK alone, and counts and reports")

    fixture = (ROOT / "tests" / "fan_indirect_test.cpp").read_text(encoding="utf-8")
    parts = {"/* CUT_FAN_INDIRECT */": cut, "/* CUT_DRAWINDEX */": reads, "/* CUT_SITE_WAY */": way_line, "/* CUT_SITE_GATE */": gate,
             "/* CUT_SITE_INDIRECT */": indirect, "/* CUT_SITE_NOTE */": n_line}
    for mark, text in parts.items():
        if mark not in fixture:
            raise SystemExit("fan_indirect_test.cpp: no %s" % mark)
        fixture = fixture.replace(mark, text)
    with tempfile.TemporaryDirectory(prefix="fan-indirect-") as temp:
        cpp = Path(temp) / "fan_indirect_test.cpp"
        exe = Path(temp) / "fan_indirect_test"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I" + str(args.headers),
                        "-I" + str(VK), str(cpp), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        print(r.stdout, end="")
        if r.returncode or "ALL PASS" not in r.stdout:
            raise SystemExit("fan_indirect_test failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
