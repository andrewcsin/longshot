"""Compile and run the mesh fallback's batches' slices (gpu/vk/fallback_overlap.h, RX_VK_FALLBACK_OVERLAP; no game/GPU), and check
the renderer and the shader translator still use them as the header says."""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
SPIRV = "gpu/vk/eden/shader_recompiler/backend/spirv/"


def body(src, signature):
    """A function's text, from its signature to its closing brace at the line's start"""
    at = src.index(signature)
    return src[at:src.index("\n}\n", at)]


def check_source():
    """A slice's stride shift reaches every place the stages lay out or read a Soa or Aos record, the host pushes it, and a
    batch's slices are where its stages and its draws look"""
    needles = {
        SPIRV + "emit_spirv.h": ["constexpr u32 MESH_FALLBACK_FIT_SHIFT_PUSH_OFFSET = MESH_FALLBACK_PUSH_OFFSET + 24;",
                                 "constexpr u32 MESH_FALLBACK_PUSH_END = MESH_FALLBACK_PUSH_OFFSET + 32;"],
        SPIRV + "spirv_emit_context.cpp": ["mesh_fallback_fit_shift_member_index = member_index++;",
                                           "MESH_FALLBACK_FIT_SHIFT_PUSH_OFFSET);"],
        SPIRV + "emit_spirv_mesh.cpp": [
            # (the epilogue's Soa lines, the allocator's check, and the generated vertex stage's Soa reads)
            "ctx.OpIMul(ctx.U32[1], word, fit_now)",
            "const Id fit_now{packed ? ctx.Const(fit) : FallbackFitShifted(ctx, fit)};",
            "const Id stride_now{lines ? FallbackFitShifted(ctx, stride) : ctx.Const(stride)};"],
        "gpu/vk/vk_draw.cpp": [
            '#include "fallback_overlap.h"',
            "vkCmdDrawIndirect(cmd, fallback_draw_records, fallback_draw_offset, 1, sizeof(VkDrawIndirectCommand));",
            "c.offset + (VkDeviceSize)Shader::Backend::SPIRV::MESH_FALLBACK_DISPATCH_WORD * 4",
            "fallback_records_address = f->records_address + c.offset;",
            "const uint64_t records_alloc = records + 4096;"],
        "gpu/vk/vk_replay.cpp": ["if (fallback_batch_pending() && !fallback_batch_goes_on(h.op, p + 8, h.size - 8)) fallback_batch_flush(cmd);",
                                 "if (fallback_batch_pending()) fallback_batch_flush(cmd);   // (RX_VK_FALLBACK_OVERLAP: its draws go out in this part)"],
    }
    for path, wanted in needles.items():
        src = (ROOT / path).read_text(encoding="utf-8")
        for needle in wanted:
            if needle not in src:
                raise SystemExit(path + " no longer has: " + needle)
    mesh = (ROOT / (SPIRV + "emit_spirv_mesh.cpp")).read_text(encoding="utf-8")
    # (a Soa line stride left unshifted would write a slice's records into the next one's)
    soa = mesh[mesh.index("void WriteFallbackLines("):]
    soa = soa[:soa.index("\n}\n")]
    if "ctx.Const(fit)" in soa:
        raise SystemExit(SPIRV + "emit_spirv_mesh.cpp: WriteFallbackLines strides a line by the unshifted fit")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    # (the batch leaves out the layouts whose stride is not shifted, its counters' fills, and a GPU where some mesh draws are
    # native, whatever the switch asks: a native draw would go before the batch's)
    fn = body(draw, "bool fallback_overlap_able() {")
    for needle in ("mesh_fallback_layout() != 2", "Shader::Backend::SPIRV::MeshFallbackCounters()",
                   "Shader::Backend::SPIRV::mesh_fallback_global_attributes", "!dev.mesh_shader && dev.mesh_fallback",
                   "all_fallback && !counters"):
        if needle not in fn:
            raise SystemExit("vk_draw.cpp: fallback_overlap_able no longer checks " + needle)
    # (both of a batched draw's stage kinds are pushed its slice's shift: the kept compute's push block, fallback_push_data,
    # set after the shift is, and the graphics draw's, push_constants)
    push = body(draw, "void fallback_push_data(const Program& p, uint32_t first, uint8_t* data) {")
    if "MESH_FALLBACK_FIT_SHIFT_PUSH_OFFSET, &fallback_fit_shift, 4);" not in push:
        raise SystemExit("vk_draw.cpp: fallback_push_data no longer pushes the slice's shift to the kept compute")
    keep = body(draw, "bool fallback_keep(")
    if keep.find("fallback_fit_shift = fallback_slice_shift();") > keep.find("fallback_push_data(p, d.first_task, c.push);"):
        raise SystemExit("vk_draw.cpp: fallback_keep pushes the kept compute's data before its slice's shift is set")
    if "MESH_FALLBACK_FIT_SHIFT_PUSH_OFFSET, &fallback_fit_shift, 4);" not in draw.replace(push, ""):
        raise SystemExit("vk_draw.cpp: the graphics draw's push constants no longer carry the slice's shift")
    # (a batch takes only compute that can wait beside others': no image read, no memory written, and a payload that fits
    # a slot's; a draw taken has its after-draw guards disarmed, as the batch's end draws it again)
    take = body(draw, "BatchTake fallback_batch_take(")
    if "fallback_compute_batchable(p) && fallback_fits_slice(p, d)" not in take:
        raise SystemExit("vk_draw.cpp: fallback_batch_take no longer asks fallback_compute_batchable")
    able = body(draw, "bool fallback_compute_batchable(const Program& p) {")
    for needle in ("texture_descriptors.empty()", "image_descriptors.empty()", "texture_buffer_descriptors.empty()",
                   "image_buffer_descriptors.empty()", "return !writes_memory(p);"):
        if needle not in able:
            raise SystemExit("vk_draw.cpp: fallback_compute_batchable no longer checks " + needle)
    if "fallback_overlap::kSlotTaskGroups" not in body(draw, "bool fallback_fits_slice(") or \
            "fallback_overlap::kSlotTaskGroups * p.fallback_payload_words" not in body(draw, "bool fallback_slot_buffers_of("):
        raise SystemExit("vk_draw.cpp: a slot's payload and the draws a batch takes no longer agree on kSlotTaskGroups")
    if "capture_guard.cmd = rt_guard.cmd = history_guard.cmd = after_guard.cmd = each_guard.cmd = VK_NULL_HANDLE;" not in draw:
        raise SystemExit("vk_draw.cpp: a draw the batch took runs its after-draw guards before it is drawn")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="fallback-overlap-") as tmp:
        exe = Path(tmp) / ("fallback-overlap.exe" if os.name == "nt" else "fallback-overlap")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_fallback_overlap.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
