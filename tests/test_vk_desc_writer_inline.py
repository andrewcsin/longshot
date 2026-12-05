"""RX_VK_DESC_WRITER_INLINE: pre-sized DescWriter, stack-inline pointer-bump staging, TLS overflow scratch, and =check parity.

Cuts real production code from gpu/vk/desc_writer_inline.h, gpu/vk/draw_key.h, and gpu/vk/vk_draw.cpp
(struct DescWriter, parse_desc_writer_inline_env, desc_writer_inline_begin_recording, build_descriptors),
compiles with both clang++ and g++, and verifies:
- Source wiring across switches.def, vk_draw.cpp, and tests/test_hos_ab.py
- Strict parity across mode 0 (legacy push_back), mode 1 (inline pointer-bump), and mode 2 (=check)
  across UBOs, SSBOs, texel views, textures, handle tables, storage images, depth samples, desc_fp, draw_sampled
- Exact capacity boundaries (kInline* - 1, kInline*, kInline* + 1) for every InlineCursorBuf
- Zero heap allocations (operator new count == 0) for inline builds and steady-state TLS OverflowScratch reuse
- Integer/byte-size overflow guards (compute_plan / count_fits / prepare_slow) with safe legacy fallback
- HOS_AB mode 0/1/2 flipping across recordings + =check mismatch detection and 100k summary logging
- 18 MUST_FAIL mutants covering both desc_writer_inline.h and vk_draw.cpp wiring, three of them a wrong Mode-1
  write pointer that check mode alone (no mode-1 build compared) must report

python -X utf8 -I tests/test_vk_desc_writer_inline.py [--cxx clang++]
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
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")

MUST_FAIL = (
    "plan_skip_writes",
    "plan_skip_ubo",
    "plan_overflow_wrap",
    "plan_bytes_overflow",
    "plan_skip_fp",
    "cursor_no_advance",
    "prepare_wrong_inline_cap",
    "prepare_slow_no_grow",
    "commit_skip_writes",
    "commit_skip_depth",
    "commit_skip_sampled",
    "verify_skip_write_ptr",
    "verify_skip_staged_base",
    "verify_skip_ubo_entry",
    "build_wrong_buf_ptr",
    "check_wrong_staged_buf_ptr",
    "check_wrong_staged_img_ptr",
    "check_wrong_staged_view_ptr",
)


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def source_checks():
    sw = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_DESC_WRITER_INLINE," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_DESC_WRITER_INLINE, ...)")
    if sw.index("SW(RX_VK_DESC_SPAN_FAST,") > sw.index("SW(RX_VK_DESC_WRITER_INLINE,"):
        fail("gpu/vk/switches.def: RX_VK_DESC_WRITER_INLINE is out of alphabetical order")

    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "desc_writer_inline.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "desc_writer_inline.h"')

    begin_rec = block(draw, "void draw_begin_recording(")
    if "desc_writer_inline_begin_recording();" not in begin_rec:
        fail("draw_begin_recording does not call desc_writer_inline_begin_recording()")
    if "c.bytes = std::move(bytes);" not in begin_rec:
        fail("draw_begin_recording does not preserve BankCache::bytes capacity when RX_VK_DESC_WRITER_INLINE is active")

    rec_fn = block(draw, "void desc_writer_inline_begin_recording() {")
    if 'host->ab_value("RX_VK_DESC_WRITER_INLINE", env)' not in rec_fn:
        fail("desc_writer_inline_begin_recording does not read RX_VK_DESC_WRITER_INLINE via host->ab_value")

    bd_fn = block(draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    for needle in (
        "desc_writer_inline::compute_plan(",
        "stage.prepare(",
        "stage.commit(",
        "stage.verify_parity(",
        "desc_writer_inline_checks % 100000 == 0",
    ):
        if needle not in bd_fn:
            fail(f"build_descriptors is missing {needle!r}")

    ab = (ROOT / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_DESC_WRITER_INLINE": "gpu/vk/vk_draw.cpp"' not in ab:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_DESC_WRITER_INLINE"')


VK_INTERNAL_STUB = r"""#pragma once
#include <cstdint>
#include <cstddef>

using VkBuffer = uint64_t;
using VkImageView = uint64_t;
using VkSampler = uint64_t;
using VkBufferView = uint64_t;
using VkDescriptorSet = uint64_t;
using VkDeviceAddress = uint64_t;
using VkImage = uint64_t;
using VkShaderStageFlags = uint32_t;
using VkFormat = int;

constexpr uint64_t VK_NULL_HANDLE = 0;
constexpr uint64_t VK_WHOLE_SIZE = ~0ull;
constexpr int VK_FORMAT_UNDEFINED = 0;
constexpr int VK_IMAGE_TYPE_3D = 2;

enum VkStructureType {
    VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET = 35,
};

enum VkDescriptorType {
    VK_DESCRIPTOR_TYPE_SAMPLER = 0,
    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER = 1,
    VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE = 2,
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
    VK_IMAGE_LAYOUT_UNDEFINED = 0,
    VK_IMAGE_LAYOUT_GENERAL = 1,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4,
};

enum VkShaderStageFlagBits {
    VK_SHADER_STAGE_VERTEX_BIT = 0x01,
    VK_SHADER_STAGE_FRAGMENT_BIT = 0x10,
    VK_SHADER_STAGE_COMPUTE_BIT = 0x20,
};

struct VkDescriptorBufferInfo {
    VkBuffer buffer;
    uint64_t offset;
    uint64_t range;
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

HARNESS = r"""
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "vk_internal.h"
#include "desc_writer_inline.h"

// Allocation tracker to verify zero heap allocations in steady state.
static thread_local bool g_track_allocs = false;
static thread_local uint64_t g_alloc_calls = 0;

[[gnu::noinline]] void* operator new(std::size_t sz) {
    if (g_track_allocs) g_alloc_calls++;
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
[[gnu::noinline]] void* operator new[](std::size_t sz) {
    if (g_track_allocs) g_alloc_calls++;
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
[[gnu::noinline]] void operator delete(void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete[](void* p) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete(void* p, std::size_t) noexcept { std::free(p); }
[[gnu::noinline]] void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace Shader {
inline constexpr uint32_t kSimTurfStoragePool = 0x80000000u;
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
struct TextureBufferDescriptor {
    uint32_t handle_program = ~0U;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t size_shift = 2;
    bool has_secondary = false;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_shift_left = 0;
    bool shift_single_word = false;
    uint32_t count = 1;
};
struct ImageBufferDescriptor {
    uint32_t handle_program = ~0U;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t size_shift = 2;
    bool has_secondary = false;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_shift_left = 0;
    bool shift_single_word = false;
    uint32_t format = 0;
    bool is_integer = false;
    bool is_written = false;
    uint32_t count = 1;
};
struct TextureDescriptor {
    uint32_t handle_program = ~0U;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t size_shift = 2;
    bool has_secondary = false;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_shift_left = 0;
    bool shift_single_word = false;
    bool is_depth = false;
    uint32_t type = 1;
    bool is_integer = false;
    bool handle_is_pointer_word = false;
    uint32_t count = 1;
};
struct ImageDescriptor {
    uint32_t handle_program = ~0U;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t size_shift = 2;
    bool has_secondary = false;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_shift_left = 0;
    bool shift_single_word = false;
    uint32_t type = 1;
    uint32_t format = 0;
    bool is_integer = false;
    bool is_written = false;
    uint32_t count = 1;
};
struct Info {
    std::vector<ConstantBufferDescriptor> constant_buffer_descriptors;
    std::vector<StorageBufferDescriptor> storage_buffers_descriptors;
    std::vector<TextureBufferDescriptor> texture_buffer_descriptors;
    std::vector<ImageBufferDescriptor> image_buffer_descriptors;
    std::vector<TextureDescriptor> texture_descriptors;
    std::vector<ImageDescriptor> image_descriptors;
    bool native_global_bounds = false;
};
static inline bool IsSimTurfStorage(const StorageBufferDescriptor&) { return false; }
static inline uint32_t SimTurfStorageOrig(const StorageBufferDescriptor& d) { return d.cbuf_offset; }
} // namespace Shader

namespace mkwvk {

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL(%d): %s\n", __LINE__, #cond); g_fail++; } } while (0)

constexpr int kNvnStages = 8;
struct nvn_p_bind_buf { uint64_t addr = 0; uint64_t size = 0; };
struct NvnState {
    nvn_p_bind_buf ubo[kNvnStages][16]{};
    nvn_p_bind_buf ssbo[kNvnStages][16]{};
    uint64_t tex[kNvnStages][128]{};
    uint64_t samp[kNvnStages][128]{};
    uint64_t img[kNvnStages][32]{};
    uint32_t grid[3]{1, 1, 1};
};
struct Stage {
    int nvn_stage = 0;
    uint32_t vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    Shader::Info info{};
};
struct Program {
    uint64_t key = 0x1122334455667788ull;
    std::vector<Stage> stages;
    std::atomic<bool> ready{true};
    mutable std::atomic<uint64_t> desc_counts{~0ull};
    Program() = default;
    Program(const Program& o)
        : key(o.key), stages(o.stages), ready(o.ready.load()), desc_counts(o.desc_counts.load()) {}
    Program& operator=(const Program& o) {
        key = o.key;
        stages = o.stages;
        ready.store(o.ready.load());
        desc_counts.store(o.desc_counts.load());
        return *this;
    }
};
struct Texture {
    uint32_t id = 0;
    uint64_t gpu = 0;
    int format = 0;
    uint32_t width = 64, height = 64, depth = 1, layers = 1, levels = 1;
    int type = 1;
    bool sparse = false;
    bool gpu_written = false;
    bool is_depth = false;
    VkImage image = 0;
};
struct nvn_tex {};
struct nvn_view {};
enum class ViewUse { Sample, Storage };

static int g_ab_ret = 1;
static struct Host {
    int (*ab_value)(const char*, int) = +[](const char*, int) { return g_ab_ret; };
    uint64_t (*gpu_guest)(uint64_t a) = +[](uint64_t a) { return a; };
    bool (*gpu_read)(uint64_t, void*, size_t) = +[](uint64_t, void*, size_t) { return false; };
} g_host_inst;
static Host* host = &g_host_inst;

static std::vector<std::string> g_logs;
static void logf(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    g_logs.emplace_back(buf);
}

#define FINE_N(...) ((void)0)
#define FINE_SCOPE(...) ((void)0)

struct { bool null_descriptor = true; struct { struct { uint64_t maxStorageBufferRange = 1ull << 30; } limits; } props; } dev;
static VkBuffer zero_buffer = 999;
static struct {
    VkImageView view[7]{10001, 10002, 10003, 10004, 10005, 10006, 10007};
    VkImageView depth_view[7]{10101, 10102, 10103, 10104, 10105, 10106, 10107};
} dummies;
static struct { std::atomic<bool> watching{false}; } sampler_book;
static int64_t st_dummy_textures = 0;
[[maybe_unused]] static thread_local bool upload_defer_ok = false;
static int last_view_format = 0;

static bool g_ubo_delta_safe = true;
static bool g_desc_fp_on = true;
static uint64_t g_ub_gen = 1, g_bind_stamp = 1, g_cap_view = 1;
static uint64_t g_reg_gen = 1, g_dgen = 1, g_sgen = 1;
static uint32_t g_tex_epoch = 1;
static int tex_desc_memo_mode = 0;
static int ubo_ssbo_fast_mode = 1;
static thread_local int draw_overhead_lean_mode = 1;
[[maybe_unused]] static uint64_t ubo_ssbo_fast_checks = 0, ubo_ssbo_fast_mismatches = 0;
static void ubo_ssbo_fast_log_summary_if_due() {}
static bool tex_desc_exact_stale = true;
static uint64_t tex_desc_checks = 0, tex_desc_hits = 0, tex_desc_misses = 0, tex_desc_mismatches = 0;

static thread_local int desc_writer_inline_mode = 1;
static thread_local uint64_t desc_writer_inline_checks = 0, desc_writer_inline_mismatches = 0;
static thread_local bool desc_fp_dummy = false;
static thread_local bool desc_fp_on = false;
[[maybe_unused]] static thread_local uint64_t desc_samp_seen = 0, desc_destroy_seen = 0;

struct DumpWritten { Texture* tex; uint32_t level; };
struct UbReadsScope { ~UbReadsScope() {} };

@DESC_COUNTS@
@DESC_WRITER_STRUCT@

static DescWriter g_dw;
static DescWriter& dw() { return g_dw; }
static desc_writer_inline::Scratch<DescWriter::UboEntry, DescWriter::DepthSample, Texture> g_scratch;
static auto& desc_inline_scratch() { return g_scratch; }
static std::vector<const Texture*> g_draw_sampled;
static std::vector<const Texture*>& draw_sampled() { return g_draw_sampled; }
static std::vector<DumpWritten> g_dump_written;
static std::vector<DumpWritten>& dump_written() { return g_dump_written; }
static std::string g_dump_inputs;
static std::string& dump_inputs() { return g_dump_inputs; }
static std::vector<uint64_t> g_desc_fp;
static std::vector<uint64_t>& desc_fp() { return g_desc_fp; }

static bool program_ubo_delta_safe(const Program&) { return g_ubo_delta_safe; }
static bool desc_slotgen_on() { return g_desc_fp_on; }
static uint64_t sampler_registrations_generation() { return g_sgen; }
static uint64_t texture_destroy_generation() { return g_dgen; }
static uint64_t registrations_generation() { return g_reg_gen; }
static uint32_t texture_epoch() { return g_tex_epoch; }
static uint32_t texture_slot_version(int slot) { return 10u + (uint32_t)(slot & 0xFF); }
static void desc_fp_note(uint32_t handle) {
    if (!desc_fp_on) return;
    const uint32_t slot = handle & 0xFFFFF;
    desc_fp().push_back((uint64_t)texture_slot_version((int)slot) << 20 | slot);
    desc_fp_dummy |= handle == 0;
}
static bool dump_on() { return false; }
static bool probe_on() { return false; }
static int dump_seq() { return 0; }
static uint64_t watch_prog() { return 0; }
static bool stats_frame_now() { return false; }
static bool slow_desc_timing() { return false; }
static void slow_descriptor(std::chrono::steady_clock::time_point, const char*, uint64_t, uint64_t) {}
static uint64_t storage_binding_align() { return 16; }
static uint64_t ub_generation() { return g_ub_gen; }
static uint64_t gpu_bind_stamp() { return g_bind_stamp; }
static uint64_t lean_bind_stamp() { return gpu_bind_stamp(); }
static uint64_t memory_capture_view() { return g_cap_view; }
static bool desc_span_fast_on() { return true; }
static VkDescriptorBufferInfo uniform_range(const NvnState& s, const Stage& st, uint32_t index) {
    const uint32_t slot = index >= 3 ? (index - 3) & 15u : 0u;
    const auto& u = s.ubo[st.nvn_stage & 7][slot];
    return {0x100000ull + (uint64_t)st.nvn_stage * 0x1000ull + index, u.addr & 0xFFFu, std::max<uint64_t>(u.size, 64)};
}
static VkDescriptorBufferInfo miss_binding(uint64_t) { return {zero_buffer, 0, 16}; }
static VkDescriptorBufferInfo sim_turf_private_binding(uint64_t, uint32_t, uint64_t) { return {}; }
static uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t idx, uint32_t off) {
    if (idx == 0) return (uint32_t)(0x20000000u + (uint32_t)st.nvn_stage * 0x10000u + off);
    if (idx == 2) return (uint32_t)(0x100u + ((off >> 2) & 0xFFu) + (uint32_t)st.nvn_stage * 16u);
    const auto& u = s.ubo[st.nvn_stage & 7][0];
    return (uint32_t)(u.addr + off);
}
static bool page_table_cover_wanted(uint64_t, bool) { return false; }
static void gp_table_cover(uint64_t, const Stage&, uint64_t, uint64_t, BufferRef) {}
static uint64_t gpu_pool_end(uint64_t a) { return a + 0x100000ull; }
static void memory_writer_key(uint64_t) {}
static BufferRef gpu_buffer_bind(uint64_t base, uint64_t n, bool) { return {0x200000ull + (base & 0xFFFFu), base & 0xFFFu, n, base}; }
static BufferRef fast_read_bind(uint64_t base, uint64_t n) { return gpu_buffer_bind(base, n, false); }
static void memory_protect_gpu(uint64_t, uint64_t) {}
static void memory_note_gpu_write(uint64_t, uint64_t) {}
static void memory_check_writer(int, uint64_t) {}
static void memory_stamp_gpu(uint64_t, uint64_t) {}
static bool stats_prog_wanted(uint64_t) { return false; }
static void stats_note_bind(uint64_t, int, uint64_t, uint64_t, bool, bool, uint32_t, uint32_t, uint64_t, uint64_t, uint64_t) {}
static bool table_track_open(int, int, int) { return false; }
static uint64_t texture_frame_no() { return 1; }
static void watch_note(const char*, ...) {}
static bool dump_ssbo_wanted(uint64_t) { return false; }
static void dump_input(char, uint32_t, uint32_t, const Texture*) {}
static bool trace_tex_wanted(const Texture*) { return false; }
[[maybe_unused]] static const Texture* trace_tex_hit = nullptr;
static bool log_img_wanted(uint64_t) { return false; }
static bool dump_sampled_wanted(uint64_t) { return false; }
static std::vector<Texture*> g_dump_sampled;
static std::vector<Texture*>& dump_sampled() { return g_dump_sampled; }

namespace draw_overhead_lean {   // (gpu/vk/draw_overhead_lean.h's, over this file's Vk stubs)
static inline bool image_unbindable(const VkDescriptorImageInfo& img, bool null_descriptor) {
    return !img.sampler || (!null_descriptor && !img.imageView);
}
} // namespace draw_overhead_lean

namespace tex_desc_memo {
struct Entry {};
struct State { VkSampler zero_sampler[2]{}; };
struct HitResult { VkDescriptorImageInfo img; Texture* sampled_tex; Texture* depth_tex; uint64_t fp_word; bool fp_dummy; bool nonzero_dummy; };
struct PeekResult { bool hit; VkDescriptorImageInfo img; Texture* tex; bool depth_img; uint64_t fp_word; bool fp_dummy; bool nonzero_dummy; uint32_t tex_epoch; };
static State g_st;
static inline bool c2_can_read(int, const Shader::TextureDescriptor&) { return false; }
static inline uint32_t c2_handle_of(const NvnState&, int, const Shader::TextureDescriptor&, uint32_t) { return 0; }
static inline bool c0_ssbo_can_read(int, uint32_t, uint32_t) { return false; }
static inline void c0_ssbo_read(const NvnState&, int, uint32_t, uint64_t*, uint64_t*) {}
static inline bool ssbo_lookup(State&, uint64_t, uint64_t, uint64_t, BufferRef&) { return false; }
static inline void ssbo_store(State&, uint64_t, uint64_t, uint64_t, BufferRef) {}
static inline void sync_generations(State&, uint64_t, uint64_t, uint32_t (*)(int), bool) {}
template <typename... Args> static inline bool lookup(Args&&...) { return false; }
template <typename... Args> static inline PeekResult peek(Args&&...) { return {}; }
template <typename... Args> static inline void store(Args&&...) {}
} // namespace tex_desc_memo

static tex_desc_memo::State& tex_desc_memo_tls() { return tex_desc_memo::g_st; }
static void tex_desc_touch_slow(tex_desc_memo::State&, tex_desc_memo::Entry&, uint32_t, bool, uint64_t*) {}
static VkSampler tex_desc_zero_sampler(bool) { return 1; }
static bool texture_still_resolved(uint32_t, uint64_t, uint64_t) { return true; }

static Texture g_tex_pool[1024];
static void init_tex_pool() {
    for (uint32_t i = 0; i < 1024; i++) {
        g_tex_pool[i].id = i + 1;
        g_tex_pool[i].gpu = 0x50000000ull + i * 0x1000ull;
        g_tex_pool[i].is_depth = (i % 5 == 0);
        g_tex_pool[i].gpu_written = (i % 3 == 0);
        g_tex_pool[i].levels = (i % 2 == 0) ? 1 : 4;
    }
}
static VkImageViewType view_type(uint32_t t) { return static_cast<VkImageViewType>(t % 7); }
template <class D>
static uint32_t handle_of(const NvnState& s, const Stage& st, const D& d, uint32_t k) {
    if (d.handle_program != ~0U) return 0x300000u + k + d.handle_program;
    return stage_cbuf_word(s, st, d.cbuf_index, d.cbuf_offset + k * (1u << d.size_shift));
}
static void stage_handles(const NvnState&, const Stage&, uint32_t prog, uint32_t count, uint32_t* out, uint64_t) {
    for (uint32_t k = 0; k < count; k++) out[k] = 0x400000u + prog + (k & 0xFFu);
}
static bool handle_is_storage_pointer(const Shader::Info&, const Shader::TextureDescriptor& d, uint32_t) {
    return d.handle_is_pointer_word;
}
static bool texture_of(int slot, nvn_tex*, nvn_view*, bool* has_view) { *has_view = false; return slot > 0; }
static VkBufferView texel_buffer_view(const nvn_tex*, const nvn_view*, bool storage) { return storage ? 8001 : 8002; }
static VkImageView texture_view_of(uint32_t handle, VkImageViewType vt, ViewUse, VkFormat, Texture** tex_out, uint32_t* lvl = nullptr) {
    Texture* t = &g_tex_pool[handle & 1023u];
    if (tex_out) *tex_out = t;
    if (lvl) *lvl = 0;
    return 20000ull + (handle & 1023u) + ((uint64_t)vt << 12);
}
static bool is_depth_texture(const Texture* t) { return t && t->is_depth; }
static bool is_depth_format(int) { return true; }
static VkSampler sampler_for(int id, bool depth, bool single_lvl) {
    return 50000ull + (uint64_t)(id & 0xFF) + (depth ? 0x1000ull : 0ull) + (single_lvl ? 0x2000ull : 0ull);
}
static VkFormat image_format(uint32_t f) { return static_cast<VkFormat>(f); }
static void texture_written(Texture*, const char*) {}
static void guard_depth_comparison(VkImageView&, Texture*&, VkFormat, bool, bool, uint64_t, uint32_t) {}
struct LsSettings { int bare_read_mb = 0; };
static const LsSettings& settings_start() { static const LsSettings s{}; return s; }

@PARSE_ENV_FN@
@BEGIN_REC_FN@
@BUILD_DESCRIPTORS_FN@

static Program make_program(uint64_t key, uint32_t n_cb, uint32_t n_sb, uint32_t n_tb, uint32_t n_ib,
                            uint32_t n_tex, uint32_t n_img, uint32_t tex_count = 1, bool use_table = false) {
    Program p;
    p.key = key;
    Stage st;
    st.nvn_stage = 4;
    st.vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    for (uint32_t i = 0; i < n_cb; i++) st.info.constant_buffer_descriptors.push_back({3u + (i % 16u), 1});
    for (uint32_t i = 0; i < n_sb; i++) st.info.storage_buffers_descriptors.push_back({0, i * 16u, 1, (i & 1u) != 0});
    for (uint32_t i = 0; i < n_tb; i++) st.info.texture_buffer_descriptors.push_back({~0U, 2, i * 4u, 2});
    for (uint32_t i = 0; i < n_ib; i++) st.info.image_buffer_descriptors.push_back({~0U, 2, i * 4u, 2});
    if (use_table) {
        Shader::TextureDescriptor td;
        td.handle_program = 7;
        td.count = tex_count;
        st.info.texture_descriptors.push_back(td);
    } else {
        for (uint32_t i = 0; i < n_tex; i++) {
            Shader::TextureDescriptor td;
            td.cbuf_offset = i * 4u;
            td.count = tex_count;
            td.is_depth = (i & 1u) != 0;
            st.info.texture_descriptors.push_back(td);
        }
    }
    for (uint32_t i = 0; i < n_img; i++) {
        Shader::ImageDescriptor id;
        id.cbuf_offset = i * 4u;
        id.count = 1;
        id.is_written = (i & 1u) != 0;
        st.info.image_descriptors.push_back(id);
    }
    p.stages.push_back(st);
    return p;
}

static void assert_writers_equal(const DescWriter& a, const DescWriter& b,
                                 const std::vector<uint64_t>& fp_a, const std::vector<uint64_t>& fp_b,
                                 const std::vector<const Texture*>& samp_a, const std::vector<const Texture*>& samp_b) {
    CHECK(a.writes.size() == b.writes.size());
    CHECK(a.bufs.size() == b.bufs.size());
    CHECK(a.imgs.size() == b.imgs.size());
    CHECK(a.views.size() == b.views.size());
    CHECK(a.depth_samples.size() == b.depth_samples.size());
    CHECK(a.ubo_entries.size() == b.ubo_entries.size());
    CHECK(fp_a == fp_b);
    CHECK(samp_a == samp_b);
    for (size_t i = 0; i < std::min(a.writes.size(), b.writes.size()); i++) {
        const auto& wa = a.writes[i];
        const auto& wb = b.writes[i];
        CHECK(wa.sType == wb.sType);
        CHECK(wa.dstBinding == wb.dstBinding);
        CHECK(wa.descriptorCount == wb.descriptorCount);
        CHECK(wa.descriptorType == wb.descriptorType);
        if (wa.pBufferInfo || wb.pBufferInfo) {
            CHECK(wa.pBufferInfo && wb.pBufferInfo);
            if (wa.pBufferInfo && wb.pBufferInfo) {
                CHECK(wa.pBufferInfo >= a.bufs.data() && wa.pBufferInfo <= a.bufs.data() + a.bufs.size());
                CHECK(wb.pBufferInfo >= b.bufs.data() && wb.pBufferInfo <= b.bufs.data() + b.bufs.size());
                CHECK((wa.pBufferInfo - a.bufs.data()) == (wb.pBufferInfo - b.bufs.data()));
            }
        }
        if (wa.pImageInfo || wb.pImageInfo) {
            CHECK(wa.pImageInfo && wb.pImageInfo);
            if (wa.pImageInfo && wb.pImageInfo) {
                CHECK(wa.pImageInfo >= a.imgs.data() && wa.pImageInfo <= a.imgs.data() + a.imgs.size());
                CHECK(wb.pImageInfo >= b.imgs.data() && wb.pImageInfo <= b.imgs.data() + b.imgs.size());
                CHECK((wa.pImageInfo - a.imgs.data()) == (wb.pImageInfo - b.imgs.data()));
            }
        }
        if (wa.pTexelBufferView || wb.pTexelBufferView) {
            CHECK(wa.pTexelBufferView && wb.pTexelBufferView);
            if (wa.pTexelBufferView && wb.pTexelBufferView) {
                CHECK(wa.pTexelBufferView >= a.views.data() && wa.pTexelBufferView <= a.views.data() + a.views.size());
                CHECK(wb.pTexelBufferView >= b.views.data() && wb.pTexelBufferView <= b.views.data() + b.views.size());
                CHECK((wa.pTexelBufferView - a.views.data()) == (wb.pTexelBufferView - b.views.data()));
            }
        }
    }
    for (size_t i = 0; i < std::min(a.bufs.size(), b.bufs.size()); i++) {
        CHECK(a.bufs[i].buffer == b.bufs[i].buffer && a.bufs[i].offset == b.bufs[i].offset &&
              a.bufs[i].range == b.bufs[i].range);
    }
    for (size_t i = 0; i < std::min(a.imgs.size(), b.imgs.size()); i++) {
        CHECK(a.imgs[i].sampler == b.imgs[i].sampler && a.imgs[i].imageView == b.imgs[i].imageView &&
              a.imgs[i].imageLayout == b.imgs[i].imageLayout);
    }
    for (size_t i = 0; i < std::min(a.views.size(), b.views.size()); i++) {
        CHECK(a.views[i] == b.views[i]);
    }
    for (size_t i = 0; i < std::min(a.depth_samples.size(), b.depth_samples.size()); i++) {
        CHECK(a.depth_samples[i].tex == b.depth_samples[i].tex &&
              a.depth_samples[i].img_index == b.depth_samples[i].img_index);
    }
    for (size_t i = 0; i < std::min(a.ubo_entries.size(), b.ubo_entries.size()); i++) {
        const auto& ua = a.ubo_entries[i];
        const auto& ub = b.ubo_entries[i];
        CHECK(ua.write_idx == ub.write_idx && ua.buf_idx == ub.buf_idx && ua.nvn_stage == ub.nvn_stage &&
              ua.slot == ub.slot && ua.st_index == ub.st_index && ua.addr == ub.addr && ua.size == ub.size &&
              ua.ub_gen == ub.ub_gen && ua.bind_stamp == ub.bind_stamp && ua.cap_view == ub.cap_view &&
              ua.cached.buffer == ub.cached.buffer && ua.cached.offset == ub.cached.offset &&
              ua.cached.range == ub.cached.range);
    }
}

static void check_parity(const NvnState& s, Program& p) {
    desc_writer_inline_mode = 0;
    build_descriptors(s, p);
    const VkDescriptorBufferInfo* leg_bufs_base = g_dw.bufs.data();
    const VkDescriptorImageInfo* leg_imgs_base = g_dw.imgs.data();
    const VkBufferView* leg_views_base = g_dw.views.data();
    // (made as the renderer's own writer is, its reserved capacity and all, then assigned: a copy-constructed empty vector
    // has no storage, so a count-0 write's pointer into it would rebase to null where g_dw's points into reserved storage)
    DescWriter leg;
    leg = g_dw;
    for (auto& w : leg.writes) {
        if (w.pBufferInfo) w.pBufferInfo = leg.bufs.data() + (w.pBufferInfo - leg_bufs_base);
        if (w.pImageInfo) w.pImageInfo = leg.imgs.data() + (w.pImageInfo - leg_imgs_base);
        if (w.pTexelBufferView) w.pTexelBufferView = leg.views.data() + (w.pTexelBufferView - leg_views_base);
    }
    std::vector<uint64_t> leg_fp = g_desc_fp;
    std::vector<const Texture*> leg_samp = g_draw_sampled;

    // Poison outputs before mode=1 so commit() must overwrite them cleanly.
    g_dw.reset();
    if (g_desc_fp_on) g_desc_fp.assign(1, 0xDEADBEEFull);
    g_draw_sampled.assign(1, reinterpret_cast<const Texture*>(0x1234));
    desc_writer_inline_mode = 1;
    build_descriptors(s, p);
    assert_writers_equal(g_dw, leg, g_desc_fp, leg_fp, g_draw_sampled, leg_samp);

    const uint64_t prev_mm = desc_writer_inline_mismatches;
    desc_writer_inline_mode = 2;
    build_descriptors(s, p);
    CHECK(desc_writer_inline_mismatches == prev_mm);
    assert_writers_equal(g_dw, leg, g_desc_fp, leg_fp, g_draw_sampled, leg_samp);
}

static void run_tests() {
    init_tex_pool();
    NvnState s{};
    for (int st = 0; st < kNvnStages; st++) {
        for (int i = 0; i < 16; i++) s.ubo[st][i] = {0x10000000ull + (uint64_t)st * 0x100000ull + i * 0x100u, 256};
    }

#ifdef DWI_CHECK_MODE_ONLY
    // Check mode alone, no mode-1 build compared with it: a wrong Mode-1 write pointer must be a check mismatch
    {
        Program cp = make_program(700, 2, 2, 1, 1, 4, 2);
        const uint64_t prev_mm = desc_writer_inline_mismatches;
        desc_writer_inline_mode = 2;
        build_descriptors(s, cp);
        CHECK(desc_writer_inline_mismatches == prev_mm);
        return;
    }
#endif

    // 1. Empty program & zero-count descriptors
    {
        Program empty_p = make_program(1, 0, 0, 0, 0, 0, 0);
        check_parity(s, empty_p);
        Program zero_cnt = make_program(2, 1, 1, 1, 1, 1, 1, 0, false);
        zero_cnt.stages[0].info.constant_buffer_descriptors[0].count = 0;
        zero_cnt.stages[0].info.storage_buffers_descriptors[0].count = 0;
        zero_cnt.stages[0].info.texture_buffer_descriptors[0].count = 0;
        zero_cnt.stages[0].info.image_buffer_descriptors[0].count = 0;
        zero_cnt.stages[0].info.image_descriptors[0].count = 0;
        check_parity(s, zero_cnt);
    }

    // 2. Exact capacity boundaries (kInline* - 1, kInline*, kInline* + 1) for every buffer
    using namespace desc_writer_inline;
    {
        size_t boundaries[] = {
            kInlineWrites - 1, kInlineWrites, kInlineWrites + 1,
            kInlineBufs - 1, kInlineBufs, kInlineBufs + 1,
            kInlineImgs - 1, kInlineImgs, kInlineImgs + 1,
            kInlineViews - 1, kInlineViews, kInlineViews + 1,
            kInlineUbos - 1, kInlineUbos, kInlineUbos + 1,
            kInlineDepths - 1, kInlineDepths, kInlineDepths + 1,
            kInlineFp - 1, kInlineFp, kInlineFp + 1,
            kInlineSampled - 1, kInlineSampled, kInlineSampled + 1,
        };
        for (size_t b : boundaries) {
            Program pw = make_program(100 + b, (uint32_t)(b / 2), (uint32_t)(b - b / 2), 0, 0, 0, 0);
            check_parity(s, pw);
            Program pi = make_program(200 + b, 0, 0, (uint32_t)(b / 3), 0, (uint32_t)b, 1);
            check_parity(s, pi);
        }
        // Handle table boundaries around kInlineTable
        for (uint32_t tc : {(uint32_t)kInlineTable - 1u, (uint32_t)kInlineTable, (uint32_t)kInlineTable + 1u}) {
            Program pt = make_program(300 + tc, 1, 1, 0, 0, 1, 0, tc, true);
            check_parity(s, pt);
        }
    }

    // 3. Zero heap allocations (operator new == 0) for BOTH inline steady-state AND overflow steady-state
    {
        Program small_p = make_program(401, 4, 4, 2, 1, 8, 2);
        // Reserve DescWriter vectors above small_p once (simulating steady-state thread).
        desc_writer_inline_mode = 1;
        build_descriptors(s, small_p); // warmup build (1st time fills capacities)
        g_alloc_calls = 0;
        g_track_allocs = true;
        for (int i = 0; i < 50; i++) {
            build_descriptors(s, small_p);
        }
        g_track_allocs = false;
        CHECK(g_alloc_calls == 0);

        // Overflow program (> kInline*): warmup grows OverflowScratch & DescWriter once, then 0 allocs!
        Program big_p = make_program(402, (uint32_t)(kInlineUbos + 8), (uint32_t)(kInlineBufs + 8),
                                     (uint32_t)(kInlineViews + 4), 2, (uint32_t)(kInlineImgs + 16), 4);
        big_p.stages[0].info.texture_descriptors[0].handle_program = 9;
        big_p.stages[0].info.texture_descriptors[0].count = (uint32_t)(kInlineTable + 12);
        build_descriptors(s, big_p); // warmup overflow
        g_alloc_calls = 0;
        g_track_allocs = true;
        for (int i = 0; i < 20; i++) {
            build_descriptors(s, big_p);
        }
        g_track_allocs = false;
        CHECK(g_alloc_calls == 0);
    }

    // 4. Overflow / wraparound guards in checked_add, compute_plan & InlineCursorBuf::prepare
    {
        size_t sum = 0;
        CHECK(!checked_add(SIZE_MAX - 3, 4, sum));
        CHECK(checked_add(SIZE_MAX - 3, 3, sum) && sum == SIZE_MAX);
        Program ov;
        mkwvk::Stage st;
        st.info.constant_buffer_descriptors.push_back({3, 0xFFFFFFFFu});
        st.info.storage_buffers_descriptors.push_back({0, 0, 0xFFFFFFFFu, false});
        ov.stages.push_back(st);
        DescBuildPlan bad_plan = compute_plan(ov, true, true, SIZE_MAX - 2, 10, 10);
        CHECK(!bad_plan.ok);
        // Byte-size overflow check (count_fits)
        DescBuildPlan huge_bytes = compute_plan(make_program(500, 1, 0, 0, 0, 0, 0), false, false,
                                                (SIZE_MAX / sizeof(VkDescriptorBufferInfo)) + 1, 0, 0);
        CHECK(!huge_bytes.ok);

        InlineCursorBuf<VkWriteDescriptorSet, 4> cb;
        std::vector<VkWriteDescriptorSet> scratch_v;
        CHECK(!cb.prepare((SIZE_MAX / sizeof(VkWriteDescriptorSet)) + 1, [&]() -> auto& { return scratch_v; }));
    }

    // 5. =check mismatch detection + 100k summary logging + HOS_AB mode switching
    {
        Program p = make_program(600, 2, 2, 1, 1, 4, 1);
        g_dw.reset();
        g_desc_fp.clear();
        g_draw_sampled.clear();
        g_dw.bufs.reserve(16);
        g_dw.imgs.reserve(16);
        g_dw.views.reserve(8);
        DescBuildPlan plan = compute_plan(p, true, true, 4, 5, 2);
        CHECK(plan.ok);
        desc_writer_inline::Stage<DescWriter::UboEntry, DescWriter::DepthSample, Texture> stg;
        CHECK(stg.prepare(plan, g_dw, true, true, [&]() -> auto& { return g_scratch; }));
        // Matching empty parity
        char msg[256]{};
        CHECK(stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));

        // Corrupt a write pointer -> must catch mismatch
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        w.pBufferInfo = g_dw.bufs.data();
        stg.writes.push(w);
        g_dw.writes.push_back(w);
        CHECK(stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));
        g_dw.writes[0].pBufferInfo = nullptr;
        CHECK(!stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));
        g_dw.writes[0].pBufferInfo = w.pBufferInfo;

        // A staged base that is not the writer's array (a wrong Mode-1 backing pointer) -> must catch mismatch
        stg.out_imgs_base = g_dw.imgs.data() + 1;
        CHECK(!stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));
        stg.out_imgs_base = g_dw.imgs.data();
        // A staged write pointer at another index than the legacy write's -> must catch mismatch
        stg.writes.data()[0].pBufferInfo = g_dw.bufs.data() + 1;
        CHECK(!stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));
        stg.writes.data()[0].pBufferInfo = g_dw.bufs.data();
        CHECK(stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));

        // Corrupt UboEntry -> must catch mismatch
        DescWriter::UboEntry ue{0, 0, 4, 3, 0, 0x1000, 256, 1, 1, 1, {1, 0, 64}};
        stg.ubo_entries.push(ue);
        g_dw.ubo_entries.push_back(ue);
        CHECK(stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));
        g_dw.ubo_entries[0].addr = 0x2000;
        CHECK(!stg.verify_parity(g_dw, &g_desc_fp, g_draw_sampled, msg, sizeof msg));

        // 100k summary logging
        g_logs.clear();
        desc_writer_inline_checks = 99999;
        desc_writer_inline_mismatches = 0;
        desc_writer_inline_mode = 2;
        build_descriptors(s, p);
        CHECK(desc_writer_inline_checks == 100000);
        CHECK(desc_writer_inline_mismatches == 0);
        bool saw_summary = false;
        for (const auto& l : g_logs) {
            if (l.find("vk: desc_writer_inline check: 100000 checks, 0 mismatches") != std::string::npos) saw_summary = true;
        }
        CHECK(saw_summary);

        // HOS_AB flipping across recordings
        for (int m : {0, 2, 1, 0, 1}) {
            g_ab_ret = m;
            desc_writer_inline_begin_recording();
            CHECK(desc_writer_inline_mode == m);
        }
    }

    // 6. Randomized parity across 120 programs (varying stage counts, fp_on, ubo_delta_safe)
    {
        uint32_t rng = 0x9E3779B9u;
        for (int iter = 0; iter < 120; iter++) {
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            g_desc_fp_on = (iter & 1) == 0;
            g_ubo_delta_safe = (iter % 3) != 0;
            Program p = make_program(1000 + iter, 1 + (rng & 3u), (rng >> 2) & 3u, (rng >> 4) & 3u,
                                     (rng >> 6) & 1u, (rng >> 7) & 7u, (rng >> 10) & 3u,
                                     1 + ((rng >> 12) & 3u), (iter % 11) == 0);
            if ((iter % 5) == 0) {
                p.stages.push_back(p.stages[0]);
                p.stages[1].nvn_stage = 0;
                p.stages[1].vk_stage = VK_SHADER_STAGE_VERTEX_BIT;
            }
            check_parity(s, p);
        }
    }
}

} // namespace mkwvk

int main() {
    mkwvk::run_tests();
    if (mkwvk::g_fail) {
        std::printf("FAILED: %d checks\n", mkwvk::g_fail);
        return 1;
    }
    std::printf("PASS: RX_VK_DESC_WRITER_INLINE parity, boundaries, 0-alloc steady state, overflow guards, and =check verified\n");
    return 0;
}
"""


def replace_once(text, old, new, label):
    if text.count(old) != 1:
        raise RuntimeError(f"Expected 1 occurrence of {label!r}, found {text.count(old)}")
    return text.replace(old, new)


def mutate_sources(header, build_fn, variant):
    flags = []
    if variant == "plan_skip_writes":
        header = replace_once(
            header,
            "!checked_add(plan.nwrite, info.image_descriptors.size(), plan.nwrite)",
            "false",
            variant,
        )
    elif variant == "plan_skip_ubo":
        header = replace_once(header, "if (ubo_delta_safe) {", "if (false) {", variant)
    elif variant == "plan_overflow_wrap":
        header = replace_once(
            header,
            "if (a > std::numeric_limits<size_t>::max() - b) return false;",
            "if (false) return false;",
            variant,
        )
    elif variant == "plan_bytes_overflow":
        header = replace_once(
            header,
            "return n <= (static_cast<size_t>(std::numeric_limits<ptrdiff_t>::max()) / sizeof(T));",
            "return true;",
            variant,
        )
    elif variant == "plan_skip_fp":
        header = replace_once(
            header,
            "if (!checked_add(nview, nimg, plan.nfp)) {",
            "if (!checked_add(0, nimg, plan.nfp)) {",
            variant,
        )
    elif variant == "cursor_no_advance":
        header = replace_once(header, "*cur_++ = v;", "*cur_ = v;", variant)
    elif variant == "prepare_wrong_inline_cap":
        header = replace_once(header, "if (max_count <= kInlineCap) {", "if (max_count <= kInlineCap + 1) {", variant)
    elif variant == "prepare_slow_no_grow":
        header = replace_once(
            header,
            "if (overflow_vec.size() < max_count) {\n            overflow_vec.resize(max_count);\n        }",
            "(void)overflow_vec;",
            variant,
        )
    elif variant == "commit_skip_writes":
        header = replace_once(header, "writes.commit(out.writes);", "(void)out;", variant)
    elif variant == "commit_skip_depth":
        header = replace_once(header, "depth_samples.commit(out.depth_samples);", "", variant)
    elif variant == "commit_skip_sampled":
        header = replace_once(header, "sampled.commit(sampled_out);", "(void)sampled_out;", variant)
    elif variant == "verify_skip_write_ptr":
        header = replace_once(header, "if (a.pBufferInfo != b.pBufferInfo)", "if (false)", variant)
    elif variant == "verify_skip_staged_base":
        header = replace_once(
            header,
            'return fail_msg("staged base differs',
            'if (false) return fail_msg("staged base differs',
            variant,
        )
    elif variant == "verify_skip_ubo_entry":
        header = replace_once(header, "a.addr != b.addr ||", "false ||", variant)
    elif variant == "build_wrong_buf_ptr":
        build_fn = replace_once(
            build_fn,
            "w.pBufferInfo = stage.out_bufs_base + first;",
            "w.pBufferInfo = stage.bufs.data() + first;",
            variant,
        )
    elif variant in ("check_wrong_staged_buf_ptr", "check_wrong_staged_img_ptr", "check_wrong_staged_view_ptr"):
        line = {
            "check_wrong_staged_buf_ptr": "w.pBufferInfo = stage.out_bufs_base + first",
            "check_wrong_staged_img_ptr": "w.pImageInfo = stage.out_imgs_base + first",
            "check_wrong_staged_view_ptr": "w.pTexelBufferView = stage.out_views_base + first",
        }[variant]
        build_fn = replace_once(build_fn, line + ";", line + " + 1;", variant)
        flags.append("-DDWI_CHECK_MODE_ONLY")
    else:
        raise ValueError("Unknown variant: " + variant)
    return header, build_fn, flags


def compile_and_run(cxx, header_text, draw_parts, tmp_dir, name, extra_flags=()):
    d = tmp_dir / name
    d.mkdir(parents=True, exist_ok=True)
    (d / "vk_internal.h").write_text(VK_INTERNAL_STUB, encoding="utf-8")
    (d / "desc_writer_inline.h").write_text(header_text, encoding="utf-8")
    src = (
        HARNESS
        .replace("@DESC_COUNTS@", draw_parts["desc_counts"])
        .replace("@DESC_WRITER_STRUCT@", draw_parts["desc_writer"])
        .replace("@PARSE_ENV_FN@", draw_parts["parse_env"])
        .replace("@BEGIN_REC_FN@", draw_parts["begin_rec"])
        .replace("@BUILD_DESCRIPTORS_FN@", draw_parts["build_fn"])
    )
    cpp = d / "test.cpp"
    exe = d / ("test.exe" if sys.platform == "win32" else "test")
    cpp.write_text(src, encoding="utf-8")
    cmd = [
        cxx, "-std=c++20", "-include", ENV_ON_H, "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-Wno-missing-field-initializers", "-Wno-unused-parameter",
        *extra_flags, "-I", str(d), str(cpp), "-o", str(exe),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f"compile failed ({name} with {cxx}):\n{r.stdout}{r.stderr}")
    run_env = os.environ.copy()
    if sys.platform == "win32":
        run_env["PATH"] = str(Path(cxx).resolve().parent) + os.pathsep + run_env.get("PATH", "")
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, env=run_env)
    return r.returncode, r.stdout + r.stderr


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    a = p.parse_args()
    primary_cxx = shutil.which(a.cxx)
    if not primary_cxx:
        fail("C++ compiler not found: " + a.cxx)

    source_checks()

    draw_src = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    key_src = (ROOT / "gpu/vk/draw_key.h").read_text(encoding="utf-8")
    real_header = (ROOT / "gpu/vk/desc_writer_inline.h").read_text(encoding="utf-8")
    draw_parts = {
        "desc_counts": block(key_src, "inline uint64_t desc_counts_pack(") + "\n" + block(key_src, "inline void desc_counts_unpack("),
        "desc_writer": block(draw_src, "struct DescWriter {") + ";",
        "parse_env": block(draw_src, "int parse_desc_writer_inline_env("),
        "begin_rec": block(draw_src, "void desc_writer_inline_begin_recording() {"),
        "build_fn": block(draw_src, "void build_descriptors(const NvnState& s, const Program& p) {"),
    }

    compilers = [primary_cxx]
    for other in ("clang++", "g++"):
        w = shutil.which(other)
        if w and os.path.normcase(w) != os.path.normcase(primary_cxx):
            compilers.append(w)

    with tempfile.TemporaryDirectory(prefix="vk-desc-writer-inline-") as td:
        tmp = Path(td)
        for idx, cxx in enumerate(compilers):
            rc, out = compile_and_run(cxx, real_header, draw_parts, tmp, f"pass_{idx}")
            if rc != 0:
                fail(f"unit test failed ({cxx}):\n{out}")
            print(f"[{Path(cxx).name}] {out.strip()}")

        for variant in MUST_FAIL:
            mut_hdr, mut_build, flags = mutate_sources(real_header, draw_parts["build_fn"], variant)
            mut_parts = dict(draw_parts, build_fn=mut_build)
            rc, out = compile_and_run(primary_cxx, mut_hdr, mut_parts, tmp, f"bad_{variant}", flags)
            if rc == 0:
                fail(f"broken variant '{variant}' unexpectedly passed!")
            why = (out.strip().splitlines() or [f"exited rc={rc}"])[0]
            print(f"MUST_FAIL {variant}: caught ({why})")

    print(f"PASS: source wiring, {len(compilers)} compiler(s), parity/boundaries/0-alloc/overflow/=check, and all {len(MUST_FAIL)} MUST_FAIL controls")


if __name__ == "__main__":
    main()
