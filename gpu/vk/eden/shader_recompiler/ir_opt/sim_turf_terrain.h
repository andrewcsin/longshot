// SPDX-License-Identifier: GPL-3.0-or-later
// Included inside sim_turf_detail. Keep native blade decoding centered on the actor.

inline bool TurfWord(IR::Value value, u32 offset) {
    value = value.Resolve();
    if (value.IsImmediate()) return false;
    const auto* inst = value.InstRecursive();
    return inst->GetOpcode() == IR::Opcode::GetCbufF32 &&
           inst->Arg(0).IsImmediate() && inst->Arg(0).U32() == 3 &&
           inst->Arg(1).IsImmediate() && inst->Arg(1).U32() == offset;
}

inline bool IsTurfPlaneWord(IR::Value value) {
    for (u32 offset = 1216; offset <= 1244; offset += 4)
        if (TurfWord(value, offset)) return true;
    for (u32 offset = 1280; offset <= 1308; offset += 4)
        if (TurfWord(value, offset)) return true;
    return false;
}

inline bool TurfPlane(IR::Value value, int depth, std::vector<const IR::Inst*>& seen) {
    value = value.Resolve();
    if (value.IsImmediate() || depth == 0) return false;
    const auto* inst = value.InstRecursive();
    if (inst->GetOpcode() == IR::Opcode::GetCbufF32) return IsTurfPlaneWord(value);
    switch (inst->GetOpcode()) {
    case IR::Opcode::FPAdd32:
    case IR::Opcode::FPMul32:
    case IR::Opcode::FPFma32:
    case IR::Opcode::BitCastU32F32:
    case IR::Opcode::BitCastF32U32:
    case IR::Opcode::Phi: break;
    default: return false;
    }
    if (std::find(seen.begin(), seen.end(), inst) != seen.end()) return false;
    seen.push_back(inst);
    for (size_t i = 0; i < inst->NumArgs(); ++i)
        if (TurfPlane(inst->Arg(i), depth - 1, seen)) return true;
    return false;
}

inline void DropTurfFrustum(IR::Program& program) {
    const auto plane = [](IR::Value value) {
        std::vector<const IR::Inst*> seen;
        return TurfPlane(value, 16, seen);
    };
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions()) {
            if (inst.GetOpcode() == IR::Opcode::FPOrdGreaterThan32 && plane(inst.Arg(0)))
                inst.ReplaceUsesWith(IR::Value{false});
            if (inst.GetOpcode() == IR::Opcode::FPUnordLessThanEqual32) {
                if (plane(inst.Arg(0))) inst.ReplaceUsesWith(IR::Value{true});
                else if (plane(inst.Arg(1))) inst.ReplaceUsesWith(IR::Value{false});
            }
        }
    // The programs can carry unused projection values across control-flow joins.
    // Remove their remaining view uniforms as well so they cannot influence an output.
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions()) {
            if (inst.GetOpcode() != IR::Opcode::GetCbufF32) continue;
            const IR::Value value{&inst};
            if (IsTurfPlaneWord(value) || TurfWord(value, 1600) || TurfWord(value, 1604) ||
                TurfWord(value, 1608) || TurfWord(value, 1612)) inst.ReplaceUsesWith(IR::Value{0.0f});
        }
}

inline void DecodeTurfAtActor(IR::Program& program, u32 blades) {
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions()) {
            for (u32 axis = 0; axis < 3; ++axis) {
                if (!TurfWord(IR::Value{&inst}, 64 + 4 * axis)) continue;
                const auto at = block->Instructions().iterator_to(inst);
                const auto load = block->PrependNewInst(at, IR::Opcode::LoadStorage32, {IR::Value{blades}, IR::Value{4 * axis}});
                const auto value = block->PrependNewInst(at, IR::Opcode::BitCastF32U32, {IR::Value{&*load}});
                inst.ReplaceUsesWith(IR::Value{&*value});
            }
        }
    DropTurfFrustum(program);
}
