"""Compile and run the mesh fallback's batches' slices (gpu/vk/fallback_overlap.h, RX_VK_FALLBACK_OVERLAP; no game/GPU), and check
the renderer and the shader translator still use them as the header says."""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
SPIRV = "gpu/vk/eden/shader_recompiler/backend/spirv/"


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
            "std::memcpy(data + Shader::Backend::SPIRV::MESH_FALLBACK_FIT_SHIFT_PUSH_OFFSET, &fallback_fit_shift, 4);",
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
    # (the batch leaves out the layouts whose stride is not shifted, and its counters' fills)
    fn = draw[draw.index("uint32_t fallback_overlap_draws() {"):]
    fn = fn[:fn.index("\n}\n")]
    for needle in ("mesh_fallback_layout() != 2", "!Shader::Backend::SPIRV::MeshFallbackCounters()",
                   "!Shader::Backend::SPIRV::mesh_fallback_global_attributes", "!dev.mesh_shader && dev.mesh_fallback"):
        if needle not in fn:
            raise SystemExit("vk_draw.cpp: fallback_overlap_draws no longer checks " + needle)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="fallback-overlap-") as tmp:
        exe = Path(tmp) / "fallback-overlap"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_fallback_overlap.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
