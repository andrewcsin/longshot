"""ConstantPropagationPass bitwise and shift shortcuts must preserve associated pseudo-operations.

When an instruction has an associated pseudo-operation (e.g. GetZeroFromOp or GetSignFromOp from LOP.CC),
folding the instruction away with ReplaceUsesWith leaves the pseudo-operation orphaned. This cuts the
BitwiseAnd32, BitwiseOr32, BitwiseXor32, and shift cases from constant_propagation_pass.cpp and verifies
that shortcuts fold when HasAssociatedPseudoOperation() is false and refuse to fold when it is true.

python -I -B tests/test_constant_prop_pseudo_ops.py --cxx g++
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
CONST_PROP = ROOT / "gpu" / "vk" / "eden" / "shader_recompiler" / "ir_opt" / "constant_propagation_pass.cpp"

HEAD = r"""
#include <cstdint>
#include <cstdio>

using u32 = uint32_t;
using s32 = int32_t;

namespace IR {
enum class Opcode {
    ShiftLeftLogical32,
    ShiftRightLogical32,
    ShiftRightArithmetic32,
    BitwiseAnd32,
    BitwiseOr32,
    BitwiseXor32,
};

struct Value {
    bool is_imm = false;
    u32 imm = 0;
    int sym = 0;

    Value() = default;
    explicit Value(u32 v) : is_imm(true), imm(v), sym(-1) {}
    static Value Sym(int id) {
        Value v;
        v.is_imm = false;
        v.sym = id;
        return v;
    }
    bool IsImmediate() const { return is_imm; }
    u32 U32() const { return imm; }
    bool operator==(const Value& o) const {
        return is_imm == o.is_imm && (is_imm ? imm == o.imm : sym == o.sym);
    }
};

struct Inst {
    Opcode op;
    Value args[2];
    bool has_pseudo = false;
    bool replaced = false;
    Value replacement{};

    Opcode GetOpcode() const { return op; }
    const Value& Arg(size_t i) const { return args[i]; }
    bool HasAssociatedPseudoOperation() const { return has_pseudo; }
    void ReplaceUsesWith(const Value& v) {
        replaced = true;
        replacement = v;
    }
};
} // namespace IR

template <typename Func>
bool FoldWhenAllImmediates(IR::Inst&, Func&&) {
    return false;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    src = CONST_PROP.read_text(encoding="utf-8")
    cases_cpp = "\n".join(
        block(src, f"case IR::Opcode::{op}:")
        for op in (
            "ShiftLeftLogical32",
            "ShiftRightLogical32",
            "ShiftRightArithmetic32",
            "BitwiseAnd32",
            "BitwiseOr32",
            "BitwiseXor32",
        )
    )

    body = (
        HEAD
        + "\nvoid RunCases(IR::Inst& inst) {\n    switch (inst.GetOpcode()) {\n"
        + cases_cpp
        + "\n    default: return;\n    }\n}\n"
        + r"""
static int check(IR::Opcode op, IR::Value a, IR::Value b, bool pseudo, bool expect_fold, IR::Value expect_val, const char* name) {
    IR::Inst inst{op, {a, b}, pseudo};
    RunCases(inst);
    if (inst.replaced != expect_fold) {
        std::printf("FAIL %s: replaced=%d expected=%d\n", name, (int)inst.replaced, (int)expect_fold);
        return 1;
    }
    if (expect_fold && !(inst.replacement == expect_val)) {
        std::printf("FAIL %s: wrong replacement value\n", name);
        return 1;
    }
    return 0;
}

int main() {
    const IR::Value x = IR::Value::Sym(1);
    const IR::Value z{0U};
    const IR::Value all_ones{0xFFFFFFFFU};
    int err = 0;
    err |= check(IR::Opcode::BitwiseAnd32, x, z, false, true, z, "and_zero_fold");
    err |= check(IR::Opcode::BitwiseAnd32, x, z, true, false, z, "and_zero_pseudo");
    err |= check(IR::Opcode::BitwiseAnd32, x, all_ones, false, true, x, "and_ones_fold");
    err |= check(IR::Opcode::BitwiseAnd32, x, all_ones, true, false, x, "and_ones_pseudo");
    err |= check(IR::Opcode::BitwiseOr32, x, z, false, true, x, "or_zero_fold");
    err |= check(IR::Opcode::BitwiseOr32, x, z, true, false, x, "or_zero_pseudo");
    err |= check(IR::Opcode::BitwiseOr32, x, all_ones, false, true, all_ones, "or_ones_fold");
    err |= check(IR::Opcode::BitwiseOr32, x, all_ones, true, false, all_ones, "or_ones_pseudo");
    err |= check(IR::Opcode::BitwiseXor32, x, z, false, true, x, "xor_zero_fold");
    err |= check(IR::Opcode::BitwiseXor32, x, z, true, false, x, "xor_zero_pseudo");
    err |= check(IR::Opcode::BitwiseXor32, x, x, false, true, z, "xor_self_fold");
    err |= check(IR::Opcode::BitwiseXor32, x, x, true, false, z, "xor_self_pseudo");
    err |= check(IR::Opcode::ShiftLeftLogical32, x, z, false, true, x, "shl_zero_fold");
    err |= check(IR::Opcode::ShiftLeftLogical32, x, z, true, false, x, "shl_zero_pseudo");
    err |= check(IR::Opcode::ShiftRightLogical32, x, z, false, true, x, "shr_zero_fold");
    err |= check(IR::Opcode::ShiftRightLogical32, x, z, true, false, x, "shr_zero_pseudo");
    err |= check(IR::Opcode::ShiftRightArithmetic32, x, z, false, true, x, "sar_zero_fold");
    err |= check(IR::Opcode::ShiftRightArithmetic32, x, z, true, false, x, "sar_zero_pseudo");
    if (!err) std::puts("constant propagation pseudo-op guard ok");
    return err;
}
"""
    )

    with tempfile.TemporaryDirectory(prefix="cprop-pseudo-") as folder:
        folder = Path(folder)
        cpp = folder / "t.cpp"
        exe = folder / "t.exe"
        cpp.write_text(body, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", str(cpp), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
        if run.returncode:
            raise SystemExit(run.stdout.strip() or "constant propagation pseudo-op check failed")
        print(run.stdout.strip())


if __name__ == "__main__":
    main()
