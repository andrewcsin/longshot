"""8-bit indices widened by LS on MoltenVK (gpu/vk/widen8.h, gpu/vk/widen8_scan.h, gpu/vk/shaders/widen8.comp; Widen8). No game or
GPU required.

MoltenVK widens every 8-bit indexed draw's indices to 16 bits itself, in a compute encoder that ends the Metal render pass and begins
it again with loads (MVKCmdDraw.mm convertUint8IndexBuffer). On MoltenVK LS widens a pass's 8-bit indices itself before the pass
begins, with MoltenVK's own values, and its draws bind them as 16-bit indices where that is exact. tests/widen8_test.cpp runs
widen8.h, widen8_scan.h and the shader's own code (shaders/widen8_pair.glsl) on the CPU against MoltenVK's widening: every value,
restart, base vertex and first index, direct and indirect draws, the table's rules, buffers updated after the widening, the scan.
Then the shader: its push block is widen8::Push, its SPIR-V header made from it as it is now (when glslangValidator is here). Then
the renderer's source: the fix on MoltenVK's driver only with its switch, the widening between begin_pass's barrier and the pass with
its two barriers, the bind paths, the draws that may write memory, the replay's cursor, the report and the docs.

python -I -B tests/test_widen8.py [--cxx c++]
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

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


def need(text, parts, what):
    for part in parts:
        if part not in text:
            raise SystemExit("%s: %s is gone" % (what, part))


def gate_checks():
    """MoltenVK's driver only, with RX_VK_WIDEN8; push descriptors; the bench's B arm on MoltenVK only"""
    vendor = (VK / "vk_vendor.h").read_text(encoding="utf-8")
    fixes = function(vendor, "inline VendorFixes vendor_fixes(const VendorFacts& f) {")
    if "x.widen8 = f.driver_id == VK_DRIVER_ID_MOLTENVK;" not in fixes or fixes.count("widen8") != 1:
        raise SystemExit("vk_vendor.h: widen8 is not on for MoltenVK's driver alone")
    if 'over("RX_VK_WIDEN8", x.widen8);' not in vendor:
        raise SystemExit("vk_vendor.h: RX_VK_WIDEN8 does not turn widen8 off and on")
    main = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    if main.count("dev.widen8 =") != 1 or "dev.widen8 = dev.fixes.widen8 && dev.push_descriptor;" not in main:
        raise SystemExit("vk_main.cpp: dev.widen8 is not the fix with push descriptors")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    on = function(draw, "bool widen8_on() {")
    need(on, ["dev.push_descriptor", "dev.driver_id == VK_DRIVER_ID_MOLTENVK", "dev.widen8", 'perf_lines::bench_b("widen8")'], "widen8_on")
    for fn in ("void widen8_before_pass(VkCommandBuffer cmd, uint64_t serial) {",
               "const widen8::Range* widen8_range(VkCommandBuffer cmd, const DrawArgs& d, const BufferRef& ib, bool restart) {"):
        if "if (!widen8_on()" not in function(draw, fn):
            raise SystemExit("%s: not behind widen8_on()" % fn.split("(")[0])
    if len(re.findall(r"dev\.widen8\b", draw)) != 2:   # (widen8_on and widen8_report: nowhere else)
        raise SystemExit("vk_draw.cpp: dev.widen8 read outside widen8_on and widen8_report")


def widening_checks(draw):
    """Between begin_pass's pass-start barrier and the pass; a full barrier before, the index barrier after; its own bindings"""
    bp = function(draw, "void begin_pass(VkCommandBuffer cmd, const Targets& at) {")
    call = "widen8_before_pass(cmd, ++w8_serial);"
    if bp.count(call) != 1:
        raise SystemExit("begin_pass: the widening is not made once a new pass")
    before(bp, "pass_start_barrier(cmd);", call, "begin_pass: the widening after the pass-start barrier")
    before(bp, 'full_barrier(cmd, "barrier (after BC slice loads)");', call, "begin_pass: the widening after the BC slice loads")
    before(bp, call, "vkCmdBeginRendering(cmd, &ri);", "begin_pass: the widening before the pass")
    before(bp, "if (same) return;", call, "begin_pass: no widening for a pass already open")
    wb = function(draw, "void widen8_before_pass(VkCommandBuffer cmd, uint64_t serial) {")
    order = ["t.begin(serial, (uint64_t)(uintptr_t)cmd);", "if (!widen8_on() || cmd != rec_cmd || !cur) return;",
             "replay_cursor(&end);", "widen8::scan(at, end, widen8::kMostRanges, wants);",
             "gpu_buffer_bind_imported(w.ibuf, w.indirect ? 1 : w.count, &to_end);", "seg_arena_take(widen8::dst_bytes(n), align)",
             "if (!n_jobs) return;", 'full_barrier(cmd, "barrier (before a pass\'s 8-bit indices are widened)");',
             "vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, wp.pipe);", "vkCmdPushDescriptorSetKHR(", "vkCmdDispatch(",
             "descriptors_disturbed();", "vkCmdPipelineBarrier2(cmd, &dep);"]
    for a, b in zip(order, order[1:]):
        before(wb, a, b, "widen8_before_pass")
    need(wb, ["const uint64_t n = w.indirect ? to_end : w.count;", "w.indirect ? widen8::kMostIndirect : widen8::kMostDirect",
              "if (t.has(w)) continue;", "b.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;",
              "b.dstStageMask = VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;", "b.dstAccessMask = VK_ACCESS_2_INDEX_READ_BIT;",
              "const widen8::Push pc{(uint32_t)(j.src.offset - sw.offset), (uint32_t)j.n, 1u, 0u};",
              "sw.range = (sw.range + 3) & ~3ull;", "dev.props.limits.minStorageBufferOffsetAlignment"], "widen8_before_pass")
    if re.search(r"\bgpu_buffer_bind\(", wb):
        raise SystemExit("widen8_before_pass: a binding that may import or sync, ahead of the draws' admission")
    mem = (VK / "vk_memory.cpp").read_text(encoding="utf-8")
    bi = function(mem, "BufferRef gpu_buffer_bind_imported(uint64_t gpu, uint64_t size, uint64_t* to_end) {")
    for bad in ("pool_of(", "pool_lookup(", "import_for(", "mirror_sync(", "mirror_make("):
        if bad in bi:
            raise SystemExit("gpu_buffer_bind_imported: %s may import, make or sync" % bad)
    need(bi, ["imported.upper_bound(gpu)", "size > p.hi - gpu", "mirror_on() && mirror_upload && p.mstate != Pool::MIRROR_REFUSED",
              "alias_dirty = true;", "p.last_value = mem_rec_value", "*to_end = p.hi - gpu;", "return {p.buffer, gpu - p.lo, size, 0};",
              "gpu >= (1ull << 40)", "par_active"], "gpu_buffer_bind_imported")
    if "BufferRef gpu_buffer_bind_imported(uint64_t gpu, uint64_t size, uint64_t* to_end);" not in \
            (VK / "vk_internal.h").read_text(encoding="utf-8"):
        raise SystemExit("vk_internal.h: gpu_buffer_bind_imported is not declared")


def bind_checks(draw):
    """The two 8-bit binds: the range where Table::find gives one, else the 8-bit bind as before; the draws that may write memory"""
    d = function(draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    use = "const widen8::Range* w8 = d.itype == 0 && !seg_ib ? widen8_range(cmd, d, ib, last_dyn.restart) : nullptr;"
    bind16 = "if (w8) bind_index(cmd, (VkBuffer)(uintptr_t)w8->dst_buffer, w8->dst_offset, VK_INDEX_TYPE_UINT16);"
    if d.count(use) != 2 or d.count(bind16) != 2:
        raise SystemExit("draw: the direct and indirect 8-bit binds do not both ask widen8_range")
    if "else bind_index(cmd, ib.buffer, ib.offset, itype);" not in d or \
            "else bind_index(cmd, ib.buffer, ib.offset, itype, index8_bind_size(dev.index8_size, d));" not in d:
        raise SystemExit("draw: a draw without a range no longer binds its 8-bit indices as before")
    ind = d[d.index("if (d.indirect) {\n        // (longshot) the records the draw reads"):d.index("} else if (pv.made) {")]
    before(ind, "gpu_buffer_bind(d.ibuf, 4, false);", use, "draw: the indirect range asked for with the draw's own binding")
    direct = d[d.index("} else if (d.indexed) {\n        const uint32_t unit"):]
    before(direct, "gpu_buffer_bind(d.ibuf, index_bytes(d), false);", use, "draw: the direct range asked for with the draw's own binding")
    before(d, "dynamic_state(cmd, s, at, topo, d.mesh && !p.fallback);", use, "draw: restart's state set before the range is asked for")
    before(d, "begin_pass(cmd, at);", "widen8_drawn(cmd, p);", "draw: a draw's memory writes noted after its pass begins")
    before(d, "widen8_drawn(cmd, p);", "if (d.mesh) {", "draw: every draw's memory writes noted, mesh and quad draws too")
    before(d, "widen8_drawn(cmd, p);", "if (d.prim == NVN_DRAW_PRIMITIVE_QUADS) {   // (quads", "draw: quad draws' writes noted")
    dr = function(draw, "void widen8_drawn(VkCommandBuffer cmd, const Program& p) {")
    need(dr, ["w8_drawn16 = false;", "t.live(w8_serial, (uint64_t)(uintptr_t)cmd)", "t.drawn(writes_memory(p));"], "widen8_drawn")
    rg = function(draw, "const widen8::Range* widen8_range(VkCommandBuffer cmd, const DrawArgs& d, const BufferRef& ib, bool restart) {")
    need(rg, ["pass().open ? t.find(w8_serial, c, d.ibuf, indirect ? 0 : (uint64_t)d.count, indirect,",
              "(uint64_t)(uintptr_t)ib.buffer, ib.offset)", "widen8::usable(dev.provoking_vertex, restart)", "w8_drawn16 = true;"],
         "widen8_range")
    perf = function(draw, "static void perf_drawn(VkCommandBuffer cmd, const Program& p, const DrawArgs& d, VkPrimitiveTopology topo,")
    if "f.index8 = d.indexed && d.itype == 0 && d.prim != NVN_DRAW_PRIMITIVE_QUADS && !w8_drawn16;" not in perf:
        raise SystemExit("perf_drawn: PerfInstr's L3 counts a draw bound with widened indices as one MoltenVK splits for")
    rep = function(draw, "void draw_index8_report(const char* when) {")
    if "widen8_report(when);" not in rep:
        raise SystemExit("draw_index8_report: the widening is not reported with the frame statistics")
    wr = function(draw, "void widen8_report(const char* when) {")
    if "if (!dev.widen8 && !t.passes.load()) return;" not in wr:
        raise SystemExit("widen8_report: it prints where the widening was never on")


def replay_checks():
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    rp = function(replay, "void replay(VkCommandBuffer& cmd, NvnState& s, const uint8_t* p, const uint8_t* end = nullptr) {")
    need(rp, ["~CursorKeep() { replay_at = at, replay_end = end; }", "replay_end = end;"], "replay")
    before(rp, "if (p == end) return;", "replay_at = p;", "replay: the cursor set at each op")
    before(rp, "replay_at = p;", "switch (h.op) {", "replay: the cursor set before the op is replayed")
    if "replay_work_left" in replay or replay.count('perf_lines::bench_b("chunk")') != 1:
        raise SystemExit("vk_replay.cpp: the part size's B arm read outside maybe_split")
    internal = (VK / "vk_internal.h").read_text(encoding="utf-8")
    need(internal, ["const uint8_t* replay_cursor(const uint8_t** end);"], "vk_internal.h")


def shader_checks():
    shader = (VK / "shaders" / "widen8.comp").read_text(encoding="utf-8")
    header = (VK / "widen8.h").read_text(encoding="utf-8")
    block = shader[shader.index("uniform P {"):shader.index("} pc;")]
    fields = [f.strip() for f in block[block.index("{") + 1:].replace("uint", "", 1).strip().rstrip(";").split(",")]
    push = header[header.index("struct Push {"):header.index("};", header.index("struct Push {"))]
    members = re.findall(r"^\s*uint32_t (\w+);", push, re.M)
    if fields != members:
        raise SystemExit("widen8.comp's push constants %s are not widen8::Push's %s" % (fields, members))
    if '#include "widen8_pair.glsl"' not in shader or "layout(local_size_x = 64) in;" not in shader or \
            "constexpr uint32_t kGroup = 64;" not in header or "widen8_pair(gl_GlobalInvocationID.x);" not in shader:
        raise SystemExit("widen8.comp does not run widen8_pair.glsl, the code the CPU test runs, in groups of kGroup")


def docs_checks():
    docs = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    if "| `RX_VK_WIDEN8=0` or `1` |" not in docs or "`widen8` as `RX_VK_WIDEN8=1`" not in docs:
        raise SystemExit("docs/development.md: RX_VK_WIDEN8 or the bench's widen8 arm is not described")


def spirv_words(text):
    return re.findall(r"0x[0-9a-fA-F]{8}", text[text.index("{"):])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    gate_checks()
    widening_checks(draw)
    bind_checks(draw)
    replay_checks()
    shader_checks()
    docs_checks()
    with tempfile.TemporaryDirectory(prefix="widen8-") as tmp:
        glslang = shutil.which("glslangValidator")
        if glslang:
            out = Path(tmp) / "widen8_comp_spv.h"
            subprocess.run([glslang, "-V", "--target-env", "vulkan1.3", "--vn", "WIDEN8_COMP_SPV", "-o", str(out),
                            str(VK / "shaders" / "widen8.comp")], check=True, capture_output=True)
            if spirv_words(out.read_text()) != spirv_words((VK / "shaders" / out.name).read_text()):
                raise SystemExit("shaders/widen8_comp_spv.h is not made from widen8.comp as it is now (glslangValidator -V "
                                 "--target-env vulkan1.3 --vn WIDEN8_COMP_SPV -o widen8_comp_spv.h widen8.comp)")
        else:
            print("glslangValidator not found: the SPIR-V header not checked")
        exe = Path(tmp) / "widen8"
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "widen8_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("widen8: source checks passed")


if __name__ == "__main__":
    main()
