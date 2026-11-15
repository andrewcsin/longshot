"""The mesh draws' log-only counters (reports/2026-11-14-mesh-gap.md section 2; no game, no GPU).

LS counted the game's mesh draws in one host counter shared by the three NVN calls, printed nothing of them in the frame
statistics, and nothing of what the compute fallback (issue 640) leaves out or cuts. This checks the counters in the sources:
  - the host (host/nvn_native.c draw_mesh): one counter a kind, each printed at its own first three calls and every 20,000th;
  - the renderer's tally (vk_draw.cpp MeshTally): the game's mesh draws by kind at draw()'s entry (a direct task draw's batches
    once), those drawn by path at the three places a mesh draw is recorded, the batches, count draws' maxDrawCount, native count
    draws past the ring's 4096 records, direct mesh-only draws past the slots, and every reason fallback_record and draw() leave a
    fallback draw out for;
  - the census (emit_spirv.h MESH_FALLBACK_CENSUS_WORD): the records' header carries the drawn program's census row (host memory,
    a row a program) and the fallback's stages add what they cut there, each only in its cut branch: mesh workgroups past task_cap,
    meshlets refused past the slots and task workgroups wholly past them, mesh-only workgroups past the slots, records past the area;
  - the report (draw_mesh_report): declared in vk_draw.h, called with the frame statistics right after the count draws' report,
    printed where the fallback draws or a mesh draw was made, with the census's sums and the programs that cut something.
The census's SPIR-V goes through spirv-val in tests/test_seg_shader.py (its task_cs and mesh_cs stages).

    python -I -B tests/test_mesh_census.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SPIRV = VK / "eden" / "shader_recompiler" / "backend" / "spirv"


def block(text, marker):
    """A function's or block's text from marker to its matching closing brace"""
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def require(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    host = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    mesh_host = block(host, "static void draw_mesh(Ctx *c, int kind) {")
    require("static volatile LONG64 n[3];" in mesh_host, "the host: not one counter a kind")
    require("InterlockedIncrement64(&n[kind == 0 ? 0 : kind == 1 ? 1 : 2])" in mesh_host, "the host: the kind's own counter not counted")
    require("if (k <= 3 || k % 20000 == 0)" in mesh_host and "so far of this kind" in mesh_host,
            "the host: a kind not printed at its own first three calls and every 20,000th")

    header = (SPIRV / "emit_spirv.h").read_text(encoding="utf-8")
    words = dict(re.findall(r"constexpr u32 (MESH_CENSUS_\w+|MESH_FALLBACK_CENSUS_WORD|MESH_FALLBACK_HEADER_WORDS) = (\d+);", header))
    require(words.get("MESH_FALLBACK_CENSUS_WORD") == "8" and words.get("MESH_FALLBACK_HEADER_WORDS") == "16",
            "emit_spirv.h: the census row's address is not at header words 8 and 9, or the header is not 16 words")
    names = ("CAPPED_MESHLETS", "CAPPED_TASKS", "MOST_MESHLETS", "TASKS_PAST", "SLOTS_PAST", "MESH_PAST", "RECORDS_PAST",
             "GROUPS_UNFIT", "RECORDS_NEED")
    row = int(words.get("MESH_CENSUS_ROW_WORDS", "0"))
    seen = set()
    for n in names:
        v = words.get("MESH_CENSUS_" + n)
        require(v is not None and int(v) < row and v not in seen, "emit_spirv.h: census word %s missing, past the row or shared" % n)
        seen.add(v)

    mesh = (SPIRV / "emit_spirv_mesh.cpp").read_text(encoding="utf-8")
    census = block(mesh, "void WithCensus(EmitContext& ctx, Func&& body) {")
    require("ctx.Const(word)" in census and "header_word(MESH_FALLBACK_CENSUS_WORD + 1)" in census and
            "ctx.OpINotEqual(ctx.U1, row, ctx.Constant(ctx.U64, u64{0}))" in census,
            "WithCensus: the row is not read from the header's two words, or a row of 0 is not passed over")
    require("OpAtomicUMax" in census and "OpAtomicIAdd" in census, "WithCensus: no add and no most")
    task = block(mesh, "void TaskEpilogue(EmitContext& ctx) {")
    epilogue = block(mesh, "void MeshFallbackEpilogue(EmitContext& ctx) {")
    for text, word, where in ((task, "MESH_CENSUS_CAPPED_MESHLETS", "the task"), (task, "MESH_CENSUS_CAPPED_TASKS", "the task"),
                              (task, "MESH_CENSUS_MOST_MESHLETS", "the task"), (task, "MESH_CENSUS_SLOTS_PAST", "the task"),
                              (task, "MESH_CENSUS_TASKS_PAST", "the task"), (epilogue, "MESH_CENSUS_RECORDS_PAST", "the mesh"),
                              (epilogue, "MESH_CENSUS_GROUPS_UNFIT", "the mesh"), (epilogue, "MESH_CENSUS_RECORDS_NEED", "the mesh"),
                              (epilogue, "MESH_CENSUS_MESH_PAST", "the mesh")):
        require(word in text, "%s epilogue does not count %s" % (where, word))
    # (each count only where something is cut)
    require("ctx.OpUGreaterThan(ctx.U1, asked, ctx.Const(cap))" in task, "the task: task_cap's cut not its condition")
    require("ctx.OpUGreaterThanEqual(ctx.U1, slot, ctx.Const(MESH_FALLBACK_CAPACITY))" in task, "the task: the slots' cut not its condition")
    require("ctx.OpUGreaterThanEqual(ctx.U1, first_slot, ctx.Const(MESH_FALLBACK_CAPACITY))" in task,
            "the task: a task wholly past the slots not its condition")
    require("If(ctx, ctx.OpLogicalNot(ctx.U1, fits)" in epilogue, "the mesh: the records' cut not its condition")
    require("ctx.OpLogicalNot(ctx.U1, in_range)" in epilogue, "the mesh: a mesh-only workgroup past the slots not its condition")
    native = task[task.index("const Id one{ctx.Const(1U)};"):]
    require("WithCensus" not in native, "the native task path counts in a census it has not got")

    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    record = block(draw, "bool fallback_record(VkCommandBuffer cmd, Program& p, const DrawArgs& d) {")
    require("const uint64_t census = mesh_census_row(p);" in record and "(uint32_t)census, (uint32_t)(census >> 32)" in record,
            "fallback_record: the census row is not in the header")
    for reason in ("kLostDescriptors", "kLostBuffers", "kLostCompiling", "kLostRefused", "kLostArena", "kLostConverted", "kLostBind"):
        require("mesh_lost(" in record and reason in record, "fallback_record: %s not counted" % reason)
    # (MeshCountDraws: a count draw is drawn, fallback_record_count; what it cannot bind or rewrite is counted, loudly)
    counted = block(draw, "bool fallback_record_count(VkCommandBuffer cmd, Program& p, const DrawArgs& d, FallbackBuffers& f, ")
    for reason in ("kLostRecords", "kLostRewrite", "kLostArena", "kLostRefused", "kLostBind"):
        require(reason in counted, "fallback_record_count: %s not counted" % reason)
    # (MeshProvoking: a rotated draw whose list covers fewer corners than its area holds carries what the list covers in the header's
    # area word, so the epilogue's census counts the corners past it as past the area; the draw is counted at the draw)
    require(draw.count("(uint32_t)census, (uint32_t)(census >> 32), (uint32_t)rot.area,") == 2 and "++provoking_tally.cut;" in draw,
            "a rotated draw's area cut to its list: not in the header's area word, or not counted")
    require("mesh_tally.groups_past++" in record, "fallback_record: a direct mesh-only draw past the slots not counted")
    body = block(draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    require("mesh_count(d);" in body[:body.index("mesh_indirect_convert(cmd, d);")], "draw: the game's mesh draws not counted at its entry")
    require("mesh_in_batch = true;" in body and "mesh_tally.batched++" in body, "draw: a direct task draw's batches counted as the game's")
    require(body.count("mesh_tally.drawn[0]++") == 2 and body.count("mesh_tally.drawn[1]++") == 1,
            "draw: the drawn mesh draws not counted at the three places one is recorded")
    require("mesh_lost(kLostHeld);" in body and "mesh_tally.past_ring++" in body, "draw: the held draws or the ring's cut not counted")
    count = block(draw, "void mesh_count(const DrawArgs& d) {")
    require("if (!d.mesh || mesh_in_batch) return;" in count and "t.kind[d.count_addr ? 2 : d.indirect ? 1 : 0]++;" in count,
            "mesh_count: not by kind, or a batch counted")
    ready = block(draw, "bool mesh_census_ready() {")
    require("create_buffer_cached(" in ready and "VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT" in ready and "std::memset(mapped, 0, bytes);" in ready,
            "the census: not host memory the GPU reaches by address, or not zeroed")
    report = block(draw, "void draw_mesh_report(const char* when, double frames) {")
    require("if (!dev.mesh_fallback && !dev.task_mesh_fallback && !k[0] && !k[1] && !k[2]) return;" in report,
            "draw_mesh_report: printed where no mesh draw was made and the fallback is off")
    require("invalidate_mapped(c.alloc," in report, "draw_mesh_report: the census read without invalidating what the GPU wrote")
    for n in names:
        require("MESH_CENSUS_" + n in report, "draw_mesh_report: census word %s not reported" % n)
    require("kMeshLostNames[r]" in report, "draw_mesh_report: the left-out reasons not named")

    header_h = (VK / "vk_draw.h").read_text(encoding="utf-8")
    require("void draw_mesh_report(const char* when, double frames);" in header_h, "vk_draw.h: draw_mesh_report not declared")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    stats = block(replay, "void log_frame_stats() {")
    require("draw_mesh_report(when, 120.0);" in stats and
            stats.index("draw_count_report(when, 120.0);") < stats.index("draw_mesh_report(when, 120.0);"),
            "vk_replay.cpp: the mesh report is not with the frame statistics after the count draws'")
    print("mesh draw counters and the fallback's census ok")


if __name__ == "__main__":
    main()
