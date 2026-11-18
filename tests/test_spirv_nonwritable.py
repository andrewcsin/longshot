"""Read-only SSBOs, storage images and image buffers carry SPIR-V NonWritable, and Task/Mesh 0x880 pointer tables are
marked written when stores_global_memory is true.

1. translate_program.cpp (AddGlobalTables, AddNVNStorageBuffers, cut with srccut.py):
   - Task and Mesh shaders with stores_global_memory=true must mark the 0x880 pointer table is_written=true (Compute
     was already guarded, Task/Mesh were not); with stores_global_memory=false it stays is_written=false.
   - If descs already holds a descriptor with count > 1 when stores_global_memory=true, AddNVNStorageBuffers marks it
     is_written=true as well.
2. spirv_emit_context.cpp (real Eden IR -> SPIR-V backend + Sirit):
   - DefineSsbos, DefineImageBuffers and DefineImages decorate OpVariable (not shared OpTypeStruct members) with
     spv::Decoration::NonWritable when !desc.is_written, and omit it when desc.is_written is true.
   - DefineGlobalMemoryFunctions omits write_global_func_u32/u32x2/u32x4 when info.stores_global_memory is false so no
     OpStore in an uncalled helper targets a NonWritable SSBO.
   - If spirv-val is on PATH (Linux CI), validates every emitted SPIR-V module against Vulkan 1.3.

python -I -B tests/test_spirv_nonwritable.py --headers <SPIRV-Headers/include> [--cxx clang++]
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import concurrent.futures
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{spirv_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
TRANSLATE = VK / "eden" / "shader_recompiler" / "frontend" / "maxwell" / "translate_program.cpp"
CONTEXT = VK / "eden" / "shader_recompiler" / "backend" / "spirv" / "spirv_emit_context.cpp"

OP_NAME = 5
OP_FUNCTION = 54
OP_FUNCTION_END = 56
OP_IMAGE_TEXEL_POINTER = 60
OP_STORE = 62
OP_ACCESS_CHAIN = 65
OP_DECORATE = 71
OP_MEMBER_DECORATE = 72
OP_IMAGE_WRITE = 99
OP_ATOMIC_STORE = 228
ATOMIC_OPS = set(range(227, 239)) | {6035, 6086}  # OpAtomic* + OpAtomicFAddEXT / FMin/FMax
DECORATION_NON_WRITABLE = 24


CPP_FIXTURE = r"""
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "common/settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"

namespace Shader::Optimization {
extern thread_local u32 g_nvn2_compute_ssbo_base;
extern thread_local u32 g_nvn2_compute_ssbo_count;
extern thread_local u32 g_nvn2_compute_layout_end;
extern thread_local bool g_nvn2_miss_log_this;
}

namespace Shader::Maxwell {
namespace {
@@ADD_GLOBAL_TABLES@@
@@ADD_NVN_SSBOS@@
}  // namespace
}  // namespace Shader::Maxwell

using namespace Shader;

struct TestEnv final : Environment {
    explicit TestEnv(Stage st) {
        stage = st;
        if (st == Stage::Compute) {
            workgroup_size = {64, 1, 1};
        }
    }
    std::array<u32, 3> workgroup_size{1, 1, 1};
    u64 ReadInstruction(u32) override { return 0; }
    u32 ReadCbufValue(u32, u32) override { return 1; }
    TextureType ReadTextureType(u32) override { return TextureType::Color2D; }
    TexturePixelFormat ReadTexturePixelFormat(u32) override { return {}; }
    bool IsTexturePixelFormatInteger(u32) override { return false; }
    u32 ReadViewportTransformState() override { return 1; }
    u32 TextureBoundBuffer() const override { return 0; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 0; }
    std::array<u32, 3> WorkgroupSize() const override { return workgroup_size; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<ReplaceConstant> GetReplaceConstBuffer(u32, u32) override { return std::nullopt; }
    void Dump(u64, u64) override {}
};

static int CheckFrontendTables() {
    auto make_prog = [](Stage stage, bool stores) {
        IR::Program p{};
        p.stage = stage;
        p.info.uses_global_memory = true;
        p.info.stores_global_memory = stores;
        p.info.nvn_buffer_used[0] = true;
        return p;
    };
    auto find_0x880 = [](const IR::Program& p) -> const StorageBufferDescriptor* {
        for (const auto& d : p.info.storage_buffers_descriptors) {
            if (d.cbuf_index == 0U && d.cbuf_offset == 0x880U && d.count == 3U) {
                return &d;
            }
        }
        return nullptr;
    };

    Optimization::g_nvn2_compute_ssbo_base = 0;
    Optimization::g_nvn2_compute_ssbo_count = 0;
    Optimization::g_nvn2_compute_layout_end = 0;
    Optimization::g_nvn2_miss_log_this = false;

    for (Stage st : {Stage::Task, Stage::Mesh}) {
        {
            IR::Program p = make_prog(st, true);
            Maxwell::AddNVNStorageBuffers(p);
            Maxwell::AddGlobalTables(p);
            const auto* t = find_0x880(p);
            if (!t || !t->is_written) {
                std::fprintf(stderr, "FAIL: stage %d stores_global_memory=true did not mark 0x880 is_written=true\n",
                             int(st));
                return 1;
            }
        }
        {
            IR::Program p = make_prog(st, false);
            Maxwell::AddNVNStorageBuffers(p);
            Maxwell::AddGlobalTables(p);
            const auto* t = find_0x880(p);
            if (!t || t->is_written) {
                std::fprintf(stderr, "FAIL: stage %d stores_global_memory=false marked 0x880 is_written=true\n",
                             int(st));
                return 1;
            }
        }
    }

    Optimization::g_nvn2_compute_layout_end = 0x800U;
    {
        IR::Program p = make_prog(Stage::Compute, true);
        Maxwell::AddNVNStorageBuffers(p);
        Maxwell::AddGlobalTables(p);
        const auto* t = find_0x880(p);
        if (!t || !t->is_written) {
            std::fprintf(stderr, "FAIL: compute stores_global_memory=true did not mark 0x880 is_written=true\n");
            return 1;
        }
    }
    {
        IR::Program p = make_prog(Stage::Compute, false);
        Maxwell::AddNVNStorageBuffers(p);
        Maxwell::AddGlobalTables(p);
        const auto* t = find_0x880(p);
        if (!t || t->is_written) {
            std::fprintf(stderr, "FAIL: compute stores_global_memory=false marked 0x880 is_written=true\n");
            return 1;
        }
    }
    Optimization::g_nvn2_compute_layout_end = 0;

    // Pre-existing count > 1 descriptor in descs when stores_global_memory=true must also become is_written=true.
    {
        IR::Program p = make_prog(Stage::Compute, true);
        p.info.storage_buffers_descriptors.push_back({.cbuf_index = 2U, .cbuf_offset = 0x40U, .count = 4U, .is_written = false});
        Maxwell::AddNVNStorageBuffers(p);
        if (!p.info.storage_buffers_descriptors[0].is_written) {
            std::fprintf(stderr, "FAIL: AddNVNStorageBuffers left count > 1 descriptor non-written when stores_global_memory=true\n");
            return 1;
        }
    }
    return 0;
}

static Profile MakeProfile() {
    Profile p{};
    p.supported_spirv = 0x00010600U;
    p.unified_descriptor_binding = true;
    p.support_descriptor_aliasing = true;
    p.support_int8 = p.support_int16 = p.support_int64 = true;
    p.support_uniform_and_storage_buffer_8bit = p.support_storage_buffer_8bit = true;
    p.support_uniform_and_storage_buffer_16bit = p.support_storage_buffer_16bit = true;
    p.support_float_controls = true;
    p.support_separate_denorm_behavior = p.support_separate_rounding_mode = true;
    p.support_fp32_denorm_preserve = p.support_fp32_denorm_flush = true;
    p.support_fp16_signed_zero_nan_preserve = p.support_fp32_signed_zero_nan_preserve = true;
    p.support_vote = true;
    p.supported_subgroup_stages = 0x7fffffffU;
    p.support_typeless_image_loads = true;
    p.support_int64_atomics = true;
    p.max_subgroup_size = 32;
    p.min_ssbo_alignment = 16;
    return p;
}

static HostTranslateInfo MakeHostInfo() {
    HostTranslateInfo h{};
    h.min_ssbo_alignment = 16;
    h.support_float64 = true;
    h.support_float16 = true;
    h.support_int64 = true;
    h.support_snorm_render_buffer = true;
    h.ApplyDescriptorLimitPolicy();
    return h;
}

static std::vector<u32> BuildRoGlobalMem(const Profile& profile) {
    ObjectPool<IR::Inst> inst_pool;
    IR::Block block{inst_pool};
    IR::Program program{};
    program.stage = Stage::Compute;
    program.workgroup_size = {64, 1, 1};
    program.blocks.push_back(&block);
    program.post_order_blocks.push_back(&block);
    IR::AbstractSyntaxNode node{};
    node.type = IR::AbstractSyntaxNode::Type::Block;
    node.data.block = &block;
    program.syntax_list.push_back(node);
    IR::AbstractSyntaxNode ret{};
    ret.type = IR::AbstractSyntaxNode::Type::Return;
    program.syntax_list.push_back(ret);

    IR::IREmitter ir{block};
    const IR::U32 lane{ir.LocalInvocationIdX()};
    // Dynamic address so GlobalMemoryToStorageBufferPass keeps it global (uses_global_memory=true, stores_global_memory=false)
    const IR::U64 addr{ir.PackUint2x32(ir.CompositeConstruct(lane, lane))};
    const IR::U32 gval{ir.LoadGlobal32(addr)};

    // Read-only ImageBuffer at c0[0x120] and read-only Image2D at c0[0x140]
    IR::TextureInstInfo buf_info{};
    buf_info.type.Assign(TextureType::Buffer);
    buf_info.image_format.Assign(ImageFormat::R32_UINT);
    const IR::Value buf_val{ir.ImageRead(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x120)), lane, buf_info)};

    IR::TextureInstInfo img_info{};
    img_info.type.Assign(TextureType::Color2D);
    img_info.image_format.Assign(ImageFormat::R32_UINT);
    const IR::Value coord2{ir.CompositeConstruct(lane, ir.Imm32(0))};
    const IR::Value img_val{ir.ImageRead(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x140)), coord2, img_info)};

    // Write combined value to an output Image2D at c0[0x160] so reads are live (and read c0[0] so cbuf 0 is bound)
    const IR::U32 c0_val{ir.GetCbuf(ir.Imm32(0), ir.Imm32(0))};
    const IR::U32 b0{IR::U32{ir.CompositeExtract(buf_val, 0)}};
    const IR::U32 i0{IR::U32{ir.CompositeExtract(img_val, 0)}};
    const IR::U32 sum{ir.IAdd(ir.IAdd(gval, c0_val), ir.IAdd(b0, i0))};
    const IR::Value out_vec{ir.CompositeConstruct(sum, sum, sum, sum)};
    ir.ImageWrite(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x160)), coord2, out_vec, img_info);
    ir.Epilogue();

    TestEnv env{Stage::Compute};
    HostTranslateInfo host_info{MakeHostInfo()};
    Optimization::g_nvn2_compute_layout_end = 0x800U;
    Optimization::GlobalMemoryToStorageBufferPass(env, program, host_info);
    Optimization::TexturePass(env, program, host_info);
    Optimization::DeadCodeEliminationPass(program);
    Optimization::CollectShaderInfoPass(env, program);
    // Add one tracked read-only SSBO (c0[0x310]) plus 0x880 read-only table
    program.info.nvn_buffer_used[0] = true;
    Maxwell::AddNVNStorageBuffers(program);
    Maxwell::AddGlobalTables(program);
    Optimization::g_nvn2_compute_layout_end = 0;
    return Backend::SPIRV::EmitSPIRV(profile, program);
}

static std::vector<u32> BuildMixedRw(const Profile& profile) {
    ObjectPool<IR::Inst> inst_pool;
    IR::Block block{inst_pool};
    IR::Program program{};
    program.stage = Stage::Compute;
    program.workgroup_size = {64, 1, 1};
    program.blocks.push_back(&block);
    program.post_order_blocks.push_back(&block);
    IR::AbstractSyntaxNode node{};
    node.type = IR::AbstractSyntaxNode::Type::Block;
    node.data.block = &block;
    program.syntax_list.push_back(node);
    IR::AbstractSyntaxNode ret{};
    ret.type = IR::AbstractSyntaxNode::Type::Return;
    program.syntax_list.push_back(ret);

    IR::IREmitter ir{block};
    const IR::U32 lane{ir.LocalInvocationIdX()};
    const IR::Value coord2{ir.CompositeConstruct(lane, ir.Imm32(0))};

    // SSBO 0 (c0[0x310]): resolved read-only via GlobalMemoryToStorageBufferPass
    const IR::U64 ro_addr{ir.PackUint2x32(
        ir.CompositeConstruct(ir.IAdd(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x310)), ir.Imm32(16)),
                              ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x314))))};
    const IR::U32 s_ro{ir.LoadGlobal32(ro_addr)};

    // SSBO 1 (c0[0x320]): resolved read-write via GlobalMemoryToStorageBufferPass (stores_global_memory stays false)
    const IR::U64 rw_addr{ir.PackUint2x32(
        ir.CompositeConstruct(ir.IAdd(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x320)), ir.Imm32(16)),
                              ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x324))))};

    IR::TextureInstInfo buf_info{};
    buf_info.type.Assign(TextureType::Buffer);
    buf_info.image_format.Assign(ImageFormat::R32_UINT);
    const IR::Value ib_ro{ir.ImageRead(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x120)), lane, buf_info)};

    IR::TextureInstInfo img_info{};
    img_info.type.Assign(TextureType::Color2D);
    img_info.image_format.Assign(ImageFormat::R32_UINT);
    const IR::Value im_ro{ir.ImageRead(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x140)), coord2, img_info)};

    const IR::U32 b0{IR::U32{ir.CompositeExtract(ib_ro, 0)}};
    const IR::U32 i0{IR::U32{ir.CompositeExtract(im_ro, 0)}};
    const IR::U32 total{ir.IAdd(s_ro, ir.IAdd(b0, i0))};
    ir.WriteGlobal32(rw_addr, total);
    const IR::Value out_vec{ir.CompositeConstruct(total, total, total, total)};
    ir.ImageWrite(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x160)), lane, out_vec, buf_info);
    ir.ImageWrite(ir.GetCbuf(ir.Imm32(0), ir.Imm32(0x180)), coord2, out_vec, img_info);
    ir.Epilogue();

    TestEnv env{Stage::Compute};
    HostTranslateInfo host_info{MakeHostInfo()};
    Optimization::GlobalMemoryToStorageBufferPass(env, program, host_info);
    Optimization::TexturePass(env, program, host_info);
    Optimization::DeadCodeEliminationPass(program);
    Optimization::CollectShaderInfoPass(env, program);
    Maxwell::AddNVNStorageBuffers(program);
    Maxwell::AddGlobalTables(program);
    return Backend::SPIRV::EmitSPIRV(profile, program);
}

static std::vector<u32> BuildTaskMeshGlobalStore(const Profile& profile, Stage stage) {
    ObjectPool<IR::Inst> inst_pool;
    IR::Block block{inst_pool};
    IR::Program program{};
    program.stage = stage;
    program.workgroup_size = {32, 1, 1};
    program.mesh.payload_words = 16;
    program.mesh.max_vertices = 3;
    program.mesh.max_primitives = 1;
    program.mesh.topology = 4;
    program.blocks.push_back(&block);
    program.post_order_blocks.push_back(&block);
    IR::AbstractSyntaxNode node{};
    node.type = IR::AbstractSyntaxNode::Type::Block;
    node.data.block = &block;
    program.syntax_list.push_back(node);
    IR::AbstractSyntaxNode ret{};
    ret.type = IR::AbstractSyntaxNode::Type::Return;
    program.syntax_list.push_back(ret);

    IR::IREmitter ir{block};
    const IR::U32 c0_val{ir.GetCbuf(ir.Imm32(0), ir.Imm32(0))};
    const IR::U32 lane{ir.Imm32(4)};
    const IR::U64 addr{ir.PackUint2x32(ir.CompositeConstruct(lane, lane))};
    ir.WriteGlobal32(addr, c0_val);
    ir.Epilogue();

    TestEnv env{stage};
    HostTranslateInfo host_info{MakeHostInfo()};
    Optimization::GlobalMemoryToStorageBufferPass(env, program, host_info);
    Optimization::TexturePass(env, program, host_info);
    Optimization::DeadCodeEliminationPass(program);
    Optimization::CollectShaderInfoPass(env, program);
    program.info.nvn_buffer_used[0] = true;
    Maxwell::AddNVNStorageBuffers(program);
    Maxwell::AddGlobalTables(program);
    return Backend::SPIRV::EmitSPIRV(profile, program);
}

static void WriteSpv(const std::filesystem::path& path, const std::vector<u32>& code) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
    if (!out) {
        std::fprintf(stderr, "FAIL: failed writing %s\n", path.string().c_str());
        std::exit(3);
    }
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: spirv_nonwritable_ir <out_dir>\n");
        return 2;
    }
    if (CheckFrontendTables() != 0) {
        return 1;
    }
    const std::filesystem::path out_dir{argv[1]};
    std::filesystem::create_directories(out_dir);
    const Profile profile{MakeProfile()};
    WriteSpv(out_dir / "ro_global_mem.spv", BuildRoGlobalMem(profile));
    WriteSpv(out_dir / "mixed_rw.spv", BuildMixedRw(profile));
    WriteSpv(out_dir / "task_global_store.spv", BuildTaskMeshGlobalStore(profile, Stage::Task));
    WriteSpv(out_dir / "mesh_global_store.spv", BuildTaskMeshGlobalStore(profile, Stage::Mesh));
    return 0;
}
"""


def decode_string(words):
    raw = b"".join(struct.pack("<I", w) for w in words)
    return raw.split(b"\x00", 1)[0].decode("utf-8", "replace")


def parse_spv(path):
    data = path.read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    names = {}
    decorates = []
    member_decorates = []
    functions = []
    cur_func = None
    i = 5
    while i < len(words):
        op = words[i] & 0xFFFF
        n = words[i] >> 16
        ops = words[i + 1:i + n]
        if op == OP_NAME and len(ops) >= 2:
            names[ops[0]] = decode_string(ops[1:])
        elif op == OP_DECORATE and len(ops) >= 2:
            decorates.append((ops[0], ops[1], ops[2:]))
        elif op == OP_MEMBER_DECORATE and len(ops) >= 3:
            member_decorates.append((ops[0], ops[1], ops[2], ops[3:]))
        elif op == OP_FUNCTION:
            cur_func = [ops[1], []]
            functions.append(cur_func)
        elif op == OP_FUNCTION_END:
            cur_func = None
        elif cur_func is not None:
            cur_func[1].append((op, ops))
        i += n
    return names, decorates, member_decorates, functions


def nonwritable_ids(decorates):
    return {target for target, dec, _ in decorates if dec == DECORATION_NON_WRITABLE}


def named_ids(names, prefix):
    return {vid for vid, name in names.items() if name.startswith(prefix)}


def verify_no_writes_to_nonwritable(path, names, decorates, functions):
    nw = nonwritable_ids(decorates)
    # Track pointer aliases derived from NonWritable OpVariables via OpAccessChain / OpImageTexelPointer
    for _, insts in functions:
        tainted = set(nw)
        for op, ops in insts:
            if op in (OP_ACCESS_CHAIN, OP_IMAGE_TEXEL_POINTER) and len(ops) >= 3:
                if ops[2] in tainted:
                    tainted.add(ops[1])
            elif op == OP_STORE and len(ops) >= 1:
                if ops[0] in tainted:
                    raise SystemExit(f"{path.name}: OpStore writes through NonWritable id {ops[0]}")
            elif op == OP_IMAGE_WRITE and len(ops) >= 1:
                if ops[0] in tainted:
                    raise SystemExit(f"{path.name}: OpImageWrite writes to NonWritable image {ops[0]}")
            elif op == OP_ATOMIC_STORE and len(ops) >= 1:
                if ops[0] in tainted:
                    raise SystemExit(f"{path.name}: OpAtomicStore writes to NonWritable id {ops[0]}")
            elif op in ATOMIC_OPS and len(ops) >= 3:
                if ops[2] in tainted:
                    raise SystemExit(f"{path.name}: atomic op {op} writes to NonWritable id {ops[2]}")


def check_modules(out_dir, spirv_val):
    for spv in sorted(out_dir.glob("*.spv")):
        names, decorates, member_decorates, functions = parse_spv(spv)
        for st_id, _, dec, _ in member_decorates:
            if dec == DECORATION_NON_WRITABLE:
                raise SystemExit(f"{spv.name}: OpMemberDecorate NonWritable applied to shared struct {st_id}")
        verify_no_writes_to_nonwritable(spv, names, decorates, functions)
        if spirv_val:
            subprocess.run([spirv_val, "--target-env", "vulkan1.3", str(spv)], check=True)

    # 1. ro_global_mem: SSBO, ssbo_table0, read-only imgbuf (cs_imgbuf0_120), read-only img (cs_img0_140) must be NonWritable;
    #    writable img (cs_img0_160) must NOT be NonWritable; no write_global_func_* helper OpStores may touch SSBOs.
    names, decorates, _, _ = parse_spv(out_dir / "ro_global_mem.spv")
    nw = nonwritable_ids(decorates)
    ssbos = named_ids(names, "ssbo0")
    tables = named_ids(names, "ssbo_table0")
    if not ssbos or not ssbos.issubset(nw):
        raise SystemExit(f"ro_global_mem.spv: expected ssbo0 {ssbos} to be NonWritable, got {nw}")
    if not tables or not tables.issubset(nw):
        raise SystemExit(f"ro_global_mem.spv: expected ssbo_table0 {tables} to be NonWritable, got {nw}")
    ro_ib = named_ids(names, "cs_imgbuf0_120")
    if not ro_ib or not ro_ib.issubset(nw):
        raise SystemExit(f"ro_global_mem.spv: expected read-only imgbuf cs_imgbuf0_120 {ro_ib} to be NonWritable, got {nw}")
    ro_img = named_ids(names, "cs_img0_140")
    rw_img = named_ids(names, "cs_img0_160")
    if not ro_img or not ro_img.issubset(nw) or not rw_img or (rw_img & nw):
        raise SystemExit(f"ro_global_mem.spv: expected cs_img0_140 NonWritable and cs_img0_160 writable, ro={ro_img}, rw={rw_img}, nw={nw}")

    # 2. mixed_rw: ssbo0 NonWritable, ssbo1 writable; cs_imgbuf0_120 NonWritable, cs_imgbuf0_160 writable;
    #    cs_img0_140 NonWritable, cs_img0_180 writable.
    names, decorates, _, _ = parse_spv(out_dir / "mixed_rw.spv")
    nw = nonwritable_ids(decorates)
    ssbo0 = named_ids(names, "ssbo0")
    ssbo1 = named_ids(names, "ssbo1")
    if not ssbo0 or not ssbo0.issubset(nw):
        raise SystemExit(f"mixed_rw.spv: expected ssbo0 {ssbo0} to be NonWritable, got {nw}")
    if not ssbo1 or (ssbo1 & nw):
        raise SystemExit(f"mixed_rw.spv: ssbo1 {ssbo1} must NOT be NonWritable, got {nw}")
    ib_ro = named_ids(names, "cs_imgbuf0_120")
    ib_rw = named_ids(names, "cs_imgbuf0_160")
    if not ib_ro or not ib_ro.issubset(nw) or not ib_rw or (ib_rw & nw):
        raise SystemExit(f"mixed_rw.spv: expected cs_imgbuf0_120 NonWritable and cs_imgbuf0_160 writable, ro={ib_ro}, rw={ib_rw}, nw={nw}")
    im_ro = named_ids(names, "cs_img0_140")
    im_rw = named_ids(names, "cs_img0_180")
    if not im_ro or not im_ro.issubset(nw) or not im_rw or (im_rw & nw):
        raise SystemExit(f"mixed_rw.spv: expected cs_img0_140 NonWritable and cs_img0_180 writable, ro={im_ro}, rw={im_rw}, nw={nw}")

    # 3. task_global_store & mesh_global_store: 0x880 table and ssbo0 must NOT be NonWritable.
    for spv_name in ("task_global_store.spv", "mesh_global_store.spv"):
        names, decorates, _, _ = parse_spv(out_dir / spv_name)
        nw = nonwritable_ids(decorates)
        if nw:
            raise SystemExit(f"{spv_name}: expected no NonWritable variables when stores_global_memory=true, got {nw}")


def build_and_run(args):
    # Sanity-check srccut markers on spirv_emit_context.cpp as well
    ctx_text = CONTEXT.read_text(encoding="utf-8")
    for marker in ("void DefineSsbos(", "void EmitContext::DefineImageBuffers(",
                   "void EmitContext::DefineImages(", "void EmitContext::DefineGlobalMemoryFunctions("):
        block(ctx_text, marker)

    tr_text = TRANSLATE.read_text(encoding="utf-8")
    add_tables = block(tr_text, "void AddGlobalTables(")
    add_nvn = block(tr_text, "void AddNVNStorageBuffers(")
    cpp_source = (CPP_FIXTURE
                  .replace("@@ADD_GLOBAL_TABLES@@", add_tables)
                  .replace("@@ADD_NVN_SSBOS@@", add_nvn))

    sources = sorted({p for directory in ("eden/shader_recompiler/backend/spirv",
                                          "eden/shader_recompiler/frontend/ir",
                                          "eden/shader_recompiler/ir_opt",
                                          "sirit/src")
                      for p in (VK / directory).rglob("*.cpp")})

    with tempfile.TemporaryDirectory(prefix="spirv-nonwritable-") as tmp:
        tmp = Path(tmp)
        (tmp / "obj").mkdir()
        (tmp / "modules").mkdir()
        fixture = tmp / "fixture.cpp"
        fixture.write_text(cpp_source, encoding="utf-8")
        all_sources = [fixture, *sources]
        flags = ["-std=c++20", "-include", str(VK / "compat" / "longshot_env.h"), "-O1",
                 "-D_CRT_SECURE_NO_WARNINGS", "-DVK_NO_PROTOTYPES", "-DMKWVK_INCLUDES=2"]
        for header in ("algorithm", "cstdio", "cstdlib", "cstring", "functional", "string", "vector"):
            flags += ["-include", header]
        flags += ["-I" + str(p) for p in (VK / "compat", ROOT / "gpu/compat", VK / "eden",
                                          ROOT / "gpu/third_party/suyu", VK / "sirit/include",
                                          VK / "sirit/src", args.headers)]
        objs = [tmp / "obj" / ("%03d.o" % i) for i in range(len(all_sources))]
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            list(pool.map(lambda job: subprocess.run([args.cxx, *flags, "-c", str(job[0]), "-o", str(job[1])], check=True),
                          zip(all_sources, objs)))
        exe = tmp / ("fixture.exe" if os.name == "nt" else "fixture")
        subprocess.run([args.cxx, *map(str, objs), "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(tmp / "modules")], check=True)
        check_modules(tmp / "modules", args.spirv_val)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--headers", required=True)
    p.add_argument("--spirv-val", default=shutil.which("spirv-val"))
    p.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = p.parse_args()
    build_and_run(args)
    print("PASS: read-only SSBOs, storage images and image buffers emit NonWritable safely (0x880 Task/Mesh & global store guarded)")


if __name__ == "__main__":
    main()
