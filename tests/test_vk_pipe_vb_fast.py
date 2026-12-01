"""Wave 5C (RX_VK_PIPE_VB_FAST): L1 256-slot PipeMemo + pipeline-masked sparse vertex buffer binding.

Compiles gpu/vk/pipe_vb_memo.h and gpu/vk/draw_key.h verbatim against stub runtime types; verifies source wiring,
PipeMemo hit/miss/EDS3/non-EDS3/mesh/fallback/vinput_gen/Program*-key checks, sparse VB binding parity across
pipeline swaps, stride updates, zero_used, stamp bumps, failed binds, fallback/reset invalidations, randomized
A/B + HOS_AB flip oracle trace, and broken variants.

python -X utf8 -I tests/test_vk_pipe_vb_fast.py [--cxx clang++] [--headers <Vulkan headers>]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

MUST_FAIL = (
    "ignore_vinput_gen",
    "ignore_non_eds3",
    "ignore_rt_sig",
    "ignore_vb_dirty",
    "ignore_vb_stamp",
    "ignore_zero_used",
    "skip_failed_vb_retry",
)

VK_CORE_STUB = r"""#pragma once
#include <cstdint>
using VkBuffer = uint64_t;
using VkDeviceSize = uint64_t;
using VkDeviceAddress = uint64_t;
using VkCommandBuffer = uintptr_t;
using VkPipeline = uintptr_t;
#define VK_NULL_HANDLE 0
#define VK_WHOLE_SIZE (~0ULL)
enum VkFormat {
    VK_FORMAT_UNDEFINED = 0,
    VK_FORMAT_R8_UNORM = 9,
    VK_FORMAT_R8_SNORM = 10,
    VK_FORMAT_R8_UINT = 13,
    VK_FORMAT_R8_SINT = 14,
    VK_FORMAT_R8G8_UNORM = 16,
    VK_FORMAT_R8G8_SNORM = 17,
    VK_FORMAT_R8G8_UINT = 20,
    VK_FORMAT_R8G8_SINT = 21,
    VK_FORMAT_R8G8B8_UNORM = 23,
    VK_FORMAT_R8G8B8_SNORM = 24,
    VK_FORMAT_R8G8B8_UINT = 27,
    VK_FORMAT_R8G8B8_SINT = 28,
    VK_FORMAT_R8G8B8A8_UNORM = 37,
    VK_FORMAT_R8G8B8A8_SNORM = 38,
    VK_FORMAT_R8G8B8A8_UINT = 41,
    VK_FORMAT_R8G8B8A8_SINT = 42,
    VK_FORMAT_B8G8R8A8_UNORM = 44,
    VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64,
    VK_FORMAT_A2B10G10R10_SNORM_PACK32 = 65,
    VK_FORMAT_A2B10G10R10_UINT_PACK32 = 68,
    VK_FORMAT_A2B10G10R10_SINT_PACK32 = 69,
    VK_FORMAT_R16_UNORM = 70,
    VK_FORMAT_R16_SNORM = 71,
    VK_FORMAT_R16_UINT = 74,
    VK_FORMAT_R16_SINT = 75,
    VK_FORMAT_R16_SFLOAT = 76,
    VK_FORMAT_R16G16_UNORM = 77,
    VK_FORMAT_R16G16_SNORM = 78,
    VK_FORMAT_R16G16_UINT = 81,
    VK_FORMAT_R16G16_SINT = 82,
    VK_FORMAT_R16G16_SFLOAT = 83,
    VK_FORMAT_R16G16B16_UNORM = 84,
    VK_FORMAT_R16G16B16_SNORM = 85,
    VK_FORMAT_R16G16B16_UINT = 88,
    VK_FORMAT_R16G16B16_SINT = 89,
    VK_FORMAT_R16G16B16_SFLOAT = 90,
    VK_FORMAT_R16G16B16A16_UNORM = 91,
    VK_FORMAT_R16G16B16A16_SNORM = 92,
    VK_FORMAT_R16G16B16A16_UINT = 95,
    VK_FORMAT_R16G16B16A16_SINT = 96,
    VK_FORMAT_R16G16B16A16_SFLOAT = 97,
    VK_FORMAT_R32_UINT = 98,
    VK_FORMAT_R32_SINT = 99,
    VK_FORMAT_R32_SFLOAT = 100,
    VK_FORMAT_R32G32_UINT = 101,
    VK_FORMAT_R32G32_SINT = 102,
    VK_FORMAT_R32G32_SFLOAT = 103,
    VK_FORMAT_R32G32B32_UINT = 104,
    VK_FORMAT_R32G32B32_SINT = 105,
    VK_FORMAT_R32G32B32_SFLOAT = 106,
    VK_FORMAT_R32G32B32A32_UINT = 107,
    VK_FORMAT_R32G32B32A32_SINT = 108,
    VK_FORMAT_R32G32B32A32_SFLOAT = 109,
    VK_FORMAT_B10G11R11_UFLOAT_PACK32 = 122,
    VK_FORMAT_D32_SFLOAT = 126,
};
enum VkPrimitiveTopology {
    VK_PRIMITIVE_TOPOLOGY_POINT_LIST = 0,
    VK_PRIMITIVE_TOPOLOGY_LINE_LIST = 1,
    VK_PRIMITIVE_TOPOLOGY_LINE_STRIP = 2,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST = 3,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP = 4,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN = 5,
    VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY = 6,
    VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY = 7,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY = 8,
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY = 9,
    VK_PRIMITIVE_TOPOLOGY_PATCH_LIST = 10,
};
enum VkSampleCountFlagBits {
    VK_SAMPLE_COUNT_1_BIT = 1,
    VK_SAMPLE_COUNT_2_BIT = 2,
    VK_SAMPLE_COUNT_4_BIT = 4,
};
enum VkCompareOp { VK_COMPARE_OP_NEVER = 0, VK_COMPARE_OP_ALWAYS = 7 };
enum VkStencilOp { VK_STENCIL_OP_KEEP = 0 };
enum VkBlendFactor {
    VK_BLEND_FACTOR_ZERO = 0, VK_BLEND_FACTOR_ONE = 1, VK_BLEND_FACTOR_SRC_COLOR = 2,
    VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR = 3, VK_BLEND_FACTOR_DST_COLOR = 4,
    VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR = 5, VK_BLEND_FACTOR_SRC_ALPHA = 6,
    VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7, VK_BLEND_FACTOR_DST_ALPHA = 8,
    VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA = 9, VK_BLEND_FACTOR_CONSTANT_COLOR = 10,
    VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR = 11, VK_BLEND_FACTOR_CONSTANT_ALPHA = 12,
    VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA = 13, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE = 14,
    VK_BLEND_FACTOR_SRC1_COLOR = 15, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR = 16,
    VK_BLEND_FACTOR_SRC1_ALPHA = 17, VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA = 18,
};
enum VkBlendOp {
    VK_BLEND_OP_ADD = 0, VK_BLEND_OP_SUBTRACT = 1, VK_BLEND_OP_REVERSE_SUBTRACT = 2,
    VK_BLEND_OP_MIN = 3, VK_BLEND_OP_MAX = 4,
};
enum VkShaderStageFlagBits {
    VK_SHADER_STAGE_VERTEX_BIT = 0x1,
    VK_SHADER_STAGE_FRAGMENT_BIT = 0x10,
    VK_SHADER_STAGE_COMPUTE_BIT = 0x20,
    VK_SHADER_STAGE_TASK_BIT_EXT = 0x40,
    VK_SHADER_STAGE_MESH_BIT_EXT = 0x80,
};
struct VkDescriptorBufferInfo { VkBuffer buffer; VkDeviceSize offset; VkDeviceSize range; };
struct VkDescriptorImageInfo { uint64_t sampler; uint64_t imageView; int imageLayout; };
struct VkWriteDescriptorSet {
    uint32_t dstBinding;
    uint32_t descriptorCount;
    int descriptorType;
    const VkDescriptorImageInfo* pImageInfo;
    const VkDescriptorBufferInfo* pBufferInfo;
    const uint64_t* pTexelBufferView;
};
"""

VK_STATE_STUB = r"""#pragma once
#include <cstdint>
#include "render/nvn_api.h"
namespace mkwvk {
constexpr int kNvnStages = 8;
struct nvn_blend_st {
    uint64_t target : 3, src_rgb : 7, dst_rgb : 7, src_a : 7, dst_a : 7, eq_rgb : 3, eq_a : 3;
};
struct nvn_color_st { uint32_t blend_en : 8, logic_op : 4, alpha_func : 4; };
struct nvn_chmask_st { uint32_t mask = 0xffffffffu; };
struct nvn_ms_st { uint8_t enable, samples, a2c, pad[7]; };
struct nvn_poly_st { uint32_t cull : 2, front : 1, mode : 2, offset_en : 3; };
struct nvn_vs_st { uint32_t stride, divisor; };
struct nvn_va_st { uint32_t fmt : 8, offset : 19, stream : 5; };
struct NvnState {
    nvn_blend_st blend[8]{};
    nvn_color_st color{};
    nvn_chmask_st chmask{0xffffffffu};
    nvn_ms_st ms{};
    nvn_poly_st poly{};
    uint32_t vattr[16]{};
    int nvattr = 0;
    nvn_vs_st vstream[16]{};
    NVNbufferRange vbuf[16]{};
    bool depth_clamp = false;
};
} // namespace mkwvk
"""

VK_INTERNAL_STUB = r"""#pragma once
#include <cstdint>
#include <vulkan/vulkan_core.h>
namespace mkwvk {
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, size = 0;
    VkDeviceAddress address = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
} // namespace mkwvk
"""

VK_SHADER_STUB = r"""#pragma once
#include <cstdint>
#include <vector>
#include <vulkan/vulkan_core.h>
namespace Shader {
struct Loads {
    uint32_t mask = 0;
    bool Generic(uint32_t i) const { return ((mask >> i) & 1u) != 0; }
};
struct Info {
    Loads loads{};
    bool stores_frag_color[8]{};
    uint8_t frag_color_components[8]{};
};
} // namespace Shader
namespace mkwvk {
struct Stage {
    int nvn_stage = 0;
    VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_VERTEX_BIT;
    Shader::Info info{};
};
struct Program {
    uint64_t key = 0;
    uint64_t variant = 0;
    bool mesh = false;
    bool fallback = false;
    std::vector<Stage> stages;
};
} // namespace mkwvk
"""

HARNESS = r"""
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "pipe_vb_memo.h"

using namespace mkwvk;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL(%d): %s\n", __LINE__, #cond); g_fail++; } } while (0)

struct Targets {
    VkFormat color_format[8]{};
    void* depth = nullptr;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    int n = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint64_t rt_pipe_sig = 0;
};

struct PipeEntry {
    uint64_t id = 0;
    uint16_t stream_mask = 0;
    bool zero_used = false;
    bool vb_mask_set = false;
};

struct LastVb { VkBuffer b[16]{}; VkDeviceSize o[16]{}, z[16]{}, s[16]{}; };
struct CmdBound {
    LastVb vb{};
    bool vb_valid = false;
    uint16_t vb_bound_mask = 0;
    uint16_t vb_known_mask = 0;
    uint64_t vb_stamp = 0;
    uint64_t vb_reset_seq = 0;
    void reset_keeping_index() {
        vb_valid = false;
        vb_bound_mask = 0;
        vb_known_mask = 0;
        vb_stamp = 0;
        vb_reset_seq++;
    }
    void reset() { reset_keeping_index(); }
};
struct KeptVertex {
    uint64_t addr = 0, size = 0, stamp = 0;
    BufferRef ref{};
    int ok = 0;
};

static uint32_t target_write_mask_stub(const Program& p, const NvnState& s, int i) {
    const Stage* fs = nullptr;
    for (const Stage& st : p.stages)
        if (st.vk_stage == VK_SHADER_STAGE_FRAGMENT_BIT) fs = &st;
    if (!fs || i >= 8 || !fs->info.stores_frag_color[i]) return 0;
    const uint32_t written = fs->info.frag_color_components[i];
    return (s.chmask.mask >> (4 * i)) & 0xFu & (!written ? 0xFu : written);
}

static uint64_t oracle_pipeline_key(const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo,
                                    bool eds3_blend, bool eds3_polygon, bool eds3_clamp, bool eds3_a2c) {
    KeyInputs k;
    k.prog = p.key, k.variant = p.variant;
    k.topo_class = (uint64_t)topology_class(topo), k.samples = (uint64_t)at.samples;
    k.vertex_input = !p.mesh && !p.fallback;
    if (k.vertex_input) {
        const Shader::Info& vs = *pipe_vb_memo::vertex_info_of(p);
        for (int i = 0; i < 16; i++) {
            if (vs.loads.Generic(i)) k.loads |= 1u << i;
            k.vattr[i] = (uint64_t)s.vattr[i], k.divisor[i] = (uint64_t)s.vstream[i].divisor;
        }
        k.nvattr = s.nvattr;
    }
    k.n = at.n;
    for (int i = 0; i < at.n; i++) {
        k.color_format[i] = (uint64_t)at.color_format[i];
        std::memcpy(&k.blend[i], &s.blend[i], 8);
    }
    k.depth_format = (uint64_t)at.depth_format;
    k.blend_en = s.color.blend_en;
    k.eds3_blend = eds3_blend, k.eds3_polygon = eds3_polygon, k.eds3_clamp = eds3_clamp, k.eds3_a2c = eds3_a2c;
    if (!k.eds3_blend)
        for (int i = 0; i < at.n; i++) k.write_masks |= (uint64_t)target_write_mask_stub(p, s, i) << (4 * i);
    k.poly_mode = (uint64_t)s.poly.mode, k.depth_clamp = (uint64_t)s.depth_clamp, k.a2c = (uint64_t)s.ms.a2c;
    return pipeline_key(k);
}

static uint32_t make_va(uint32_t fmt, uint32_t stream, uint32_t off = 0) {
    nvn_va_st a{};
    a.fmt = fmt;
    a.stream = stream;
    a.offset = off;
    uint32_t u = 0;
    std::memcpy(&u, &a, sizeof u);
    return u;
}

static Program make_prog(uint64_t key, uint64_t variant, uint32_t vs_loads, bool mesh = false, bool fallback = false) {
    Program p;
    p.key = key;
    p.variant = variant;
    p.mesh = mesh;
    p.fallback = fallback;
    if (mesh) {
        Stage ms{7, VK_SHADER_STAGE_MESH_BIT_EXT, {}};
        Stage fs{1, VK_SHADER_STAGE_FRAGMENT_BIT, {}};
        fs.info.stores_frag_color[0] = true;
        p.stages = {ms, fs};
    } else {
        Stage vs{0, VK_SHADER_STAGE_VERTEX_BIT, {}};
        vs.info.loads.mask = vs_loads;
        Stage fs{1, VK_SHADER_STAGE_FRAGMENT_BIT, {}};
        fs.info.stores_frag_color[0] = true;
        fs.info.stores_frag_color[1] = true;
        p.stages = {vs, fs};
    }
    return p;
}

static Targets make_targets(int n, VkFormat c0, VkFormat c1, VkFormat df, bool has_d, VkSampleCountFlagBits samples) {
    Targets at;
    at.n = n;
    at.color_format[0] = c0;
    at.color_format[1] = c1;
    at.depth = has_d ? (void*)1 : nullptr;
    at.depth_format = df;
    at.samples = samples;
    at.rt_pipe_sig = pipe_vb_memo::compute_rt_pipe_sig(at.n, (uint32_t)at.samples, at.depth_format, at.depth != nullptr,
                                                       at.color_format);
    return at;
}

// Fake GPU VB state + pool resolver
static VkBuffer buf(uint64_t v) { return reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(v)); }
static VkCommandBuffer cmd_handle() { return reinterpret_cast<VkCommandBuffer>(uintptr_t{1}); }
static const VkBuffer kZeroBuffer = buf(0x99990001ull);
static uint64_t g_stamp = 1;
static std::unordered_map<uint64_t, BufferRef> g_pool_map;
static uint64_t g_gpu_bind_calls = 0;
static uint64_t g_stamp_calls = 0;

struct BoundHwState {
    VkBuffer b[16]{};
    VkDeviceSize o[16]{}, z[16]{}, s[16]{};
    uint32_t bind_calls = 0;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
};

static uint64_t fake_stamp() {
    g_stamp_calls++;
    return g_stamp;
}
static BufferRef fake_bind(uint64_t addr, uint64_t size, bool) {
    (void)size;
    g_gpu_bind_calls++;
    auto it = g_pool_map.find(addr);
    return it != g_pool_map.end() ? it->second : BufferRef{};
}

static uint32_t xorshift(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static void test_pipe_memo() {
    pipe_vb_memo::State st{};
    std::unordered_map<uint64_t, PipeEntry> pipe_table;
    auto oracle_get = [&](const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo,
                          bool eb, bool ep, bool ec, bool ea) -> PipeEntry* {
        uint64_t k = oracle_pipeline_key(p, s, at, topo, eb, ep, ec, ea);
        auto [it, fresh] = pipe_table.emplace(k, PipeEntry{});
        if (fresh) {
            it->second.id = k;
            pipe_vb_memo::compute_vertex_stream_mask(p, s, &it->second.stream_mask, &it->second.zero_used);
            it->second.vb_mask_set = true;
        }
        return &it->second;
    };

    auto lookup_or_fill = [&](const Program& p, const NvnState& s, const Targets& at, VkPrimitiveTopology topo,
                              uint64_t vinput_gen, bool eb, bool ep, bool ec, bool ea, bool* was_hit) -> PipeEntry* {
        pipe_vb_memo::PipeMemoKey pmk{};
        PipeEntry* hit = pipe_vb_memo::memo_lookup<PipeEntry>(
            st, p, s, at, topo, vinput_gen, eb, ep, ec, ea, target_write_mask_stub, pmk);
        if (hit) {
            *was_hit = true;
            return hit;
        }
        *was_hit = false;
        PipeEntry* pe = oracle_get(p, s, at, topo, eb, ep, ec, ea);
        pipe_vb_memo::memo_store(st, pmk, pe);
        return pe;
    };

    Program p1 = make_prog(0x1111, 1, 0b0011u); // loads attrs 0, 1
    Program p2 = make_prog(0x2222, 1, 0b0001u); // loads attr 0
    Program p_mesh = make_prog(0x3333, 1, 0, true, false);
    Program p_fb = make_prog(0x4444, 1, 0b0011u, false, true);

    NvnState s{};
    s.nvattr = 3;
    s.vattr[0] = make_va(0x2e, 0); // rgba32f, stream 0
    s.vattr[1] = make_va(0x16, 2); // rg32f, stream 2
    s.vattr[2] = make_va(0x0a, 5); // r32f, stream 5 (NOT loaded by p1!)
    uint64_t vgen = 1;
    Targets at1 = make_targets(1, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, VK_FORMAT_D32_SFLOAT, true, VK_SAMPLE_COUNT_1_BIT);
    Targets at2 = make_targets(2, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_D32_SFLOAT, true, VK_SAMPLE_COUNT_1_BIT);

    // 1. Cold miss then warm hit
    bool hit = false;
    PipeEntry* e1 = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && e1->stream_mask == 0b0101u && !e1->zero_used);
    PipeEntry* e1_again = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(hit && e1_again == e1);

    // Same topo_class (TRIANGLE_STRIP -> class 2 == TRIANGLE_LIST) still hits
    PipeEntry* e1_strip = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, vgen, true, true, true, true, &hit);
    CHECK(hit && e1_strip == e1);

    // Different topo_class (LINE_LIST -> class 1) misses
    PipeEntry* e1_line = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && e1_line != e1 && e1_line == oracle_get(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, true, true, true, true));

    // 2. Stride / vbuf changes do NOT affect vgen -> still hits
    s.vstream[0].stride = 32;
    s.vbuf[0] = {0x10000, 4096};
    PipeEntry* e1_stride = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(hit && e1_stride == e1);

    // 3. Unloaded attribute (attr 2) changed + vgen bumped -> vinput_sig unchanged -> STILL HITS PipeMemo!
    s.vattr[2] = make_va(0x25, 4);
    vgen++;
    PipeEntry* e1_unloaded = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(hit && e1_unloaded == e1);

    // 4. Loaded attribute (attr 1) changed + vgen bumped -> misses & returns new PipeEntry
    s.vattr[1] = make_va(0x2e, 3);
    vgen++;
    PipeEntry* e1_attr1 = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && e1_attr1 != e1 && e1_attr1->stream_mask == 0b1001u);

    // 5. Divisor change + vgen bumped -> misses & returns new PipeEntry
    s.vstream[0].divisor = 1;
    vgen++;
    PipeEntry* e1_div = lookup_or_fill(p1, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && e1_div != e1_attr1);

    // 6. RT signature change (at1 -> at2) -> misses
    PipeEntry* e1_at2 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && e1_at2 != e1_div);

    // 7. EDS3 all true: changing blend / poly / depth_clamp / a2c STILL HITS!
    s.color.blend_en = 1;
    s.blend[0].src_rgb = 6;
    s.poly.mode = 1;
    s.depth_clamp = true;
    s.ms.a2c = 1;
    PipeEntry* e1_eds3 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(hit && e1_eds3 == e1_at2);

    // 8. Non-EDS3: each disabled eds3_* flag causes misses when its state mutates
    PipeEntry* eb0 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, false, true, true, true, &hit);
    CHECK(!hit);
    s.blend[0].dst_rgb = 7;
    PipeEntry* eb1 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, false, true, true, true, &hit);
    CHECK(!hit && eb1 != eb0);
    s.chmask.mask = 0x5;
    PipeEntry* eb2 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, false, true, true, true, &hit);
    CHECK(!hit && eb2 != eb1);

    s.poly.mode = 0;
    PipeEntry* ep0 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, false, true, true, &hit);
    CHECK(!hit);
    s.poly.mode = 1;
    PipeEntry* ep1 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, false, true, true, &hit);
    CHECK(!hit && ep1 != ep0);

    s.depth_clamp = false;
    PipeEntry* ec0 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, false, true, &hit);
    CHECK(!hit);
    s.depth_clamp = true;
    PipeEntry* ec1 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, false, true, &hit);
    CHECK(!hit && ec1 != ec0);

    s.ms.a2c = 0;
    PipeEntry* ea0 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, false, &hit);
    CHECK(!hit);
    s.ms.a2c = 1;
    PipeEntry* ea1 = lookup_or_fill(p1, s, at2, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, false, &hit);
    CHECK(!hit && ea1 != ea0);

    // 9. Mesh and fallback programs: vinput_sig == 0, ignore vattr/divisor changes
    PipeEntry* em0 = lookup_or_fill(p_mesh, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && em0->stream_mask == 0);
    s.vattr[0] = make_va(0x01, 1);
    s.vstream[0].divisor = 4;
    vgen++;
    PipeEntry* em1 = lookup_or_fill(p_mesh, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(hit && em1 == em0);

    PipeEntry* ef0 = lookup_or_fill(p_fb, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && ef0->stream_mask == 0);
    s.vattr[0] = make_va(0x2e, 0);
    vgen++;
    PipeEntry* ef1 = lookup_or_fill(p_fb, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(hit && ef1 == ef0);

    // 10. Program* address reuse with different key must not falsely hit loads_cache or memo!
    Program* dyn_p = new Program(p1);
    PipeEntry* ed0 = lookup_or_fill(*dyn_p, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit);
    dyn_p->key = 0xABCDEF0123456789ull;
    dyn_p->stages[0].info.loads.mask = 0b0100u;
    PipeEntry* ed1 = lookup_or_fill(*dyn_p, s, at1, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, vgen, true, true, true, true, &hit);
    CHECK(!hit && ed1 != ed0 && ed1->stream_mask == (1u << 4));
    delete dyn_p;

    // Unused variable check
    (void)p2;
}

static void test_sparse_vb() {
    g_stamp = 1;
    g_pool_map.clear();
    g_pool_map[0x1000] = {buf(101), 0x100, 0x1000, 0};
    g_pool_map[0x2000] = {buf(102), 0x200, 0x1000, 0};
    g_pool_map[0x3000] = {buf(103), 0x300, 0x1000, 0};
    g_pool_map[0x4000] = {buf(104), 0x400, 0x1000, 0};
    g_pool_map[0x5000] = {buf(105), 0x500, 0x1000, 0};

    NvnState s{};
    s.vbuf[0] = {0x1000, 256}; s.vstream[0].stride = 16;
    s.vbuf[1] = {0x2000, 512}; s.vstream[1].stride = 32;
    s.vbuf[4] = {0x3000, 128}; s.vstream[4].stride = 12;
    s.vbuf[7] = {0x4000, 64};  s.vstream[7].stride = 8;

    CmdBound cb{};
    KeptVertex kept[16]{};
    BoundHwState hw{};
    auto cmd_bind = [&](VkCommandBuffer, uint32_t first, uint32_t count, const VkBuffer* b, const VkDeviceSize* o,
                        const VkDeviceSize* z, const VkDeviceSize* st) {
        hw.bind_calls++;
        hw.ranges.push_back({first, count});
        for (uint32_t i = 0; i < count; i++) {
            hw.b[first + i] = b[i];
            hw.o[first + i] = o[i];
            hw.z[first + i] = z[i];
            hw.s[first + i] = st[i];
        }
    };
    uint16_t vb_dirty = 0xFFFFu;
    auto take_dirty = [&]() { uint16_t d = vb_dirty; vb_dirty = 0; return d; };

    // 1. Pipeline A uses streams {0, 1}
    uint64_t stamp_calls_before = g_stamp_calls;
    bool ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0011u, false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.bind_calls == 1 && hw.ranges.back() == std::pair(0u, 2u));
    CHECK(hw.b[0] == buf(101) && hw.b[1] == buf(102) && hw.b[4] == VK_NULL_HANDLE);
    CHECK(g_stamp_calls - stamp_calls_before == 4); // 1 initial + 2 cold kept_vb misses + 1 end-of-bind stamp check

    // 2. Pipeline B uses only stream {0}; meanwhile stream 1 mutates to 0x5000!
    s.vbuf[1] = {0x5000, 1024};
    vb_dirty |= uint16_t(1u << 1);
    hw.ranges.clear();
    uint32_t calls_before = hw.bind_calls;
    stamp_calls_before = g_stamp_calls;
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0001u, false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.bind_calls == calls_before); // Pipeline B didn't touch stream 1 or rebind stream 0!
    CHECK(g_stamp_calls - stamp_calls_before == 1); // ONLY 1 gpu_bind_stamp() call on hit!

    // 3. Pipeline A again ({0, 1}): MUST rebind stream 1 to 105 (NOT skip it!), and MUST NOT rebind stream 0!
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0011u, false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.bind_calls == calls_before + 1 && hw.ranges.back() == std::pair(1u, 1u));
    CHECK(hw.b[1] == buf(105) && hw.z[1] == 1024);

    // 4. Stride-only mutation on stream 0: rebinds stream 0 only, hits kept_vb[0] (0 gpu_buffer_bind calls)
    uint64_t binds_before = g_gpu_bind_calls;
    s.vstream[0].stride = 24;
    vb_dirty |= uint16_t(1u << 0);
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0011u, false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && g_gpu_bind_calls == binds_before && hw.ranges.back() == std::pair(0u, 1u) && hw.s[0] == 24);

    // 5. zero_used binds slot 15 once, then skips on repeated draws
    calls_before = hw.bind_calls;
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0011u, true, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.bind_calls == calls_before + 1 && hw.ranges.back() == std::pair(15u, 1u) && hw.b[15] == kZeroBuffer);
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0011u, true, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.bind_calls == calls_before + 1);

    // 6. gpu_bind_stamp() bump re-resolves streams 0..14 (e.g. VRAM mirror created)
    g_pool_map[0x1000] = {buf(201), 0x100, 0x1000, 0};
    g_stamp++;
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b0011u, true, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.b[0] == buf(201) && hw.b[1] == buf(105) && hw.b[15] == kZeroBuffer);
    // Notice stream 1 resolved to the SAME {105, 0x500, 1024, 32}, so vb_known_mask skipped re-emitting slot 1!
    CHECK(hw.ranges.back() == std::pair(0u, 1u));

    // 7. Failed gpu_buffer_bind (!r) returns false, binds zero_buffer, and retries on next draw once mapped
    s.vbuf[4] = {0xDEAD, 64};
    vb_dirty |= uint16_t(1u << 4);
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b10000u, false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(!ok && hw.b[4] == kZeroBuffer);
    g_pool_map[0xDEAD] = {buf(304), 0, 64, 0};
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), 0b10000u, false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.b[4] == buf(304));

    // 8. Non-contiguous dirty slots {0, 4, 7} emit exact contiguous runs
    cb.reset();
    hw.ranges.clear();
    ok = pipe_vb_memo::bind_vertex_streams_fast(
        cmd_handle(), s, take_dirty(), fake_stamp(), (1u << 0) | (1u << 4) | (1u << 7), false, cb, kept, kZeroBuffer,
        fake_stamp, fake_bind, cmd_bind, [] {});
    CHECK(ok && hw.ranges.size() == 3);
    CHECK(hw.ranges[0] == std::pair(0u, 1u) && hw.ranges[1] == std::pair(4u, 1u) && hw.ranges[2] == std::pair(7u, 1u));
}

static void test_randomized_ab_trace() {
    uint32_t rng = 0xCAFEBABEu;
    g_stamp = 10;
    g_pool_map.clear();
    const uint64_t addrs[8] = {0, 0x10000, 0x20000, 0x30000, 0x40000, 0x50000, 0x60000, 0x70000};
    for (int i = 1; i < 8; i++) g_pool_map[addrs[i]] = {buf((uint64_t)(1000 + i)), (uint64_t)i * 64, 0x2000, 0};

    std::vector<Program> progs;
    progs.push_back(make_prog(0xA001, 1, 0b0001u));
    progs.push_back(make_prog(0xA002, 1, 0b0101u));
    progs.push_back(make_prog(0xA003, 1, 0b10110u));
    progs.push_back(make_prog(0xA004, 1, 0b111111u));
    progs.push_back(make_prog(0xA005, 1, 0, true, false));
    progs.push_back(make_prog(0xA006, 1, 0b0011u, false, true));

    Targets rts[3] = {
        make_targets(1, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, VK_FORMAT_D32_SFLOAT, true, VK_SAMPLE_COUNT_1_BIT),
        make_targets(2, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_D32_SFLOAT, true, VK_SAMPLE_COUNT_1_BIT),
        make_targets(1, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, false, VK_SAMPLE_COUNT_4_BIT),
    };

    pipe_vb_memo::State memo_st{};
    std::unordered_map<uint64_t, PipeEntry> pipe_table;
    NvnState s{};
    s.nvattr = 6;
    for (int i = 0; i < 6; i++) s.vattr[i] = make_va(0x2e, (uint32_t)(i % 6));
    uint64_t vgen = 1;
    uint16_t vb_dirty = 0xFFFFu;
    CmdBound cb_fast{}, cb_legacy{};
    KeptVertex kept_fast[16]{}, kept_legacy[16]{};
    BoundHwState hw_fast{}, hw_legacy{};

    auto bind_fast = [&](VkCommandBuffer, uint32_t first, uint32_t count, const VkBuffer* b, const VkDeviceSize* o,
                         const VkDeviceSize* z, const VkDeviceSize* st) {
        for (uint32_t i = 0; i < count; i++) {
            hw_fast.b[first + i] = b[i]; hw_fast.o[first + i] = o[i];
            hw_fast.z[first + i] = z[i]; hw_fast.s[first + i] = st[i];
        }
    };
    auto bind_legacy = [&](VkCommandBuffer, uint32_t first, uint32_t count, const VkBuffer* b, const VkDeviceSize* o,
                           const VkDeviceSize* z, const VkDeviceSize* st) {
        for (uint32_t i = 0; i < count; i++) {
            hw_legacy.b[first + i] = b[i]; hw_legacy.o[first + i] = o[i];
            hw_legacy.z[first + i] = z[i]; hw_legacy.s[first + i] = st[i];
        }
    };

    int fast_mode = 1;
    for (int step = 0; step < 2000; step++) {
        // Simulate HOS_AB flips between recordings (draw_begin_recording calls bound().reset())
        if (step % 40 == 0) {
            fast_mode = ((step / 40) % 2 == 0) ? 1 : 0;
            cb_fast.reset();
            cb_legacy.reset();
            if (fast_mode != 0) std::memset(&memo_st, 0, sizeof memo_st);
        }
        // Random state mutations
        if (xorshift(rng) % 4 == 0) {
            uint32_t slot = xorshift(rng) % 8u;
            uint64_t addr = addrs[xorshift(rng) % 8u];
            uint64_t sz = (xorshift(rng) % 5 == 0) ? 0 : (64u + (xorshift(rng) % 1024u));
            if (slot < 15 && (s.vbuf[slot].address != addr || s.vbuf[slot].size != sz))
                vb_dirty |= uint16_t(1u << slot);
            s.vbuf[slot] = {addr, sz};
        }
        if (xorshift(rng) % 5 == 0) {
            uint32_t slot = xorshift(rng) % 8u;
            uint32_t str = (xorshift(rng) % 4u) * 8u;
            uint32_t div = (xorshift(rng) % 6 == 0) ? (xorshift(rng) % 3u) : 0u;
            if (s.vstream[slot].divisor != div) vgen++;
            if (slot < 15 && s.vstream[slot].stride != str) vb_dirty |= uint16_t(1u << slot);
            s.vstream[slot] = {str, div};
        }
        if (xorshift(rng) % 7 == 0) {
            uint32_t ai = xorshift(rng) % 8u;
            uint32_t fmt = (xorshift(rng) % 5 == 0) ? 0u : 0x2eu;
            uint32_t strm = xorshift(rng) % 16u; // sometimes >= 15 (triggers zero_used!)
            uint32_t va = make_va(fmt, strm);
            if (s.vattr[ai] != va) { s.vattr[ai] = va; vgen++; }
        }
        if (xorshift(rng) % 19 == 0) {
            int nn = 1 + (int)(xorshift(rng) % 8u);
            if (s.nvattr != nn) { s.nvattr = nn; vgen++; }
        }
        if (xorshift(rng) % 9 == 0) {
            s.color.blend_en = (uint32_t)(xorshift(rng) & 3u);
            s.blend[0].src_rgb = (uint32_t)(xorshift(rng) % 10u);
            s.chmask.mask = (uint32_t)(xorshift(rng) & 0xFFu);
            s.poly.mode = (uint32_t)(xorshift(rng) % 3u);
            s.depth_clamp = (xorshift(rng) & 1u) != 0;
            s.ms.a2c = (uint8_t)(xorshift(rng) & 1u);
        }
        if (xorshift(rng) % 23 == 0) {
            g_stamp++;
            if (xorshift(rng) % 2 == 0) g_pool_map[0x20000] = {buf((uint64_t)(2000 + step)), 0x100, 0x2000, 0};
        }
        if (xorshift(rng) % 31 == 0) {
            cb_fast.reset_keeping_index();
            cb_legacy.reset_keeping_index();
        }

        const Program& p = progs[xorshift(rng) % progs.size()];
        const Targets& at = rts[xorshift(rng) % 3u];
        const VkPrimitiveTopology topo = (xorshift(rng) % 4 == 0) ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        const bool eb = (step & 1) == 0;
        const bool ep = (step & 2) == 0;
        const bool ec = (step & 4) == 0;
        const bool ea = (step & 8) == 0;

        // Legacy oracle pipeline
        const uint64_t okey = oracle_pipeline_key(p, s, at, topo, eb, ep, ec, ea);
        auto [it, fresh] = pipe_table.emplace(okey, PipeEntry{});
        if (fresh) {
            it->second.id = okey;
            pipe_vb_memo::compute_vertex_stream_mask(p, s, &it->second.stream_mask, &it->second.zero_used);
            it->second.vb_mask_set = true;
        }
        PipeEntry* legacy_pe = &it->second;

        // Fast PipeMemo check
        pipe_vb_memo::PipeMemoKey pmk{};
        PipeEntry* memo_pe = pipe_vb_memo::memo_lookup<PipeEntry>(
            memo_st, p, s, at, topo, vgen, eb, ep, ec, ea, target_write_mask_stub, pmk);
        if (memo_pe) {
            CHECK(memo_pe == legacy_pe);
        } else {
            pipe_vb_memo::memo_store(memo_st, pmk, legacy_pe);
        }

        if (p.fallback) {
            cb_fast.reset_keeping_index();
            cb_legacy.reset_keeping_index();
        }
        if (p.mesh || p.fallback) continue;

        // Legacy VB resolution
        VkBuffer vbufs[16]; VkDeviceSize voffs[16], vsizes[16], vstrides[16];
        for (uint32_t b = 0; b < 16; b++) {
            vbufs[b] = kZeroBuffer; voffs[b] = 0; vsizes[b] = 65536; vstrides[b] = 0;
            if (b == 15 || !s.vbuf[b].address) continue;
            const uint64_t va = s.vbuf[b].address, vs = std::max<uint64_t>(s.vbuf[b].size, 1);
            BufferRef r;
            if (vertex_bind_reuse(va, vs, g_stamp, kept_legacy[b].addr, kept_legacy[b].size, kept_legacy[b].stamp, kept_legacy[b].ok))
                r = kept_legacy[b].ref;
            else {
                r = fake_bind(va, vs, false);
                kept_legacy[b] = {va, vs, g_stamp, r, r ? 1 : 0};
            }
            if (!r) continue;
            vbufs[b] = r.buffer; voffs[b] = r.offset;
            vsizes[b] = s.vbuf[b].size ? s.vbuf[b].size : VK_WHOLE_SIZE;
            vstrides[b] = s.vstream[b].stride;
        }
        uint32_t f0 = 0, c0 = 0;
        vertex_bind_range(vbufs, voffs, vsizes, vstrides, cb_legacy.vb.b, cb_legacy.vb.o, cb_legacy.vb.z, cb_legacy.vb.s,
                          cb_legacy.vb_valid, &f0, &c0);
        if (c0) {
            bind_legacy(cmd_handle(), f0, c0, vbufs + f0, voffs + f0, vsizes + f0, vstrides + f0);
            std::memcpy(cb_legacy.vb.b, vbufs, sizeof vbufs);
            std::memcpy(cb_legacy.vb.o, voffs, sizeof voffs);
            std::memcpy(cb_legacy.vb.z, vsizes, sizeof vsizes);
            std::memcpy(cb_legacy.vb.s, vstrides, sizeof vstrides);
            cb_legacy.vb_valid = true;
        }

        // Fast sparse VB (mode == 1) vs shadow parity check (mode == 0/2)
        const uint16_t dirty = vb_dirty;
        vb_dirty = 0;
        if (fast_mode == 1) {
            pipe_vb_memo::bind_vertex_streams_fast(
                cmd_handle(), s, dirty, g_stamp, legacy_pe->stream_mask, legacy_pe->zero_used, cb_fast, kept_fast, kZeroBuffer,
                fake_stamp, fake_bind, bind_fast, [] {});
            const uint16_t need_mask = (uint16_t)(legacy_pe->stream_mask | (legacy_pe->zero_used ? (1u << 15) : 0u));
            for (uint32_t b = 0; b < 16; b++) {
                if (!((need_mask >> b) & 1u)) continue;
                CHECK(hw_fast.b[b] == hw_legacy.b[b] && hw_fast.o[b] == hw_legacy.o[b] &&
                      hw_fast.z[b] == hw_legacy.z[b] && hw_fast.s[b] == hw_legacy.s[b]);
            }
        } else {
            pipe_vb_memo::check_vb_shadow_step(
                memo_st.check_vb, s, dirty, g_stamp, cb_legacy.vb_reset_seq, legacy_pe->stream_mask,
                legacy_pe->zero_used, kept_fast, kZeroBuffer, fake_stamp, fake_bind);
            uint64_t mismatches = 0;
            pipe_vb_memo::check_vb_parity(
                memo_st.check_vb, cb_legacy, legacy_pe->stream_mask, legacy_pe->zero_used, p.key, mismatches,
                [](uint32_t, uint64_t, VkBuffer, VkDeviceSize, VkDeviceSize, VkDeviceSize,
                   VkBuffer, VkDeviceSize, VkDeviceSize, VkDeviceSize) {});
            CHECK(mismatches == 0);
        }
    }
}

int main() {
    test_pipe_memo();
    test_sparse_vb();
    test_randomized_ab_trace();
    if (g_fail) {
        std::printf("FAILED: %d checks\n", g_fail);
        return 1;
    }
    std::printf("OK: PipeMemo, sparse VB binding, and 2000-op randomized A/B trace matched oracle (0 mismatches)\n");
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def find_vulkan_headers(explicit):
    if explicit:
        return explicit
    local_app = os.environ.get("LOCALAPPDATA")
    if local_app:
        tools = Path(local_app) / "longshot-dev" / "tools-store"
        if tools.is_dir():
            for inc in sorted(tools.glob("*/tools/cpm/vulkanheaders/*/include")):
                if (inc / "vulkan" / "vulkan_core.h").is_file():
                    return inc
    return None


def mutate_header(text, variant):
    if variant is None:
        return text
    if variant == "ignore_vinput_gen":
        old = "if (slot.valid && slot.gen == vinput_gen && slot.mask == loads) return slot.sig;"
        assert old in text
        return text.replace(old, "if (slot.valid && ((void)vinput_gen, true) && slot.mask == loads) return slot.sig;", 1)
    if variant == "ignore_non_eds3":
        old = "if (eds3_blend && eds3_polygon && eds3_clamp && eds3_a2c) return 0;"
        assert old in text
        return text.replace(old, "(void)eds3_blend; (void)eds3_polygon; (void)eds3_clamp; (void)eds3_a2c; return 0;", 1)
    if variant == "ignore_rt_sig":
        old = "const uint64_t rt_sig = at.rt_pipe_sig;"
        assert old in text
        return text.replace(old, "const uint64_t rt_sig = ((void)at, 0ull);", 1)
    if variant == "ignore_vb_dirty":
        old = "cb.vb_bound_mask &= (uint16_t)~vb_dirty;"
        assert old in text
        return text.replace(old, "(void)vb_dirty;", 1)
    if variant == "ignore_vb_stamp":
        old = "if (vstamp != cb.vb_stamp) {"
        assert old in text
        return text.replace(old, "if (((void)vstamp, false)) {", 1)
    if variant == "ignore_zero_used":
        old = "const uint16_t need_mask = (uint16_t)(stream_mask | (zero_used ? (1u << 15) : 0u));"
        assert old in text
        return text.replace(old, "(void)zero_used; const uint16_t need_mask = stream_mask;", 2)
    if variant == "skip_failed_vb_retry":
        old = "if (ok) resolved_ok_mask |= uint16_t(1u << b);\n        else complete = false;"
        assert old in text
        return text.replace(old, "resolved_ok_mask |= uint16_t(1u << b); if (!ok) complete = false;", 1)
    raise ValueError("unknown variant: " + variant)


def source_checks(src):
    sw = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_PIPE_VB_FAST," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_PIPE_VB_FAST, ...)")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "pipe_vb_memo.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "pipe_vb_memo.h"')
    if "pipe_vb_fast_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fail("draw_begin_recording does not call pipe_vb_fast_begin_recording()")
    if 'host->ab_value("RX_VK_PIPE_VB_FAST"' not in block(draw, "void pipe_vb_fast_begin_recording()"):
        fail("pipe_vb_fast_begin_recording does not read host->ab_value(\"RX_VK_PIPE_VB_FAST\", ...)")
    if "TLS_OBJECT(pipe_memo_tls, pipe_vb_memo::State)" not in draw:
        fail("vk_draw.cpp does not declare pipe_memo_tls as TLS_OBJECT")
    draw_fn = block(draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    for needle in ("pipe_vb_memo::memo_lookup<PipeEntry>(", "pipe_vb_memo::memo_store(",
                   "pipe_vb_memo::bind_vertex_streams_fast(", "pipe_vb_memo::check_vb_shadow_step(",
                   "pipe_vb_memo::check_vb_parity("):
        if needle not in draw_fn:
            fail("draw() is missing " + needle)
    fast_vb_blk = draw_fn[draw_fn.index("pipe_vb_memo::bind_vertex_streams_fast("):draw_fn.index("goto vb_after_bind;")]
    if "vkCmdBindVertexBuffers2(" not in fast_vb_blk or "\n            vkCmdBindVertexBuffers2," in fast_vb_blk:
        fail("bind_vertex_streams_fast must invoke vkCmdBindVertexBuffers2(...) via macro expansion, not bare function pointer")
    ab_test = (src / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_PIPE_VB_FAST": "gpu/vk/vk_draw.cpp"' not in ab_test:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_PIPE_VB_FAST"')
    replay = (src / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    for op in ("case NOP_BIND_VATTR:", "case NOP_BIND_VSTREAM:", "case NOP_BIND_VBUF:"):
        if op not in replay:
            fail("vk_replay.cpp missing " + op)
    vstream_blk = replay[replay.index("case NOP_BIND_VSTREAM:"):replay.index("case NOP_BIND_VBUF:")]
    if "vinput_gen++" not in vstream_blk or "vb_dirty |=" not in vstream_blk:
        fail("NOP_BIND_VSTREAM does not maintain vinput_gen and vb_dirty")
    vbuf_blk = replay[replay.index("case NOP_BIND_VBUF:"):replay.index("case NOP_BIND_BUFS:")]
    if "vinput_gen" in vbuf_blk or "vb_dirty |=" not in vbuf_blk:
        fail("NOP_BIND_VBUF must update vb_dirty without bumping vinput_gen")


def build_and_run(cxx, src, tmp, vk_headers, variant=None):
    vdir = tmp / (variant or "good")
    vkdir = vdir / "vk"
    vkdir.mkdir(parents=True, exist_ok=True)
    (vdir / "render").mkdir(parents=True, exist_ok=True)
    shutil.copy(src / "gpu/render/nvn_api.h", vdir / "render/nvn_api.h")
    shutil.copy(src / "gpu/vk/draw_key.h", vkdir / "draw_key.h")
    (vkdir / "vk_state.h").write_text(VK_STATE_STUB, encoding="utf-8")
    (vkdir / "vk_internal.h").write_text(VK_INTERNAL_STUB, encoding="utf-8")
    (vkdir / "vk_shader.h").write_text(VK_SHADER_STUB, encoding="utf-8")
    if not vk_headers:
        (vkdir / "vulkan").mkdir(parents=True, exist_ok=True)
        (vkdir / "vulkan/vulkan_core.h").write_text(VK_CORE_STUB, encoding="utf-8")
    memo_text = (src / "gpu/vk/pipe_vb_memo.h").read_text(encoding="utf-8")
    (vkdir / "pipe_vb_memo.h").write_text(mutate_header(memo_text, variant), encoding="utf-8")
    cpp = vkdir / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8")
    exe = vdir / ("pipe_vb_memo_test.exe" if os.name == "nt" else "pipe_vb_memo_test")
    cmd = [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
           "-I" + str(vkdir), "-I" + str(vdir)]
    if vk_headers:
        cmd.extend(["-I", str(vk_headers)])
    cmd.extend([str(cpp), "-o", str(exe)])
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("compile failed for " + (variant or "good"))
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, creationflags=flags)
    return r.returncode, (r.stdout + r.stderr).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--headers", type=Path, default=None)
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    src = args.source
    if not (src / "gpu/vk/pipe_vb_memo.h").exists():
        fail("gpu/vk/pipe_vb_memo.h is missing")
    vk_headers = find_vulkan_headers(args.headers)
    source_checks(src)
    with tempfile.TemporaryDirectory(prefix="longshot-pipe-vb-fast-") as folder:
        tmp = Path(folder)
        rc, out = build_and_run(cxx, src, tmp, vk_headers, None)
        print(out)
        if rc != 0:
            fail("pipe_vb_memo verification failed")
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, src, tmp, vk_headers, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))
    print("PASS: gpu/vk/pipe_vb_memo.h PipeMemo, sparse VB binding, 2000-op A/B trace, source wiring, and %d broken variants"
          % len(MUST_FAIL))


if __name__ == "__main__":
    main()
