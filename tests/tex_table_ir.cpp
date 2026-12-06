// SPDX-License-Identifier: GPL-3.0-or-later
// The texture table's translation (RX_VK_TEX_TABLE): Eden's real IR passes and SPIR-V back end, no game or GPU
// (tests/test_tex_table.py). A fragment program samples a 2D colour texture whose handle it reads from c3, a bound 2D colour
// texture (its handle in c2, which the program reads nothing else of), a depth comparison of a bound texture (in c2 too)
// and an integer-format texture, translated with the table and without it. Prints each texture descriptor and the constant
// buffers declared, and writes each module to <folder>/table-<on|off>.spv for spirv-val.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"
#include "tex_table.h"
using namespace Shader;

// (a handle word: its offset in the bank, as a slot, and a sampler id; the integer-format texture's at c3[0x20])
constexpr u32 Word(u32 index, u32 offset) { return (index << 28) | (offset << 8) | 1u; }

struct TestEnv : Environment {
    TestEnv() { stage = Stage::Fragment; }
    u64 ReadInstruction(u32) override { return 0; }
    u32 ReadCbufValue(u32 index, u32 offset) override { return Word(index, offset); }
    TextureType ReadTextureType(u32) override { return TextureType::Color2D; }
    TexturePixelFormat ReadTexturePixelFormat(u32) override { return {}; }
    bool IsTexturePixelFormatInteger(u32 handle) override { return handle == Word(3, 0x20); }
    u32 ReadViewportTransformState() override { return 1; }
    u32 TextureBoundBuffer() const override { return 2; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 0; }
    std::array<u32, 3> WorkgroupSize() const override { return {1, 1, 1}; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<ReplaceConstant> GetReplaceConstBuffer(u32, u32) override { return {}; }
    void Dump(u64, u64) override {}
};

// (the renderer's device as the back end is told of it: vk_shader.cpp make_profile)
Profile RendererProfile() {
    Profile profile{};
    profile.supported_spirv = 0x00010600;
    profile.unified_descriptor_binding = true;
    profile.support_descriptor_aliasing = true;
    profile.support_int64 = true;
    return profile;
}

// (where the renderer's host_info puts the table's arrays: tex_table.h)
TextureTableLayout TableLayout() {
    TextureTableLayout table{};
    table.set = mkwvk::kTexTableSet;
    table.slots = mkwvk::kTexTableSlots;
    table.samplers = mkwvk::kTexTableSamplerDescs;
    table.sampler_binding = mkwvk::kTexTableSamplerBinding;
    table.one_level_samplers = mkwvk::tex_table_sampler_index(0, true);
    const auto bind = [&](TextureType type, mkwvk::TexClass c) { table.image_binding[static_cast<size_t>(type)] = static_cast<u32>(c); };
    bind(TextureType::Color1D, mkwvk::TexClass::Tex1D);
    bind(TextureType::ColorArray1D, mkwvk::TexClass::Tex1DArray);
    bind(TextureType::Color2D, mkwvk::TexClass::Tex2D);
    bind(TextureType::ColorArray2D, mkwvk::TexClass::Tex2DArray);
    bind(TextureType::Color3D, mkwvk::TexClass::Tex3D);
    bind(TextureType::ColorCube, mkwvk::TexClass::Cube);
    bind(TextureType::ColorArrayCube, mkwvk::TexClass::CubeArray);
    bind(TextureType::Color2DRect, mkwvk::TexClass::Tex2D);
    return table;
}

int main(int argc, char** argv) {
    try {
        if (argc != 2) return 2;
        std::filesystem::create_directories(argv[1]);
        for (const bool table : {true, false}) {
            ObjectPool<IR::Inst> pool;
            IR::Block block{pool};
            IR::Program program;
            program.stage = Stage::Fragment;
            program.blocks.push_back(&block);
            program.post_order_blocks.push_back(&block);
            IR::AbstractSyntaxNode body{};
            body.type = IR::AbstractSyntaxNode::Type::Block;
            body.data.block = &block;
            program.syntax_list.push_back(body);
            IR::AbstractSyntaxNode ret{};
            ret.type = IR::AbstractSyntaxNode::Type::Return;
            program.syntax_list.push_back(ret);
            IR::IREmitter ir{block};
            const IR::Value coords{ir.CompositeConstruct(ir.Imm32(.5f), ir.Imm32(.5f))};
            IR::TextureInstInfo color{};
            color.type.Assign(TextureType::Color2D);
            IR::TextureInstInfo depth{color};
            depth.is_depth.Assign(1);
            (void)ir.ImageSampleImplicitLod(ir.GetCbuf(ir.Imm32(3), ir.Imm32(0x10)), coords, {}, {}, {}, color);
            (void)ir.ImageSampleImplicitLod(ir.Imm32(0x58u), coords, {}, {}, {}, color);
            (void)ir.ImageSampleDrefImplicitLod(ir.Imm32(0x48u), coords, ir.Imm32(.5f), {}, {}, {}, depth);
            (void)ir.ImageSampleImplicitLod(ir.GetCbuf(ir.Imm32(3), ir.Imm32(0x20)), coords, {}, {}, {}, color);
            ir.Epilogue();
            TestEnv env;
            HostTranslateInfo host{};
            host.support_texture_table = table;
            host.texture_table = TableLayout();
            Optimization::TexturePass(env, program, host);
            Optimization::CollectShaderInfoPass(env, program);
            const std::string name{table ? "table-on" : "table-off"};
            for (const TextureDescriptor& desc : program.info.texture_descriptors)
                std::printf("%s texture c%u+0x%x depth=%d integer=%d table=%d\n", name.c_str(), desc.cbuf_index, desc.cbuf_offset,
                            desc.is_depth ? 1 : 0, desc.is_integer ? 1 : 0, desc.from_table ? 1 : 0);
            for (const ConstantBufferDescriptor& cbuf : program.info.constant_buffer_descriptors)
                std::printf("%s cbuf c%u\n", name.c_str(), cbuf.index);
            const auto words = Backend::SPIRV::EmitSPIRV(RendererProfile(), program);
            std::ofstream file(std::filesystem::path(argv[1]) / (name + ".spv"), std::ios::binary);
            file.write(reinterpret_cast<const char*>(words.data()), words.size() * sizeof(u32));
            if (!file) return 3;
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
