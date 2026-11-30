"""A compare-exchange loop runs until its exchange succeeds, or after one attempt on a word out of bounds.

Under robust buffer access an exchange on a storage word out of bounds never succeeds (the read gives 0, the write is
dropped), so a loop that only leaves on success spun for ever on such a word: on an Intel Arc B390 that hung the frame
after the intro movie (issue 17), with no device loss. A ceiling of 1024 attempts ended it, but also ended loops on real
words under heavy contention, losing the add, increment or store without a trace. Now a storage buffer's word is checked
against the buffer's bound length (OpArrayLength), and one out of bounds is left alone, as robust access leaves it; a
word in bounds is written until the exchange succeeds, which it does, since every failed attempt is another
invocation's success. A workgroup word is checked against the words the program declares (an access past them is
undefined: robust access does not cover workgroup memory; word 0 is asked in its place, and given back unchanged), and
the global memory fallbacks only reach a word their search found inside a bound buffer (bounded by OpArrayLength) or
that the page table maps.

The check is no branch around the loop: NVIDIA's compiler (617.42) faulted on a compare-exchange loop inside a selection
on the bounds, in both forms tried (an early return, an if-then): 32 of OoT's compute programs, 400 faults a
preparation. The loop keeps the shape it had with the ceiling, the function's whole body, and leaves on success or on a
word out of bounds, after one attempt that asks for no change (the new word is the expected one).
python -I -B tests/test_cas_loop_bounds.py
"""
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SPIRV = ROOT / "gpu" / "vk" / "eden" / "shader_recompiler" / "backend" / "spirv"


def fail(message):
    raise SystemExit("FAIL: " + message)


def before(body, first, second, name):
    if first not in body or second not in body:
        fail("%s: no %r or no %r" % (name, first, second))
    if body.index(first) > body.index(second):
        fail("%s: %r comes after %r" % (name, first, second))


def main():
    source = (SPIRV / "spirv_emit_context.cpp").read_text(encoding="utf-8")
    memory = (SPIRV / "emit_spirv_memory.cpp").read_text(encoding="utf-8")
    for gone in ("CAS_LOOP_MAX_TRIES", "CasLoopDone", "CasTriesVariable", "tries_var"):
        if gone in source or gone in memory:
            fail("%s is still there: a loop that gives up loses its write" % gone)

    # no compare-exchange loop sits in a selection (NVIDIA 617.42 faults on those): the bounds are in the exit condition
    for name, body in (("CasLoop", block(source, "Id CasLoop(EmitContext& ctx")),
                       ("the shared-memory stores", block(source, "const auto make_function{[&](u32 mask, u32 size)")),
                       ("the storage-buffer stores", block(source, "void EmitContext::DefineWriteStorageCasLoopFunction("))):
        if "SelectionMerge(" in body:
            fail("%s: a selection around the loop (NVIDIA's compiler faults on it)" % name)

    # CasLoop: a word bounded (a storage buffer's by its bound length, a workgroup one by the words the program declares,
    # word 0 in its place out of bounds); leaves on success, or after one attempt that asks for no change out of bounds
    cas = block(source, "Id CasLoop(EmitContext& ctx")
    before(cas, "is_shared ? ctx.Const(shared_words) : ctx.OpArrayLength(ctx.U32[1], base, 0U)", "ctx.OpLoopMerge(", "CasLoop")
    before(cas, "ctx.OpULessThan(ctx.U1, index, words)", "ctx.OpLoopMerge(", "CasLoop")
    before(cas, "ctx.OpSelect(ctx.U32[1], in_bounds, index, zero)", "ctx.OpLoopMerge(", "CasLoop")
    if "ctx.OpSelect(ctx.U32[1], in_bounds, new_word, expected)" not in cas:
        fail("CasLoop: a word out of bounds should be asked for no change")
    shared_functions = block(source, "void EmitContext::DefineSharedMemoryFunctions(")
    if "Common::DivCeil(program.shared_memory_size, 4U)" not in shared_functions or \
            shared_functions.count("spv::Scope::Workgroup, shared_words)") != shared_functions.count("CasLoop("):
        fail("a workgroup CasLoop is not given the array's words")
    if "ctx.OpLogicalOr(ctx.U1, success, ctx.OpLogicalNot(ctx.U1, in_bounds))" not in cas:
        fail("CasLoop does not leave on its exchange's success, or out of bounds")
    if "ctx.OpSelect(ctx.U32[1], in_bounds, atomic_res, zero)" not in cas:
        fail("CasLoop: a word out of bounds should give 0, what robust access reads")

    # the shared-memory byte and halfword stores
    shared = block(source, "const auto make_function{[&](u32 mask, u32 size)")
    before(shared, "OpULessThan(U1, word_offset, Const(num_elements))", "OpLoopMerge(", "the shared-memory stores")
    before(shared, "OpSelect(U32[1], in_bounds, word_offset, u32_zero_value)", "OpLoopMerge(", "the shared-memory stores")
    if "OpSelect(U32[1], in_bounds, OpBitFieldInsert(" not in shared:
        fail("the shared-memory stores: a word out of bounds should be asked for no change")
    if "OpBranchConditional(OpLogicalOr(U1, success, OpLogicalNot(U1, in_bounds)), merge_block, loop_header);" not in shared:
        fail("the shared-memory stores do not leave on success, or out of bounds")

    # the storage buffers' byte and halfword stores: told by their caller whether the word is in bounds
    storage = block(source, "void EmitContext::DefineWriteStorageCasLoopFunction(")
    if "TypeFunction(void_id, ptr_type, U32[1], U32[1], U32[1], U1)" not in storage:
        fail("the storage-buffer stores take no in-bounds flag")
    if "OpSelect(U32[1], in_bounds, OpBitFieldInsert(" not in storage:
        fail("the storage-buffer stores: a word out of bounds should be asked for no change")
    if "OpBranchConditional(OpLogicalOr(U1, store_successful, OpLogicalNot(U1, in_bounds)), endloop_label, continue_label);" \
            not in storage:
        fail("the storage-buffer stores do not leave on success, or out of bounds")
    caller = block(memory, "void WriteStorageByCasLoop(")
    before(caller, "ctx.OpArrayLength(ctx.U32[1], ssbo, 0U)", "write_storage_cas_loop_func", "WriteStorageByCasLoop")
    before(caller, "ctx.OpSelect(ctx.U32[1], in_bounds, index, ctx.u32_zero_value)", "write_storage_cas_loop_func",
           "WriteStorageByCasLoop: a word out of bounds replaced by word 0")
    if "bit_count, in_bounds);" not in caller:
        fail("WriteStorageByCasLoop does not pass the in-bounds flag")

    # the global memory fallbacks: their words come from the bounded searches
    globals_ = [block(source, marker) for marker in ("// (longshot) 8- and 16-bit global stores:",
                                                     "// (longshot) RED/ATOM.E.ADD.F32 at an address no buffer")]
    for body in globals_:
        if "OpBranchConditional(success, end_label, continue_label);" not in block(body, "const auto cas_loop{[&](Id pointer)"):
            fail("a global memory fallback does not leave on success")
    define_body = block(source, "const auto define_body{[&](DefPtr ssbo_member")
    if define_body.count("OpArrayLength(") < 3:
        fail("define_body's searches (candidates, buffers, tables) should each bound a word by the bound length")

    # every compare-exchange but ATOMG.CAS's single one is in one of the five loops above
    single = 0
    marker = "// (longshot) ATOMG.CAS's:"
    if marker in source:
        single = block(source[source.index(marker):], "const auto cas{[&](Id pointer)").count("OpAtomicCompareExchange(")
    loops = (cas, shared, storage) + tuple(block(b, "const auto cas_loop{[&](Id pointer)") for b in globals_)
    in_loops = sum(b.count("OpAtomicCompareExchange(") for b in loops)
    if source.count("OpAtomicCompareExchange(") - single != in_loops:
        fail("a compare-exchange outside the loops checked here (%d in the file, %d single, %d in the loops)"
             % (source.count("OpAtomicCompareExchange("), single, in_loops))
    print("compare-exchange loops: until success, one attempt out of bounds, no selection around them ok")


if __name__ == "__main__":
    main()
