// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) RenoDX's zelda-oot-oz AA Strength (aa_0xA141DF7D, github.com/clshortfuse/renodx, MIT) on the game's AA: each
// pixel's anti-aliased colour mixed back towards its own scene colour before the AA's square-root encoding,
// lerp(scene, anti-aliased, strength). 1 (the default) is the game's AA exactly; 0 writes the scene colour as it is, so the
// AA is off while its output keeps the encoding the upscale networks and the renderer's stand-ins read (the mod's own 0
// copies the linear scene for its own reconstruction instead, which Longshot does not have). Read from the renderer's bank at
// each dispatch (psychov35.h kSettingAaStrength): 0 with PsychoV35, as the mod's author advises (the upscalers anti-alias the
// scene alone), 1 without it.
//
// The AA writes two pixels a thread, eight apart: each through one image write whose red, green and blue are the bits of a
// square root plus a constant buffer word; the pixels' own scene colours are the scene texture's two fetches, in the same
// order. The scene colour is taken as working_gamut_pass.h has made the AA's reads (BT.2020 while PsychoV35 is on): this pass
// runs after it. Found in the IR; nothing of the game's code is kept.

#pragma once

#include <array>
#include <vector>

#include "shader_recompiler/ir_opt/working_gamut_pass.h"

namespace Shader::Optimization {

namespace aa_strength_detail {

/// The square root a write's channel encodes: the word (through copies) is its bits plus a constant buffer word
inline IR::Inst* EncodedRoot(const IR::Value& word) {
    if (word.IsImmediate()) return nullptr;
    IR::Inst* add{word.InstRecursive()};
    if (add->GetOpcode() != IR::Opcode::IAdd32) return nullptr;
    for (size_t side = 0; side < 2; side++) {
        const IR::Value bits{add->Arg(side)}, other{add->Arg(1 - side)};
        if (bits.IsImmediate() || other.IsImmediate()) continue;
        if (other.InstRecursive()->GetOpcode() != IR::Opcode::GetCbufU32) continue;
        IR::Inst* cast{bits.InstRecursive()};
        if (cast->GetOpcode() != IR::Opcode::BitCastU32F32 || cast->Arg(0).IsImmediate()) continue;
        IR::Inst* root{cast->Arg(0).InstRecursive()};
        if (root->GetOpcode() == IR::Opcode::FPSqrt) return root;
    }
    return nullptr;
}

} // namespace aa_strength_detail

/// AA Strength on the game's AA program; nullptr when made, else why not
inline const char* AaStrengthPass(IR::Program& program) {
    using namespace working_gamut_detail;
    using namespace aa_strength_detail;
    std::vector<std::pair<IR::Block*, IR::Inst*>> fetches;   // (the scene texture's, in program order)
    std::vector<IR::Inst*> writes;
    std::vector<u32> sampled;
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions()) {
            if (IsSample(inst.GetOpcode())) sampled.push_back(inst.Flags<IR::TextureInstInfo>().descriptor_index);
            if (inst.GetOpcode() == IR::Opcode::ImageWrite) writes.push_back(&inst);
        }
    if (sampled.empty() || std::count(sampled.begin(), sampled.end(), sampled.front()) != std::ssize(sampled))
        return "not one sampled scene texture";
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions())
            if (inst.GetOpcode() == IR::Opcode::ImageFetch &&
                inst.Flags<IR::TextureInstInfo>().descriptor_index == sampled.front())
                fetches.push_back({block, &inst});
    if (writes.size() != 2 || fetches.size() != 2) return "not two pixels a thread";
    std::array<std::array<IR::Inst*, 3>, 2> roots{};
    for (size_t pixel = 0; pixel < 2; pixel++) {
        const IR::Value value{writes[pixel]->Arg(2)};
        if (value.IsImmediate() || value.InstRecursive()->GetOpcode() != IR::Opcode::CompositeConstructU32x4)
            return "a write not of four words";
        for (int c = 0; c < 3; c++)
            if (!(roots[pixel][c] = EncodedRoot(value.InstRecursive()->Arg(c))))
                return "a written channel not a square root's bits plus a constant";
    }
    for (size_t pixel = 0; pixel < 2; pixel++) {
        IR::Inst* const fetch{fetches[pixel].second};
        for (int c = 0; c < 3; c++) {
            IR::Inst* const root{roots[pixel][c]};
            IR::Block* block{nullptr};
            for (IR::Block* b : program.blocks)
                for (IR::Inst& inst : b->Instructions())
                    if (&inst == root) block = b;
            if (!block) return "a square root outside the program's blocks";
            IR::IREmitter ir{*block, block->Instructions().iterator_to(*root)};
            // the pixel's scene colour as the AA reads it (in BT.2020 while the working gamut is on, at most 0)
            std::array<IR::F32, 3> rgb;
            for (int k = 0; k < 3; k++) rgb[k] = IR::F32{ir.CompositeExtract(IR::Value{fetch}, k)};
            const std::array<IR::F32, 3> wide{Times(ir, kBt709ToBt2020, rgb)};
            const IR::F32 scene{ir.Select(On(ir), IR::F32{ir.FPMax(wide[c], ir.Imm32(0.0f))}, rgb[c])};
            const IR::F32 smoothed{root->Arg(0)};
            const IR::F32 strength{ir.GetFloatCbuf(ir.Imm32(PsychoV35::kSettingsBank),
                                                   ir.Imm32(PsychoV35::kSettingAaStrength * 4u))};
            // (1: the AA's own value, untouched)
            const IR::F32 mixed{ir.FPFma(strength, ir.FPAdd(smoothed, ir.FPNeg(scene)), scene)};
            root->SetArg(0, ir.Select(ir.FPEqual(strength, ir.Imm32(1.0f)), smoothed, mixed));
        }
    }
    scene_tonemap_detail::UseSettingsBank(program.info);
    return nullptr;
}

} // namespace Shader::Optimization

namespace Shader::Optimization {
/// The game's AA (zelda-oot-oz aa 0xA141DF7D), by its code's key: AaStrengthPass's program
inline bool AaStrengthProgram(u64 key) { return key == 0x5363e57b5646599dull; }
} // namespace Shader::Optimization
