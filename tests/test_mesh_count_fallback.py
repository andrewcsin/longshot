"""Mesh count draws on the compute fallback (MultiDrawMeshTasksIndirectCount on a GPU without mesh shaders; reports/2026-11-14-mesh-gap.md
3.1). They were left out ("issue 640"): no dispatch takes a count. No game or GPU required.

Runs tests/mesh_count_fallback_test.cpp: the count draws' shader making the dispatch records, fallback_record_count's header steps
and the mesh epilogue's allocation, modelled on the CPU over every count to past maxDrawCount: each record draws what it draws
alone, in order, while the shared records area holds them, and the census counts exactly what does not fit. Then the source:
  - fallback_record no longer leaves a count draw out; it hands it to fallback_record_count;
  - fallback_record_count binds the records and the count as draw_demands admits them, gathers records across a segment's cut,
    takes maxDrawCount draw commands of arena, ends the pass once, resets the header (census row with it), rewrites the records
    with count_rewrite_records and count_draws::mesh() between its two barriers;
  - per record i: the vertex count and mesh dispatch emptied and the allocator copied into the draw command's first vertex (i > 0,
    the allocator never reset), the draw index i and its own record as the task's input pushed, the task (or mesh-only) dispatch from
    dispatch record i, the mesh dispatch from the header, the draw command copied into the arena, a full barrier between each step;
  - draw() draws the commands with vkCmdDrawIndirect, maxDrawCount of them, inside one pass, after one begin_pass;
  - no vkCmdDrawMeshTasksIndirectCountEXT for a fallback program; the 4096-record ring is not made for a count draw where every
    mesh program takes the fallback.

    python -I -B tests/test_mesh_count_fallback.py [--cxx c++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def before(text, first, then, what):
    a, b = text.find(first), text.find(then, max(text.find(first), 0))
    if a < 0 or b < 0:
        raise SystemExit("%s: %r is not before %r" % (what, first, then))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="c++")
    args = ap.parse_args()
    draw_src = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    record = block(draw_src, "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {")
    if "issue 640" in record or "if (d.count_addr) return fallback_record_count(cmd, p, d, *f, rot);" not in record:
        raise SystemExit("fallback_record: a count draw is still left out, or not given to fallback_record_count")
    before(record, "fallback_pipelines_ready(p)", "fallback_record_count(cmd, p, d, *f, rot)", "fallback_record: pipelines ready first")
    # (MeshProvoking: with ProvokingFirst's decision, rot: a rotated draw's commands are 20 bytes, tests/test_mesh_provoking.py)
    counted = block(draw_src, "bool fallback_record_count(VkCommandBuffer cmd, Program& p, const DrawArgs& d, FallbackBuffers& f, "
                              "const FallbackRotation& rot) {")
    for part in ("const uint64_t bytes = fallback_count_bytes(d);", "gpu_buffer_bind(d.indirect, bytes, false)",
                 "gpu_buffer_bind(d.count_addr, 4, false)", "seg_gather(cmd, *pieces, gathered, 0);",
                 "seg_arena_take((uint64_t)m * command_bytes, 16)",
                 "cmd_update_buffer(cmd, f.records, 0, sizeof header, header);",
                 "count_rewrite_records(cmd, records, records.offset + 4 * word, stride, m, cnt, count_draws::mesh(), t.count_dispatches,",
                 "vkCmdFillBuffer(cmd, f.records, MESH_FALLBACK_DRAW_WORD * 4, 4, 0);",
                 "vkCmdFillBuffer(cmd, f.records, MESH_FALLBACK_DISPATCH_WORD * 4, 4, 0);",
                 "const VkBufferCopy first{MESH_FALLBACK_ALLOC_WORD * 4, (MESH_FALLBACK_DRAW_WORD + 2) * 4, 4};",
                 "vkCmdPushConstants(cmd, p.layout, p.push_stages, MESH_DRAW_ID_PUSH_OFFSET, 4, &i);",
                 "const uint64_t input = records_at + (uint64_t)i * stride;",
                 "vkCmdPushConstants(cmd, p.layout, p.push_stages, MESH_FALLBACK_INDIRECT_INPUT_PUSH_OFFSET, 8, &input);",
                 "const VkDeviceSize at = dispatches.offset + (VkDeviceSize)i * count_draws::mesh().record();",
                 "vkCmdDispatchIndirect(cmd, dispatches.buffer, at);",
                 "vkCmdDispatchIndirect(cmd, f.records, (VkDeviceSize)MESH_FALLBACK_DISPATCH_WORD * 4);",
                 "vkCmdCopyBuffer(cmd, f.records, commands.buffer, 1, &command);",
                 "fallback_draw_records = commands.buffer, fallback_draw_offset = commands.offset, fallback_draw_count = m;"):
        if part not in counted:
            raise SystemExit("fallback_record_count: %s is gone" % part)
    if counted.count("end_pass(cmd);") != 1:
        raise SystemExit("fallback_record_count: not one pass break for the whole count draw")
    if "MESH_FALLBACK_ALLOC_WORD * 4, 4, 0" in counted:
        raise SystemExit("fallback_record_count: the allocator is reset between records")
    loop = counted[counted.index("for (uint32_t i = 0; i < m; i++) {"):]
    for first, then in (("vkCmdCopyBuffer(cmd, f.records, f.records, 1, &first);", "full_barrier(cmd);"),
                        ("full_barrier(cmd);", "vkCmdDispatchIndirect(cmd, dispatches.buffer, at);"),
                        ("vkCmdDispatchIndirect(cmd, dispatches.buffer, at);", "vkCmdDispatchIndirect(cmd, f.records,"),
                        ("vkCmdDispatchIndirect(cmd, f.records,", "vkCmdCopyBuffer(cmd, f.records, commands.buffer, 1, &command);")):
        before(loop, first, then, "fallback_record_count's loop")
    if loop.count("full_barrier(cmd);") != 4:
        raise SystemExit("fallback_record_count: not a full barrier after the resets, between the dispatches, before and after the copy")
    before(counted, "cmd_update_buffer(cmd, f.records, 0, sizeof header, header);", "count_rewrite_records(",
           "fallback_record_count: the header reset before the rewrite's first barrier")
    before(counted, "count_rewrite_records(", "for (uint32_t i = 0; i < m; i++) {", "fallback_record_count: the records rewritten first")
    draw = block(draw_src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    fb = draw[draw.index("if (p.fallback) {   // (longshot: the generated vertex stage reads the records; one vertex a corner)"):]
    fb = fb[:fb.index("return;")]
    if "vkCmdDrawIndirect(cmd, fallback_draw_records, fallback_draw_offset + (VkDeviceSize)i * sizeof(VkDrawIndirectCommand)," not in fb \
            or "std::min(most, fallback_draw_count - i), sizeof(VkDrawIndirectCommand));" not in fb or "occ.issue();" not in fb:
        raise SystemExit("draw: the fallback's commands are not drawn as one indirect draw of maxDrawCount, with its query")
    if "vkCmdDrawMeshTasksIndirectCountEXT" in fb:
        raise SystemExit("draw: a fallback program reaches the native count draw")
    before(draw, "const bool recorded = !(p.fallback && d.mesh) || fallback_record(cmd, p, d);", "begin_pass(cmd, at);",
           "draw: the dispatches before the pass")
    convert = block(draw_src, "uint64_t mesh_convert_bytes(const DrawArgs& d) {")
    if "if (d.count_addr && dev.mesh_fallback) return 0;" not in convert:
        raise SystemExit("mesh_convert_bytes: the ring is made for a count draw the fallback rewrites itself")
    demands = block(draw_src, "void draw_demands(const NvnState& s, const DrawArgs& d, const Program& p, DemandList& out) {")
    if "{d.indirect, fallback_count_bytes(d)," not in demands:
        raise SystemExit("draw_demands: a fallback count draw's records are not admitted")
    buffers = block(draw_src, "bool fallback_buffers_of(const Program& p, FallbackBuffers*& out) {")
    if "VK_BUFFER_USAGE_TRANSFER_SRC_BIT" not in buffers:
        raise SystemExit("fallback_buffers_of: the records cannot be copied from (the draw commands, the allocator)")

    with tempfile.TemporaryDirectory(prefix="mesh-count-fallback-") as tmp:
        exe = Path(tmp) / "mesh-count-fallback"
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "mesh_count_fallback_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("mesh count draws on the fallback ok")


if __name__ == "__main__":
    main()
