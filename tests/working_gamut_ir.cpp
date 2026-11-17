// SPDX-License-Identifier: GPL-3.0-or-later
// The working gamut passes (ir_opt/working_gamut_pass.h) on synthetic compute programs. The AA's: a program fetching a
// direction texture and fetching and sampling the scene; the scene's reads, and only them, go to BT.2020 (at most 0) while
// the bank's kSettingWorkingGamut is 1, and stay as they are at 0. The network's: each image write's colour (a float's
// bits) back to BT.709, signed, alpha kept. Compared with RenoDX's matrices in double. tests/test_working_gamut_pass.py
// builds and runs it.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <unordered_map>
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/ir_opt/working_gamut_pass.h"

using namespace Shader;
namespace PV = Shader::Optimization::PsychoV35;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

constexpr double k709To2020[3][3] = {{0.627403915, 0.329283029, 0.0433130674},
                                     {0.069097288, 0.919540346, 0.0113623189},
                                     {0.0163914394, 0.0880133137, 0.895595253}};
constexpr double k2020To709[3][3] = {{1.660491, -0.587641139, -0.0728498633},
                                     {-0.124550475, 1.1328999, -0.00834942259},
                                     {-0.0181507634, -0.100578898, 1.11872966}};

struct Built {
    ObjectPool<IR::Inst> insts{256};
    ObjectPool<IR::Block> blocks{4};
    IR::Program program;
};

IR::TextureInstInfo info(u32 descriptor) {
    IR::TextureInstInfo i{};
    i.descriptor_index.Assign(descriptor);
    return i;
}

/// What a program reads by descriptor: the direction (0) and the scene (1), a texel each
struct Eval {
    std::array<std::array<float, 4>, 2> texel;
    float on;
    std::unordered_map<const IR::Inst*, double> memo;
    std::array<float, 4> vec(const IR::Inst* n) {
        if (n->GetOpcode() == IR::Opcode::ImageFetch || n->GetOpcode() == IR::Opcode::ImageSampleExplicitLod)
            return texel.at(n->Flags<IR::TextureInstInfo>().descriptor_index);
        throw std::runtime_error("not a texel");
    }
    double operator()(const IR::Value& v) {
        if (v.IsImmediate()) {
            const IR::Value r = v.Resolve();
            if (r.Type() == IR::Type::F32) return r.F32();
            return r.U32();
        }
        const IR::Inst* n = v.InstRecursive();
        if (const auto it = memo.find(n); it != memo.end()) return it->second;
        auto a = [&](size_t i) { return float((*this)(n->Arg(i))); };
        auto bits = [&](size_t i) { return u32((*this)(n->Arg(i))); };
        double r;
        switch (n->GetOpcode()) {
        case IR::Opcode::CompositeExtractF32x4: r = vec(n->Arg(0).InstRecursive())[n->Arg(1).U32()]; break;
        case IR::Opcode::CompositeExtractU32x4: {
            const IR::Inst* c = n->Arg(0).InstRecursive();
            if (c->GetOpcode() != IR::Opcode::CompositeConstructU32x4) throw std::runtime_error("a vector");
            r = (*this)(c->Arg(n->Arg(1).U32()));
            break;
        }
        case IR::Opcode::BitCastF32U32: r = std::bit_cast<float>(bits(0)); break;
        case IR::Opcode::BitCastU32F32: r = std::bit_cast<u32>(a(0)); break;
        case IR::Opcode::GetCbufF32:
            if (n->Arg(0).U32() != PV::kSettingsBank || n->Arg(1).U32() != PV::kSettingWorkingGamut * 4)
                throw std::runtime_error("cbuf");
            r = on;
            break;
        case IR::Opcode::FPMul32: r = a(0) * a(1); break;
        case IR::Opcode::FPFma32: r = std::fma(a(0), a(1), a(2)); break;
        case IR::Opcode::FPMax32: r = std::fmax(a(0), a(1)); break;
        case IR::Opcode::FPOrdEqual32: r = a(0) == a(1); break;
        case IR::Opcode::SelectF32: r = a(0) != 0.0f ? a(1) : a(2); break;
        default: throw std::runtime_error("an opcode the fixture does not evaluate");
        }
        return memo[n] = r;
    }
};

int main() {
    const std::array<float, 4> colours[] = {{1.0f, 1.0f, 1.0f, 1.0f}, {0.5f, 0.2f, 0.05f, 0.7f}, {1.3f, -0.08f, 0.2f, 1.0f},
                                            {0.0f, 0.0f, 0.0f, 0.0f}, {-0.02f, 0.9f, 0.01f, 1.0f}};
    {
        Built b;
        IR::Block* block = b.blocks.Create(b.insts);
        b.program.blocks.push_back(block);
        b.program.post_order_blocks.push_back(block);
        b.program.stage = Stage::Compute;
        IR::IREmitter ir{*block};
        const IR::Value at = ir.CompositeConstruct(ir.Imm32(0u), ir.Imm32(0u));
        const auto fetch = [&](u32 descriptor) {
            const IR::Value v = ir.ImageFetch(ir.Imm32(0u), at, IR::Value{}, ir.Imm32(0u), ir.Imm32(0u), info(descriptor));
            v.InstRecursive()->ReplaceOpcode(IR::Opcode::ImageFetch);
            return v;
        };
        const IR::Value direction = fetch(0), scene = fetch(1);
        const IR::Value sampled = ir.ImageSampleExplicitLod(ir.Imm32(0u), at, ir.Imm32(0.0f), IR::Value{}, info(1));
        sampled.InstRecursive()->ReplaceOpcode(IR::Opcode::ImageSampleExplicitLod);
        std::array<IR::Inst*, 4> d, s, t;
        for (int c = 0; c < 4; c++) {
            d[c] = ir.CompositeExtract(direction, c).InstRecursive();
            s[c] = ir.CompositeExtract(scene, c).InstRecursive();
            t[c] = ir.CompositeExtract(sampled, c).InstRecursive();
        }
        const char* why = Optimization::SceneReadsToBt2020Pass(b.program);
        if (why) std::fprintf(stderr, "the AA's shape refused: %s\n", why);
        CHECK(why == nullptr);
        CHECK((b.program.info.constant_buffer_mask & (1u << PV::kSettingsBank)) != 0);
        for (const auto& colour : colours)
            for (const float on : {0.0f, 1.0f}) {
                Eval e{{colour, colour}, on, {}};
                for (int c = 0; c < 4; c++) {
                    // (the direction texture never converted; the scene's alpha kept)
                    CHECK(float(e(IR::Value{d[c]})) == colour[c]);
                    double want = colour[c];
                    if (on == 1.0f && c < 3)
                        want = std::max(0.0, k709To2020[c][0] * colour[0] + k709To2020[c][1] * colour[1] +
                                                 k709To2020[c][2] * colour[2]);
                    for (IR::Inst* read : {s[c], t[c]}) {
                        const double got = e(IR::Value{read});
                        if (!(std::fabs(got - want) <= 1e-6 * std::max(1.0, std::fabs(want)))) {
                            std::fprintf(stderr, "channel %d of (%g %g %g), on %g: %.9g, want %.9g\n", c, colour[0], colour[1],
                                         colour[2], on, got, want);
                            return 1;
                        }
                    }
                }
            }
        std::printf("the AA: the scene's fetches and samples in BT.2020 while PsychoV35 is on, at most 0; the direction texture "
                    "and alpha as they are\n");
    }
    {
        Built b;
        IR::Block* block = b.blocks.Create(b.insts);
        b.program.blocks.push_back(block);
        b.program.post_order_blocks.push_back(block);
        b.program.stage = Stage::Compute;
        IR::IREmitter ir{*block};
        // (the picture the network writes: the scene texture's texel, its words as the translation writes them)
        const IR::Value at = ir.CompositeConstruct(ir.Imm32(0u), ir.Imm32(0u));
        const IR::Value picture = ir.ImageFetch(ir.Imm32(0u), at, IR::Value{}, ir.Imm32(0u), ir.Imm32(0u), info(1));
        picture.InstRecursive()->ReplaceOpcode(IR::Opcode::ImageFetch);
        std::array<IR::Value, 4> words;
        for (int c = 0; c < 4; c++) words[c] = ir.BitCast<IR::U32>(IR::F32{ir.CompositeExtract(picture, c)});
        ir.ImageWrite(ir.Imm32(0u), at, ir.CompositeConstruct(words[0], words[1], words[2], words[3]), info(0));
        IR::Inst* write = nullptr;
        for (IR::Inst& inst : block->Instructions())
            if (inst.GetOpcode() == IR::Opcode::BoundImageWrite) inst.ReplaceOpcode(IR::Opcode::ImageWrite), write = &inst;
        CHECK(write);
        const char* why = Optimization::WritesToBt709Pass(b.program);
        if (why) std::fprintf(stderr, "the network's shape refused: %s\n", why);
        CHECK(why == nullptr);
        const IR::Inst* written = write->Arg(2).InstRecursive();
        CHECK(written->GetOpcode() == IR::Opcode::CompositeConstructU32x4);
        for (const auto& colour : colours)
            for (const float on : {0.0f, 1.0f}) {
                Eval e{{colour, colour}, on, {}};
                for (int c = 0; c < 4; c++) {
                    const double got = std::bit_cast<float>(u32(e(written->Arg(c))));
                    double want = colour[c];
                    if (on == 1.0f && c < 3)
                        want = k2020To709[c][0] * colour[0] + k2020To709[c][1] * colour[1] + k2020To709[c][2] * colour[2];
                    if (!(std::fabs(got - want) <= 1e-6 * std::max(1.0, std::fabs(want)))) {
                        std::fprintf(stderr, "written channel %d of (%g %g %g), on %g: %.9g, want %.9g\n", c, colour[0],
                                     colour[1], colour[2], on, got, want);
                        return 1;
                    }
                }
            }
        std::printf("the network: its picture back in BT.709 while PsychoV35 is on, signed, alpha kept\n");
    }
    {
        Built b;
        IR::Block* block = b.blocks.Create(b.insts);
        b.program.blocks.push_back(block);
        b.program.post_order_blocks.push_back(block);
        b.program.stage = Stage::Compute;
        IR::IREmitter ir{*block};
        const IR::Value at = ir.CompositeConstruct(ir.Imm32(0u), ir.Imm32(0u));
        for (const u32 descriptor : {0u, 1u}) {   // (two fetched textures, none sampled: no scene to tell)
            const IR::Value v = ir.ImageFetch(ir.Imm32(0u), at, IR::Value{}, ir.Imm32(0u), ir.Imm32(0u), info(descriptor));
            v.InstRecursive()->ReplaceOpcode(IR::Opcode::ImageFetch);
            (void)ir.CompositeExtract(v, 0);
        }
        const char* why = Optimization::SceneReadsToBt2020Pass(b.program);
        CHECK(why != nullptr);
        std::printf("two fetched textures and no sample: left as it is (%s)\n", why);
    }
    CHECK(Optimization::WorkingGamutRoleOf(0x26fe0c70ab9fc547ull) == Optimization::WorkingGamutRole::SceneReads);
    CHECK(Optimization::WorkingGamutRoleOf(0x5363e57b5646599dull) == Optimization::WorkingGamutRole::SceneReads);
    CHECK(Optimization::WorkingGamutRoleOf(0xfd029a317a9a4b94ull) == Optimization::WorkingGamutRole::Network);
    CHECK(Optimization::WorkingGamutRoleOf(0x1234ull) == Optimization::WorkingGamutRole::None);
    std::printf("PASS\n");
    return 0;
}
