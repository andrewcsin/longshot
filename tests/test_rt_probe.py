"""The ray-tracing geometry probe (gpu/vk/vk_rt_probe.cpp, gpu/vk/rt_probe_policy.h): its rules built as C++ and run
(tests/test_rt_probe.cpp), that the draw path asks for the switch before any of its work and hands the probe the fallback's
records, that those records can be copied out, that the program cache carries the position lines under a raised format, and
that the read-back runs once a frame on the presentation thread. No game or GPU required.

python -I -B tests/test_rt_probe.py [--cxx g++]
"""
import argparse
import re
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    # the draw path: the probe is asked for only with the switch set, after the fallback's dispatches and before the draw's pass
    call = "if (d.mesh && rt_probe_on()) rt_probe_note(cmd, s, p, d, at);"
    if call not in draw:
        raise SystemExit("vk_draw.cpp: the probe's call is not gated on d.mesh && rt_probe_on()")
    if draw.index("fallback_record(cmd, p, d)") > draw.index(call) or draw.index(call) > draw.index("begin_pass(cmd, at);", draw.index(call) - 2000):
        raise SystemExit("vk_draw.cpp: the probe is not called between the fallback's dispatches and the draw's pass")
    note = function(draw, "static void rt_probe_note(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const Targets& at) {")
    for part in ("r.records = fallback_draw_records", "fallback_draw_records_bytes", "p.fallback_record_words", "p.fallback_position_lines",
                 "rt_probe::kCameraBytes", "rt_probe_mesh_draw(cmd, r);"):
        if part not in note:
            raise SystemExit("vk_draw.cpp rt_probe_note: %s is missing" % part)
    record = function(draw, "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {")
    if "fallback_draw_records_bytes = f->records_bytes;" not in record:
        raise SystemExit("vk_draw.cpp fallback_record: the records' size is not kept for the probe")
    buffers = function(draw, "bool fallback_buffers_of(const Program& p, FallbackBuffers*& out) {")
    usage = buffers[buffers.index("const VkBufferUsageFlags usage"):]
    usage = usage[:usage.index(";")]
    if "VK_BUFFER_USAGE_TRANSFER_SRC_BIT" not in usage:
        raise SystemExit("vk_draw.cpp fallback_buffers_of: the records cannot be copied out (no TRANSFER_SRC usage)")

    # the probe itself: nothing before the switch, the copy a frame's buffer, the read-back five frames on
    probe = (VK / "vk_rt_probe.cpp").read_text(encoding="utf-8")
    hook = function(probe, "void rt_probe_mesh_draw(VkCommandBuffer cmd, const RtProbeDraw& d) {")
    if hook.index("if (!rt_probe_on()) return;") > hook.index("texture_frame_no()"):
        raise SystemExit("rt_probe_mesh_draw: work is done before RX_VK_RT_PROBE is asked")
    if "vkCmdCopyBuffer(cmd, d.records, b.buffer, 1, &region);" not in hook:
        raise SystemExit("rt_probe_mesh_draw: the records are not copied")
    tick = function(probe, "void rt_probe_tick() {")
    if "now - s.pending[i].frame > 4" not in tick or "if (!rt_probe_on()) return;" not in tick:
        raise SystemExit("rt_probe_tick: frames are not read back once the GPU is past them, or it runs without the switch")
    if "invalidate_mapped(b.memory, b.bytes)" not in function(probe, "void read_frame(State& s, ProbeFrame& f) {"):
        raise SystemExit("read_frame: the cached host memory is not invalidated before the CPU reads it")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    present = function(replay, "void do_present(const nvn_tex* t, const int crop[4]) {")
    if "rt_probe_tick();" not in present:
        raise SystemExit("vk_replay.cpp do_present: the probe's read-back does not run once a frame")

    # the position lines: set with the program, carried by the cache under a raised format
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    if "p.fallback_position_lines = rt_probe::pack_position_lines(mi.vertex_lines.data(), mi.vertex_lines.size()," not in shader:
        raise SystemExit("vk_shader.cpp: the fallback's position lines are not packed into the program")
    cache = (VK / "vk_progcache.cpp").read_text(encoding="utf-8")
    fmt = re.search(r"constexpr uint32_t kProgramCacheFormat = (\d+);", cache)
    if not fmt or int(fmt.group(1)) < 2:
        raise SystemExit("vk_progcache.cpp: the cache format was not raised for the position lines")
    put = function(cache, "void put_head(std::vector<uint8_t>& o, const Program& p) {")
    get = function(cache, "void get_head(Reader& r, Program& p) {")
    written = re.findall(r"put(?:_list)?\(o, (?:\([^)]*\))?p\.(\w+)\)", put)
    for name in written:
        if "p.%s = " % name not in get and "r.list(p.%s)" % name not in get:
            raise SystemExit("vk_progcache.cpp: put_head writes %s and get_head does not read it" % name)
    if len(written) != len(re.findall(r"p\.\w+ = (?:\([^)]*\))?r\.get<|r\.list\(p\.", get)):
        raise SystemExit("vk_progcache.cpp: put_head and get_head do not write and read the same fields")
    if "put(o, p.fallback_position_lines);" not in put or "p.fallback_position_lines = r.get<uint32_t>();" not in get:
        raise SystemExit("vk_progcache.cpp: the position lines are not in the record head")
    if put.index("put(o, p.fallback_task_threads);") > put.index("put(o, p.fallback_position_lines);") or \
            get.index("p.fallback_task_threads = r.get<uint32_t>();") > get.index("p.fallback_position_lines = r.get<uint32_t>();"):
        raise SystemExit("vk_progcache.cpp: the position lines are not the last word of the head on both sides")
    if "decltype(Program::fallback_position_lines), uint32_t" not in cache:
        raise SystemExit("vk_progcache.cpp: the static_assert on the head's words does not cover the position lines")

    # the switch is documented
    docs = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    if "RX_VK_RT_PROBE=<frames>" not in docs:
        raise SystemExit("docs/development.md does not describe RX_VK_RT_PROBE")

    # the rules, run
    with tempfile.TemporaryDirectory(prefix="rt-probe-") as tmp:
        exe = Path(tmp) / "rt-probe"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "test_rt_probe.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("test_rt_probe: ok")


if __name__ == "__main__":
    main()
