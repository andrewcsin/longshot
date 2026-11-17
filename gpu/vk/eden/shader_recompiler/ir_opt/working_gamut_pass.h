// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) PsychoV35's working gamut, as RenoDX's zelda-oot-oz has it (github.com/clshortfuse/renodx, MIT): the scene stays
// linear BT.709, signed where PsychoV35 keeps a colour outside it (psychov35.h); the game's anti-aliasing, its edge analysis
// and the AA itself, read it in BT.2020 (aa_color.slangi CustomAaWorkingRgb), where those colours are positive and survive the
// AA's square-root encoding; and the gameplay upscale networks write their linear picture back in BT.709
// (reconstruction.slangi). The renderer's own stand-ins for the networks do the same (shaders/dlss_out.comp and
// shaders/taau_upscale.comp, their RGBA16F builds). Found in the IR; nothing of the game's code is kept.
//
// Both passes are on while the renderer's bank says so (psychov35.h kSettingWorkingGamut: PsychoV35 on), read at each
// dispatch: these compute programs are not keyed by the tone mapper, and with Vanilla they run as the game's.

#pragma once

#include <array>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "shader_recompiler/ir_opt/scene_tonemap_pass.h"

namespace Shader::Optimization {

namespace working_gamut_detail {

// RenoDX's (shaders/color/rgb.hlsl) BT709_TO_BT2020_MAT and BT2020_TO_BT709_MAT, rows by output channel
inline constexpr float kBt709ToBt2020[3][3] = {{0.627403915f, 0.329283029f, 0.0433130674f},
                                               {0.069097288f, 0.919540346f, 0.0113623189f},
                                               {0.0163914394f, 0.0880133137f, 0.895595253f}};
inline constexpr float kBt2020ToBt709[3][3] = {{1.660491f, -0.587641139f, -0.0728498633f},
                                               {-0.124550475f, 1.1328999f, -0.00834942259f},
                                               {-0.0181507634f, -0.100578898f, 1.11872966f}};

inline bool IsTextureRead(IR::Opcode op) {
    return op == IR::Opcode::ImageFetch || op == IR::Opcode::ImageSampleExplicitLod ||
           op == IR::Opcode::ImageSampleImplicitLod;
}
inline bool IsSample(IR::Opcode op) {
    return op == IR::Opcode::ImageSampleExplicitLod || op == IR::Opcode::ImageSampleImplicitLod;
}

/// Whether the bank asks for the working gamut (1: PsychoV35 on)
inline IR::U1 On(IR::IREmitter& ir) {
    return ir.FPEqual(IR::F32{ir.GetFloatCbuf(ir.Imm32(PsychoV35::kSettingsBank),
                                              ir.Imm32(PsychoV35::kSettingWorkingGamut * 4u))},
                      ir.Imm32(1.0f));
}
inline std::array<IR::F32, 3> Times(IR::IREmitter& ir, const float (&m)[3][3], const std::array<IR::F32, 3>& v) {
    std::array<IR::F32, 3> out;
    for (int r = 0; r < 3; r++)
        out[r] = ir.FPFma(v[2], ir.Imm32(m[r][2]), ir.FPFma(v[1], ir.Imm32(m[r][1]), ir.FPMul(v[0], ir.Imm32(m[r][0]))));
    return out;
}

} // namespace working_gamut_detail

/// The AA's scene reads in BT.2020 (at most 0: the AA takes their square roots). The scene is the texture the program samples,
/// or with no sample, the one texture it fetches. nullptr when made, else why not
inline const char* SceneReadsToBt2020Pass(IR::Program& program) {
    using namespace working_gamut_detail;
    std::vector<std::pair<IR::Block*, IR::Inst*>> reads;
    std::unordered_set<u32> sampled, fetched;
    std::unordered_map<const IR::Inst*, std::vector<IR::Inst*>> extracts;
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions()) {
            if (IsTextureRead(inst.GetOpcode())) {
                reads.push_back({block, &inst});
                (IsSample(inst.GetOpcode()) ? sampled : fetched).insert(inst.Flags<IR::TextureInstInfo>().descriptor_index);
            }
            if (inst.GetOpcode() == IR::Opcode::CompositeExtractF32x4 && !inst.Arg(0).IsImmediate() &&
                inst.Arg(1).IsImmediate() && inst.Arg(1).U32() < 3)
                extracts[inst.Arg(0).InstRecursive()].push_back(&inst);
        }
    const std::unordered_set<u32>& scene{sampled.empty() ? fetched : sampled};
    if (scene.size() != 1) return "not one scene texture";
    const u32 descriptor{*scene.begin()};
    int converted = 0;
    for (auto [block, read] : reads) {
        if (read->Flags<IR::TextureInstInfo>().descriptor_index != descriptor) continue;
        const auto found = extracts.find(read);
        if (found == extracts.end()) continue;
        IR::IREmitter ir{*block, std::next(block->Instructions().iterator_to(*read))};
        std::array<IR::F32, 3> rgb;
        for (int c = 0; c < 3; c++) rgb[c] = IR::F32{ir.CompositeExtract(IR::Value{read}, c)};
        const std::array<IR::F32, 3> wide{Times(ir, kBt709ToBt2020, rgb)};
        const IR::U1 on{On(ir)};
        std::array<IR::F32, 3> chosen;
        for (int c = 0; c < 3; c++)
            chosen[c] = IR::F32{ir.Select(on, ir.FPMax(wide[c], ir.Imm32(0.0f)), rgb[c])};
        for (IR::Inst* e : found->second) e->ReplaceUsesWith(chosen[e->Arg(1).U32()]);
        converted++;
    }
    if (!converted) return "no read of the scene's colour";
    scene_tonemap_detail::UseSettingsBank(program.info);
    return nullptr;
}

/// The network's linear picture back in BT.709, signed and not limited: each image write's red, green and blue (a float's
/// bits, as the translation writes them). nullptr when made, else why not
inline const char* WritesToBt709Pass(IR::Program& program) {
    using namespace working_gamut_detail;
    std::vector<std::pair<IR::Block*, IR::Inst*>> writes;
    for (IR::Block* block : program.blocks)
        for (IR::Inst& inst : block->Instructions())
            if (inst.GetOpcode() == IR::Opcode::ImageWrite) writes.push_back({block, &inst});
    if (writes.empty()) return "no image write";
    for (auto [block, write] : writes) {
        const IR::Value value{write->Arg(2)};
        const IR::Type type{value.Type()};
        if (type != IR::Type::U32x4 && type != IR::Type::F32x4) return "an image write not of four words";
        IR::IREmitter ir{*block, block->Instructions().iterator_to(*write)};
        const bool bits{type == IR::Type::U32x4};
        std::array<IR::F32, 3> rgb;
        for (int c = 0; c < 3; c++) {
            const IR::Value part{ir.CompositeExtract(value, c)};
            rgb[c] = bits ? ir.BitCast<IR::F32>(IR::U32{part}) : IR::F32{part};
        }
        const std::array<IR::F32, 3> narrow{Times(ir, kBt2020ToBt709, rgb)};
        const IR::U1 on{On(ir)};
        std::array<IR::Value, 3> out;
        for (int c = 0; c < 3; c++) {
            const IR::F32 chosen{ir.Select(on, narrow[c], rgb[c])};
            out[c] = bits ? IR::Value{ir.BitCast<IR::U32>(chosen)} : IR::Value{chosen};
        }
        write->SetArg(2, ir.CompositeConstruct(out[0], out[1], out[2], ir.CompositeExtract(value, 3)));
    }
    scene_tonemap_detail::UseSettingsBank(program.info);
    return nullptr;
}

/// The game's programs these passes are for, by their code's key: the AA's edge analysis and AA (zelda-oot-oz aa_prepare
/// 0x8B59FC8F, aa 0xA141DF7D), and the gameplay upscale networks (gpu/vk/vk_draw.cpp gameplay_network and the Render
/// resolution row's fixed shares, temporal_stand_in)
enum class WorkingGamutRole { None, SceneReads, Network };
inline WorkingGamutRole WorkingGamutRoleOf(u64 key) {
    switch (key) {
    case 0x26fe0c70ab9fc547ull:   // (the edge analysis)
    case 0x5363e57b5646599dull:   // (the AA)
        return WorkingGamutRole::SceneReads;
    case 0xfd029a317a9a4b94ull: case 0x9dc98871eb7fc101ull: case 0x6676619641320ba7ull: case 0xf10782f9e58b6a7cull:
    case 0x72ba090c70fe2614ull: case 0x0775215f8da720e6ull:
        return WorkingGamutRole::Network;
    default:
        return WorkingGamutRole::None;
    }
}

} // namespace Shader::Optimization
