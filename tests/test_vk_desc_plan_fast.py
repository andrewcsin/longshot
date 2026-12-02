"""RX_VK_DESC_PLAN_FAST (gpu/vk/desc_plan_fast.h): precompiled per-program descriptor plans; no GPU or game data.

Cuts real driver_bank_word from gpu/vk/vk_bank.cpp and real view_type, image_format, handle_of,
handle_is_storage_pointer, program_ubo_delta_safe from gpu/vk/vk_draw.cpp; compiles gpu/vk/desc_plan_fast.h
and gpu/vk/flat_map.h verbatim against stub runtime types; verifies:
  1. DescPlan compilation + execution across all 6 descriptor types (UBOs, SSBOs incl. miss_binding,
     SimTurfStorage, c0+0x880, native_global_bounds, bare tables, c0 fast-read, texel/image buffers,
     textures incl. depth_samples, is_ptr, c2 primary/secondary/shift_single_word, TexTable, storage images),
     comparing every output field against a baseline oracle.
  2. L1 256 x 2 MRU hit, promotion, and eviction without recompiling plans in by_prog.
  3. (ptr, key, variant) ABA safety including 3-step same-address reuse (P1 -> P2 -> P1).
  4. Template pointer reuse (unchanged pointers skip copy/patch; capacity growth reallocation re-patches;
     !push and baseline invalidation re-copy).
  5. ubo_entries_tpl parity & depth_samples / desc_fp() / draw_sampled() parity.
  6. Source wiring checks + 14 MUST_FAIL broken variants (incl. shared execute_plan ops).

python -I -B tests/test_vk_desc_plan_fast.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import compiler_command, parse_compiler  # noqa: E402
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

MUST_FAIL = (
    "ignore_variant_in_l1",
    "ignore_key_in_l1",
    "ignore_aba_in_slow",
    "skip_l1_invalidate",
    "ignore_bufs_ptr_reuse",
    "ignore_imgs_ptr_reuse",
    "skip_ubo_entries_tpl",
    "broken_c2_shift_single",
    "skip_push_guard_reuse",
    "broken_exec_ubo",
    "broken_exec_depth_samples",
    "skip_ubo_entry_stamp",
    "broken_depth_dummy",
    "skip_depth_guard",
)

VK_STATE_STUB = r"""#pragma once
#include <cstdint>
namespace mkwvk {
constexpr int kNvnStages = 8;
struct nvn_p_bind_buf { uint64_t addr = 0; uint64_t size = 0; };
struct NvnState {
    nvn_p_bind_buf ubo[kNvnStages][16]{};
    nvn_p_bind_buf ssbo[kNvnStages][16]{};
    uint64_t tex[kNvnStages][128]{};
    uint64_t samp[kNvnStages][128]{};
    uint64_t img[kNvnStages][32]{};
    uint32_t grid[4]{};
    uint8_t cs_push[256]{};
    uint32_t cs_push_n = 0;
};
}
"""

VK_INTERNAL_STUB = r"""#pragma once
#include <cstdint>
using VkSampler = uint64_t;
using VkImageView = uint64_t;
using VkBuffer = uint64_t;
using VkBufferView = uint64_t;
using VkDescriptorSet = uint64_t;
using VkDeviceSize = uint64_t;
using VkDeviceAddress = uint64_t;
constexpr uint64_t VK_NULL_HANDLE = 0;
constexpr uint64_t VK_WHOLE_SIZE = ~0ull;

enum VkStructureType {
    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET = 35,
};
enum VkDescriptorType {
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER = 1,
    VK_DESCRIPTOR_TYPE_STORAGE_IMAGE = 3,
    VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER = 4,
    VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER = 5,
    VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER = 6,
    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER = 7,
};
enum VkImageViewType {
    VK_IMAGE_VIEW_TYPE_1D = 0,
    VK_IMAGE_VIEW_TYPE_2D = 1,
    VK_IMAGE_VIEW_TYPE_3D = 2,
    VK_IMAGE_VIEW_TYPE_CUBE = 3,
    VK_IMAGE_VIEW_TYPE_1D_ARRAY = 4,
    VK_IMAGE_VIEW_TYPE_2D_ARRAY = 5,
    VK_IMAGE_VIEW_TYPE_CUBE_ARRAY = 6,
};
enum VkImageLayout {
    VK_IMAGE_LAYOUT_GENERAL = 1,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4,
};
enum VkFormat {
    VK_FORMAT_UNDEFINED = 0,
    VK_FORMAT_R8_UINT = 13,
    VK_FORMAT_R8_SINT = 14,
    VK_FORMAT_R16_UINT = 74,
    VK_FORMAT_R16_SINT = 75,
    VK_FORMAT_R32_UINT = 98,
    VK_FORMAT_R32G32_UINT = 101,
    VK_FORMAT_R32G32B32A32_UINT = 107,
    VK_FORMAT_D32_FLOAT = 126,
};
enum VkShaderStageFlagBits {
    VK_SHADER_STAGE_VERTEX_BIT = 0x01,
    VK_SHADER_STAGE_FRAGMENT_BIT = 0x10,
    VK_SHADER_STAGE_COMPUTE_BIT = 0x20,
};
struct VkDescriptorBufferInfo {
    VkBuffer buffer;
    VkDeviceSize offset;
    VkDeviceSize range;
};
struct VkDescriptorImageInfo {
    VkSampler sampler;
    VkImageView imageView;
    VkImageLayout imageLayout;
};
struct VkWriteDescriptorSet {
    VkStructureType sType;
    const void* pNext;
    VkDescriptorSet dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
    VkDescriptorType descriptorType;
    const VkDescriptorImageInfo* pImageInfo;
    const VkDescriptorBufferInfo* pBufferInfo;
    const VkBufferView* pTexelBufferView;
};
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint64_t offset = 0, size = 0;
    VkDeviceAddress address = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
"""

VK_SHADER_STUB = r"""#pragma once
#include <atomic>
#include <cstdint>
#include <vector>
#include "vk_internal.h"
#include "vk_state.h"

namespace Shader {
enum class TextureType : uint32_t {
    Color1D,
    ColorArray1D,
    Color2D,
    ColorArray2D,
    Color3D,
    ColorCube,
    ColorArrayCube,
    Buffer,
    Color2DRect,
};
enum class ImageFormat : uint32_t {
    Typeless,
    R8_UINT,
    R8_SINT,
    R16_UINT,
    R16_SINT,
    R32_UINT,
    R32G32_UINT,
    R32G32B32A32_UINT,
};
struct ConstantBufferDescriptor {
    uint32_t index = 0;
    uint32_t count = 1;
};
struct StorageBufferDescriptor {
    uint32_t cbuf_index = 0;
    uint32_t cbuf_offset = 0;
    uint32_t count = 1;
    bool is_written = false;
};
inline constexpr uint32_t kSimTurfStorageBit = 0x80000000u, kSimTurfStoragePool = 0x40000000u,
                          kSimTurfStorageCreator = 0x20000000u;
constexpr uint32_t SimTurfStorageOffset(uint32_t orig, bool pool, bool creator) noexcept {
    return kSimTurfStorageBit | (pool ? kSimTurfStoragePool : 0u) | (creator ? kSimTurfStorageCreator : 0u) |
           (orig & 0xffffu);
}
constexpr bool IsSimTurfStorage(const StorageBufferDescriptor& d) noexcept {
    return d.cbuf_index == 0 && d.count == 1 && (d.cbuf_offset & kSimTurfStorageBit) != 0;
}
constexpr uint32_t SimTurfStorageOrig(const StorageBufferDescriptor& d) noexcept {
    return IsSimTurfStorage(d) ? (d.cbuf_offset & 0xffffu) : d.cbuf_offset;
}
struct TextureBufferDescriptor {
    bool has_secondary = false;
    bool shift_single_word = false;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t secondary_shift_left = 0;
    uint32_t count = 1;
    uint32_t size_shift = 2;
    uint32_t handle_program = ~0U;
};
struct ImageBufferDescriptor {
    ImageFormat format = ImageFormat::Typeless;
    bool is_written = false;
    bool is_read = true;
    bool is_integer = false;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t count = 1;
    uint32_t size_shift = 2;
    uint32_t handle_program = ~0U;
};
struct TextureDescriptor {
    TextureType type = TextureType::Color2D;
    bool is_depth = false;
    bool is_multisample = false;
    bool is_integer = false;
    bool has_secondary = false;
    bool shift_single_word = false;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t secondary_shift_left = 0;
    uint32_t count = 1;
    uint32_t size_shift = 2;
    uint32_t handle_program = ~0U;
    bool type_fixed = true;
    bool handle_is_pointer_word = false;
};
struct ImageDescriptor {
    TextureType type = TextureType::Color2D;
    ImageFormat format = ImageFormat::Typeless;
    bool is_written = false;
    bool is_read = true;
    bool is_integer = false;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t count = 1;
    uint32_t size_shift = 2;
    uint32_t handle_program = ~0U;
};
struct Info {
    bool native_global_bounds = false;
    std::vector<ConstantBufferDescriptor> constant_buffer_descriptors;
    std::vector<StorageBufferDescriptor> storage_buffers_descriptors;
    std::vector<TextureBufferDescriptor> texture_buffer_descriptors;
    std::vector<ImageBufferDescriptor> image_buffer_descriptors;
    std::vector<TextureDescriptor> texture_descriptors;
    std::vector<ImageDescriptor> image_descriptors;
};
} // namespace Shader

namespace mkwvk {
struct Stage {
    int nvn_stage = 0;
    VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    Shader::Info info;
    std::vector<uint8_t> c1;
};
struct Program {
    uint64_t key = 0;
    uint64_t variant = 0;
    bool push = true;
    std::atomic<bool> ready{true};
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
#include <new>
#include <vector>

#include "vk_state.h"
#include "vk_internal.h"
#include "vk_shader.h"
#include "desc_plan_fast.h"

namespace mkwvk {

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL(%d): %s\n", __LINE__, #cond); g_fail++; } } while (0)

// Fake runtime environment for oracle & executor
struct Texture {
    uint32_t id = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    bool gpu_written = false;
    bool depth = false;
    uint32_t levels = 1;
};

struct nvn_tex { uint32_t id = 0; };
struct nvn_view { uint32_t pad = 0; };
enum class ViewUse { Sample, Storage };

static struct {
    bool null_descriptor = true;
} dev;

static uint64_t g_salign = 256;
static uint32_t g_slot_vers[256]{};
static Texture g_textures[256]{};
static int g_slot_tex[256]{};
static VkImageView g_dummies[7] = {
    0xD0000001ull, 0xD0000002ull, 0xD0000003ull, 0xD0000004ull,
    0xD0000005ull, 0xD0000006ull, 0xD0000007ull,
};
static VkImageView g_depth_dummies[7] = {
    0xDD000001ull, 0xDD000002ull, 0xDD000003ull, 0xDD000004ull,
    0xDD000005ull, 0xDD000006ull, 0xDD000007ull,
};
// (the renderer's bind stamp, UBO generation and capture view: moved by the trace below, read by both sides)
static uint64_t g_bind_stamp = 1, g_ub_gen = 7, g_cap_view = 3;
static uint64_t gpu_bind_stamp() { return g_bind_stamp; }

struct HostStub {
    uint64_t gpu_guest(uint64_t addr) const {
        return (addr >= 0x80000000ull && addr < 0x90000000ull) ? addr : 0;
    }
};
static HostStub g_host;
static HostStub* host = &g_host;

struct PointerEntry { uint64_t addr, size; };
static PointerEntry g_ptrs[16]{};
const PointerEntry* pointer_table(const NvnState&, int) { return g_ptrs; }
constexpr uint32_t kPointerTable = 0x900;
constexpr uint32_t kPointerEntries = 8;
struct CsLayout {
    uint32_t ubo = 0x80, ssbo = 0x180, tex = 0x280, img = 0x680, end_ = 0x780;
    uint32_t ubo_at() const { return ubo; }
    uint32_t ssbo_at() const { return ssbo; }
    uint32_t tex_at() const { return tex; }
    uint32_t img_at() const { return img; }
    uint32_t end() const { return end_; }
};
CsLayout cs_layout(const NvnState&) { return {}; }

#include "real_bank.inc"

uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset) {
    if (index == 1) {
        uint32_t v = 0;
        if ((size_t)offset + 4 <= st.c1.size()) std::memcpy(&v, st.c1.data() + offset, 4);
        return v;
    }
    if (index == 0 || index == 2) return driver_bank_word(s, (int)index, st.nvn_stage, offset);
    if (index >= 3 && index < 19 && st.nvn_stage >= 0 && st.nvn_stage < kNvnStages) {
        const nvn_p_bind_buf& u = s.ubo[st.nvn_stage][index - 3];
        if (!u.addr) return 0;
        return (uint32_t)((u.addr + offset) & 0xFFFFFFFFu);
    }
    return 0;
}

uint32_t stage_handle(const NvnState&, const Stage&, uint32_t prog, uint32_t elem) {
    // Deterministic handle program simulation
    if (prog == 1) return (3u << 20) | (10u + elem * 2u);
    if (prog == 2) return (elem == 1) ? ((2u << 20) | 12u) : 0u;
    return 0;
}

void stage_handles(const NvnState& s, const Stage& st, uint32_t prog, uint32_t count, uint32_t* out, uint64_t) {
    for (uint32_t k = 0; k < count; k++) out[k] = stage_handle(s, st, prog, k);
}

#include "real_helpers.inc"

static uint32_t texture_slot_version(int slot) {
    return (slot >= 0 && slot < 256) ? g_slot_vers[slot] : 1u;
}
static bool is_depth_texture(const Texture* t) { return t && t->depth; }
static bool is_depth_format(VkFormat f) { return f == VK_FORMAT_D32_FLOAT; }
// (guard_depth_comparison: a depth-compare sample of a view without depth comparison support binds nothing)
static void guard_depth(VkImageView& view, Texture*& tex, bool comparison) {
    if (comparison && view && tex && !is_depth_format(tex->format)) view = VK_NULL_HANDLE, tex = nullptr;
}
static uint64_t gpu_pool_end(uint64_t addr) {
    return (addr >= 0x80000000ull && addr < 0x90000000ull) ? 0x88000000ull : 0;
}
static VkDescriptorBufferInfo miss_binding(uint64_t prog) {
    return {0x22220000ull, (prog & 0xffu) * 512u, 512u};
}
static VkDescriptorBufferInfo sim_turf_private_binding(uint64_t a, uint32_t enc, uint64_t) {
    if (a == 0x81000000ull) return {0x33330000ull + (enc & 1u), 0, 4096u};
    return {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
}
static BufferRef gpu_buffer_bind(uint64_t base, uint64_t n, bool) {
    if (!base || base < 0x80000000ull || base >= 0x90000000ull) return {};
    return {0x44440000ull + (base & 0xfffu), base & 0xffffu, n, base};
}
static VkDescriptorBufferInfo uniform_range(const NvnState& s, const Stage& st, uint32_t index) {
    if (index == 0 || index == 2) return {0x55550000ull + (uint64_t)st.nvn_stage, index * 0x100u, 256u};
    if (index == 1) return {0x55560000ull + (uint64_t)st.nvn_stage, 0, 64u};
    const nvn_p_bind_buf& u = s.ubo[st.nvn_stage][index - 3];
    if (!u.addr) return {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
    return {0x55570000ull + (u.addr & 0xffu), u.addr & 0xffffu, u.size ? u.size : 256u};
}
static bool texture_of(int slot, nvn_tex* t, nvn_view* v, bool* has_view) {
    if (slot <= 0 || slot >= 256 || g_slot_tex[slot] == 0) return false;
    t->id = (uint32_t)g_slot_tex[slot];
    v->pad = 0;
    *has_view = true;
    return true;
}
static VkBufferView texel_buffer_view(const nvn_tex* t, const nvn_view*, bool storage) {
    return (VkBufferView)(0x66660000ull + (uint64_t)t->id * 16ull + (storage ? 1ull : 0ull));
}
static VkImageView texture_view_of(uint32_t handle, VkImageViewType vt, ViewUse use, VkFormat fmt,
                                   Texture** tex_out, uint32_t* level_out = nullptr) {
    const int slot = (int)(handle & 0xFFFFFu);
    if (slot <= 0 || slot >= 256 || g_slot_tex[slot] == 0) {
        if (tex_out) *tex_out = nullptr;
        if (level_out) *level_out = 0;
        return VK_NULL_HANDLE;
    }
    Texture* tx = &g_textures[g_slot_tex[slot]];
    if (tex_out) *tex_out = tx;
    if (level_out) *level_out = 0;
    return (VkImageView)(0x77770000ull + (uint64_t)tx->id * 256ull + (uint64_t)vt * 16ull +
                         (use == ViewUse::Storage ? 8ull : 0ull) + ((uint64_t)fmt & 7ull));
}
static VkSampler sampler_for(int id, bool compare, bool one_level) {
    return (VkSampler)(0x88880000ull + (uint64_t)(id & 0xff) * 8ull + (compare ? 2ull : 0ull) + (one_level ? 1ull : 0ull));
}

struct WriterOut {
    struct DepthSample { Texture* tex; size_t img_index; };
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> bufs;
    std::vector<VkDescriptorImageInfo> imgs;
    std::vector<VkBufferView> views;
    std::vector<DepthSample> depth_samples;
    std::vector<desc_plan_fast::UboEntry> ubo_entries;
    std::vector<uint64_t> fp;
    bool fp_dummy = false;
    std::vector<const Texture*> sampled;
    bool ubo_delta_safe = false;
    uint64_t dummy_count = 0;
};

static void run_oracle(const NvnState& s, const Program& p, WriterOut& out) {
    out.writes.clear();
    out.bufs.clear();
    out.imgs.clear();
    out.views.clear();
    out.depth_samples.clear();
    out.ubo_entries.clear();
    out.fp.clear();
    out.fp_dummy = false;
    out.sampled.clear();
    out.ubo_delta_safe = program_ubo_delta_safe(p);
    out.dummy_count = 0;

    size_t nbuf = 0, nimg = 0, nview = 0;
    for (const Stage& st : p.stages) {
        for (const auto& d : st.info.constant_buffer_descriptors) nbuf += d.count;
        for (const auto& d : st.info.storage_buffers_descriptors) nbuf += d.count;
        for (const auto& d : st.info.texture_buffer_descriptors) nview += d.count;
        for (const auto& d : st.info.image_buffer_descriptors) nview += d.count;
        for (const auto& d : st.info.texture_descriptors) nimg += d.count;
        for (const auto& d : st.info.image_descriptors) nimg += d.count;
    }
    out.bufs.reserve(nbuf);
    out.imgs.reserve(nimg);
    out.views.reserve(nview);

    uint32_t binding = 0;
    auto mkwrite = [&](VkDescriptorType type, uint32_t count) {
        VkWriteDescriptorSet w{};
        w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        w.dstBinding = binding++;
        w.descriptorCount = count;
        w.descriptorType = type;
        return w;
    };
    auto fp_note = [&](uint32_t handle) {
        const uint32_t slot = handle & 0xFFFFFu;
        out.fp.push_back((uint64_t)texture_slot_version((int)slot) << 20 | slot);
        out.fp_dummy |= (handle == 0);
    };

    for (size_t si = 0; si < p.stages.size(); si++) {
        const Stage& st = p.stages[si];
        const Shader::Info& info = st.info;
        const int ns = st.nvn_stage;
        for (const auto& d : info.constant_buffer_descriptors) {
            const uint32_t wi = (uint32_t)out.writes.size();
            VkWriteDescriptorSet w = mkwrite(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, d.count);
            const size_t first = out.bufs.size();
            for (uint32_t k = 0; k < d.count; k++) {
                const uint32_t bi = (uint32_t)out.bufs.size();
                const VkDescriptorBufferInfo b = uniform_range(s, st, d.index + k);
                out.bufs.push_back(b);
                if (out.ubo_delta_safe && d.index + k >= 3 && d.index + k < 3 + 16) {
                    const nvn_p_bind_buf& u = s.ubo[ns][d.index + k - 3];
                    out.ubo_entries.push_back({wi, bi, (uint8_t)ns, (uint8_t)(d.index + k), (uint8_t)si, u.addr, u.size,
                                               g_ub_gen, gpu_bind_stamp(), g_cap_view, b});
                }
            }
            w.pBufferInfo = out.bufs.data() + first;
            out.writes.push_back(w);
        }
        for (const auto& d : info.storage_buffers_descriptors) {
            VkWriteDescriptorSet w = mkwrite(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, d.count);
            const size_t first = out.bufs.size();
            for (uint32_t k = 0; k < d.count; k++) {
                const uint32_t off = Shader::SimTurfStorageOrig(d) + k * 16;
                if (d.count == 1 && d.cbuf_index == 0 && d.cbuf_offset == 0xff0) {
                    out.bufs.push_back(miss_binding(p.key));
                    continue;
                }
                if (Shader::IsSimTurfStorage(d)) {
                    const uint64_t a = stage_cbuf_word(s, st, 0, off) |
                                       (uint64_t)stage_cbuf_word(s, st, 0, off + 4) << 32;
                    const VkDescriptorBufferInfo g = sim_turf_private_binding(a, d.cbuf_offset, g_salign);
                    if (g.buffer) {
                        out.bufs.push_back(g);
                        continue;
                    }
                }
                const uint64_t addr = stage_cbuf_word(s, st, d.cbuf_index, off) |
                                      (uint64_t)stage_cbuf_word(s, st, d.cbuf_index, off + 4) << 32;
                uint64_t size = stage_cbuf_word(s, st, d.cbuf_index, off + 8);
                bool bare = false;
                if (d.count > 1 && !size && addr && !(addr & 3) && host->gpu_guest(addr))
                    if (const uint64_t end = gpu_pool_end(addr); end > addr)
                        size = std::min<uint64_t>(end - addr, d.is_written ? (1ull << 20) : (64ull << 20)) & ~3ull,
                        bare = true;
                if (d.cbuf_index == 0 && d.cbuf_offset == 0x880 && d.count == 3) bare = true;
                if (info.native_global_bounds && d.count == 1 && d.cbuf_index != 0 && addr && !(addr & 3) &&
                    host->gpu_guest(addr)) {
                    const uint64_t end = gpu_pool_end(addr);
                    const bool sized = size && !stage_cbuf_word(s, st, d.cbuf_index, off + 12) && end > addr &&
                                       size <= end - addr;
                    if (!sized && end > addr)
                        size = std::min<uint64_t>(end - addr, d.is_written ? (1ull << 20) : (8ull << 20)) & ~3ull,
                        bare = true;
                }
                const uint64_t base = addr & ~(g_salign - 1);
                uint64_t n = std::max<uint64_t>(((size + (addr - base)) + 3) & ~3ull, 16);
                const bool plausible = d.count == 1 || (size && size <= (256ull << 20) && host->gpu_guest(base));
                BufferRef b = addr && plausible ? gpu_buffer_bind(base, n, d.is_written && !bare) : BufferRef{};
                out.bufs.push_back(b ? VkDescriptorBufferInfo{b.buffer, b.offset, n}
                                     : VkDescriptorBufferInfo{VK_NULL_HANDLE, 0, VK_WHOLE_SIZE});
            }
            w.pBufferInfo = out.bufs.data() + first;
            out.writes.push_back(w);
        }
        auto texel_views = [&](const auto& list, VkDescriptorType type, bool storage) {
            for (const auto& d : list) {
                VkWriteDescriptorSet w = mkwrite(type, d.count);
                const size_t first = out.views.size();
                for (uint32_t k = 0; k < d.count; k++) {
                    const uint32_t h = handle_of(s, st, d, k);
                    fp_note(h);
                    nvn_tex t{};
                    nvn_view v{};
                    bool has_view = false;
                    VkBufferView bv = VK_NULL_HANDLE;
                    if (h && texture_of((int)(h & 0xFFFFFu), &t, &v, &has_view))
                        bv = texel_buffer_view(&t, has_view ? &v : nullptr, storage);
                    out.views.push_back(bv);
                }
                w.pTexelBufferView = out.views.data() + first;
                out.writes.push_back(w);
            }
        };
        texel_views(info.texture_buffer_descriptors, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, false);
        texel_views(info.image_buffer_descriptors, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, true);
        for (const auto& d : info.texture_descriptors) {
            VkWriteDescriptorSet w = mkwrite(VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, d.count);
            const size_t first = out.imgs.size();
            const VkImageViewType vt = view_type(d.type);
            const VkImageView dummy = d.is_depth ? g_depth_dummies[(int)vt] : g_dummies[(int)vt];
            const bool is_table = d.handle_program != ~0U && d.count > 1;
            std::vector<uint32_t> table(is_table ? d.count : 0);
            if (is_table) stage_handles(s, st, d.handle_program, d.count, table.data(), p.key);
            uint32_t prev_h = 0;
            VkImageView prev_v = VK_NULL_HANDLE;
            Texture* prev_t = nullptr;
            bool have_prev = false;
            for (uint32_t k = 0; k < d.count; k++) {
                const uint32_t h = is_table ? table[k]
                                            : (st.vk_stage == VK_SHADER_STAGE_FRAGMENT_BIT &&
                                               handle_is_storage_pointer(info, d, k))
                                                  ? 0u
                                                  : handle_of(s, st, d, k);
                fp_note(h);
                Texture* tex = nullptr;
                VkImageView view = VK_NULL_HANDLE;
                if (is_table && have_prev && h == prev_h) {
                    view = prev_v, tex = prev_t;
                } else {
                    view = h ? texture_view_of(h, vt, ViewUse::Sample, VK_FORMAT_UNDEFINED, &tex) : VK_NULL_HANDLE;
                    guard_depth(view, tex, d.is_depth);
                    if (is_table) prev_h = h, prev_v = view, prev_t = tex, have_prev = true;
                }
                const bool depth_img = view && is_depth_texture(tex);
                if (view && tex && tex->gpu_written) out.sampled.push_back(tex);
                if (depth_img) out.depth_samples.push_back({tex, out.imgs.size()});
                if (!view) {
                    view = dummy;
                    if (h != 0) out.dummy_count++;
                }
                const VkSampler samp = sampler_for((int)(h >> 20), d.is_depth, tex && tex->levels <= 1);
                out.imgs.push_back({samp, view,
                                    depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                              : VK_IMAGE_LAYOUT_GENERAL});
            }
            w.pImageInfo = out.imgs.data() + first;
            out.writes.push_back(w);
        }
        for (const auto& d : info.image_descriptors) {
            VkWriteDescriptorSet w = mkwrite(VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, d.count);
            const size_t first = out.imgs.size();
            const VkImageViewType vt = view_type(d.type);
            for (uint32_t k = 0; k < d.count; k++) {
                const uint32_t h = handle_of(s, st, d, k);
                fp_note(h);
                Texture* tex = nullptr;
                VkImageView view = h ? texture_view_of(h, vt, ViewUse::Storage, image_format(d.format), &tex)
                                     : VK_NULL_HANDLE;
                if (view && tex) out.sampled.push_back(tex);
                if (!view && !dev.null_descriptor) view = g_dummies[(int)vt];
                out.imgs.push_back({VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL});
            }
            w.pImageInfo = out.imgs.data() + first;
            out.writes.push_back(w);
        }
    }
}

struct DumpWrittenStub {
    Texture* tex;
    uint32_t level;
};

struct TestExecOps {
    using TexturePtr = Texture*;
    WriterOut& out_ref;

    uint32_t texture_slot_version(int slot) const { return mkwvk::texture_slot_version(slot); }
    VkDescriptorBufferInfo uniform_range(const NvnState& st_nvn, const Stage& st, uint32_t index) const {
        return mkwvk::uniform_range(st_nvn, st, index);
    }
    VkDescriptorBufferInfo miss_binding(uint64_t prog) const { return mkwvk::miss_binding(prog); }
    uint32_t stage_cbuf_word(const NvnState& st_nvn, const Stage& st, uint32_t index, uint32_t off) const {
        return mkwvk::stage_cbuf_word(st_nvn, st, index, off);
    }
    VkDescriptorBufferInfo sim_turf_binding(const Program&, const Stage&, const desc_plan_fast::PlanOp& op,
                                            uint64_t a) const {
        return mkwvk::sim_turf_private_binding(a, op.slot_or_prog, g_salign);
    }
    bool try_ssbo_memo(const Program&, const desc_plan_fast::PlanOp&, uint64_t, uint64_t,
                       VkDescriptorBufferInfo&) const {
        return false;
    }
    VkDescriptorBufferInfo ssbo_slow(const NvnState& st_nvn, const Program& prog, const desc_plan_fast::PlanOp& op,
                                     uint64_t addr, uint64_t size) const {
        const Stage& st = prog.stages[op.st_index];
        const bool is_written = (op.flags & desc_plan_fast::kSsboWritten) != 0;
        const bool is_table_entry = (op.flags & desc_plan_fast::kSsboTableEntry) != 0;
        const bool is_ptr_0x880 = (op.flags & desc_plan_fast::kSsboPtrTable0x880) != 0;
        const bool native_gb = (op.flags & desc_plan_fast::kSsboNativeGlobalBounds) != 0;
        bool bare = false;
        if (is_table_entry && !size && addr && !(addr & 3) && host->gpu_guest(addr))
            if (const uint64_t end = gpu_pool_end(addr); end > addr)
                size = std::min<uint64_t>(end - addr, is_written ? (1ull << 20) : (64ull << 20)) & ~3ull,
                bare = true;
        if (is_ptr_0x880) bare = true;
        if (native_gb && !is_table_entry && op.cbuf_index != 0 && addr && !(addr & 3) && host->gpu_guest(addr)) {
            const uint64_t end = gpu_pool_end(addr);
            const bool sized = size && !mkwvk::stage_cbuf_word(st_nvn, st, op.cbuf_index, op.cbuf_off + 12) &&
                               end > addr && size <= end - addr;
            if (!sized && end > addr)
                size = std::min<uint64_t>(end - addr, is_written ? (1ull << 20) : (8ull << 20)) & ~3ull,
                bare = true;
        }
        const uint64_t base = addr & ~(g_salign - 1);
        uint64_t n = std::max<uint64_t>(((size + (addr - base)) + 3) & ~3ull, 16);
        const bool plausible = !is_table_entry || (size && size <= (256ull << 20) && host->gpu_guest(base));
        BufferRef b = addr && plausible ? gpu_buffer_bind(base, n, is_written && !bare) : BufferRef{};
        return b ? VkDescriptorBufferInfo{b.buffer, b.offset, n}
                 : VkDescriptorBufferInfo{VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
    }
    template <typename D>
    uint32_t handle_of(const NvnState& st_nvn, const Stage& st, const D& d, uint32_t k) const {
        return mkwvk::handle_of(st_nvn, st, d, k);
    }
    VkBufferView texel_view(uint32_t handle, bool storage) const {
        nvn_tex t{};
        nvn_view v{};
        bool has_view = false;
        VkBufferView bv = VK_NULL_HANDLE;
        if (handle && texture_of((int)(handle & 0xFFFFFu), &t, &v, &has_view))
            bv = texel_buffer_view(&t, has_view ? &v : nullptr, storage);
        return bv;
    }
    void begin_ubo_entries() const {}
    void stamp_ubo_entry(const NvnState& st_nvn, desc_plan_fast::UboEntry& e, const VkDescriptorBufferInfo& bi) const {
        const nvn_p_bind_buf& u = st_nvn.ubo[e.nvn_stage][e.slot - 3];
        e.addr = u.addr;
        e.size = u.size;
        e.ub_gen = g_ub_gen;
        e.bind_stamp = gpu_bind_stamp();
        e.cap_view = g_cap_view;
        e.cached = bi;
    }
    void ssbo_sync_stage(uint16_t) const {}
    void tex_sync_stage(uint16_t) const {}
    bool try_tex_memo(uint32_t, VkImageViewType, bool, bool, VkImageView, bool, std::vector<uint64_t>&, bool&,
                      std::vector<const Texture*>&, std::vector<WriterOut::DepthSample>&, size_t,
                      VkDescriptorImageInfo&) const {
        return false;
    }
    VkImageView sample_tex_view(uint32_t handle, VkImageViewType vt, bool, Texture** tex_out) const {
        return handle ? texture_view_of(handle, vt, ViewUse::Sample, VK_FORMAT_UNDEFINED, tex_out) : VK_NULL_HANDLE;
    }
    bool is_depth_tex(const Texture* tex) const { return is_depth_texture(tex); }
    bool tex_gpu_written(const Texture* tex) const { return tex->gpu_written; }
    bool tex_one_level(const Texture* tex) const { return tex && tex->levels <= 1; }
    void guard_depth_comparison(VkImageView& view, Texture*& tex, bool comparison, bool, uint64_t, uint32_t) const {
        guard_depth(view, tex, comparison);
    }
    VkImageView dummy_view(VkImageViewType vt, bool depth) const {
        return depth ? g_depth_dummies[(int)vt] : g_dummies[(int)vt];
    }
    void note_dummy_tex() const { out_ref.dummy_count++; }
    VkSampler sampler_for(int id, bool compare, bool one_level) const {
        return mkwvk::sampler_for(id, compare, one_level);
    }
    void store_tex_memo(uint32_t, VkImageViewType, bool, bool, VkSampler, VkImageView, Texture*, bool, uint32_t) const {}
    void stage_handles(const NvnState& st_nvn, const Stage& st, uint32_t prog, uint32_t count, uint32_t* out_h,
                       uint64_t key) const {
        mkwvk::stage_handles(st_nvn, st, prog, count, out_h, key);
    }
    void note_table_last(const Program&, uint32_t, const Texture*) const {}
    VkImageView storage_img_view(uint32_t handle, VkImageViewType vt, VkFormat fmt, Texture** tex_out,
                                 uint32_t*) const {
        return handle ? texture_view_of(handle, vt, ViewUse::Storage, fmt, tex_out) : VK_NULL_HANDLE;
    }
    void on_storage_image(const Program&, uint32_t, VkFormat, bool, Texture*, uint32_t, VkImageView,
                          std::vector<DumpWrittenStub>&) const {}
    bool need_dummy_storage_img() const { return !dev.null_descriptor; }
};

static bool run_plan_exec(desc_plan_fast::State& st_state, const NvnState& s, const Program& p, WriterOut& out) {
    const desc_plan_fast::DescPlan& plan =
        desc_plan_fast::get_plan(st_state, p, view_type, image_format, program_ubo_delta_safe, handle_is_storage_pointer);
    out.dummy_count = 0;
    std::vector<DumpWrittenStub> written_stub;
    TestExecOps ops{out};
    return desc_plan_fast::execute_plan(s, p, st_state, plan, out, out.fp, out.fp_dummy, out.sampled, written_stub,
                                        true, ops);
}

static void assert_parity(const WriterOut& a, const WriterOut& b) {
    CHECK(a.ubo_delta_safe == b.ubo_delta_safe);
    CHECK(a.dummy_count == b.dummy_count);
    CHECK(a.fp == b.fp);
    CHECK(a.fp_dummy == b.fp_dummy);
    CHECK(a.sampled == b.sampled);
    CHECK(a.depth_samples.size() == b.depth_samples.size());
    for (size_t i = 0; i < std::min(a.depth_samples.size(), b.depth_samples.size()); i++) {
        CHECK(a.depth_samples[i].tex == b.depth_samples[i].tex);
        CHECK(a.depth_samples[i].img_index == b.depth_samples[i].img_index);
    }
    CHECK(a.ubo_entries.size() == b.ubo_entries.size());
    for (size_t i = 0; i < std::min(a.ubo_entries.size(), b.ubo_entries.size()); i++) {
        CHECK(a.ubo_entries[i].write_idx == b.ubo_entries[i].write_idx);
        CHECK(a.ubo_entries[i].buf_idx == b.ubo_entries[i].buf_idx);
        CHECK(a.ubo_entries[i].nvn_stage == b.ubo_entries[i].nvn_stage);
        CHECK(a.ubo_entries[i].slot == b.ubo_entries[i].slot);
        CHECK(a.ubo_entries[i].st_index == b.ubo_entries[i].st_index);
        CHECK(a.ubo_entries[i].addr == b.ubo_entries[i].addr);
        CHECK(a.ubo_entries[i].size == b.ubo_entries[i].size);
        CHECK(a.ubo_entries[i].ub_gen == b.ubo_entries[i].ub_gen);
        CHECK(a.ubo_entries[i].bind_stamp == b.ubo_entries[i].bind_stamp);
        CHECK(a.ubo_entries[i].cap_view == b.ubo_entries[i].cap_view);
        CHECK(a.ubo_entries[i].cached.buffer == b.ubo_entries[i].cached.buffer);
        CHECK(a.ubo_entries[i].cached.offset == b.ubo_entries[i].cached.offset);
        CHECK(a.ubo_entries[i].cached.range == b.ubo_entries[i].cached.range);
    }
    CHECK(a.writes.size() == b.writes.size());
    for (size_t wi = 0; wi < std::min(a.writes.size(), b.writes.size()); wi++) {
        const auto& w1 = a.writes[wi];
        const auto& w2 = b.writes[wi];
        CHECK(w1.dstBinding == w2.dstBinding);
        CHECK(w1.descriptorType == w2.descriptorType);
        CHECK(w1.descriptorCount == w2.descriptorCount);
        CHECK((w1.pBufferInfo != nullptr) == (w2.pBufferInfo != nullptr));
        CHECK((w1.pImageInfo != nullptr) == (w2.pImageInfo != nullptr));
        CHECK((w1.pTexelBufferView != nullptr) == (w2.pTexelBufferView != nullptr));
        if (w1.pBufferInfo && w2.pBufferInfo) {
            CHECK((w1.pBufferInfo - a.bufs.data()) == (w2.pBufferInfo - b.bufs.data()));
            for (uint32_t k = 0; k < w1.descriptorCount; k++) {
                CHECK(w1.pBufferInfo[k].buffer == w2.pBufferInfo[k].buffer);
                CHECK(w1.pBufferInfo[k].offset == w2.pBufferInfo[k].offset);
                CHECK(w1.pBufferInfo[k].range == w2.pBufferInfo[k].range);
            }
        }
        if (w1.pImageInfo && w2.pImageInfo) {
            CHECK((w1.pImageInfo - a.imgs.data()) == (w2.pImageInfo - b.imgs.data()));
            for (uint32_t k = 0; k < w1.descriptorCount; k++) {
                CHECK(w1.pImageInfo[k].sampler == w2.pImageInfo[k].sampler);
                CHECK(w1.pImageInfo[k].imageView == w2.pImageInfo[k].imageView);
                CHECK(w1.pImageInfo[k].imageLayout == w2.pImageInfo[k].imageLayout);
            }
        }
        if (w1.pTexelBufferView && w2.pTexelBufferView) {
            CHECK((w1.pTexelBufferView - a.views.data()) == (w2.pTexelBufferView - b.views.data()));
            for (uint32_t k = 0; k < w1.descriptorCount; k++) {
                CHECK(w1.pTexelBufferView[k] == w2.pTexelBufferView[k]);
            }
        }
    }
}

static void init_rich_program(Program& p, uint64_t key, uint64_t variant, bool push, bool ubo_safe) {
    p.key = key;
    p.variant = variant;
    p.push = push;
    p.stages.clear();

    // Stage 0: Vertex
    Stage vs{};
    vs.nvn_stage = 0;
    vs.vk_stage = VK_SHADER_STAGE_VERTEX_BIT;
    vs.info.constant_buffer_descriptors.push_back({0, 1});
    vs.info.constant_buffer_descriptors.push_back({3, 2});
    vs.info.storage_buffers_descriptors.push_back({0, 0x110, 1, false}); // c0 fast SSBO
    vs.info.storage_buffers_descriptors.push_back({0, 0x120, 1, false}); // c0 fast SSBO slot 1 (null addr test)
    vs.info.texture_descriptors.push_back(
        {Shader::TextureType::Color1D, false, false, false, false, false, 2, 0x20, 0, 2, 0, 0, 1, 3, ~0U, true, false});

    // Stage 1: Fragment
    Stage fs{};
    fs.nvn_stage = 1;
    fs.vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    fs.info.constant_buffer_descriptors.push_back({2, 1});
    fs.info.constant_buffer_descriptors.push_back({4, 1});
    if (!ubo_safe) {
        fs.info.native_global_bounds = true;
        fs.info.storage_buffers_descriptors.push_back({0, 0xff0, 1, false}); // miss_binding
        fs.info.storage_buffers_descriptors.push_back(
            {0, Shader::SimTurfStorageOffset(0x510, true, false), 1, false}); // SimTurf private
        fs.info.storage_buffers_descriptors.push_back({0, 0x880, 3, false}); // c0+0x880 pointer table
        fs.info.storage_buffers_descriptors.push_back({3, 0x10, 1, true});   // native_global_bounds + written
        fs.info.storage_buffers_descriptors.push_back({3, 0x20, 2, false});  // bare table entry
        fs.info.image_descriptors.push_back(
            {Shader::TextureType::Color2D, Shader::ImageFormat::R32_UINT, true, true, true, 2, 0x120, 1, 3, ~0U});
    } else {
        fs.info.storage_buffers_descriptors.push_back({0, 0x510, 1, false}); // read-only c0 fast SSBO
    }
    fs.info.texture_buffer_descriptors.push_back(
        {false, true, 2, 0x20, 1, 2, 0, 0, 1, 3, ~0U}); // shift_single_word!
    fs.info.image_buffer_descriptors.push_back(
        {Shader::ImageFormat::R16_UINT, false, true, true, 2, 0x30, 1, 3, ~0U});
    // Regular c2 texture + depth texture + secondary c2 texture + storage pointer texture + handle=0 dummy + TexTable
    fs.info.texture_descriptors.push_back(
        {Shader::TextureType::Color2D, false, false, false, false, false, 2, 0x168, 0, 2, 0, 0, 2, 3, ~0U, true, false});
    fs.info.texture_descriptors.push_back(
        {Shader::TextureType::Color2D, true, false, false, true, false, 2, 0x178, 0, 2, 0x568, 20, 1, 3, ~0U, true, false});
    fs.info.texture_descriptors.push_back(
        {Shader::TextureType::Color2D, false, false, false, false, true, 2, 0x188, 0, 2, 0, 0, 1, 3, ~0U, true, false});
    fs.info.texture_descriptors.push_back(
        {Shader::TextureType::ColorCube, false, false, false, false, false, 0, 0x510, 0, 2, 0, 0, 1, 3, ~0U, true, false}); // storage pointer word -> 0!
    if (!ubo_safe) {
        fs.info.texture_descriptors.push_back(
            {Shader::TextureType::ColorArray2D, true, false, false, false, false, 2, 0x168, 0, 2, 0, 0, 3, 3, 1, true, false}); // TexTable!
    }

    p.stages.push_back(vs);
    p.stages.push_back(fs);
}

} // namespace mkwvk

int main() {
    using namespace mkwvk;

    for (int i = 0; i < 256; i++) {
        g_slot_vers[i] = (uint32_t)(10 + i);
        g_slot_tex[i] = (i % 7 == 0) ? 0 : i;
        g_textures[i].id = (uint32_t)i;
        g_textures[i].gpu_written = (i % 3 == 0);
        g_textures[i].depth = (i % 5 == 0);
        g_textures[i].format = g_textures[i].depth ? VK_FORMAT_D32_FLOAT : VK_FORMAT_R8_UINT;
        g_textures[i].levels = (i % 2 == 0) ? 1u : 4u;
    }

    NvnState s{};
    for (int st = 0; st < kNvnStages; st++) {
        for (int i = 0; i < 16; i++) {
            s.ubo[st][i] = {0x80100000ull + (uint64_t)st * 0x10000u + (uint64_t)i * 0x100u, 0x200u};
        }
        s.ssbo[st][0] = {0x81000000ull + (uint64_t)st * 0x1000u, 0x400u}; // matches SimTurf on st=1, normal on st=0
        s.ssbo[st][1] = {0, 0}; // null addr
        for (int i = 0; i < 128; i++) {
            s.tex[st][i] = (uint64_t)((i % 20 == 5) ? 0 : (1 + (i + st * 3) % 60));
            s.samp[st][i] = (uint64_t)(1 + (i % 12));
        }
        for (int i = 0; i < 32; i++) s.img[st][i] = (uint64_t)(2 + (i % 20));
    }

    desc_plan_fast::State st;
    WriterOut oracle_out, fast_out;

    // 1. Full parity across both ubo_safe=true and ubo_safe=false (all 6 descriptor types + variants)
    Program p_safe, p_full, p_nopush;
    init_rich_program(p_safe, 0x1111222233334444ull, 1, true, true);
    init_rich_program(p_full, 0xAAAABBBBCCCCDDDDull, 2, true, false);
    init_rich_program(p_nopush, 0x5555666677778888ull, 3, false, true);

    run_oracle(s, p_safe, oracle_out);
    CHECK(!run_plan_exec(st, s, p_safe, fast_out)); // cold compile -> no tpl reuse
    assert_parity(oracle_out, fast_out);
    CHECK(fast_out.ubo_delta_safe && !fast_out.ubo_entries.empty());

    run_oracle(s, p_full, oracle_out);
    CHECK(!run_plan_exec(st, s, p_full, fast_out));
    assert_parity(oracle_out, fast_out);
    CHECK(!fast_out.ubo_delta_safe && fast_out.ubo_entries.empty());
    CHECK(!fast_out.depth_samples.empty());

    // 2. Template pointer reuse: unchanged pointers -> reused; capacity growth -> re-patched; !push -> never reused
    run_oracle(s, p_safe, oracle_out);
    CHECK(!run_plan_exec(st, s, p_safe, fast_out)); // switched back to p_safe -> not reused
    assert_parity(oracle_out, fast_out);

    CHECK(run_plan_exec(st, s, p_safe, fast_out)); // exact same plan + unchanged ptrs -> reused!
    assert_parity(oracle_out, fast_out);

    // Force bufs capacity growth reallocation between same-plan draws
    {
        const size_t old_cap = fast_out.bufs.capacity();
        fast_out.bufs.reserve(old_cap + 1024);
        CHECK(!run_plan_exec(st, s, p_safe, fast_out)); // bufs.data() moved -> MUST NOT reuse old pointers!
        assert_parity(oracle_out, fast_out);
        CHECK(run_plan_exec(st, s, p_safe, fast_out)); // now reused again at new pointer!
        assert_parity(oracle_out, fast_out);
    }
    // Force imgs capacity growth reallocation between same-plan draws
    {
        const size_t old_cap = fast_out.imgs.capacity();
        fast_out.imgs.reserve(old_cap + 1024);
        CHECK(!run_plan_exec(st, s, p_safe, fast_out)); // imgs.data() moved -> MUST NOT reuse!
        assert_parity(oracle_out, fast_out);
    }
    // !push program never skips writes_tpl copy
    run_oracle(s, p_nopush, oracle_out);
    CHECK(!run_plan_exec(st, s, p_nopush, fast_out));
    CHECK(!run_plan_exec(st, s, p_nopush, fast_out));
    assert_parity(oracle_out, fast_out);

    // 3. L1 256 x 2 MRU hit, promotion, and eviction
    Program slots[64];
    std::vector<Program*> col_ptrs;
    const uint32_t target_set = desc_plan_fast::l1_index(&slots[0], 0xCAFE0001ull, 1);
    init_rich_program(slots[0], 0xCAFE0001ull, 1, true, true);
    col_ptrs.push_back(&slots[0]);
    for (int idx = 1; idx < 64 && col_ptrs.size() < 3; idx++) {
        for (uint64_t v = 1; v < 2000; v++) {
            const uint64_t k = 0xCAFE0000ull + (uint64_t)idx;
            if (desc_plan_fast::l1_index(&slots[idx], k, v) == target_set) {
                init_rich_program(slots[idx], k, v, true, true);
                col_ptrs.push_back(&slots[idx]);
                break;
            }
        }
    }
    CHECK(col_ptrs.size() == 3);
    const uint64_t id_before_col = st.next_plan_id;
    run_plan_exec(st, s, *col_ptrs[0], fast_out); // compile 0 -> ways[0]=0
    run_plan_exec(st, s, *col_ptrs[1], fast_out); // compile 1 -> ways[0]=1, ways[1]=0
    CHECK(st.next_plan_id == id_before_col + 2);
    CHECK(st.l1[target_set].ways[0].ptr == col_ptrs[1] && st.l1[target_set].ways[1].ptr == col_ptrs[0]);
    // Hit way 1 (col_ptrs[0]) -> promotes to way 0!
    run_plan_exec(st, s, *col_ptrs[0], fast_out);
    CHECK(st.next_plan_id == id_before_col + 2);
    CHECK(st.l1[target_set].ways[0].ptr == col_ptrs[0] && st.l1[target_set].ways[1].ptr == col_ptrs[1]);
    // Insert col_ptrs[2] -> evicts LRU way 1 (col_ptrs[1]), keeps col_ptrs[0] in way 1!
    run_plan_exec(st, s, *col_ptrs[2], fast_out);
    CHECK(st.next_plan_id == id_before_col + 3);
    CHECK(st.l1[target_set].ways[0].ptr == col_ptrs[2] && st.l1[target_set].ways[1].ptr == col_ptrs[0]);
    // Re-access evicted col_ptrs[1] -> hits by_prog (no recompile!), promotes to way 0!
    run_plan_exec(st, s, *col_ptrs[1], fast_out);
    CHECK(st.next_plan_id == id_before_col + 3);
    CHECK(st.l1[target_set].ways[0].ptr == col_ptrs[1] && st.l1[target_set].ways[1].ptr == col_ptrs[2]);

    // 4. ABA safety at exact same Program* address (including 3-step P1 -> P2 -> P1!)
    alignas(Program) unsigned char aba_buf[sizeof(Program)];
    Program* aba = new (aba_buf) Program();
    init_rich_program(*aba, 0xABA10001ull, 11, true, true);
    run_oracle(s, *aba, oracle_out);
    run_plan_exec(st, s, *aba, fast_out);
    assert_parity(oracle_out, fast_out);
    const uint64_t aba_id1 = st.next_plan_id;

    // Same ptr & key, DIFFERENT colliding variant (hits same L1 set!)
    uint64_t col_v = 22;
    const uint32_t aba_set = desc_plan_fast::l1_index(aba, 0xABA10001ull, 11);
    for (uint64_t v = 22; v < 4096; v++) {
        if (desc_plan_fast::l1_index(aba, 0xABA10001ull, v) == aba_set) { col_v = v; break; }
    }
    aba->~Program();
    aba = new (aba_buf) Program();
    init_rich_program(*aba, 0xABA10001ull, col_v, true, false);
    run_oracle(s, *aba, oracle_out);
    run_plan_exec(st, s, *aba, fast_out);
    CHECK(st.next_plan_id == aba_id1 + 1); // MUST recompile!
    assert_parity(oracle_out, fast_out);

    // Same ptr & same variant, DIFFERENT colliding key (hits same L1 set!)
    uint64_t col_k = 0xABA20002ull;
    for (uint64_t k = 0xABA20002ull; k < 0xABA20002ull + 4096; k++) {
        if (desc_plan_fast::l1_index(aba, k, col_v) == aba_set) { col_k = k; break; }
    }
    aba->~Program();
    aba = new (aba_buf) Program();
    init_rich_program(*aba, col_k, col_v, true, true);
    run_oracle(s, *aba, oracle_out);
    run_plan_exec(st, s, *aba, fast_out);
    CHECK(st.next_plan_id == aba_id1 + 2);
    assert_parity(oracle_out, fast_out);

    // 3rd step: Same ptr, BACK to (0xABA10001, 11) (P3 with same key/variant as P1, different descriptors!)
    aba->~Program();
    aba = new (aba_buf) Program();
    init_rich_program(*aba, 0xABA10001ull, 11, true, false);
    // Give P3 an extra UBO so its descriptor count differs from P1 even if key/variant match!
    aba->stages[0].info.constant_buffer_descriptors.push_back({5, 1});
    run_oracle(s, *aba, oracle_out);
    run_plan_exec(st, s, *aba, fast_out);
    CHECK(st.next_plan_id == aba_id1 + 3); // P1's L1 entry MUST have been invalidated when P2 overwrote slot!
    assert_parity(oracle_out, fast_out);
    aba->~Program();

    // Non-colliding ABA 3-step (P1 -> P2 at different L1 set -> P3 back to P1's L1 set)
    alignas(Program) unsigned char aba2_buf[sizeof(Program)];
    Program* aba2 = new (aba2_buf) Program();
    init_rich_program(*aba2, 0xBBB10001ull, 101, true, true);
    run_plan_exec(st, s, *aba2, fast_out);
    const uint64_t aba2_id1 = st.next_plan_id;
    uint64_t noncol_k = 0xBBB20001ull;
    const uint32_t aba2_set = desc_plan_fast::l1_index(aba2, 0xBBB10001ull, 101);
    while (desc_plan_fast::l1_index(aba2, noncol_k, 202) == aba2_set) noncol_k++;
    aba2->~Program();
    aba2 = new (aba2_buf) Program();
    init_rich_program(*aba2, noncol_k, 202, true, false);
    run_plan_exec(st, s, *aba2, fast_out);
    CHECK(st.next_plan_id == aba2_id1 + 1);
    aba2->~Program();
    aba2 = new (aba2_buf) Program();
    init_rich_program(*aba2, 0xBBB10001ull, 101, true, false);
    aba2->stages[0].info.constant_buffer_descriptors.push_back({5, 1});
    run_oracle(s, *aba2, oracle_out);
    run_plan_exec(st, s, *aba2, fast_out);
    CHECK(st.next_plan_id == aba2_id1 + 2);
    assert_parity(oracle_out, fast_out);
    aba2->~Program();

    // 5. Randomized 400-draw A/B trace with changing state, slot versions, and capacities
    Program pool[4];
    init_rich_program(pool[0], 0x1001, 1, true, true);
    init_rich_program(pool[1], 0x1002, 2, true, false);
    init_rich_program(pool[2], 0x1003, 3, false, true);
    init_rich_program(pool[3], 0x1004, 4, true, true);
    pool[3].stages[1].info.texture_descriptors[0].count = 4;
    uint32_t rng = 0x12345678u;
    for (int step = 0; step < 400; step++) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        if (step % 17 == 0) {
            const int sl = 1 + (int)(rng % 120);
            g_slot_vers[sl]++;
            g_slot_tex[sl] = (sl + step) % 100;
        }
        if (step % 23 == 0) {
            s.tex[1][step % 32] = (uint64_t)(1 + (rng % 120));
            s.ubo[0][0].addr += 16;
            g_bind_stamp++;
            g_ub_gen += 2;
            g_cap_view ^= 1;
        }
        if (step % 61 == 0) st.last_plan_id = 0; // simulate baseline invalidation
        const Program& prog = pool[rng & 3u];
        run_oracle(s, prog, oracle_out);
        run_plan_exec(st, s, prog, fast_out);
        assert_parity(oracle_out, fast_out);
    }

    if (g_fail) {
        std::printf("FAILED: %d checks\n", g_fail);
        return 1;
    }
    std::printf("OK: all 6 descriptor types, L1 256x2 MRU, ABA safety, template pointer reuse, ubo_entries_tpl, "
                "depth_samples, desc_fp, and 400-draw trace matched oracle\n");
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def mutate_header(src_text, variant):
    if variant is None:
        return src_text
    if variant == "ignore_variant_in_l1":
        old = "if (w0.ptr == &p && w0.key == p.key && w0.variant == p.variant)"
        assert old in src_text
        return src_text.replace(old, "if (w0.ptr == &p && w0.key == p.key)", 1)
    if variant == "ignore_key_in_l1":
        old = "if (w0.ptr == &p && w0.key == p.key && w0.variant == p.variant)"
        assert old in src_text
        return src_text.replace(old, "if (w0.ptr == &p && w0.variant == p.variant)", 1)
    if variant == "ignore_aba_in_slow":
        old = "if (existing.prog != &p || existing.key != p.key || existing.variant != p.variant)"
        assert old in src_text
        return src_text.replace(old, "if (existing.prog != &p)", 1)
    if variant == "skip_l1_invalidate":
        old = "l1_invalidate(st, existing.prog, existing.key, existing.variant);"
        assert old in src_text
        return src_text.replace(old, "(void)0;", 1)
    if variant == "ignore_bufs_ptr_reuse":
        old = "st.last_bufs_ptr == bp &&"
        assert old in src_text
        return src_text.replace(old, "((void)bp, true) &&", 1)
    if variant == "ignore_imgs_ptr_reuse":
        old = "st.last_imgs_ptr == ip &&"
        assert old in src_text
        return src_text.replace(old, "((void)ip, true) &&", 1)
    if variant == "skip_ubo_entries_tpl":
        old = "if (out.ubo_delta_safe && slot >= 3 && slot < 3 + 16) {"
        assert old in src_text
        return src_text.replace(old, "if (false) {", 1)
    if variant == "broken_c2_shift_single":
        old = "h <<= op.shift_left;"
        assert old in src_text
        return src_text.replace(old, "(void)h;", 1)
    if variant == "skip_push_guard_reuse":
        old = "if (st.last_plan_id == plan.plan_id && plan.push && writes.size() == plan.writes_tpl.size() &&"
        assert old in src_text
        return src_text.replace(old, "if (st.last_plan_id == plan.plan_id && writes.size() == plan.writes_tpl.size() &&", 1)
    if variant == "broken_exec_ubo":
        old = "const VkDescriptorBufferInfo bi = ops.uniform_range(s, p.stages[op.st_index], op.slot_or_prog);"
        assert old in src_text
        return src_text.replace(old, "const VkDescriptorBufferInfo bi{};", 1)
    if variant == "broken_exec_depth_samples":
        old = "if (depth_img) out.depth_samples.push_back({tex, (size_t)(ip - ip_base)});"
        assert old in src_text
        return src_text.replace(old, "(void)depth_img;", 1)
    if variant == "skip_ubo_entry_stamp":
        old = "ops.stamp_ubo_entry(s, *ue++, bi);"
        assert old in src_text
        return src_text.replace(old, "ue++;", 1)
    if variant == "broken_depth_dummy":
        old = "const VkImageView dummy = ops.dummy_view(vt, is_depth);"
        assert old in src_text
        return src_text.replace(old, "const VkImageView dummy = ops.dummy_view(vt, false);")
    if variant == "skip_depth_guard":
        old = "ops.guard_depth_comparison(raw_view, tex, is_depth, false, p.key, op.k);"
        assert old in src_text
        return src_text.replace(old, "(void)0;", 1)
    raise ValueError("unknown variant: " + variant)


def source_checks(src):
    sw = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_DESC_PLAN_FAST," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_DESC_PLAN_FAST, ...)")
    draw_h = (src / "gpu/vk/vk_draw.h").read_text(encoding="utf-8")
    if "void desc_plan_fast_close();" not in draw_h:
        fail("gpu/vk/vk_draw.h does not declare desc_plan_fast_close()")
    main_cpp = (src / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    if "desc_plan_fast_close();" not in block(main_cpp, "void mkwvk_close_asked(void) {"):
        fail("gpu/vk/vk_main.cpp::mkwvk_close_asked() does not call desc_plan_fast_close()")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "desc_plan_fast.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "desc_plan_fast.h"')
    if "desc_plan_fast_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fail("draw_begin_recording does not call desc_plan_fast_begin_recording()")
    ex = block(draw, "void execute_desc_plan(")
    if "desc_plan_fast::execute_plan(" not in ex:
        fail("execute_desc_plan does not delegate to desc_plan_fast::execute_plan()")
    bd = block(draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    if "desc_plan_fast::get_plan(" not in bd or "execute_desc_plan(" not in bd or "check_desc_plan_parity(" not in bd:
        fail("build_descriptors does not wire desc_plan_fast get_plan/execute/check")
    ab_test = (src / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_DESC_PLAN_FAST": "gpu/vk/vk_draw.cpp"' not in ab_test:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_DESC_PLAN_FAST"')


def build_and_run(cxx, src, tmp, variant=None):
    vdir = tmp / (variant or "good")
    vdir.mkdir(parents=True, exist_ok=True)
    bank = (src / "gpu/vk/vk_bank.cpp").read_text(encoding="utf-8")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    (vdir / "real_bank.inc").write_text(
        block(bank, "uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset)") + "\n",
        encoding="utf-8",
    )
    helpers = "\n".join([
        block(draw, "VkImageViewType view_type(Shader::TextureType t)"),
        block(draw, "VkFormat image_format(Shader::ImageFormat f)"),
        block(draw, "template <class D>\nuint32_t handle_of(const NvnState& s, const Stage& st, const D& d, uint32_t k)"),
        block(draw, "bool handle_is_storage_pointer(const Shader::Info& info, const Shader::TextureDescriptor& d, uint32_t k)"),
        block(draw, "bool program_ubo_delta_safe(const Program& p)"),
    ]) + "\n"
    (vdir / "real_helpers.inc").write_text(helpers, encoding="utf-8")
    (vdir / "vk_state.h").write_text(VK_STATE_STUB, encoding="utf-8")
    (vdir / "vk_internal.h").write_text(VK_INTERNAL_STUB, encoding="utf-8")
    (vdir / "vk_shader.h").write_text(VK_SHADER_STUB, encoding="utf-8")
    shutil.copyfile(src / "gpu/vk/flat_map.h", vdir / "flat_map.h")
    plan_text = (src / "gpu/vk/desc_plan_fast.h").read_text(encoding="utf-8")
    (vdir / "desc_plan_fast.h").write_text(mutate_header(plan_text, variant), encoding="utf-8")
    cpp = vdir / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8")
    exe = vdir / ("desc_plan_fast_test.exe" if os.name == "nt" else "desc_plan_fast_test")
    cmd = [*cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
           "-I" + str(vdir), str(cpp), "-o", str(exe)]
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("compile failed for " + (variant or "good"))
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, creationflags=flags)
    return r.returncode, (r.stdout + r.stderr).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=None)
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    cxx = parse_compiler(args.cxx) if args.cxx else compiler_command("CXX", "clang++", "g++")
    if not cxx or not cxx[0] or not (os.path.isfile(cxx[0]) or shutil.which(cxx[0])):
        raise SystemExit("C++ compiler not found: " + (args.cxx or "CXX / clang++ / g++"))
    src = args.source
    if not (src / "gpu/vk/desc_plan_fast.h").exists():
        fail("gpu/vk/desc_plan_fast.h is missing")
    source_checks(src)
    with tempfile.TemporaryDirectory(prefix="longshot-desc-plan-fast-") as folder:
        tmp = Path(folder)
        rc, out = build_and_run(cxx, src, tmp, None)
        print(out)
        if rc != 0:
            fail("desc_plan_fast verification failed")
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, src, tmp, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))


if __name__ == "__main__":
    main()
