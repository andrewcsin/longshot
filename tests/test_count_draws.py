"""Count draws on a device without drawIndirectCount (gpu/vk/count_draws.h; MoltenVK 1.4.2's vkCmdDraw*IndirectCount are empty
functions, so every such draw was dropped). No game or GPU required.

Runs tests/count_draws_test.cpp: the rewrite shader's own code (shaders/count_draws_record.glsl) and count_draws.h's plan, on the CPU,
over every count from 0 to past maxDrawCount, strides, offsets, alignments, indexed and not, and dispatches split by range and group
limits. Then checks that the SPIR-V header is made from count_draws.comp as it is now (when glslangValidator is here), that the
shader's push constants are count_draws::Push's, and the renderer's source: the rewrite asked of drawIndirectCount alone and on macOS
only, made at draw()'s pre-pass point (after the segment gathers, before the pass begins) between two full barriers, the driver's
count draws reached only without it, the report with the frame statistics and the device line (macOS only too).

python -I -B tests/test_count_draws.py [--cxx c++]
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


def spirv_words(text):
    """The SPIR-V words of a glslang --vn header"""
    return re.findall(r"0x[0-9a-f]{8}", text)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()

    # the shader: its push constants are count_draws::Push's, word for word, and its work is the shared record code
    shader = (VK / "shaders" / "count_draws.comp").read_text(encoding="utf-8")
    header = (VK / "count_draws.h").read_text(encoding="utf-8")
    block = shader[shader.index("uniform P {"):shader.index("} pc;")]
    fields = [f.strip() for f in block[block.index("{") + 1:].replace("uint", "", 1).strip().rstrip(";").split(",")]
    push = header[header.index("struct Push {"):header.index("};", header.index("struct Push {"))]
    members = re.findall(r"^\s*uint32_t (\w+);", push, re.M)
    if fields != members:
        raise SystemExit("count_draws.comp's push constants %s are not count_draws::Push's %s" % (fields, members))
    if "static_assert(sizeof(Push) == %d," % (4 * len(members)) not in header:
        raise SystemExit("count_draws.h: Push's size is not asserted as its words")
    if '#include "count_draws_record.glsl"' not in shader or "count_draws_record(gl_GlobalInvocationID.x);" not in shader:
        raise SystemExit("count_draws.comp does not run count_draws_record.glsl, the code the CPU test runs")
    if "layout(local_size_x = 64) in;" not in shader or "constexpr uint32_t kGroup = 64;" not in header:
        raise SystemExit("count_draws.comp's workgroup is not count_draws::kGroup")

    # the renderer
    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    on = function(draw_src, "bool count_rewrite_on() {")
    if "count_draws::rewrite(dev.vk12.drawIndirectCount == VK_TRUE, forced)" not in on or 'env_on("RX_VK_COUNT_REWRITE")' not in on:
        raise SystemExit("count_rewrite_on: not asked of drawIndirectCount alone (or RX_VK_COUNT_REWRITE)")
    apple, _, rest = on.partition("#if defined(__APPLE__)\n")
    mac, _, other = rest.partition("#else\n")
    if "count_draws::rewrite(" not in mac or other.split("#endif", 1)[0].strip().split(";", 1)[0] != "return false" or \
            "count_draws::rewrite(" in apple:
        raise SystemExit("count_rewrite_on: the rewrite is not macOS's alone (elsewhere the driver's count draw, as before)")
    # (MeshCountDraws: the rewrite's commands are count_rewrite_records', shared with the mesh fallback's count draws; count_rewrite
    # gives it the plain layout, every word of the game's record copied, so its records are as before)
    core = function(draw_src, "bool count_rewrite_records(VkCommandBuffer cmd,")
    rewrite = function(draw_src, "bool count_rewrite(VkCommandBuffer cmd,")
    for part in ("seg_arena_take((uint64_t)max_draws * record, align)", "count_draws::window(cnt.offset, 4, align)",
                 "vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cp.layout, 0, 3, w);",
                 "count_draws::push(c, stride, cw.word, l)", "vkCmdDispatch(cmd, count_draws::groups(c), 1, 1);",
                 "descriptors_disturbed();", "dev.props.limits.maxStorageBufferRange",
                 "dev.props.limits.maxComputeWorkGroupCount[0]", "dev.props.limits.minStorageBufferOffsetAlignment",
                 "const uint32_t read = l.read(), record = l.record();"):
        if part not in core:
            raise SystemExit("count_rewrite_records: %s is gone" % part)
    for part in ("std::max(d.stride, d.indexed ? 20 : 16)", "(uint32_t)std::max(d.max, 1)",
                 "count_rewrite_records(cmd, args, args.offset, stride, max_draws, cnt, count_draws::plain(d.indexed), t.dispatches, out,"):
        if part not in rewrite:
            raise SystemExit("count_rewrite: %s is gone" % part)
    before(core, "count_draws::words(at, stride, cnt.offset)", "end_pass(cmd);", "count_rewrite_records: checked before the pass ends")
    before(core, "seg_arena_take(", "end_pass(cmd);", "count_rewrite_records: the arena taken before the pass ends")
    before(core, "end_pass(cmd);", "full_barrier(cmd, \"barrier (before a count draw's records)\");", "count_rewrite_records")
    before(core, "full_barrier(cmd, \"barrier (before a count draw's records)\");", "vkCmdDispatch(", "count_rewrite_records")
    before(core, "vkCmdDispatch(", "full_barrier(cmd, \"barrier (after a count draw's records)\");", "count_rewrite_records")
    if "constexpr Layout plain(bool indexed) { return {record_bytes(indexed) / 4, 0}; }" not in header or \
            "constexpr Layout mesh() { return {1, 2}; }" not in header:
        raise SystemExit("count_draws.h: the plain layout no longer copies the whole record, or the mesh layout is not {count, 1, 1}")
    draw = function(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    call = "if (args && cnt && !count_rewrite(cmd, d, args, cnt, topo, count_records)) SKIP_HERE();"
    if call not in draw:
        raise SystemExit("draw: the rewrite is not made (or a draw it could not rewrite is not left out)")
    gate = draw[draw.rindex("if (", 0, draw.index(call)):draw.index(call)]
    for part in ("!d.mesh && d.indirect && d.count_addr", "d.prim != NVN_DRAW_PRIMITIVE_QUADS", "count_rewrite_on()"):
        if part not in gate:
            raise SystemExit("draw: the rewrite's condition lacks %s" % part)
    before(draw, 'full_barrier(cmd, "barrier (after segment gathers)");', call, "draw: the rewrite reads the gathered records")
    before(draw, call, "begin_pass(cmd, at);", "draw: the rewrite is outside the pass")
    for native, plain, rec in (("vkCmdDrawIndexedIndirectCount(", "vkCmdDrawIndexedIndirect(", "count_draws::record_bytes(true)"),
                               ("vkCmdDrawIndirectCount(", "vkCmdDrawIndirect(", "count_draws::record_bytes(false)")):
        if draw_src.count(native) != 1 or draw.count(native) != 1:
            raise SystemExit("vk_draw.cpp: %s is called somewhere other than draw()'s one place" % native.rstrip("("))
        at = draw.index(native)
        head = draw[draw.rindex("if (count_records)", 0, at):at]
        if ("%scmd, count_records.buffer, count_records.offset, std::max(d.max, 1), %s);" % (plain, rec)) not in head or \
                not head.rstrip().endswith("else if (cnt)"):
            raise SystemExit("draw: %s is reached with the rewritten records (it must be the driver's only where they are not)" % native)

    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    if "draw_count_report(when, 120.0);" not in function(replay, "void log_frame_stats() {"):
        raise SystemExit("vk_replay.cpp: the count draws are not reported with the frame statistics")
    if "void draw_count_report(const char* when, double frames);" not in (VK / "vk_draw.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_draw.h: draw_count_report is not declared")
    report = function(draw_src, "void draw_count_report(const char* when, double frames) {")
    if not report.lstrip().split("\n", 2)[1].strip() == "if (!count_rewrite_on()) return;":
        raise SystemExit("draw_count_report: it prints where the device draws count draws itself")
    main_src = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    said = main_src.find("if (!f12.drawIndirectCount)\n        logf(\"vk: no drawIndirectCount:")
    if said < 0:
        raise SystemExit("vk_main.cpp: a device without drawIndirectCount is not said")
    if main_src.rfind("#if defined(__APPLE__)", 0, said) < main_src.rfind("#endif", 0, said) or \
            main_src.find("#endif", said) > main_src.find("dev.vk13 = f13;", said):
        raise SystemExit("vk_main.cpp: a device without drawIndirectCount is said off macOS too (no rewrite there)")

    with tempfile.TemporaryDirectory(prefix="count-draws-") as tmp:
        glslang = shutil.which("glslangValidator")
        if glslang:
            out = Path(tmp) / "count_draws_comp_spv.h"
            subprocess.run([glslang, "-V", "--target-env", "vulkan1.3", "--vn", "COUNT_DRAWS_COMP_SPV", "-o", str(out),
                            str(VK / "shaders" / "count_draws.comp")], check=True, capture_output=True)
            if spirv_words(out.read_text()) != spirv_words((VK / "shaders" / out.name).read_text()):
                raise SystemExit("shaders/%s is not made from count_draws.comp as it is now (glslangValidator -V --target-env "
                                 "vulkan1.3 --vn COUNT_DRAWS_COMP_SPV -o %s count_draws.comp)" % (out.name, out.name))
        else:
            print("glslangValidator not found: the SPIR-V header not checked")
        exe = Path(tmp) / "count-draws"
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "count_draws_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
