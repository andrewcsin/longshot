// SPDX-License-Identifier: GPL-3.0-or-later
// The AA Strength pass (ir_opt/aa_strength_pass.h) on a synthetic AA program shaped as the game's: two pixels a thread, each
// fetched from the scene texture (the one the program samples), its anti-aliased colour encoded as the bits of a square root
// plus a constant buffer word in one image write. After the working gamut pass, as the renderer runs them: each written
// channel is the square root of lerp(the pixel's scene colour, the anti-aliased one, strength), both in the AA's basis
// (BT.2020 while PsychoV35 is on); strength 1 the AA's own value exactly. tests/test_aa_strength_pass.py builds and runs it.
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
#include "shader_recompiler/ir_opt/aa_strength_pass.h"

using namespace Shader;
namespace PV = Shader::Optimization::PsychoV35;

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

constexpr double k709To2020[3][3] = {{0.627403915, 0.329283029, 0.0433130674},
                                     {0.069097288, 0.919540346, 0.0113623189},
                                     {0.0163914394, 0.0880133137, 0.895595253}};
constexpr float kSmoothing = 0.75f;   // (the synthetic AA: the sampled colour times this)

struct Built {
    ObjectPool<IR::Inst> insts{256};
    ObjectPool<IR::Block> blocks{4};
    IR::Program program;
    std::array<IR::Inst*, 2> fetches{}, writes{};
    IR::Inst* sample{};
};

IR::TextureInstInfo info(u32 descriptor) {
    IR::TextureInstInfo i{};
    i.descriptor_index.Assign(descriptor);
    return i;
}

void build(Built& b) {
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
    (void)ir.CompositeExtract(fetch(0), 0);   // (the direction texture)
    const IR::Value first = fetch(1), second = fetch(1);
    b.fetches = {first.InstRecursive(), second.InstRecursive()};
    const IR::Value sampled = ir.ImageSampleExplicitLod(ir.Imm32(0u), at, ir.Imm32(0.0f), IR::Value{}, info(1));
    sampled.InstRecursive()->ReplaceOpcode(IR::Opcode::ImageSampleExplicitLod);
    b.sample = sampled.InstRecursive();
    for (int pixel = 0; pixel < 2; pixel++) {
        std::array<IR::Value, 4> words;
        for (int c = 0; c < 3; c++) {
            const IR::F32 smoothed = ir.FPMul(IR::F32{ir.CompositeExtract(sampled, c)}, ir.Imm32(kSmoothing));
            const IR::U32 bits = ir.BitCast<IR::U32>(IR::F32{ir.FPSqrt(smoothed)});
            words[c] = ir.IAdd(bits, ir.GetCbuf(ir.Imm32(0u), ir.Imm32(80u + 4u * c)));
        }
        words[3] = ir.Imm32(0x3f800000u);
        ir.ImageWrite(ir.Imm32(0u), at, ir.CompositeConstruct(words[0], words[1], words[2], words[3]), info(2));
    }
    int n = 0;
    for (IR::Inst& inst : block->Instructions())
        if (inst.GetOpcode() == IR::Opcode::BoundImageWrite) inst.ReplaceOpcode(IR::Opcode::ImageWrite), b.writes[n++] = &inst;
}

struct Eval {
    std::unordered_map<const IR::Inst*, std::array<float, 4>> texel;
    float on, strength;
    std::unordered_map<const IR::Inst*, double> memo;
    double operator()(const IR::Value& v) {
        if (v.IsImmediate()) {
            const IR::Value r = v.Resolve();
            if (r.Type() == IR::Type::F32) return r.F32();
            return r.U32();
        }
        const IR::Inst* n = v.InstRecursive();
        if (const auto it = memo.find(n); it != memo.end()) return it->second;
        auto a = [&](size_t i) { return float((*this)(n->Arg(i))); };
        auto u = [&](size_t i) { return u32((*this)(n->Arg(i))); };
        double r;
        switch (n->GetOpcode()) {
        case IR::Opcode::CompositeExtractF32x4: r = texel.at(n->Arg(0).InstRecursive())[n->Arg(1).U32()]; break;
        case IR::Opcode::GetCbufF32: {
            const u32 at = n->Arg(1).U32();
            if (n->Arg(0).U32() != PV::kSettingsBank) throw std::runtime_error("cbuf");
            r = at == PV::kSettingWorkingGamut * 4 ? on : at == PV::kSettingAaStrength * 4 ? strength
                                                                                           : throw std::runtime_error("slot");
            break;
        }
        case IR::Opcode::GetCbufU32: r = 0.0; break;   // (the encoding's offset words: 0 here)
        case IR::Opcode::IAdd32: r = u32(u(0) + u(1)); break;
        case IR::Opcode::BitCastU32F32: r = std::bit_cast<u32>(a(0)); break;
        case IR::Opcode::BitCastF32U32: r = std::bit_cast<float>(u(0)); break;
        case IR::Opcode::FPSqrt: r = std::sqrt(a(0)); break;
        case IR::Opcode::FPMul32: r = a(0) * a(1); break;
        case IR::Opcode::FPAdd32: r = a(0) + a(1); break;
        case IR::Opcode::FPNeg32: r = -a(0); break;
        case IR::Opcode::FPFma32: r = std::fma(a(0), a(1), a(2)); break;
        case IR::Opcode::FPMax32: r = std::fmax(a(0), a(1)); break;
        case IR::Opcode::FPOrdEqual32: r = a(0) == a(1); break;
        case IR::Opcode::SelectF32: r = a(0) != 0.0f ? a(1) : a(2); break;
        default: throw std::runtime_error("an opcode the fixture does not evaluate");
        }
        return memo[n] = r;
    }
};

double basis(const std::array<float, 4>& t, int c, bool on) {
    if (!on) return t[c];
    return std::max(0.0, k709To2020[c][0] * t[0] + k709To2020[c][1] * t[1] + k709To2020[c][2] * t[2]);
}

int main() {
    Built b;
    build(b);
    CHECK(Optimization::SceneReadsToBt2020Pass(b.program) == nullptr);
    const char* why = Optimization::AaStrengthPass(b.program);
    if (why) std::fprintf(stderr, "the AA's shape refused: %s\n", why);
    CHECK(why == nullptr);
    const std::array<float, 4> scenes[2] = {{0.8f, 0.2f, 0.1f, 1.0f}, {0.05f, 0.6f, 1.4f, 1.0f}};
    const std::array<float, 4> neighbourhood = {0.3f, 0.9f, 0.02f, 1.0f};
    for (const float on : {0.0f, 1.0f})
        for (const float strength : {0.0f, 0.25f, 0.5f, 1.0f}) {
            Eval e{{{b.fetches[0], scenes[0]}, {b.fetches[1], scenes[1]}, {b.sample, neighbourhood}}, on, strength, {}};
            for (int pixel = 0; pixel < 2; pixel++) {
                const IR::Inst* written = b.writes[pixel]->Arg(2).InstRecursive();
                for (int c = 0; c < 3; c++) {
                    const double got = std::bit_cast<float>(u32(e(written->Arg(c))));
                    const double smoothed = float(basis(neighbourhood, c, on == 1.0f)) * kSmoothing;
                    const double scene = basis(scenes[pixel], c, on == 1.0f);
                    const double want = std::sqrt(strength == 1.0f ? smoothed : scene + strength * (smoothed - scene));
                    if (!(std::fabs(got - want) <= 1e-6 * std::max(1.0, want))) {
                        std::fprintf(stderr, "pixel %d channel %d, on %g, strength %g: %.9g, want %.9g\n", pixel, c, on, strength,
                                     got, want);
                        return 1;
                    }
                }
            }
        }
    std::printf("AA Strength: each pixel's own scene colour mixed in before the square root, in the AA's basis; 1 the AA's own, "
                "0 the scene as it is\n");
    CHECK(Optimization::AaStrengthProgram(0x5363e57b5646599dull));
    CHECK(!Optimization::AaStrengthProgram(0x26fe0c70ab9fc547ull));
    std::printf("PASS\n");
    return 0;
}
