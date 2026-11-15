// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) Descriptors bound as pieces (RuntimeInfo::segmented, reports/2026-11-14-full-range-design.md section 4) and texel codecs
// (RuntimeInfo::texel_codecs, reports/2026-11-14-texel-formats-design.md section 4) through the real back end, from synthetic IR:
// storage buffer loads, stores and atomics, the global memory fallbacks' searches (single buffers, native candidates and tables,
// written out and in the loop), and texel and image buffer fetches, size queries, reads, writes and atomics. Each program is
// emitted plain (nothing in pieces, no codec) and segmented. The plain modules are what the back end made before the fields
// existed: tests/test_seg_shader.py --base-tree builds this file against an older tree (SEG_SHADER_BASE: one without
// RuntimeInfo::segmented; TEXEL_CODEC_BASE: one without RuntimeInfo::texel_codecs) and compares them byte for byte. The
// segmented ones are checked here: each piece array at its descriptor's binding, every piece reached by a constant index, the
// pieces measured, the accesses in DontInline helpers, and the capabilities and addressing model the plain module's (no
// PhysicalStorageBuffer, no dynamic descriptor indexing). Each texel codec's module is checked for its carrier image types and
// tables, its decode and encode functions are run on the CPU (tests/spirv_run.h) against reference conversions written from the
// Vulkan specification (every input of the 8- and 16-bit formats, a large random set and the rounding boundaries for 32-bit
// ones), and its whole entry point is run over texel buffers held in memory, bound whole and as pieces. spirv-val runs in the
// driver.
//   seg_shader_ir <output folder>    writes plain-*.spv (and, without SEG_SHADER_BASE, seg-*.spv and arm-e.spv; and without
//                                    either base, codec-*.spv, codecseg-*.spv, texel-probe.spv and its probe-*.bin vectors)
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <random>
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

#if !defined(SEG_SHADER_BASE) && !defined(TEXEL_CODEC_BASE)
#define TEXEL_CODECS 1   // (this tree: RuntimeInfo::texel_codecs)
#include "spirv_run.h"
#endif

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

/// (texel codecs) Compute, 64 lanes, w = workgroup * 64 + lane: texel w of texture buffer 0 fetched, texel w of image buffer 0 read
/// (untyped) and texture buffer 0's size, to storage buffer 0, 48 bytes a lane (words 0-3 the fetch's bits, 4-7 the read, 8 the
/// size); then texel w of image buffer `written` written (untyped) with storage buffer 1's 16 bytes at 16w. written 1: a second image
/// buffer, only written (the codec modules); written 0: image buffer 0, read and then written (the GPU probe's module). Bindings:
/// storage buffer 0 at 0, 1 at 1, the texture buffer at 2, the image buffers from 3
void build_texel_codec(Fixture& f, u32 written) {
    IR::Block& b{f.block()};
    f.program.stage = Stage::Compute;
    f.program.workgroup_size = {64, 1, 1};
    f.single(b);
    IR::IREmitter ir{b};
    const IR::U32 w{ir.IAdd(ir.IMul(ir.WorkgroupIdX(), ir.Imm32(64u)), ir.LocalInvocationIdX())};
    IR::TextureInstInfo texbuf{};
    texbuf.type.Assign(TextureType::Buffer);
    IR::TextureInstInfo read{};
    read.type.Assign(TextureType::Buffer);
    read.image_format.Assign(ImageFormat::Typeless);
    IR::TextureInstInfo write{read};
    write.descriptor_index.Assign(written);
    const IR::Value zero{ir.Imm32(0u)};
    using Op = IR::Opcode;
    const IR::Value fetched{append(b, Op::ImageFetch, {zero, w, IR::Value{}, zero, IR::Value{}}, texbuf.raw)};
    const IR::Value size{append(b, Op::ImageQueryDimensions, {zero, zero, IR::Value{true}}, texbuf.raw)};
    const IR::Value got{append(b, Op::ImageRead, {zero, w}, read.raw)};
    const IR::U32 out{ir.IMul(w, ir.Imm32(48u))};
    const IR::Value fetched_bits{ir.CompositeConstruct(ir.BitCast<IR::U32>(IR::F32{ir.CompositeExtract(fetched, 0)}),
                                                       ir.BitCast<IR::U32>(IR::F32{ir.CompositeExtract(fetched, 1)}),
                                                       ir.BitCast<IR::U32>(IR::F32{ir.CompositeExtract(fetched, 2)}),
                                                       ir.BitCast<IR::U32>(IR::F32{ir.CompositeExtract(fetched, 3)}))};
    append(b, Op::WriteStorage128, {zero, out, fetched_bits});
    append(b, Op::WriteStorage128, {zero, ir.IAdd(out, ir.Imm32(16u)), got});
    append(b, Op::WriteStorage32, {zero, ir.IAdd(out, ir.Imm32(32u)), ir.CompositeExtract(size, 0)});
    const IR::Value color{append(b, Op::LoadStorage128, {ir.Imm32(1u), ir.ShiftLeftLogical(w, ir.Imm32(4u))})};
    append(b, Op::ImageWrite, {zero, w, color}, write.raw);
    ir.Epilogue();
    f.finish();
    TestEnvironment env{Stage::Compute, f.program.workgroup_size};
    Optimization::CollectShaderInfoPass(env, f.program);
    f.program.info.storage_buffers_descriptors.push_back({0, 0x10, 1, true});
    f.program.info.storage_buffers_descriptors.push_back({0, 0x20, 1, false});
    f.program.info.texture_buffer_descriptors.push_back({.has_secondary = false, .cbuf_index = 0, .cbuf_offset = 0x80,
                                                         .shift_left = 0, .secondary_cbuf_index = 0, .secondary_cbuf_offset = 0,
                                                         .secondary_shift_left = 0, .count = 1, .size_shift = 0});
    f.program.info.image_buffer_descriptors.push_back({.format = ImageFormat::Typeless, .is_written = written == 0, .is_read = true,
                                                       .is_integer = false, .cbuf_index = 0, .cbuf_offset = 0x88, .count = 1,
                                                       .size_shift = 0});
    if (written == 1)
        f.program.info.image_buffer_descriptors.push_back({.format = ImageFormat::Typeless, .is_written = true, .is_read = false,
                                                           .is_integer = false, .cbuf_index = 0, .cbuf_offset = 0x90, .count = 1,
                                                           .size_shift = 0});
    f.program.info.uses_image_buffers = true;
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

#ifdef TEXEL_CODECS
// ---- texel codecs (RuntimeInfo::texel_codecs): the modules' structure, and their functions and entry points run on the CPU ----

using spirv_run::Val;

u32 float_bits(float f) {
    u32 u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}
float bits_float(u32 u) {
    float f;
    std::memcpy(&f, &u, sizeof f);
    return f;
}

// The reference conversions, written from the Vulkan specification's text (Fixed-Point Data Conversions, Conversion to RGBA, the
// formats' bit layouts) and nothing of the back end's: a b-bit unsigned normalized code c reads c / (2^b - 1), one IEEE float
// division; an 8-bit signed one max(c / 127, -1); a float written is clamped to [0, 1] ([-1, 1]) and times 2^b - 1 (exact in a
// double), rounded to the nearest integer, halfway to the even one (std::nearbyint), NaN 0
u32 ref_unorm(u32 code, u32 bits) {
    return float_bits(static_cast<float>(code) / static_cast<float>((1u << bits) - 1));
}
u32 ref_snorm8(u32 code) {
    const int s{static_cast<int>(static_cast<std::int8_t>(static_cast<std::uint8_t>(code)))};
    return float_bits(std::max(static_cast<float>(s) / 127.0f, -1.0f));
}
u32 ref_quantize(u32 value, u32 bits) {
    const float f{bits_float(value)};
    if (std::isnan(f)) return 0;
    return static_cast<u32>(std::nearbyint(std::clamp(static_cast<double>(f), 0.0, 1.0) * static_cast<double>((1u << bits) - 1)));
}
u32 ref_snorm8_encode(u32 value) {
    const float f{bits_float(value)};
    if (std::isnan(f)) return 0;
    return static_cast<u32>(static_cast<int>(std::nearbyint(std::clamp(static_cast<double>(f), -1.0, 1.0) * 127.0))) & 0xffu;
}
u32 sign_extend8(u32 code) {
    return static_cast<u32>(static_cast<int>(static_cast<std::int8_t>(static_cast<std::uint8_t>(code))));
}
/// A 16-bit packed format's fields from bit 0 up: (component, r g b a as 0 1 2 3; its bits), from VkFormat's layouts
std::vector<std::pair<int, u32>> packed_fields(TexelCodec codec) {
    switch (codec) {
    case TexelCodec::R5G6B5: return {{2, 5}, {1, 6}, {0, 5}};             // (R5G6B5_UNORM_PACK16: R 15..11, G 10..5, B 4..0)
    case TexelCodec::B5G6R5: return {{0, 5}, {1, 6}, {2, 5}};             // (B 15..11, G 10..5, R 4..0)
    case TexelCodec::A1R5G5B5: return {{2, 5}, {1, 5}, {0, 5}, {3, 1}};   // (A 15, R 14..10, G 9..5, B 4..0)
    case TexelCodec::B5G5R5A1: return {{3, 1}, {0, 5}, {1, 5}, {2, 5}};   // (B 15..11, G 10..6, R 5..1, A 0)
    case TexelCodec::A4B4G4R4: return {{0, 4}, {1, 4}, {2, 4}, {3, 4}};   // (A 15..12, B 11..8, G 7..4, R 3..0)
    default: return {};
    }
}
/// What a view of the format reads for these elements: the components' bits, a missing alpha 1.0 (an integer format's 1)
std::array<u32, 4> ref_decode(TexelCodec codec, const std::array<u32, 3>& e) {
    const u32 one{float_bits(1.0f)};
    switch (codec) {
    case TexelCodec::Rgb32Float: return {e[0], e[1], e[2], one};
    case TexelCodec::Rgb8Unorm: return {ref_unorm(e[0], 8), ref_unorm(e[1], 8), ref_unorm(e[2], 8), one};
    case TexelCodec::Rgb8Snorm: return {ref_snorm8(e[0]), ref_snorm8(e[1]), ref_snorm8(e[2]), one};
    case TexelCodec::Rgb8Uint: return {e[0], e[1], e[2], 1};
    case TexelCodec::Rgb8Sint: return {sign_extend8(e[0]), sign_extend8(e[1]), sign_extend8(e[2]), 1};
    default: {
        std::array<u32, 4> c{0, 0, 0, one};
        u32 at{};
        for (const auto& [component, bits] : packed_fields(codec)) {
            c[component] = ref_unorm((e[0] >> at) & ((1u << bits) - 1), bits);
            at += bits;
        }
        return c;
    }
    }
}
/// What a view of the format writes for these components' bits: the elements (one for a packed format)
std::array<u32, 3> ref_encode(TexelCodec codec, const std::array<u32, 4>& c) {
    switch (codec) {
    case TexelCodec::Rgb32Float: return {c[0], c[1], c[2]};
    case TexelCodec::Rgb8Unorm: return {ref_quantize(c[0], 8), ref_quantize(c[1], 8), ref_quantize(c[2], 8)};
    case TexelCodec::Rgb8Snorm: return {ref_snorm8_encode(c[0]), ref_snorm8_encode(c[1]), ref_snorm8_encode(c[2])};
    case TexelCodec::Rgb8Uint:
    case TexelCodec::Rgb8Sint: return {c[0] & 0xffu, c[1] & 0xffu, c[2] & 0xffu};
    default: {
        u32 word{}, at{};
        for (const auto& [component, bits] : packed_fields(codec)) {
            word |= ref_quantize(c[component], bits) << at;
            at += bits;
        }
        return {word, 0, 0};
    }
    }
}
u32 element_max(TexelCodec codec) {
    const u32 bytes{TexelCarrierBytes(codec)};
    return bytes == 4 ? 0xffffffffu : (1u << (8 * bytes)) - 1;
}

/// Float bits a write is tried with: zeros, ones, infinities, NaNs with payloads, denormals, the largest and the neighbours of
/// 1.0, and every rounding boundary of 1, 15, 31, 63, 127 and 255 steps ((k + 1/2) / steps) with the four floats either side,
/// positive and negative
std::vector<u32> write_values() {
    std::vector<u32> v{0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x3f000000, 0xbf000000, 0x7f800000, 0xff800000, 0x7fc00000,
                       0xffc00000, 0x7f800001, 0xff800001, 0x7fffffff, 0xffffffff, 0x00000001, 0x80000001, 0x007fffff, 0x807fffff,
                       0x00800000, 0x80800000, 0x3f7fffff, 0x3f800001, 0xbf7fffff, 0xbf800001, 0x7f7fffff, 0xff7fffff, 0x3b800000,
                       0x3b808081, 0x3c010204, 0x40000000, 0xc0000000, 0x00000080, 0x000000ff, 0x0000ff00, 0x12345678, 0x87654321};
    for (const u32 steps : {1u, 15u, 31u, 63u, 127u, 255u}) {
        for (u32 k = 0; k < steps; ++k) {
            const float middle{static_cast<float>((k + 0.5) / steps)};
            float x{middle};
            for (int i = 0; i < 4; ++i) x = std::nextafter(x, 0.0f);
            for (int i = 0; i < 9; ++i, x = std::nextafter(x, 2.0f)) {
                v.push_back(float_bits(x));
                v.push_back(float_bits(-x));
            }
        }
    }
    return v;
}

/// Every decode and encode of codec's module run on the CPU against the reference: decode on every input of the 8- and 16-bit
/// formats (each of the 2^24 texels of the 3 x 8-bit ones, each 16-bit word) and, for the 32-bit one, every combination of the
/// specials and a large random set; the bits above an element's width ignored; encode on the specials and boundaries in every
/// component, a large random set over all float bits and one in [0, 1] and [-1, 0]; and every code decoded and encoded again
/// itself (but the 8-bit signed -128, which reads -1.0 and writes -127)
void test_codec_functions(const std::string& name, const std::vector<u32>& code, TexelCodec codec) {
    spirv_run::Machine m{code};
    const std::string suffix{TexelCodecName(codec)};
    const u32 decode{m.FunctionNamed("texel_decode_" + suffix)};
    const u32 encode{m.FunctionNamed("texel_encode_" + suffix)};
    if (!decode || !encode) {
        fail(name, "no texel_decode_" + suffix + " or texel_encode_" + suffix);
        return;
    }
    const u32 k{TexelCarrierElements(codec)};
    const u32 top{element_max(codec)};
    size_t decodes{}, encodes{}, wrong{};
    const auto report{[&](const char* what, const std::array<u32, 4>& in, const std::array<u32, 4>& got, const std::array<u32, 4>& want) {
        if (wrong++ < 10)
            std::printf("  %s %s of %08x %08x %08x %08x: %08x %08x %08x %08x, not %08x %08x %08x %08x\n", name.c_str(), what, in[0], in[1],
                        in[2], in[3], got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
    }};
    std::vector<Val> elements(k);
    const auto decoded{[&](const std::array<u32, 3>& e) {
        for (u32 j = 0; j < k; ++j) elements[j].w[0] = e[j];
        ++decodes;
        return m.Call(decode, elements).w;
    }};
    std::vector<Val> color(1);
    const auto encoded{[&](const std::array<u32, 4>& c) {
        color[0].w = c;
        ++encodes;
        const Val v{m.Call(encode, color)};
        return k == 1 ? std::array<u32, 3>{v.w[0], 0, 0} : std::array<u32, 3>{v.w[0], v.w[1], v.w[2]};
    }};
    const auto check_decode{[&](const std::array<u32, 3>& e) {
        const std::array<u32, 4> got{decoded(e)}, want{ref_decode(codec, e)};
        if (got != want) report("decode", {e[0], e[1], e[2], 0}, got, want);
    }};
    const auto check_encode{[&](const std::array<u32, 4>& c) {
        const std::array<u32, 3> got{encoded(c)}, want{ref_encode(codec, c)};
        if (got != want) report("encode", c, {got[0], got[1], got[2], 0}, {want[0], want[1], want[2], 0});
    }};
    std::mt19937 rng{0x7e7ec0deu + static_cast<u32>(codec)};
    const std::vector<u32> specials{write_values()};
    if (k == 1) {
        for (u32 word = 0; word <= 0xffff; ++word) check_decode({word, 0, 0});
    } else if (codec != TexelCodec::Rgb32Float) {
        for (u32 t = 0; t < (1u << 24); ++t) check_decode({t & 0xff, (t >> 8) & 0xff, t >> 16});
    } else {
        for (size_t a = 0; a < 36; ++a)
            for (size_t b = 0; b < 36; ++b)
                for (size_t c = 0; c < 36; ++c) check_decode({specials[a], specials[b], specials[c]});
        for (u32 i = 0; i < (1u << 18); ++i) check_decode({static_cast<u32>(rng()), static_cast<u32>(rng()), static_cast<u32>(rng())});
    }
    if (top != 0xffffffffu) {
        for (u32 i = 0; i < 4096; ++i) {
            std::array<u32, 3> e{}, high{};
            for (u32 j = 0; j < 3; ++j) e[j] = static_cast<u32>(rng()) & top, high[j] = e[j] | (static_cast<u32>(rng()) & ~top);
            if (decoded(high) != decoded(e)) report("decode (bits above the element)", {high[0], high[1], high[2], 0}, decoded(high), decoded(e));
        }
    }
    const auto pick{[&] { return specials[static_cast<u32>(rng()) % specials.size()]; }};
    for (const u32 value : specials) {
        for (u32 p = 0; p < 4; ++p) {
            std::array<u32, 4> c{pick(), pick(), pick(), pick()};
            c[p] = value;
            check_encode(c);
        }
    }
    const auto random_in{[&](u32 low, u32 high) { return low + static_cast<u32>(rng()) % (high - low + 1); }};
    for (u32 i = 0; i < (1u << 18); ++i)
        check_encode({static_cast<u32>(rng()), static_cast<u32>(rng()), static_cast<u32>(rng()), static_cast<u32>(rng())});
    for (u32 i = 0; i < (1u << 18); ++i)
        check_encode({random_in(0, 0x3f800000), random_in(0, 0x3f800000), random_in(0, 0x3f800000), random_in(0, 0x3f800000)});
    for (u32 i = 0; i < (1u << 16); ++i)
        check_encode({random_in(0x80000000, 0xbf800000), random_in(0x80000000, 0xbf800000), random_in(0x80000000, 0xbf800000),
                      random_in(0x80000000, 0xbf800000)});
    size_t round_trips{};
    const auto round_trip{[&](const std::array<u32, 3>& e) {
        const std::array<u32, 4> c{decoded(e)};
        const std::array<u32, 3> again{encoded(c)};
        std::array<u32, 3> want{e};
        if (codec == TexelCodec::Rgb8Snorm)
            for (u32& x : want) x = x == 0x80 ? 0x81 : x;
        ++round_trips;
        if (again != want) report("round trip", {e[0], e[1], e[2], 0}, {again[0], again[1], again[2], 0}, {want[0], want[1], want[2], 0});
    }};
    if (k == 1) {
        for (u32 word = 0; word <= 0xffff; ++word) round_trip({word, 0, 0});
    } else if (codec != TexelCodec::Rgb32Float) {
        for (u32 c = 0; c < 256; ++c) round_trip({c, (c + 85) & 0xff, (c + 170) & 0xff});
    } else {
        for (u32 i = 0; i < (1u << 16); ++i) round_trip({static_cast<u32>(rng()), static_cast<u32>(rng()), static_cast<u32>(rng())});
    }
    std::printf("%s functions: %zu decodes, %zu encodes, %zu round trips, %zu instructions run on the CPU: %s\n", name.c_str(), decodes,
                encodes, round_trips, m.steps, wrong ? "DIFFER from the reference" : "all bit-exact against the reference");
    if (wrong) fail(name, std::to_string(wrong) + " codec results differ from the reference");
}

/// Elements split into pieces: cuts at about equal steps, each moved one element on, so that a texel of 3 elements lies across a
/// cut; of four pieces or more the second is empty (its OpImageQuerySize 0: passed over)
std::vector<std::vector<u32>> split(const std::vector<u32>& elements, u32 pieces) {
    std::vector<std::vector<u32>> out(pieces);
    size_t at{};
    for (u32 j = 0; j < pieces; ++j) {
        size_t end{j + 1 == pieces ? elements.size() : std::min(elements.size(), elements.size() * (j + 1) / pieces + 1)};
        if (pieces >= 4 && j == 1) end = at;
        out[j].assign(elements.begin() + static_cast<std::ptrdiff_t>(at), elements.begin() + static_cast<std::ptrdiff_t>(end));
        at = end;
    }
    return out;
}

/// A storage texel buffer's or texture buffer's view (pieces 0: bound whole) in the machine at binding
void bind_view(spirv_run::Machine& m, u32 binding, const std::vector<u32>& elements, u32 max, u32 pieces) {
    if (!pieces) {
        m.texels[{binding, 0}] = {elements, max};
        return;
    }
    const std::vector<std::vector<u32>> parts{split(elements, pieces)};
    for (u32 j = 0; j < pieces; ++j) m.texels[{binding, j}] = {parts[j], max};
}
std::vector<u32> view_elements(spirv_run::Machine& m, u32 binding, u32 pieces, size_t* bad_writes, size_t* reads_past) {
    std::vector<u32> out;
    for (u32 j = 0; j < std::max(pieces, 1u); ++j) {
        const spirv_run::TexelView& view{m.texels.at({binding, j})};
        out.insert(out.end(), view.elements.begin(), view.elements.end());
        *bad_writes += view.bad_writes;
        *reads_past += view.reads_past;
    }
    return out;
}

/// The codec module's whole entry point (build_texel_codec(f, 1)) run on the CPU for 128 lanes over texel buffers in memory (the
/// texture buffer 100 texels, image buffer 0 90, image buffer 1 110, each with a part of a texel after its last whole one), bound
/// whole or as pieces (pieces: the texture buffer's and the two image buffers'), and its stores compared with the reference: lanes
/// past a buffer's last whole texel read (0, 0, 0, 0) and write nothing, every element past them is kept, no write leaves a view
void test_codec_entry(const std::string& name, const std::vector<u32>& code, TexelCodec codec, const std::array<u32, 3>& pieces) {
    constexpr u32 lanes{128}, tex_texels{100}, read_texels{90}, write_texels{110};
    const u32 k{TexelCarrierElements(codec)};
    const u32 top{element_max(codec)};
    const u32 partial{k > 1 ? k - 1 : 0};
    std::mt19937 rng{0xc0dec0deu + static_cast<u32>(codec)};
    const auto random_elements{[&](u32 count) {
        std::vector<u32> v(count);
        for (u32& x : v) x = static_cast<u32>(rng()) & top;
        return v;
    }};
    const std::vector<u32> texbuf{random_elements(tex_texels * k + partial)};
    const std::vector<u32> read{random_elements(read_texels * k + partial)};
    const std::vector<u32> before(write_texels * k + partial, 0xa5a5a5a5u & top);
    const std::vector<u32> specials{write_values()};
    std::vector<u32> colors(lanes * 4);
    for (u32& x : colors) x = rng() & 1 ? specials[static_cast<u32>(rng()) % specials.size()] : static_cast<u32>(rng());
    spirv_run::Machine m{code};
    m.storage[0].assign(lanes * 12, 0);
    m.storage[1] = colors;
    bind_view(m, 2, texbuf, top, pieces[0]);
    bind_view(m, 3, read, top, pieces[1]);
    bind_view(m, 4, before, top, pieces[2]);
    for (u32 group = 0; group < lanes / 64; ++group)
        for (u32 lane = 0; lane < 64; ++lane) m.RunEntry({group, 0, 0}, {lane, 0, 0});
    std::vector<u32> want_out(lanes * 12, 0);
    std::vector<u32> want_written{before};
    const auto texel{[&](const std::vector<u32>& v, u32 w) { return std::array<u32, 3>{v[w * k], k > 1 ? v[w * k + 1] : 0, k > 1 ? v[w * k + 2] : 0}; }};
    for (u32 w = 0; w < lanes; ++w) {
        if (w < tex_texels) {
            const std::array<u32, 4> c{ref_decode(codec, texel(texbuf, w))};
            std::copy(c.begin(), c.end(), want_out.begin() + w * 12);
        }
        if (w < read_texels) {
            const std::array<u32, 4> c{ref_decode(codec, texel(read, w))};
            std::copy(c.begin(), c.end(), want_out.begin() + w * 12 + 4);
        }
        want_out[w * 12 + 8] = tex_texels;
        if (w < write_texels) {
            const std::array<u32, 3> e{ref_encode(codec, {colors[w * 4], colors[w * 4 + 1], colors[w * 4 + 2], colors[w * 4 + 3]})};
            for (u32 j = 0; j < k; ++j) want_written[w * k + j] = e[j];
        }
    }
    size_t bad_writes{}, reads_past{};
    const std::vector<u32> written{view_elements(m, 4, pieces[2], &bad_writes, &reads_past)};
    (void)view_elements(m, 2, pieces[0], &bad_writes, &reads_past);
    (void)view_elements(m, 3, pieces[1], &bad_writes, &reads_past);
    size_t wrong_out{}, wrong_written{};
    for (size_t i = 0; i < want_out.size(); ++i) {
        if (m.storage[0][i] != want_out[i] && wrong_out++ < 6)
            std::printf("  %s: lane %zu word %zu: %08x, not %08x\n", name.c_str(), i / 12, i % 12, m.storage[0][i], want_out[i]);
    }
    for (size_t i = 0; i < want_written.size(); ++i) {
        if (written[i] != want_written[i] && wrong_written++ < 6)
            std::printf("  %s: written element %zu: %08x, not %08x\n", name.c_str(), i, written[i], want_written[i]);
    }
    std::printf("%s entry point: %u lanes over texel buffers in %u, %u and %u pieces (0: whole), %zu instructions: %zu output "
                "words and %zu written elements differ, %zu writes outside a view, %zu reads past one\n",
                name.c_str(), lanes, pieces[0], pieces[1], pieces[2], m.steps, wrong_out, wrong_written, bad_writes, reads_past);
    if (wrong_out || wrong_written || bad_writes || reads_past) fail(name, "the entry point's results differ from the reference");
}

/// An image buffer of a codec module: its binding and descriptor index, its codec, and whether it is read and written
struct ImgBufExpect {
    u32 binding, index;
    TexelCodec codec;
    bool read, written;
};
bool normalized_codec(TexelCodec codec) {
    return IsTexelCarrierCodec(codec) && codec != TexelCodec::Rgb32Float && codec != TexelCodec::Rgb8Uint && codec != TexelCodec::Rgb8Sint;
}

/// What a codec module declares: the texture buffer (binding 2) an image of U32 texels (S32 for NativeSint), Dim Buffer, Sampled 1,
/// format Unknown; a carrier codec's image buffer U32, Sampled 2, the carrier's format (no Unknown format storage image),
/// StorageImageExtendedFormats with an R8 or R16 one; the decode, encode and write functions it needs and no other write; and its
/// tables (Function variables with a constant initializer) where a normalized format's components are decoded, none otherwise
void check_codec_module(const std::string& name, const std::vector<u32>& code, TexelCodec texbuf_codec,
                        const std::vector<ImgBufExpect>& imgbufs) {
    const Module m{parse(code)};
    struct ImageType {
        u32 sampled_type, dim, sampled, format;
    };
    std::map<u32, ImageType> images;
    std::map<u32, std::pair<u32, u32>> ints;   // (width, signedness)
    size_t tables{};
    for (const Inst& inst : m.insts) {
        if (inst.op == spv::Op::OpTypeImage) images[inst.words[0]] = {inst.words[1], inst.words[2], inst.words[6], inst.words[7]};
        if (inst.op == spv::Op::OpTypeInt) ints[inst.words[0]] = {inst.words[1], inst.words[2]};
        if (inst.op == spv::Op::OpVariable && inst.words.size() >= 4 && inst.words[2] == static_cast<u32>(spv::StorageClassFunction))
            ++tables;
    }
    const auto image_at{[&](u32 binding) -> std::optional<ImageType> {
        const std::set<u32> vars{variables_at(m, binding)};
        if (vars.size() != 1) return std::nullopt;
        u32 type{m.pointers.at(m.variable_types.at(*vars.begin())).second};
        if (const auto array{m.arrays.find(type)}; array != m.arrays.end()) type = array->second.first;
        const auto it{images.find(type)};
        return it == images.end() ? std::nullopt : std::optional<ImageType>{it->second};
    }};
    const auto sampled_int{[&](const ImageType& t, u32 signedness) {
        const auto it{ints.find(t.sampled_type)};
        return it != ints.end() && it->second.first == 32 && it->second.second == signedness;
    }};
    const auto texbuf{image_at(2)};
    if (!texbuf || texbuf->dim != static_cast<u32>(spv::DimBuffer) || texbuf->sampled != 1 || texbuf->format != 0 ||
        !sampled_int(*texbuf, texbuf_codec == TexelCodec::NativeSint ? 1 : 0))
        fail(name, "the texture buffer's image is not one of " + std::string(texbuf_codec == TexelCodec::NativeSint ? "S32" : "U32") +
                       " texels, Dim Buffer, Sampled 1, format Unknown");
    std::set<std::string> functions;
    for (const auto& [id, title] : m.names)
        if (m.controls.contains(id)) functions.insert(title);
    std::vector<std::string> want, never;
    if (IsTexelCarrierCodec(texbuf_codec)) want.push_back(std::string("texel_decode_") + TexelCodecName(texbuf_codec));
    bool narrow{}, normalized{normalized_codec(texbuf_codec)};
    std::string formats;
    for (const ImgBufExpect& e : imgbufs) {
        const bool carrier{IsTexelCarrierCodec(e.codec)};
        const u32 bytes{TexelCarrierBytes(e.codec)};
        const u32 carrier_format{static_cast<u32>(bytes == 1 ? spv::ImageFormatR8ui : bytes == 2 ? spv::ImageFormatR16ui : spv::ImageFormatR32ui)};
        const auto img{image_at(e.binding)};
        const std::string where{"image buffer binding " + std::to_string(e.binding)};
        if (!img || img->dim != static_cast<u32>(spv::DimBuffer) || img->sampled != 2) {
            fail(name, where + " is not a storage texel buffer");
        } else if (carrier && (img->format != carrier_format || !sampled_int(*img, 0))) {
            fail(name, where + " is not its carrier, U32 texels of format " + std::to_string(carrier_format));
        } else if (!carrier && img->format != 0) {
            fail(name, where + " changed without a codec");
        }
        formats += " " + (carrier ? std::to_string(carrier_format) : std::string("unknown"));
        narrow |= carrier && bytes != 4;
        normalized |= normalized_codec(e.codec);
        const std::string write{"texel_write_imgbuf" + std::to_string(e.index)};
        if (carrier && e.read) want.push_back(std::string("texel_decode_") + TexelCodecName(e.codec));
        if (carrier && e.written) {
            want.push_back(std::string("texel_encode_") + TexelCodecName(e.codec));
            want.push_back(write);
        } else {
            never.push_back(write);
        }
    }
    for (const std::string& f : want)
        if (!functions.contains(f)) fail(name, "no function " + f);
    for (const std::string& f : never)
        if (functions.contains(f)) fail(name, "a function " + f + " for an image buffer with no codec write");
    const bool extended{m.capabilities.contains(static_cast<u32>(spv::CapabilityStorageImageExtendedFormats))};
    if (extended != narrow) fail(name, "StorageImageExtendedFormats declared where no R8 or R16 carrier is, or not where one is");
    if ((tables != 0) != normalized) fail(name, std::to_string(tables) + " tables, where a normalized format's components need them");
    std::printf("%s: texture buffer %s texels, image buffer formats%s, %zu tables, %zu functions, StorageImageExtendedFormats %d\n",
                name.c_str(), texbuf_codec == TexelCodec::NativeSint ? "S32" : "U32", formats.c_str(), tables, functions.size(),
                extended ? 1 : 0);
}

void save_vector(const std::string& name, const std::vector<u32>& values, u32 bytes) {
    std::ofstream file(out_dir / (name + ".bin"), std::ios::binary);
    for (const u32 v : values) file.write(reinterpret_cast<const char*>(&v), bytes);   // (little-endian on both CPUs)
    if (!file) {
        std::fprintf(stderr, "could not write %s\n", name.c_str());
        std::exit(2);
    }
}

/// The GPU probe's module (reports/TexelCodec-files/probe): build_texel_codec(f, 0) with R32G32B32_SFLOAT texels at the texture
/// buffer (an R32 UINT view, 3 elements a texel) and R8G8B8_UNORM texels at the image buffer (an R8 UINT view), read and then
/// written. Its inputs and the outputs the reference gives for them are written beside it, and the module is run on the CPU over
/// them first: 16 workgroups of 64 lanes, 1000 texels in each buffer (and a part of one after), so that lanes 1000 to 1023 read
/// zeros and write nothing
void probe_module(const Profile& profile) {
    constexpr u32 groups{16}, lanes{groups * 64}, tex_texels{1000}, img_texels{1000};
    RuntimeInfo rt{};
    rt.texel_codecs = {{SegEntry::Kind::TexBuf, 0, TexelCodec::Rgb32Float}, {SegEntry::Kind::ImgBuf, 0, TexelCodec::Rgb8Unorm}};
    Fixture f;
    build_texel_codec(f, 0);
    const std::vector<u32> code{emit(f, profile, rt)};
    save("texel-probe", code);
    check_codec_module("texel-probe", code, TexelCodec::Rgb32Float, {{3, 0, TexelCodec::Rgb8Unorm, true, true}});
    std::mt19937 rng{0x9e3779b9u};
    const std::vector<u32> specials{write_values()};
    std::vector<u32> texbuf(tex_texels * 3 + 2);
    for (size_t i = 0; i < texbuf.size(); ++i) texbuf[i] = i < specials.size() ? specials[i] : static_cast<u32>(rng());
    std::vector<u32> imgbuf(img_texels * 3 + 1);
    for (size_t i = 0; i < imgbuf.size(); ++i) imgbuf[i] = i < 256 ? static_cast<u32>(i) : static_cast<u32>(rng()) & 0xffu;
    std::vector<u32> colors(lanes * 4);
    for (size_t i = 0; i < colors.size(); ++i) colors[i] = i < specials.size() ? specials[i] : rng() & 1 ? static_cast<u32>(rng()) : float_bits(static_cast<float>(rng() % 1000001) / 1e6f);
    spirv_run::Machine m{code};
    m.storage[0].assign(lanes * 12, 0);
    m.storage[1] = colors;
    m.texels[{2, 0}] = {texbuf, 0xffffffffu};
    m.texels[{3, 0}] = {imgbuf, 0xffu};
    for (u32 group = 0; group < groups; ++group)
        for (u32 lane = 0; lane < 64; ++lane) m.RunEntry({group, 0, 0}, {lane, 0, 0});
    std::vector<u32> want_out(lanes * 12, 0);
    std::vector<u32> want_imgbuf{imgbuf};
    for (u32 w = 0; w < lanes; ++w) {
        if (w < tex_texels) {
            const std::array<u32, 4> c{ref_decode(TexelCodec::Rgb32Float, {texbuf[w * 3], texbuf[w * 3 + 1], texbuf[w * 3 + 2]})};
            std::copy(c.begin(), c.end(), want_out.begin() + w * 12);
        }
        if (w < img_texels) {
            const std::array<u32, 4> c{ref_decode(TexelCodec::Rgb8Unorm, {imgbuf[w * 3], imgbuf[w * 3 + 1], imgbuf[w * 3 + 2]})};
            std::copy(c.begin(), c.end(), want_out.begin() + w * 12 + 4);
            const std::array<u32, 3> e{ref_encode(TexelCodec::Rgb8Unorm, {colors[w * 4], colors[w * 4 + 1], colors[w * 4 + 2], colors[w * 4 + 3]})};
            for (u32 j = 0; j < 3; ++j) want_imgbuf[w * 3 + j] = e[j];
        }
        want_out[w * 12 + 8] = tex_texels;
    }
    const spirv_run::TexelView& after{m.texels.at({3, 0})};
    const size_t outside{after.bad_writes + m.texels.at({2, 0}).reads_past + after.reads_past};
    if (m.storage[0] != want_out || after.elements != want_imgbuf || outside)
        fail("texel-probe", "the probe module run on the CPU differs from the reference");
    save_vector("probe-texbuf", texbuf, 4);
    save_vector("probe-imgbuf", imgbuf, 1);
    save_vector("probe-colors", colors, 4);
    save_vector("probe-expected-out", want_out, 4);
    save_vector("probe-expected-imgbuf", want_imgbuf, 1);
    std::printf("texel-probe: run on the CPU over its vectors: %s (%zu instructions)\n",
                m.storage[0] == want_out && after.elements == want_imgbuf && !outside ? "the reference's outputs" : "DIFFERENT", m.steps);
    std::printf("PROBE out_binding=0 colors_binding=1 texbuf_binding=2 imgbuf_binding=3 local_size_x=64 workgroups=%u lanes=%u "
                "texbuf_texels=%u texbuf_elements=%zu imgbuf_texels=%u imgbuf_elements=%zu out_words_per_lane=12\n",
                groups, lanes, tex_texels, texbuf.size(), img_texels, imgbuf.size());
}
#endif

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
        // (the texel codec programs with no codec, bound whole and as pieces: as an older tree emits them, byte for byte)
        const std::vector<SegEntry> codec_pieces{{Kind::TexBuf, 0, 3}, {Kind::ImgBuf, 0, 2}, {Kind::ImgBuf, 1, 4}};
        const auto codec_program{[](Fixture& f) { build_texel_codec(f, 1); }};
        run_case("codec", codec_program, renderer, &codec_pieces, {{2, {1, 3}}, {3, {1, 2}}, {4, {1, 4}}}, true);
        run_case("probe", [](Fixture& f) { build_texel_codec(f, 0); }, renderer);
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
#ifdef TEXEL_CODECS
        Profile codecs{renderer};
        codecs.support_texel_codecs = true;
        {   // (the profile's bit alone changes nothing)
            size_t same{};
            const std::vector<std::pair<std::string, std::function<void(Fixture&)>>> programs{
                {"storage", storage_all}, {"fragment", build_fragment}, {"texel", build_texel}, {"codec", codec_program},
                {"arm-e", build_arm_e}};
            for (const auto& [name, build] : programs) {
                Fixture a;
                Fixture b;
                build(a);
                build(b);
                if (emit(a, renderer, {}) != emit(b, codecs, {})) fail("profile bit", name + " changed by support_texel_codecs alone");
                else ++same;
            }
            std::printf("profile bit: %zu of %zu programs the same, byte for byte, with support_texel_codecs and no codec\n", same,
                        programs.size());
        }
        // (each carrier codec at the texture buffer and both image buffers, bound whole and as pieces; and an integer format's
        // own view at the texture buffer, its texels U32 or S32)
        const auto codec_case{[&](TexelCodec codec) {
            const bool carrier{IsTexelCarrierCodec(codec)};
            const std::string name{std::string("codec-") + TexelCodecName(codec)};
            const std::string seg_name{std::string("codecseg-") + TexelCodecName(codec)};
            const TexelCodec image_codec{carrier ? codec : TexelCodec::Native};
            RuntimeInfo rt{};
            rt.texel_codecs = {{Kind::TexBuf, 0, codec}};
            if (carrier) {
                rt.texel_codecs.push_back({Kind::ImgBuf, 0, codec});
                rt.texel_codecs.push_back({Kind::ImgBuf, 1, codec});
            }
            const std::vector<ImgBufExpect> imgbufs{{3, 0, image_codec, true, false}, {4, 1, image_codec, false, true}};
            Fixture f;
            codec_program(f);
            const std::vector<u32> code{emit(f, codecs, rt)};
            save(name, code);
            check_codec_module(name, code, codec, imgbufs);
            rt.segmented = codec_pieces;
            Fixture g;
            codec_program(g);
            const std::vector<u32> seg{emit(g, codecs, rt)};
            save(seg_name, seg);
            check_codec_module(seg_name, seg, codec, imgbufs);
            check(seg_name, code, seg, {{2, 1, 3, true}, {3, 1, 2, true}, {4, 1, 4, true}}, false, true);
            Fixture again;
            codec_program(again);
            if (emit(again, codecs, rt) != seg) fail(seg_name, "a second emission differs");
            if (carrier) {
                test_codec_functions(name, code, codec);
                test_codec_entry(name, code, codec, {0, 0, 0});
                test_codec_entry(seg_name, seg, codec, {3, 2, 4});
            }
        }};
        for (u32 c = static_cast<u32>(TexelCodec::Rgb32Float); c < static_cast<u32>(TexelCodec::Count); ++c)
            codec_case(static_cast<TexelCodec>(c));
        codec_case(TexelCodec::NativeUint);
        codec_case(TexelCodec::NativeSint);
        probe_module(codecs);
        {   // (lists that do not fit the program or the profile: refused, not emitted)
            struct Bad {
                const char* why;
                std::function<void(Fixture&)> build;
                bool bit;
                std::vector<TexelEntry> list;
            };
            const std::vector<Bad> bads{
                {"without the profile's bit", codec_program, false, {{Kind::TexBuf, 0, TexelCodec::Rgb8Unorm}}},
                {"Native named", codec_program, true, {{Kind::TexBuf, 0, TexelCodec::Native}}},
                {"a typed image buffer with atomics", build_texel, true, {{Kind::ImgBuf, 0, TexelCodec::Rgb8Unorm}}},
                {"an integer view at an image buffer", codec_program, true, {{Kind::ImgBuf, 0, TexelCodec::NativeUint}}},
                {"a descriptor named twice", codec_program, true,
                 {{Kind::TexBuf, 0, TexelCodec::R5G6B5}, {Kind::TexBuf, 0, TexelCodec::Rgb8Unorm}}},
                {"past the descriptors", codec_program, true, {{Kind::ImgBuf, 2, TexelCodec::Rgb8Unorm}}},
                {"a storage buffer", codec_program, true, {{Kind::Storage, 0, TexelCodec::Rgb8Unorm}}},
                {"no such codec", codec_program, true, {{Kind::TexBuf, 0, TexelCodec::Count}}}};
            for (const Bad& bad : bads) {
                Fixture f;
                bad.build(f);
                RuntimeInfo rt{};
                rt.texel_codecs = bad.list;
                bool refused{};
                try {
                    (void)emit(f, bad.bit ? codecs : renderer, rt);
                } catch (const LogicError&) {
                    refused = true;
                }
                if (!refused) fail("codec refusals", std::string("a texel codec list emitted: ") + bad.why);
            }
            std::printf("codec refusals: %zu lists that do not fit the program or the profile refused\n", bads.size());
        }
#endif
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
