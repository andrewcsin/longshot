"""A float add to a storage buffer whose result is unused (the game's RED.ADD.F32) is summed per subgroup before its
compare-exchange loop, where the GPU has no float atomic add of its own (Longshot issue 343).

OoT's compute program 499dbfd0721d2858 adds the sky's light into a few words of a storage buffer from every invocation.
Without the GPU's own float add (VK_EXT_shader_atomic_float, vk_main.cpp native_fadd_wanted) each add was its own
compare-exchange loop (CasLoop), and each attempt that fails does so because another adder's succeeded: the attempts grow
with the square of the adders. On an Arc B580 with Intel's driver 101.9150 the dispatch outlasted the driver's timeout,
and the GPU was lost right after the opening movie, every time; adders past CAS_LOOP_MAX_TRIES lost their adds (the
exposure's white haze on Panther Lake and Lunar Lake). Now the invocations of a subgroup that add to one word sum their
values (OpGroupNonUniformFAdd Reduce) and the lowest of them (OpGroupNonUniformElect) runs the loop once with the sum
(SubgroupCasLoop), so a word sees one adder per subgroup.

The back end's CAS helpers (CasFunction to the end of the loops, spirv_emit_context.cpp), DefineStorageBuffers' float add
blocks and EmitStorageAtomicAddF32 with its helpers (emit_spirv_atomic.cpp) are cut out into a Sirit fixture: a compute
shader that adds 1.0 to a word. Each module must pass spirv-val. With the result unused, in a compute stage, on a GPU
whose compute subgroups elect, broadcast and add floats (the profile's support_subgroup_float_add, make_profile): the
entry point calls a function that elects one invocation per word and sums the subgroup's values, and only it calls the
loop, which keeps its one compare-exchange. With the result read (ATOM), without those subgroup operations, or in a
fragment stage (whose helper invocations would add their values too): the plain loop and no subgroup operation. On main
the RED is the plain loop: it fails there. Nothing runs on a GPU: the sum's order, the passes over the subgroup's words
and the time a dispatch takes are the driver's.

    python -I -B tests/test_float_add_subgroup.py --headers <SPIRV-Headers/include> [--cxx g++] [--spirv-val spirv-val]
"""
import argparse
from pathlib import Path
import struct
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{spirv_headers}", "--spirv-val", "{spirv_val}"]
# (spirv-val: SPIRV-Tools comes with the Linux runner's packages, not on Windows)
RUN_ALL_SKIP = {"windows": "needs spirv-val: checked on Linux"}

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SPIRV = VK / "eden" / "shader_recompiler" / "backend" / "spirv"


def block(text, marker, start=0):
    at = text.index(marker, start)
    end = text.index("{", at) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[at:end]


def between(text, start, end, what):
    if start not in text or end not in text[text.index(start):]:
        raise SystemExit("FAIL: %s: no '%s' ... '%s'" % (what, start, end))
    at = text.index(start)
    return text[at:text.index(end, at)]


def cut(text, marker, what):
    if marker not in text:
        raise SystemExit("FAIL: %s: no '%s'" % (what, marker))
    return block(text, marker)


FIXTURE = r"""
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <utility>
#include <vector>
#include <sirit/sirit.h>
#include "shader_recompiler/profile.h"
#include "shader_recompiler/stage.h"
using Sirit::Id;
using Shader::Stage;
struct NotImplementedException : std::runtime_error {
    template <typename... A> explicit NotImplementedException(const char* what, A&&...) : std::runtime_error(what) {}
};
static bool g_result_read = false;   // (the add's result read: ATOM; not read: RED)
namespace IR {
struct Value {   // (immediate binding and offset only: what the fixture's one add uses)
    u32 value;
    bool IsImmediate() const { return true; }
    u32 U32() const { return value; }
};
struct Inst {
    bool HasUses() const { return g_result_read; }
};
}
enum class Operation { Increment, Decrement, FPAdd, FPMin, FPMax };
struct StorageTypeDefinition { Id array{}; Id element{}; };
struct StorageTypes { StorageTypeDefinition U32, F32; };
struct StorageDefinitions { Id U32{}; Id F32{}; };
struct Info { bool uses_atomic_f32_add{}; };
struct EmitContext : Sirit::Module {
    using Sirit::Module::Module;
    Shader::Profile profile{};
    Stage stage{Stage::Compute};
    bool mesh_fallback{};
    Id U1{};
    std::array<Id, 5> U32{}, F32{};
    Id u32_zero_value{};
    bool uses_explicit_workgroup_layout{};
    Id shared_memory_u32{};
    StorageTypes storage_types{};
    std::array<StorageDefinitions, 1> ssbos{};
    Id f32_add_cas{};
    Id f32_red_cas{};
    bool native_f32_add{};
    Id Const(u32 value) { return Constant(U32[1], value); }
    Id Def(const IR::Value&) { return u32_zero_value; }
    void define_storage_buffers(const Info& info);
};
@@CAS@@
void EmitContext::define_storage_buffers(const Info& info) {
@@DECIDE@@
@@ADDS@@
}
@@ATOMIC@@
int main(int argc, char** argv) {
    // (argv: the output, the stage (compute or fragment), the subgroup's float sums (1 or 0), the result read (1 or 0))
    if (argc < 5) return 2;
    EmitContext ctx{0x00010600};
    ctx.stage = std::strcmp(argv[2], "fragment") ? Stage::Compute : Stage::Fragment;
    ctx.profile.support_descriptor_aliasing = true;
    ctx.profile.supported_subgroup_stages = 0x7F;
    @@SUMS@@
    g_result_read = argv[4][0] == '1';
    ctx.AddCapability(spv::Capability::Shader);
    ctx.AddCapability(spv::Capability::VariablePointersStorageBuffer);   // (as DefineStorageBuffers for a program with a float add)
    ctx.AddExtension("SPV_KHR_storage_buffer_storage_class");
    ctx.SetMemoryModel(spv::AddressingModel::Logical, spv::MemoryModel::GLSL450);
    const Id void_t{ctx.TypeVoid()};
    ctx.U1 = ctx.TypeBool();
    ctx.U32[1] = ctx.TypeInt(32, false);
    ctx.F32[1] = ctx.TypeFloat(32);
    ctx.F32[2] = ctx.TypeVector(ctx.F32[1], 2);
    ctx.u32_zero_value = ctx.Constant(ctx.U32[1], 0u);
    std::vector<Id> interfaces;
    {   // (the u32 view, as DefineSsbos)
        const Id array{ctx.TypeRuntimeArray(ctx.U32[1])};
        ctx.Decorate(array, spv::Decoration::ArrayStride, 4U);
        const Id block{ctx.TypeStruct(array)};
        ctx.Decorate(block, spv::Decoration::Block);
        ctx.MemberDecorate(block, 0, spv::Decoration::Offset, 0U);
        ctx.storage_types.U32.array = ctx.TypePointer(spv::StorageClass::StorageBuffer, block);
        ctx.storage_types.U32.element = ctx.TypePointer(spv::StorageClass::StorageBuffer, ctx.U32[1]);
        const Id var{ctx.AddGlobalVariable(ctx.storage_types.U32.array, spv::StorageClass::StorageBuffer)};
        ctx.Decorate(var, spv::Decoration::Binding, 0U);
        ctx.Decorate(var, spv::Decoration::DescriptorSet, 0U);
        ctx.ssbos[0].U32 = var;
        interfaces.push_back(var);
    }
    Info info{true};
    ctx.define_storage_buffers(info);
    const Id main_id{ctx.OpFunction(void_t, spv::FunctionControlMask::MaskNone, ctx.TypeFunction(void_t))};
    ctx.AddLabel();
    IR::Inst add{};
    Shader::Backend::SPIRV::EmitStorageAtomicAddF32(ctx, @@INST@@IR::Value{0}, IR::Value{8}, ctx.Constant(ctx.F32[1], 1.0f));
    ctx.OpReturn();
    ctx.OpFunctionEnd();
    (void)add;
    // (a compute module whatever the stage the decision was told: the module is only for spirv-val)
    ctx.AddEntryPoint(spv::ExecutionModel::GLCompute, main_id, "main", interfaces);
    ctx.AddExecutionMode(main_id, spv::ExecutionMode::LocalSize, 64u, 1u, 1u);
    const std::vector<u32> code{ctx.Assemble()};
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) return 3;
    std::fwrite(code.data(), 4, code.size(), f);
    std::fclose(f);
    return 0;
}
"""

OP_CAPABILITY, OP_ENTRY_POINT, OP_FUNCTION, OP_FUNCTION_END, OP_FUNCTION_CALL = 17, 15, 54, 56, 57
OP_ATOMIC_COMPARE_EXCHANGE, OP_ELECT, OP_BROADCAST_FIRST, OP_GROUP_FADD = 230, 333, 338, 350
CAP_GROUP_NON_UNIFORM, CAP_ARITHMETIC, CAP_BALLOT = 61, 63, 64
GROUP_REDUCE = 0
GROUP_OPS = (OP_ELECT, OP_BROADCAST_FIRST, OP_GROUP_FADD)


def instructions(words):
    i = 5
    while i < len(words):
        n = words[i] >> 16
        yield words[i] & 0xFFFF, words[i + 1:i + n]
        i += n


def functions(ops):
    """Each function's id, the ops in it and the functions it calls; and the entry point's id."""
    funcs, current, entry = {}, None, None
    for op, operands in ops:
        if op == OP_ENTRY_POINT:
            entry = operands[1]
        elif op == OP_FUNCTION:
            current = operands[1]
            funcs[current] = {"ops": [], "calls": []}
        elif op == OP_FUNCTION_END:
            current = None
        elif current is not None:
            funcs[current]["ops"].append((op, operands))
            if op == OP_FUNCTION_CALL:
                funcs[current]["calls"].append(operands[2])
    return funcs, entry


def check(name, ops, summed):
    funcs, entry = functions(ops)
    caps = {operands[0] for op, operands in ops if op == OP_CAPABILITY}
    count = {op: sum(o == op for o, _ in ops) for op in GROUP_OPS + (OP_ATOMIC_COMPARE_EXCHANGE,)}
    if count[OP_ATOMIC_COMPARE_EXCHANGE] != 1:
        raise SystemExit("FAIL: %s: %d compare-exchanges (want the loop's one)" % (name, count[OP_ATOMIC_COMPARE_EXCHANGE]))
    loop = [f for f, body in funcs.items() if any(op == OP_ATOMIC_COMPARE_EXCHANGE for op, _ in body["ops"])][0]
    if not summed:
        if any(count[op] for op in GROUP_OPS) or caps & {CAP_GROUP_NON_UNIFORM, CAP_ARITHMETIC, CAP_BALLOT}:
            raise SystemExit("FAIL: %s: subgroup operations where the add must be the plain loop" % name)
        if loop not in funcs[entry]["calls"]:
            raise SystemExit("FAIL: %s: the entry point does not call the loop" % name)
        return "the plain loop"
    if count[OP_GROUP_FADD] != 1 or count[OP_ELECT] != 1 or count[OP_BROADCAST_FIRST] != 1:
        raise SystemExit("FAIL: %s: %d OpGroupNonUniformFAdd, %d OpGroupNonUniformElect, %d OpGroupNonUniformBroadcastFirst "
                         "(want one each): a RED's float add is a compare-exchange loop per invocation, not one per word per "
                         "subgroup" % (name, count[OP_GROUP_FADD], count[OP_ELECT], count[OP_BROADCAST_FIRST]))
    fadd = [operands for op, operands in ops if op == OP_GROUP_FADD][0]
    if fadd[3] != GROUP_REDUCE:   # (result type, result, scope, group operation, value)
        raise SystemExit("FAIL: %s: the subgroup's float add is not a Reduce (operation %d)" % (name, fadd[3]))
    if not {CAP_GROUP_NON_UNIFORM, CAP_ARITHMETIC, CAP_BALLOT} <= caps:
        raise SystemExit("FAIL: %s: the subgroup operations' capabilities are not declared" % name)
    summer = [f for f, body in funcs.items() if any(op == OP_GROUP_FADD for op, _ in body["ops"])][0]
    if summer == loop or funcs[entry]["calls"] != [summer] or funcs[summer]["calls"] != [loop]:
        raise SystemExit("FAIL: %s: the entry point does not add through the subgroup's sum, or the sum does not call the "
                         "loop (entry calls %s, the sum calls %s)" % (name, funcs[entry]["calls"], funcs[summer]["calls"]))
    body = funcs[summer]["ops"]
    elect = [i for i, (op, _) in enumerate(body) if op == OP_ELECT][0]
    call = [i for i, (op, _) in enumerate(body) if op == OP_FUNCTION_CALL][0]
    if not elect < call:
        raise SystemExit("FAIL: %s: the loop is called before one invocation is elected" % name)
    return "summed per subgroup, the loop called by the elected invocation"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--headers", type=Path, required=True)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--spirv-val", default="spirv-val")
    args = parser.parse_args()
    context = (SPIRV / "spirv_emit_context.cpp").read_text(encoding="utf-8")
    atomic = (SPIRV / "emit_spirv_atomic.cpp").read_text(encoding="utf-8")
    profile = (VK / "eden" / "shader_recompiler" / "profile.h").read_text(encoding="utf-8")
    # (the CAS helpers, CasFunction to the descriptors' names, in the source's order; on main without SubgroupCasLoop)
    cas = between(context, "Id CasFunction(EmitContext& ctx, Operation operation, Id value_type)",
                  "template <typename Desc>\nstd::string NameOf", "spirv_emit_context.cpp")
    storage = cut(context, "void EmitContext::DefineStorageBuffers(", "spirv_emit_context.cpp")
    decide = storage[storage.index("    native_f32_add = "):storage.index("if (info.storage_buffers_descriptors.empty())")]
    adds = between(storage, "    if (info.uses_atomic_f32_add && !native_f32_add) {", "    if (info.uses_atomic_f16x2_add) {",
                   "DefineStorageBuffers")
    emit = cut(atomic, "Id EmitStorageAtomicAddF32(EmitContext& ctx", "emit_spirv_atomic.cpp")
    helpers = "\n".join(cut(atomic, marker, "emit_spirv_atomic.cpp") for marker in (
        "Id StorageIndex(EmitContext& ctx", "Id StoragePointer(EmitContext& ctx", "std::pair<Id, Id> AtomicArgs(EmitContext& ctx"))
    helpers = "namespace Shader::Backend::SPIRV {\n" + helpers + "\n" + emit + "\n}\n"
    # (main: the add was not told its instruction, and the profile had no subgroup float sums)
    takes_inst = "IR::Inst* inst" in emit[:emit.index("{")]
    sums = ("ctx.profile.support_subgroup_float_add = argv[3][0] == '1';" if "bool support_subgroup_float_add" in profile
            else "(void)argv[3];")
    fixture = (FIXTURE.replace("@@CAS@@", "namespace {\n" + cas + "\n}\n").replace("@@DECIDE@@", decide)
               .replace("@@ADDS@@", adds).replace("@@ATOMIC@@", helpers).replace("@@SUMS@@", sums)
               .replace("@@INST@@", "&add, " if takes_inst else ""))
    sirit = VK / "sirit"
    with tempfile.TemporaryDirectory(prefix="float-add-subgroup-") as tmp:
        tmp = Path(tmp)
        cpp, exe = tmp / "fixture.cpp", tmp / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        r = subprocess.run([args.cxx, "-std=c++20", "-O1", "-I" + str(sirit / "include"), "-I" + str(sirit / "src"),
                            "-I" + str(args.headers), "-I" + str(VK / "eden"), "-I" + str(VK / "compat"), str(cpp),
                            *map(str, sorted((sirit / "src").rglob("*.cpp"))), "-o", str(exe)],
                           capture_output=True, text=True, timeout=600)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture did not build")
        # (name, stage, the GPU's subgroup float sums, the result read, summed per subgroup)
        for name, stage, sums_on, read, summed in (("RED", "compute", "1", "0", True),
                                                   ("ATOM", "compute", "1", "1", False),
                                                   ("RED, no subgroup float sums", "compute", "0", "0", False),
                                                   ("RED in a fragment stage", "fragment", "1", "0", False)):
            spv = tmp / ("%s.spv" % "".join(c if c.isalnum() else "_" for c in name))
            r = subprocess.run([str(exe), str(spv), stage, sums_on, read], capture_output=True, text=True, timeout=30)
            if r.returncode:
                print(r.stdout + r.stderr)
                raise SystemExit("FAIL: %s: the fixture stopped" % name)
            data = spv.read_bytes()
            ops = list(instructions(list(struct.unpack("<%dI" % (len(data) // 4), data))))
            what = check(name, ops, summed)
            r = subprocess.run([args.spirv_val, "--target-env", "vulkan1.3", str(spv)], capture_output=True, text=True,
                               timeout=60)
            if r.returncode:
                print(r.stdout + r.stderr)
                raise SystemExit("FAIL: %s: spirv-val" % name)
            print("%s: %s, spirv-val ok" % (name, what))
    print("PASS: a RED's float add is summed per subgroup before its loop; ATOM's, and without the subgroup's float sums "
          "or in a fragment stage, the plain loop")


if __name__ == "__main__":
    main()
