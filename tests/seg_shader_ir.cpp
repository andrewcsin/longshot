// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) Descriptors bound as pieces (RuntimeInfo::segmented, reports/2026-11-14-full-range-design.md section 4) through the
// real back end, from synthetic IR: storage buffer loads, stores and atomics, the global memory fallbacks' searches (single
// buffers, native candidates and tables, written out and in the loop), and texel and image buffer fetches, size queries, reads,
// writes and atomics. Each program is emitted plain (nothing in pieces) and segmented. The plain modules are what the back end
// made before the field existed: tests/test_seg_shader.py --base-tree builds this file against an older tree (SEG_SHADER_BASE)
// and compares them byte for byte. The segmented ones are checked here: each piece array at its descriptor's binding, every piece
// reached by a constant index, the pieces measured, the accesses in DontInline helpers, and the capabilities and addressing
// model the plain module's (no PhysicalStorageBuffer, no dynamic descriptor indexing). spirv-val runs in the driver.
//   seg_shader_ir <output folder>    writes plain-*.spv (and, without SEG_SHADER_BASE, seg-*.spv and arm-e.spv)
#include <array>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <spirv/unified1/spirv.hpp>
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/mma_layout.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/exception.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"

using namespace Shader;
namespace {
#ifdef SEG_SHADER_BASE
// (the older tree has no RuntimeInfo::segmented: the lists below are made, and only the plain programs emitted)
struct SegEntry {
    enum class Kind : u8 { Storage, Table, TexBuf, ImgBuf };
    Kind kind;
    u16 desc;
    u8 pieces;
};
#endif

std::filesystem::path out_dir;
int failures = 0;

void fail(const std::string& name, const std::string& what) {
    std::printf("FAIL %s: %s\n", name.c_str(), what.c_str());
    ++failures;
}

struct TestEnvironment final : Environment {
    TestEnvironment(Stage s, std::array<u32, 3> size) : workgroup{size} { stage = s; }
    u64 ReadInstruction(u32) override { return 0; }
    u32 ReadCbufValue(u32, u32) override { return 0; }
    TextureType ReadTextureType(u32) override { return TextureType::Buffer; }
    TexturePixelFormat ReadTexturePixelFormat(u32) override { return TexturePixelFormat::R8_UNORM; }
    bool IsTexturePixelFormatInteger(u32) override { return false; }
    u32 ReadViewportTransformState() override { return 0; }
    u32 TextureBoundBuffer() const override { return 0; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 0; }
    std::array<u32, 3> WorkgroupSize() const override { return workgroup; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<ReplaceConstant> GetReplaceConstBuffer(u32, u32) override { return std::nullopt; }
    void Dump(u64, u64) override {}
    std::array<u32, 3> workgroup;
};

/// A program's IR and the pools it lives in, made fresh for every module emitted from it
struct Fixture {
    ObjectPool<IR::Inst> insts{256};
    std::deque<IR::Block> blocks;
    IR::Program program;
    IR::Block& block() { return blocks.emplace_back(insts); }
    void node(IR::Block& b) {
        IR::AbstractSyntaxNode n{};
        n.type = IR::AbstractSyntaxNode::Type::Block;
        n.data.block = &b;
        program.syntax_list.push_back(n);
    }
    void single(IR::Block& b) {   // (a program of one block)
        program.blocks = {&b};
        program.post_order_blocks = {&b};
        node(b);
    }
    void finish() {
        IR::AbstractSyntaxNode ret{};
        ret.type = IR::AbstractSyntaxNode::Type::Return;
        program.syntax_list.push_back(ret);
    }
};

IR::Value append(IR::Block& b, IR::Opcode op, std::initializer_list<IR::Value> args, u32 flags = 0) {
    return IR::Value{&*b.PrependNewInst(b.end(), op, args, flags)};
}

/// What vk_shader.cpp make_profile tells the translator (the device's own answers set to this Mac's: MoltenVK on an M4 Max)
Profile renderer_profile() {
    Profile p{};
    p.supported_spirv = 0x00010600;
    p.unified_descriptor_binding = true;
    p.support_descriptor_aliasing = true;
    p.support_int8 = p.support_int16 = p.support_int64 = true;
    p.support_uniform_and_storage_buffer_8bit = p.support_storage_buffer_8bit = true;
    p.support_uniform_and_storage_buffer_16bit = p.support_storage_buffer_16bit = true;
    p.support_vertex_instance_id = false;
    p.support_float_controls = true;
    p.support_separate_denorm_behavior = p.support_separate_rounding_mode = true;
    p.support_fp32_denorm_preserve = p.support_fp32_denorm_flush = true;
    p.support_fp16_signed_zero_nan_preserve = p.support_fp32_signed_zero_nan_preserve = true;
    p.support_vote = true;
    p.supported_subgroup_stages = 0x7fffffff;
    p.support_viewport_index_layer_non_geometry = true;
    p.support_typeless_image_loads = true;
    p.support_demote_to_helper_invocation = true;
    p.support_int64_atomics = true;
    p.support_float32_atomic_add = false;
    p.support_derivative_control = true;
    p.support_native_ndc = false;
    p.support_scaled_attributes = false;
    p.support_multi_viewport = true;
    p.support_sampled_image_array_nonuniform_indexing = true;
    p.warp_size_potentially_larger_than_guest = false;
    p.max_subgroup_size = 32;
    p.min_ssbo_alignment = 16;
    return p;
}

std::vector<u32> emit(Fixture& f, const Profile& profile, const RuntimeInfo& runtime_info) {
    Backend::Bindings bindings{};
    return Backend::SPIRV::EmitSPIRV(profile, runtime_info, f.program, bindings);
}

void save(const std::string& name, const std::vector<u32>& code) {
    std::ofstream file(out_dir / (name + ".spv"), std::ios::binary);
    file.write(reinterpret_cast<const char*>(code.data()), static_cast<std::streamsize>(code.size() * sizeof(u32)));
    if (!file) {
        std::fprintf(stderr, "could not write %s\n", name.c_str());
        std::exit(2);
    }
}

/// A constant buffer descriptor, unless CollectShaderInfoPass found the program reading it already
void add_cbuf(Info& info, u32 index) {
    for (const ConstantBufferDescriptor& desc : info.constant_buffer_descriptors)
        if (desc.index == index) return;
    info.constant_buffer_descriptors.push_back({index, 1});
}

// ---- the programs ----

/// Compute: every storage buffer load, store and atomic on descriptor 0 at a lane's offset (and an immediate one), descriptor
/// 1 (bound whole in every variant) beside it. exchange64: also StorageAtomicExchange64, whose fallback without 64-bit atomics
/// stores a u64 through a u32x2 pointer (invalid SPIR-V before this change too; the renderer always has 64-bit atomics)
void build_storage(Fixture& f, bool exchange64) {
    IR::Block& b{f.block()};
    f.program.stage = Stage::Compute;
    f.program.workgroup_size = {64, 1, 1};
    f.single(b);
    IR::IREmitter ir{b};
    const IR::U32 lane{ir.LocalInvocationIdX()};
    const IR::U32 at{ir.ShiftLeftLogical(lane, ir.Imm32(4u))};
    const IR::U32 at3{ir.IAdd(at, ir.Imm32(3u))};
    const IR::U32 at2{ir.IAdd(at, ir.Imm32(2u))};
    const IR::Value d0{ir.Imm32(0u)}, d1{ir.Imm32(1u)};
    using Op = IR::Opcode;
    const IR::Value word{append(b, Op::LoadStorage32, {d0, at})};
    append(b, Op::LoadStorageU8, {d0, at3});
    append(b, Op::LoadStorageS8, {d0, at3});
    append(b, Op::LoadStorageU16, {d0, at2});
    append(b, Op::LoadStorageS16, {d0, at2});
    const IR::Value pair{append(b, Op::LoadStorage64, {d0, at})};
    const IR::Value quad{append(b, Op::LoadStorage128, {d0, at})};
    append(b, Op::WriteStorage32, {d0, ir.Imm32(64u), word});   // (an immediate offset)
    append(b, Op::WriteStorageU8, {d0, at3, word});
    append(b, Op::WriteStorageS8, {d0, at3, word});
    append(b, Op::WriteStorageU16, {d0, at2, word});
    append(b, Op::WriteStorageS16, {d0, at2, word});
    append(b, Op::WriteStorage64, {d0, at, pair});
    append(b, Op::WriteStorage128, {d0, at, quad});
    for (const Op op : {Op::StorageAtomicIAdd32, Op::StorageAtomicSMin32, Op::StorageAtomicUMin32, Op::StorageAtomicSMax32,
                        Op::StorageAtomicUMax32, Op::StorageAtomicInc32, Op::StorageAtomicDec32, Op::StorageAtomicAnd32,
                        Op::StorageAtomicOr32, Op::StorageAtomicXor32, Op::StorageAtomicExchange32})
        append(b, op, {d0, at, word});
    append(b, Op::StorageAtomicCompareExchange32, {d0, at, word, ir.Imm32(7u)});
    for (const Op op : {Op::StorageAtomicIAdd64, Op::StorageAtomicSMin64, Op::StorageAtomicUMin64, Op::StorageAtomicSMax64,
                        Op::StorageAtomicUMax64, Op::StorageAtomicAnd64, Op::StorageAtomicOr64, Op::StorageAtomicXor64})
        append(b, op, {d0, at, ir.Imm64(u64{5})});
    if (exchange64) append(b, Op::StorageAtomicExchange64, {d0, at, ir.Imm64(u64{5})});
    append(b, Op::StorageAtomicIAdd32x2, {d0, at, pair});
    append(b, Op::StorageAtomicExchange32x2, {d0, at, pair});
    append(b, Op::StorageAtomicAddF32, {d0, at, ir.Imm32(1.0f)});
    const IR::Value floats{ir.CompositeConstruct(ir.Imm32(1.0f), ir.Imm32(2.0f))};
    append(b, Op::StorageAtomicAddF32x2, {d0, at, floats});
    append(b, Op::StorageAtomicMinF32x2, {d0, at, floats});
    append(b, Op::StorageAtomicMaxF32x2, {d0, at, floats});
    append(b, Op::WriteStorage32, {d1, at, append(b, Op::LoadStorage32, {d1, at})});
    IR::IREmitter tail{b};
    tail.Epilogue();
    f.finish();
    TestEnvironment env{Stage::Compute, f.program.workgroup_size};
    Optimization::CollectShaderInfoPass(env, f.program);
    f.program.info.storage_buffers_descriptors.push_back({0, 0x10, 1, true});
    f.program.info.storage_buffers_descriptors.push_back({0, 0x20, 1, true});
}

/// A fragment stage's storage buffer read and write (a graphics stage: no page table, no PhysicalStorageBuffer)
void build_fragment(Fixture& f) {
    IR::Block& b{f.block()};
    f.program.stage = Stage::Fragment;
    f.single(b);
    IR::IREmitter ir{b};
    const IR::U32 at{ir.ShiftLeftLogical(IR::U32{ir.GetCbuf(ir.Imm32(0u), ir.Imm32(0x40u))}, ir.Imm32(2u))};
    const IR::Value d0{ir.Imm32(0u)};
    append(b, IR::Opcode::WriteStorage32, {d0, ir.IAdd(at, ir.Imm32(4u)), append(b, IR::Opcode::LoadStorage32, {d0, at})});
    IR::IREmitter tail{b};
    tail.Epilogue();
    f.finish();
    TestEnvironment env{Stage::Fragment, {1, 1, 1}};
    Optimization::CollectShaderInfoPass(env, f.program);
    add_cbuf(f.program.info, 0);
    f.program.info.used_constant_buffer_types |= IR::Type::U32;
    f.program.info.storage_buffers_descriptors.push_back({0, 0x10, 1, true});
}

/// Compute: global accesses no storage buffer was tracked to, searched in descriptor 0 (c3+0x10, a native candidate when
/// native_global_bounds) and descriptor 1, a table of four entries at c0+0x40
void build_global(Fixture& f, bool native_bounds) {
    IR::Block& b{f.block()};
    f.program.stage = Stage::Compute;
    f.program.workgroup_size = {64, 1, 1};
    f.single(b);
    IR::IREmitter ir{b};
    const IR::U64 base{ir.PackUint2x32(ir.CompositeConstruct(ir.GetCbuf(ir.Imm32(3u), ir.Imm32(0x80u)),
                                                              ir.GetCbuf(ir.Imm32(3u), ir.Imm32(0x84u))))};
    const IR::U64 address{ir.IAdd(base, ir.UConvert(64, IR::U32{ir.ShiftLeftLogical(ir.LocalInvocationIdX(), ir.Imm32(4u))}))};
    const IR::U32 word{ir.LoadGlobal32(address)};
    const IR::Value pair{ir.LoadGlobal64(address)};
    const IR::Value quad{ir.LoadGlobal128(address)};
    ir.WriteGlobal32(address, word);
    ir.WriteGlobal64(address, pair);
    ir.WriteGlobal128(address, quad);
    ir.WriteGlobalU8(address, word);
    (void)ir.GlobalAtomicIAdd(address, word);
    (void)ir.GlobalAtomicCompareExchange(address, word, ir.Imm32(3u));
    (void)ir.GlobalAtomicF32Add(address, ir.Imm32(1.0f));
    ir.Epilogue();
    f.finish();
    TestEnvironment env{Stage::Compute, f.program.workgroup_size};
    Optimization::CollectShaderInfoPass(env, f.program);
    add_cbuf(f.program.info, 0);   // (c3 the program reads; c0 the table's, read by the back end alone)
    add_cbuf(f.program.info, 3);
    f.program.info.used_constant_buffer_types |= IR::Type::U32 | IR::Type::U32x2;
    f.program.info.storage_buffers_descriptors.push_back({3, 0x10, 1, true});
    f.program.info.storage_buffers_descriptors.push_back({0, 0x40, 4, true});
    f.program.info.native_global_bounds = native_bounds;
}

/// Compute: a uniform texel buffer's fetch and size, a storage texel buffer's read, write and atomics
void build_texel(Fixture& f) {
    IR::Block& b{f.block()};
    f.program.stage = Stage::Compute;
    f.program.workgroup_size = {64, 1, 1};
    f.single(b);
    IR::IREmitter ir{b};
    const IR::U32 texel{ir.IAdd(ir.LocalInvocationIdX(), IR::U32{ir.GetCbuf(ir.Imm32(0u), ir.Imm32(0x40u))})};
    IR::TextureInstInfo texbuf{};
    texbuf.type.Assign(TextureType::Buffer);
    IR::TextureInstInfo imgbuf{};
    imgbuf.type.Assign(TextureType::Buffer);
    imgbuf.image_format.Assign(ImageFormat::R32_UINT);
    const IR::Value zero{ir.Imm32(0u)};
    using Op = IR::Opcode;
    const IR::Value fetched{append(b, Op::ImageFetch, {zero, texel, IR::Value{}, zero, IR::Value{}}, texbuf.raw)};
    const IR::Value size{append(b, Op::ImageQueryDimensions, {zero, zero, IR::Value{true}}, texbuf.raw)};
    const IR::Value read{append(b, Op::ImageRead, {zero, texel}, imgbuf.raw)};
    IR::IREmitter mid{b};
    const IR::Value color{mid.CompositeConstruct(mid.CompositeExtract(read, 0), mid.BitCast<IR::U32>(IR::F32{mid.CompositeExtract(fetched, 1)}),
                                                 mid.CompositeExtract(size, 0), mid.Imm32(1u))};
    append(b, Op::ImageWrite, {zero, texel, color}, imgbuf.raw);
    append(b, Op::ImageAtomicIAdd32, {zero, texel, mid.Imm32(1u)}, imgbuf.raw);
    append(b, Op::ImageAtomicExchange32, {zero, texel, mid.Imm32(2u)}, imgbuf.raw);
    IR::IREmitter tail{b};
    tail.Epilogue();
    f.finish();
    TestEnvironment env{Stage::Compute, f.program.workgroup_size};
    Optimization::CollectShaderInfoPass(env, f.program);
    add_cbuf(f.program.info, 0);
    f.program.info.used_constant_buffer_types |= IR::Type::U32;
    f.program.info.texture_buffer_descriptors.push_back({.has_secondary = false, .cbuf_index = 0, .cbuf_offset = 0x80,
                                                         .shift_left = 0, .secondary_cbuf_index = 0, .secondary_cbuf_offset = 0,
                                                         .secondary_shift_left = 0, .count = 1, .size_shift = 0});
    f.program.info.image_buffer_descriptors.push_back({.format = ImageFormat::R32_UINT, .is_written = true, .is_read = true,
                                                       .is_integer = true, .cbuf_index = 0, .cbuf_offset = 0x88, .count = 1,
                                                       .size_shift = 2});
    f.program.info.uses_image_buffers = true;
}

/// (the GPU probe's arm E, reports/SegmentProbe-files) Compute, 64 lanes: w = workgroup * 64 + lane; c0 word 0: words, word 1:
/// mode. Mode 0: out[w] = segmented[w]; mode 1: segmented[w] = out[w]; for w < words. Descriptor 0 the segmented buffer,
/// 1 the output, each read and written as 32-bit words. (The probe pins this module's SHA-256: change it only with SegProbe)
void build_arm_e(Fixture& f) {
    IR::Block& entry{f.block()};
    IR::Block& copy_out{f.block()};
    IR::Block& middle{f.block()};
    IR::Block& copy_in{f.block()};
    IR::Block& end{f.block()};
    f.program.stage = Stage::Compute;
    f.program.workgroup_size = {64, 1, 1};
    f.program.blocks = {&entry, &copy_out, &middle, &copy_in, &end};
    f.program.post_order_blocks = {&end, &copy_in, &middle, &copy_out, &entry};
    IR::IREmitter ir{entry};
    const IR::U32 w{ir.IAdd(ir.IMul(ir.WorkgroupIdX(), ir.Imm32(64u)), ir.LocalInvocationIdX())};
    const IR::U32 words{ir.GetCbuf(ir.Imm32(0u), ir.Imm32(0u))};
    const IR::U32 mode{ir.GetCbuf(ir.Imm32(0u), ir.Imm32(4u))};
    const IR::U1 inside{ir.ILessThan(w, words, false)};
    const IR::U1 out_cond{ir.ConditionRef(ir.LogicalAnd(inside, ir.IEqual(mode, ir.Imm32(0u))))};
    const IR::U1 in_cond{ir.ConditionRef(ir.LogicalAnd(inside, ir.IEqual(mode, ir.Imm32(1u))))};
    const IR::U32 at{ir.ShiftLeftLogical(w, ir.Imm32(2u))};
    entry.AddBranch(&copy_out);
    entry.AddBranch(&middle);
    copy_out.AddBranch(&middle);
    middle.AddBranch(&copy_in);
    middle.AddBranch(&end);
    copy_in.AddBranch(&end);
    const IR::Value seg{ir.Imm32(0u)}, out{ir.Imm32(1u)};
    append(copy_out, IR::Opcode::WriteStorage32, {out, at, append(copy_out, IR::Opcode::LoadStorage32, {seg, at})});
    append(copy_in, IR::Opcode::WriteStorage32, {seg, at, append(copy_in, IR::Opcode::LoadStorage32, {out, at})});
    f.node(entry);
    IR::AbstractSyntaxNode n{};
    n.type = IR::AbstractSyntaxNode::Type::If;
    n.data.if_node = {out_cond, &copy_out, &middle};
    f.program.syntax_list.push_back(n);
    f.node(copy_out);
    n = {};
    n.type = IR::AbstractSyntaxNode::Type::EndIf;
    n.data.end_if.merge = &middle;
    f.program.syntax_list.push_back(n);
    f.node(middle);
    n = {};
    n.type = IR::AbstractSyntaxNode::Type::If;
    n.data.if_node = {in_cond, &copy_in, &end};
    f.program.syntax_list.push_back(n);
    f.node(copy_in);
    n = {};
    n.type = IR::AbstractSyntaxNode::Type::EndIf;
    n.data.end_if.merge = &end;
    f.program.syntax_list.push_back(n);
    f.node(end);
    IR::IREmitter tail{end};
    tail.Epilogue();
    f.finish();
    TestEnvironment env{Stage::Compute, f.program.workgroup_size};
    Optimization::CollectShaderInfoPass(env, f.program);
    add_cbuf(f.program.info, 0);
    f.program.info.used_constant_buffer_types |= IR::Type::U32;
    f.program.info.storage_buffers_descriptors.push_back({0, 0x10, 1, true});
    f.program.info.storage_buffers_descriptors.push_back({0, 0x20, 1, true});
}

#ifndef SEG_SHADER_BASE
// ---- the checks of a segmented module against its plain one ----

struct Inst {
    spv::Op op;
    std::vector<u32> words;
};

struct Module {
    std::vector<Inst> insts;
    std::set<u32> capabilities;
    u32 addressing{};
    u32 entry{};
    std::map<u32, u32> constants;              // (32-bit integer constants)
    std::map<u32, std::pair<u32, u32>> pointers;   // (pointer type: storage class, pointee)
    std::map<u32, std::pair<u32, u32>> arrays;     // (array type: element, length constant)
    std::map<u32, u32> variable_types;         // (variable: its pointer type)
    std::map<u32, u32> bindings;               // (variable: its binding)
    std::map<u32, u32> function_of;            // (instruction index: the function it is in)
    std::map<u32, u32> controls;               // (function: its function control)
    std::map<u32, std::string> names;
};

Module parse(const std::vector<u32>& code) {
    Module m;
    u32 function{};
    for (size_t at = 5; at < code.size();) {
        const u32 count{code[at] >> 16};
        if (count == 0 || at + count > code.size()) throw std::runtime_error("bad SPIR-V");
        Inst inst{static_cast<spv::Op>(code[at] & 0xffff), std::vector<u32>(code.begin() + at + 1, code.begin() + at + count)};
        const auto& w{inst.words};
        switch (inst.op) {
        case spv::Op::OpCapability: m.capabilities.insert(w[0]); break;
        case spv::Op::OpMemoryModel: m.addressing = w[0]; break;
        case spv::Op::OpEntryPoint: m.entry = w[1]; break;
        case spv::Op::OpConstant: m.constants[w[1]] = w[2]; break;
        case spv::Op::OpTypePointer: m.pointers[w[0]] = {w[1], w[2]}; break;
        case spv::Op::OpTypeArray: m.arrays[w[0]] = {w[1], w[2]}; break;
        case spv::Op::OpVariable: m.variable_types[w[1]] = w[0]; break;
        case spv::Op::OpDecorate:
            if (w[1] == static_cast<u32>(spv::DecorationBinding)) m.bindings[w[0]] = w[2];
            break;
        case spv::Op::OpName: m.names[w[0]] = reinterpret_cast<const char*>(w.data() + 1); break;
        case spv::Op::OpFunction:
            function = w[1];
            m.controls[function] = w[2];
            break;
        case spv::Op::OpFunctionEnd: function = 0; break;
        default: break;
        }
        m.function_of[static_cast<u32>(m.insts.size())] = function;
        m.insts.push_back(std::move(inst));
        at += count;
    }
    return m;
}

/// A descriptor bound as pieces: its binding, the plain module's element count there (1 for a single descriptor), the pieces
/// array's, and how its pieces are measured
struct Expect {
    u32 binding;
    u32 plain_count;
    u32 seg_count;
    bool image;
};

std::set<u32> variables_at(const Module& m, u32 binding) {
    std::set<u32> out;
    for (const auto& [variable, b] : m.bindings)
        if (b == binding && m.variable_types.contains(variable)) out.insert(variable);
    return out;
}

u32 array_length(const Module& m, u32 variable) {   // (0: not an array)
    const auto pointer{m.pointers.find(m.variable_types.at(variable))};
    if (pointer == m.pointers.end()) return 0;
    const auto array{m.arrays.find(pointer->second.second)};
    return array == m.arrays.end() ? 0 : m.constants.at(array->second.second);
}

void check(const std::string& name, const std::vector<u32>& plain_code, const std::vector<u32>& seg_code,
           const std::vector<Expect>& expects, bool dynamic_pieces, bool helpers_from_main) {
    const Module plain{parse(plain_code)}, seg{parse(seg_code)};
    if (plain.capabilities != seg.capabilities) fail(name, "capabilities differ from the plain module's");
    if (plain.addressing != seg.addressing) fail(name, "addressing model differs from the plain module's");
    std::set<u32> plain_bindings, seg_bindings;
    for (const auto& [v, b] : plain.bindings) plain_bindings.insert(b);
    for (const auto& [v, b] : seg.bindings) seg_bindings.insert(b);
    if (plain_bindings != seg_bindings) fail(name, "binding numbers differ from the plain module's");
    const bool psb{seg.capabilities.contains(static_cast<u32>(spv::CapabilityPhysicalStorageBufferAddresses))};
    size_t helpers{};
    for (const auto& [function, title] : seg.names)
        if (title.rfind("seg_", 0) == 0) {
            ++helpers;
            if (seg.controls.at(function) != static_cast<u32>(spv::FunctionControlDontInlineMask))
                fail(name, title + " is not DontInline");
        }
    if (helpers_from_main && helpers == 0) fail(name, "no segmented helper");
    for (const Expect& e : expects) {
        const std::set<u32> plain_vars{variables_at(plain, e.binding)}, seg_vars{variables_at(seg, e.binding)};
        if (plain_vars.empty() || plain_vars.size() != seg_vars.size()) fail(name, "binding " + std::to_string(e.binding) + "'s variables");
        for (const u32 v : plain_vars)
            if (std::max(array_length(plain, v), 1u) != e.plain_count) fail(name, "plain binding " + std::to_string(e.binding) + " is an array");
        std::set<u32> reached;
        size_t measured{}, dynamic{}, from_main{};
        std::set<u32> loaded;   // (images loaded from a piece)
        std::set<u32> chains;   // (access chains into the pieces)
        for (const u32 v : seg_vars) {
            if (array_length(seg, v) != e.seg_count)
                fail(name, "binding " + std::to_string(e.binding) + " is not an array of " + std::to_string(e.seg_count));
        }
        for (size_t i = 0; i < seg.insts.size(); ++i) {
            const Inst& inst{seg.insts[i]};
            if (inst.op == spv::Op::OpAccessChain && inst.words.size() >= 4 && seg_vars.contains(inst.words[2])) {
                chains.insert(inst.words[1]);
                const auto constant{seg.constants.find(inst.words[3])};
                if (constant == seg.constants.end()) ++dynamic;
                else if (constant->second >= e.seg_count) fail(name, "a piece index past the array");
                else reached.insert(constant->second);
                if (seg.function_of.at(static_cast<u32>(i)) == seg.entry) ++from_main;
            }
        }
        for (const Inst& inst : seg.insts) {
            if (inst.op == spv::Op::OpLoad && inst.words.size() >= 3 && chains.contains(inst.words[2])) loaded.insert(inst.words[1]);
            if (!e.image && inst.op == spv::Op::OpArrayLength && chains.contains(inst.words[2])) ++measured;
            if (e.image && inst.op == spv::Op::OpImageQuerySize && loaded.contains(inst.words[2])) ++measured;
        }
        if (dynamic && !dynamic_pieces) fail(name, "a piece indexed dynamically");
        if (!dynamic_pieces && reached.size() != e.seg_count) fail(name, "not every piece reached by a constant index");
        if (measured == 0) fail(name, "the pieces are not measured");
        if (helpers_from_main && from_main && !e.image) fail(name, "main reaches a storage piece itself, not through its helper");
        std::printf("%s binding %u: %u -> %u descriptors, %zu of them by constant index, %zu dynamic, %zu measured, psb=%d\n",
                    name.c_str(), e.binding, e.plain_count, e.seg_count, reached.size(), dynamic, measured, psb ? 1 : 0);
    }
    std::printf("%s: %zu helpers, capabilities and addressing as plain\n", name.c_str(), helpers);
}
#endif

/// One program, plain and with its descriptors in pieces
void run_case(const std::string& name, const std::function<void(Fixture&)>& build, const Profile& profile,
              [[maybe_unused]] const std::vector<SegEntry>* segmented = nullptr,
              [[maybe_unused]] const std::vector<std::pair<u32, std::pair<u32, u32>>>& expect = {}, [[maybe_unused]] bool image = false,
              [[maybe_unused]] bool dynamic_pieces = false, [[maybe_unused]] bool helpers_from_main = true) {
    std::vector<u32> plain;
    {
        Fixture f;
        build(f);
        plain = emit(f, profile, {});
        save("plain-" + name, plain);
    }
#ifndef SEG_SHADER_BASE
    if (!segmented) return;
    RuntimeInfo rt{};
    rt.segmented = *segmented;
    Fixture f;
    build(f);
    const std::vector<u32> seg{emit(f, profile, rt)};
    save("seg-" + name, seg);
    std::vector<Expect> expects;
    for (const auto& [binding, counts] : expect) expects.push_back({binding, counts.first, counts.second, image});
    check(name, plain, seg, expects, dynamic_pieces, helpers_from_main);
    {   // (and the same again: the helpers come out the same, in the same order)
        Fixture again;
        build(again);
        if (emit(again, profile, rt) != seg) fail(name, "a second emission differs");
    }
#endif
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: seg_shader_ir <output folder>\n");
        return 2;
    }
    out_dir = argv[1];
    std::filesystem::create_directories(out_dir);
    using Kind = SegEntry::Kind;
    try {
        const Profile renderer{renderer_profile()};
        Profile native_fadd{renderer};
        native_fadd.support_float32_atomic_add = true;
        Profile narrow{renderer};   // (no 8- or 16-bit storage, no 64-bit atomics: the loops and the fallbacks)
        narrow.support_int8 = narrow.support_int16 = false;
        narrow.support_storage_buffer_8bit = narrow.support_storage_buffer_16bit = false;
        narrow.support_uniform_and_storage_buffer_8bit = narrow.support_uniform_and_storage_buffer_16bit = false;
        narrow.support_int64_atomics = false;
        Profile aligned64{renderer};
        aligned64.min_ssbo_alignment = 64;
        const std::vector<SegEntry> storage{{Kind::Storage, 0, 3}};
        // (bindings: compute storage buffers from 0 without constant buffers, after c0 (and c3) with them)
        const auto storage_all{[](Fixture& f) { build_storage(f, true); }};
        run_case("storage", storage_all, renderer, &storage, {{0, {1, 3}}});
        run_case("storage-native-fadd", storage_all, native_fadd, &storage, {{0, {1, 3}}});
        run_case("storage-narrow", [](Fixture& f) { build_storage(f, false); }, narrow, &storage, {{0, {1, 3}}});
        const std::vector<SegEntry> two{{Kind::Storage, 0, 2}};
        run_case("fragment", build_fragment, renderer, &two, {{1, {1, 2}}});
        const std::vector<SegEntry> global{{Kind::Storage, 0, 3}, {Kind::Table, 1, 2}};
        for (const bool native : {false, true})
            for (const bool loop : {false, true}) {
                Backend::SPIRV::global_table_loop = loop;
                const std::string name{std::string("global") + (native ? "-native" : "") + (loop ? "-loop" : "")};
                run_case(name, [native](Fixture& f) { build_global(f, native); }, renderer, &global, {{2, {1, 3}}, {3, {4, 8}}},
                         false, loop, false);
                Backend::SPIRV::global_table_loop = false;
            }
        run_case("global-aligned64", [](Fixture& f) { build_global(f, false); }, aligned64, &global, {{2, {1, 3}}, {3, {4, 8}}},
                 false, false, false);
        const std::vector<SegEntry> texel_tex{{Kind::TexBuf, 0, 3}};
        const std::vector<SegEntry> texel_img{{Kind::ImgBuf, 0, 2}};
        for (const bool bounds : {false, true}) {
            Backend::SPIRV::fetch_bounds = Backend::SPIRV::fetch_bounds_buffers = bounds;
            const std::string suffix{bounds ? "-bounds" : ""};
            run_case("texel-texbuf" + suffix, build_texel, renderer, &texel_tex, {{1, {1, 3}}}, true);
            run_case("texel-imgbuf" + suffix, build_texel, renderer, &texel_img, {{2, {1, 2}}}, true);
            Backend::SPIRV::fetch_bounds = Backend::SPIRV::fetch_bounds_buffers = false;
        }
        const std::vector<SegEntry> arm_e{{Kind::Storage, 0, 4}};
        run_case("arm-e", build_arm_e, renderer, &arm_e, {{1, {1, 4}}});
#ifndef SEG_SHADER_BASE
        // (arm E's module for the GPU probe: uniform buffer c0 at binding 0 {words, mode}, the 4 pieces at binding 1, the output
        // at binding 2, 64 lanes)
        std::filesystem::copy_file(out_dir / "seg-arm-e.spv", out_dir / "arm-e.spv", std::filesystem::copy_options::overwrite_existing);
        std::printf("ARM_E uniform_binding=0 segmented_binding=1 pieces=4 out_binding=2 local_size_x=64 words_offset=0 mode_offset=4\n");
        // (a descriptor named twice, and one that is not the program's: refused, not emitted)
        for (const auto& bad : {std::vector<SegEntry>{{Kind::Storage, 0, 2}, {Kind::Storage, 0, 3}},
                                std::vector<SegEntry>{{Kind::Table, 0, 2}}, std::vector<SegEntry>{{Kind::Storage, 9, 2}},
                                std::vector<SegEntry>{{Kind::Storage, 0, 0}}}) {
            Fixture f;
            build_storage(f, true);
            RuntimeInfo rt{};
            rt.segmented = bad;
            bool refused{};
            try {
                (void)emit(f, renderer, rt);
            } catch (const LogicError&) {
                refused = true;
            }
            if (!refused) fail("refusals", "a segmented list that does not fit was emitted");
        }
        std::printf("refusals: 4 lists that do not fit the program refused\n");
#endif
    } catch (const std::exception& e) {
        std::printf("FAIL: %s\n", e.what());
        return 1;
    }
    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
