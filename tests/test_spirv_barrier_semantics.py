"""SPIR-V barrier semantics and IR optimization pipeline validity.

Validates that:
1. SPIR-V MemoryBarrier contains no OpenGL-only AtomicCounterMemory and gates WorkgroupMemory by stage.
2. EmitSubgroupBarrier uses Workgroup memory scope with WorkgroupMemory semantics, or Subgroup scope with MaskNone.
3. StorageOffset in GlobalMemoryToStorageBufferPass only aligns low_cbuf when alignment > 1.
4. TranslateProgram executes ConstantPropagationPass after TexturePass/RescalingPass before DeadCodeEliminationPass.
5. ConstantPropagationPass folds shift-by-zero, bitwise identity operations, and x - 0.

python -I -B tests/test_spirv_barrier_semantics.py
"""
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
EDEN = ROOT / "gpu" / "vk" / "eden" / "shader_recompiler"
BARRIERS = EDEN / "backend" / "spirv" / "emit_spirv_barriers.cpp"
STORAGE = EDEN / "ir_opt" / "global_memory_to_storage_buffer_pass.cpp"
CONST_PROP = EDEN / "ir_opt" / "constant_propagation_pass.cpp"
TRANSLATE = EDEN / "frontend" / "maxwell" / "translate_program.cpp"


def main():
    barriers = BARRIERS.read_text(encoding="utf-8")
    if "AtomicCounterMemory" in barriers:
        raise SystemExit("emit_spirv_barriers.cpp: AtomicCounterMemory is invalid in Vulkan SPIR-V")
    mem_barrier = block(barriers, "void MemoryBarrier(")
    if "has_workgroup" not in mem_barrier or "spv::MemorySemanticsMask::WorkgroupMemory" not in mem_barrier:
        raise SystemExit("emit_spirv_barriers.cpp: MemoryBarrier must gate WorkgroupMemory by has_workgroup")
    if "?" not in mem_barrier or mem_barrier.count("spv::MemorySemanticsMask::AcquireRelease") < 2:
        raise SystemExit("emit_spirv_barriers.cpp: MemoryBarrier must conditionally include WorkgroupMemory")
    subgroup = block(barriers, "void EmitSubgroupBarrier(")
    if "spv::Scope::Workgroup : spv::Scope::Subgroup" not in subgroup:
        raise SystemExit("emit_spirv_barriers.cpp: EmitSubgroupBarrier must use Workgroup memory scope when WorkgroupMemory is set")
    if "has_workgroup" not in subgroup:
        raise SystemExit("emit_spirv_barriers.cpp: EmitSubgroupBarrier must gate WorkgroupMemory to workgroup stages")
    if "spv::MemorySemanticsMask::MaskNone" not in subgroup:
        raise SystemExit("emit_spirv_barriers.cpp: EmitSubgroupBarrier must use MaskNone when !has_workgroup (VUID 10870)")

    storage = STORAGE.read_text(encoding="utf-8")
    offset_fn = block(storage, "IR::U32 StorageOffset(")
    if "if (alignment > 1)" not in offset_fn:
        raise SystemExit("global_memory_to_storage_buffer_pass.cpp: StorageOffset must avoid redundant BitwiseAnd when alignment <= 1")

    translate = TRANSLATE.read_text(encoding="utf-8")
    dce_idx = translate.index("Optimization::DeadCodeEliminationPass(program);")
    cprop_before_dce = translate.rfind("Optimization::ConstantPropagationPass(env, program);", 0, dce_idx)
    tex_idx = translate.index("Optimization::TexturePass(env, program, normalized_host_info);")
    if cprop_before_dce < tex_idx:
        raise SystemExit("translate_program.cpp: ConstantPropagationPass must run after TexturePass/RescalingPass before DCE")

    cprop = CONST_PROP.read_text(encoding="utf-8")
    if "ShiftLeftLogical32:" not in cprop or "ShiftRightLogical32:" not in cprop:
        raise SystemExit("constant_propagation_pass.cpp: missing ShiftLeftLogical32 or ShiftRightLogical32 folding")
    if "inst.Arg(1).U32() == 0" not in cprop:
        raise SystemExit("constant_propagation_pass.cpp: missing FoldISub32 x - 0 folding")
    print("SPIR-V barrier semantics and IR optimizations ok")


if __name__ == "__main__":
    main()
