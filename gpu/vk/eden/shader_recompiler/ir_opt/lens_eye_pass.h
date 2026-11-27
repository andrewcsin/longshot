// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) The Lens of Truth's eye at the picture's own shape. With the Lens on, the effect's fragment program draws the purple
// eye over the whole picture from each pixel's place on the screen, x and y from -1 to 1: inside the eye where
// |y| < 0.9 (1 - (1.26984131 x)^2). The 1.26984131 is 16:9 over the eye's half width, 1.4 half heights
// (GlassTruthControllerParam's RadiusX): the eye 1.4 half heights wide on a 16:9 picture, as the reveal is, which the game
// sizes in half heights at every shape. On a wider picture the drawn eye stretched with it and the reveal did not: its sides
// showed nothing hidden inside the drawn eye. The pass makes the constant the picture's shape over 1.4, from the projection
// the effect's camera bank (13) holds at 0x80 (x) and 0x94 (y): 16:9 gives the game's 1.26984131 again, 2.37 (5120x2160) gives
// 1.693, and the drawn eye meets the reveal. A projection that gives no sane shape keeps the game's constant.

#pragma once

#include <bit>
#include <unordered_map>
#include <vector>

#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"

namespace Shader::Optimization {

namespace lens_eye_detail {

constexpr float kEyeScale = 1.26984131f;   // (16:9 / 1.4)
constexpr float kRadiusX = 1.4f;           // (half heights)
constexpr float kRadiusY = 0.9f;
constexpr u32 kCameraBank = 13;
constexpr u32 kProjectionX = 0x80, kProjectionY = 0x94;

inline bool IsImm(const IR::Value& v, float f) {
    if (!v.IsImmediate()) return false;
    const IR::Value r{v.Resolve()};
    return r.Type() == IR::Type::F32 && std::bit_cast<u32>(r.F32()) == std::bit_cast<u32>(f);
}

} // namespace lens_eye_detail

/// The eye's x scale made the picture's shape over 1.4; nullptr when made, else why this program is not the eye's
inline const char* LensEyePass(IR::Program& program) {
    using namespace lens_eye_detail;
    if (program.stage != Stage::Fragment) return "not a fragment program";
    if (!((program.info.constant_buffer_mask >> kCameraBank) & 1)) return "no camera bank";
    std::unordered_map<const IR::Inst*, std::vector<IR::Inst*>> users;
    std::vector<IR::Inst*> scales;
    for (IR::Block* block : program.blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            for (size_t i = 0; i < inst.NumArgs(); i++)
                if (!inst.Arg(i).IsImmediate()) users[inst.Arg(i).InstRecursive()].push_back(&inst);
            if (inst.GetOpcode() == IR::Opcode::FPMul32 && (IsImm(inst.Arg(0), kEyeScale) != IsImm(inst.Arg(1), kEyeScale)))
                scales.push_back(&inst);
        }
    }
    // (the eye's: squared, then 0.9 - 0.9 x^2)
    IR::Inst* eye = nullptr;
    for (IR::Inst* scale : scales) {
        for (IR::Inst* square : users[scale]) {
            if (square->GetOpcode() != IR::Opcode::FPMul32 || square->Arg(0).IsImmediate() || square->Arg(1).IsImmediate() ||
                square->Arg(0).InstRecursive() != scale || square->Arg(1).InstRecursive() != scale)
                continue;
            for (IR::Inst* edge : users[square]) {
                if (edge->GetOpcode() == IR::Opcode::FPFma32 && !edge->Arg(0).IsImmediate() &&
                    edge->Arg(0).InstRecursive() == square && IsImm(edge->Arg(1), -kRadiusY) && IsImm(edge->Arg(2), kRadiusY)) {
                    if (eye && eye != scale) return "two eyes";
                    eye = scale;
                }
            }
        }
    }
    if (!eye) return "no eye";
    const size_t at = IsImm(eye->Arg(0), kEyeScale) ? 0 : 1;
    IR::Block* block = nullptr;
    for (IR::Block* b : program.blocks)
        for (IR::Inst& inst : b->Instructions())
            if (&inst == eye) block = b;
    if (!block) return "the eye's block not found";
    auto& list{block->Instructions()};
    IR::IREmitter ir{*block, list.iterator_to(*eye)};
    const IR::F32 px{ir.GetFloatCbuf(ir.Imm32(kCameraBank), ir.Imm32(kProjectionX))};
    const IR::F32 py{ir.GetFloatCbuf(ir.Imm32(kCameraBank), ir.Imm32(kProjectionY))};
    const IR::F32 shape{ir.FPMul(py, IR::F32{ir.FPRecip(px)})};
    const IR::F32 scale{ir.FPMul(shape, ir.Imm32(1.0f / kRadiusX))};
    // (a sane shape, 1:2 to 10:1 over 1.4: else, NaN included, the game's constant)
    const IR::U1 sane{ir.LogicalAnd(ir.FPGreaterThan(scale, ir.Imm32(0.35f)), ir.FPLessThan(scale, ir.Imm32(7.2f)))};
    eye->SetArg(at, ir.Select(sane, scale, ir.Imm32(kEyeScale)));
    // (the bank's binding covers what it reads: only up to the words the game's program read before)
    u32& used{program.info.constant_buffer_used_sizes[kCameraBank]};
    used = std::max<u32>(used, (kProjectionY + 4 + 15) & ~15u);
    program.info.used_constant_buffer_types |= IR::Type::F32;
    return nullptr;
}

} // namespace Shader::Optimization
