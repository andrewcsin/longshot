"""Unit tests for VK_EXT_descriptor_buffer capability checks, layout eviction, null texel fallback, raw caches, and bind state."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")

FIXTURE = r"""
#define _CRT_SECURE_NO_WARNINGS
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

static void require(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", why);
        std::exit(1);
    }
}

/* DESC_BUFFER_SUPPORTED */

namespace mkwvk {

template <class T>
T& tls_make(T*& slot) {
    slot = new T();
    return *slot;
}
#define TLS_OBJECT(name, ...) \
    thread_local __VA_ARGS__* name##_tls = nullptr; \
    inline __VA_ARGS__& name() { \
        __VA_ARGS__* p = name##_tls; \
        return p ? *p : tls_make(name##_tls); \
    }

struct Device {
    VkDevice device = reinterpret_cast<VkDevice>(uintptr_t(1));
    bool descriptor_buffer = false;
    bool push_descriptor = true;
    bool null_descriptor = false;
    uint32_t max_push_descriptors = 32;
    VkDeviceSize db_offset_align = 64;
    size_t db_ub_size = 8, db_sb_size = 16, db_cis_size = 4, db_si_size = 16, db_utb_size = 16, db_stb_size = 16;
} dev;

struct Dummies {
    VkImageView view[8]{};
} dummies;
struct Texture;

struct BufferRef {
    VkBuffer buffer{};
    uint64_t offset = 0, size = 0, address = 0;
};

struct RecordingRes {
    uint8_t* db_mapped = nullptr;
    VkDeviceAddress db_addr = 0;
};
thread_local RecordingRes* cur = nullptr;

VkDeviceAddress zero_address = 0;
VkDeviceAddress query_buf_addr(VkBuffer) { return 0; }
bool g_fine = false;
enum { FC_PUSH_NONE, FC_PUSH_DELTA, FC_PUSH_WRITES, FT_PUSHCALL };
int64_t fine_n[8]{};
#define FINE_N(c, n) (fine_n[c] += (n))
#define FINE_SCOPE(t) ((void)0)

struct FakeSetLayout {
    VkDeviceSize size = 0;
    std::vector<VkDeviceSize> offsets;
};
std::unordered_map<VkDescriptorSetLayout, FakeSetLayout> fake_set_layouts;
std::vector<VkPipelineLayout> next_layouts;
uintptr_t set_layout_serial = 0x100;
uintptr_t layout_serial = 0x2000;

struct Desc { uint32_t count = 1; };
namespace Shader { struct Info {
    std::vector<Desc> constant_buffer_descriptors;
    std::vector<Desc> storage_buffers_descriptors;
    std::vector<Desc> texture_buffer_descriptors;
    std::vector<Desc> image_buffer_descriptors;
    std::vector<Desc> texture_descriptors;
    std::vector<Desc> image_descriptors;
    bool uses_render_area = false;
    bool uses_rescaling_uniform = false;
    bool uses_global_memory = false;
}; }
struct Stage {
    VkShaderStageFlags vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    Shader::Info info;
};
struct Program {
    std::vector<Stage> stages;
    std::vector<VkDescriptorType> binding_types;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderStageFlags push_stages = 0;
    bool push = false;
    bool uses_render_area = false;
    bool uses_push = false;
    bool fallback = false;
};
constexpr uint32_t kPushSize = 64;
void* const vkCmdPushDescriptorSetKHR = reinterpret_cast<void*>(uintptr_t(1));

struct GetDescCall {
    VkDescriptorType type{};
    bool has_ptr = false;
    VkDeviceAddress addr = 0;
    VkDeviceSize range = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
};
std::vector<GetDescCall> get_desc_calls;
std::unordered_map<VkDeviceAddress, VkBufferUsageFlags> addr_usage;

uint64_t alloc_cursor = 0;
int db_alloc_calls = 0;
uint64_t db_alloc(uint64_t n, uint64_t align) {
    db_alloc_calls++;
    alloc_cursor = (alloc_cursor + align - 1) & ~(align - 1);
    const uint64_t at = alloc_cursor;
    alloc_cursor += n;
    return at;
}

struct BindBufCall {
    VkCommandBuffer cmd{};
    VkDeviceAddress addr = 0;
};
struct SetOffCall {
    VkCommandBuffer cmd{};
    VkPipelineBindPoint bp{};
    VkPipelineLayout layout{};
    VkDeviceSize off = 0;
};
std::vector<BindBufCall> bind_buf_calls;
std::vector<SetOffCall> set_off_calls;

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDescriptorSetLayout(VkDevice, const VkDescriptorSetLayoutCreateInfo* ci,
                                                          const VkAllocationCallbacks*, VkDescriptorSetLayout* out) {
    *out = reinterpret_cast<VkDescriptorSetLayout>(++set_layout_serial);
    FakeSetLayout f{};
    VkDeviceSize off = 0;
    for (uint32_t i = 0; i < ci->bindingCount; i++) {
        f.offsets.push_back(off);
        off += (VkDeviceSize)ci->pBindings[i].descriptorCount * 16;
    }
    f.size = off;
    fake_set_layouts[*out] = std::move(f);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreatePipelineLayout(VkDevice, const VkPipelineLayoutCreateInfo*,
                                                      const VkAllocationCallbacks*, VkPipelineLayout* out) {
    if (!next_layouts.empty()) {
        *out = next_layouts.front();
        next_layouts.erase(next_layouts.begin());
        return VK_SUCCESS;
    }
    *out = reinterpret_cast<VkPipelineLayout>(++layout_serial);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutSizeEXT(VkDevice, VkDescriptorSetLayout sl, VkDeviceSize* size) {
    *size = fake_set_layouts.at(sl).size;
}
VKAPI_ATTR void VKAPI_CALL vkGetDescriptorSetLayoutBindingOffsetEXT(VkDevice, VkDescriptorSetLayout sl, uint32_t binding, VkDeviceSize* off) {
    *off = fake_set_layouts.at(sl).offsets.at(binding);
}
VKAPI_ATTR void VKAPI_CALL vkGetDescriptorEXT(VkDevice, const VkDescriptorGetInfoEXT* gi, size_t sz, void* dst) {
    GetDescCall c{gi->type};
    switch (gi->type) {
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        c.has_ptr = gi->data.pUniformBuffer != nullptr;
        if (c.has_ptr) c.addr = gi->data.pUniformBuffer->address, c.range = gi->data.pUniformBuffer->range;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        c.has_ptr = gi->data.pStorageBuffer != nullptr;
        if (c.has_ptr) c.addr = gi->data.pStorageBuffer->address, c.range = gi->data.pStorageBuffer->range;
        break;
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        c.has_ptr = gi->data.pUniformTexelBuffer != nullptr;
        if (c.has_ptr) c.addr = gi->data.pUniformTexelBuffer->address, c.range = gi->data.pUniformTexelBuffer->range, c.format = gi->data.pUniformTexelBuffer->format;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
        c.has_ptr = gi->data.pStorageTexelBuffer != nullptr;
        if (c.has_ptr) c.addr = gi->data.pStorageTexelBuffer->address, c.range = gi->data.pStorageTexelBuffer->range, c.format = gi->data.pStorageTexelBuffer->format;
        break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        c.has_ptr = gi->data.pStorageImage != nullptr;
        break;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        c.has_ptr = gi->data.pCombinedImageSampler != nullptr;
        break;
    default:
        break;
    }
    get_desc_calls.push_back(c);
    std::memset(dst, (int)(0x20 + (get_desc_calls.size() & 0x3f)), sz);
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindDescriptorBuffersEXT(VkCommandBuffer cmd, uint32_t count, const VkDescriptorBufferBindingInfoEXT* infos) {
    require(count == 1, "single descriptor buffer bind");
    bind_buf_calls.push_back({cmd, infos[0].address});
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDescriptorBufferOffsetsEXT(VkCommandBuffer cmd, VkPipelineBindPoint bp, VkPipelineLayout layout,
                                                              uint32_t first, uint32_t count, const uint32_t* indices, const VkDeviceSize* offsets) {
    require(first == 0 && count == 1 && indices[0] == 0, "single set offset");
    set_off_calls.push_back({cmd, bp, layout, offsets[0]});
}

/* DB_LAYOUTS */
/* ENSURE_LAYOUT */
/* NULL_DB */
/* CACHES */
/* DESC_WRITER */
/* DB_BOUND */

}  // namespace mkwvk

static VkPhysicalDeviceDescriptorBufferFeaturesEXT make_feats() {
    VkPhysicalDeviceDescriptorBufferFeaturesEXT f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};
    f.descriptorBuffer = VK_TRUE;
    f.descriptorBufferImageLayoutIgnored = VK_TRUE;
    return f;
}

static VkPhysicalDeviceDescriptorBufferPropertiesEXT make_props() {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
    p.combinedImageSamplerDescriptorSingleArray = VK_TRUE;
    p.maxResourceDescriptorBufferBindings = 1;
    p.maxSamplerDescriptorBufferBindings = 1;
    p.descriptorBufferOffsetAlignment = 64;
    p.uniformBufferDescriptorSize = 8;
    p.storageBufferDescriptorSize = 16;
    p.combinedImageSamplerDescriptorSize = 4;
    p.storageImageDescriptorSize = 16;
    p.uniformTexelBufferDescriptorSize = 16;
    p.storageTexelBufferDescriptorSize = 16;
    return p;
}

static void test_caps() {
    const auto f = make_feats();
    const auto p = make_props();
    require(!desc_buffer_supported(false, f, p, true, true), "disabled when not wanted");
    require(desc_buffer_supported(true, f, p, true, true), "enabled when all properties hold");

    auto p_no_single = p;
    p_no_single.combinedImageSamplerDescriptorSingleArray = VK_FALSE;
    require(!desc_buffer_supported(true, f, p_no_single, true, true), "L2: disabled when combinedImageSamplerDescriptorSingleArray is false");

    auto f_no_ignored = f;
    f_no_ignored.descriptorBufferImageLayoutIgnored = VK_FALSE;
    require(!desc_buffer_supported(true, f_no_ignored, p, true, true), "disabled when imageLayoutIgnored is false");

    require(!desc_buffer_supported(true, f, p, false, true), "disabled without BDA");
    require(!desc_buffer_supported(true, f, p, true, false), "disabled without loaded functions");

    auto p_bad_align = p;
    p_bad_align.descriptorBufferOffsetAlignment = 48;
    require(!desc_buffer_supported(true, f, p_bad_align, true, true), "disabled on non-pow2 alignment");

    auto p_big_cis = p;
    p_big_cis.combinedImageSamplerDescriptorSize = 96;
    require(!desc_buffer_supported(true, f, p_big_cis, true, true), "disabled when descriptor size > 64");
}

static void test_l1_layout_evict_and_reuse() {
    using namespace mkwvk;
    dev.descriptor_buffer = true;

    const VkPipelineLayout reused = reinterpret_cast<VkPipelineLayout>(uintptr_t(0x9000));
    Program p1;
    p1.stages.resize(1);
    p1.stages[0].info.constant_buffer_descriptors.resize(2);  // 2 bindings -> size 32
    next_layouts.push_back(reused);
    ensure_layout(p1);
    require(p1.layout == reused, "p1 got expected handle");

    const DbLayout* d1 = db_layout_of(reused);
    require(d1 && d1->size == 32 && d1->binding_offsets.size() == 2, "initial DbLayout populated");

    std::atomic<bool> other_cached{false};
    std::atomic<bool> proceed_evict{false};
    std::atomic<const DbLayout*> other_after{nullptr};
    std::thread t2([&] {
        const DbLayout* d = db_layout_of(reused);
        require(d && d->binding_offsets.size() == 2, "worker cached p1 layout");
        other_cached.store(true, std::memory_order_release);
        while (!proceed_evict.load(std::memory_order_acquire)) {}
        other_after.store(db_layout_of(reused), std::memory_order_release);
    });
    while (!other_cached.load(std::memory_order_acquire)) {}

    db_layout_evict(reused);
    Program p2;
    p2.stages.resize(1);
    p2.stages[0].info.constant_buffer_descriptors.resize(3);
    p2.stages[0].info.texture_descriptors.resize(2);  // 5 bindings -> size 80
    next_layouts.push_back(reused);
    ensure_layout(p2);
    require(p2.layout == reused, "p2 reused destroyed handle");

    proceed_evict.store(true, std::memory_order_release);
    t2.join();

    const DbLayout* d2 = db_layout_of(reused);
    require(d2 && d2->size == 80 && d2->binding_offsets.size() == 5, "L1: evicted layout replaced on handle reuse");
    require(other_after.load(std::memory_order_acquire) == d2, "L1: other thread TLS cache invalidated by epoch");

    // Also check insert_or_assign if a handle was reused without explicit eviction.
    Program p3;
    p3.stages.resize(1);
    p3.stages[0].info.storage_buffers_descriptors.resize(4);  // 4 bindings -> size 64
    next_layouts.push_back(reused);
    ensure_layout(p3);
    const DbLayout* d3 = db_layout_of(reused);
    require(d3 && d3->size == 64 && d3->binding_offsets.size() == 4, "L1: insert_or_assign overwrites stale entry");
}

static void test_l3_null_texel_descriptors() {
    using namespace mkwvk;
    dev.descriptor_buffer = true;
    dev.null_descriptor = false;
    zero_address = 0x50000000ull;
    addr_usage[zero_address] = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                               VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                               VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    dummies.view[VK_IMAGE_VIEW_TYPE_2D] = reinterpret_cast<VkImageView>(uintptr_t(0x77));
    get_desc_calls.clear();
    null_db_ready.store(false);
    init_null_db_descriptors();

    bool saw_utb = false, saw_stb = false;
    for (const auto& c : get_desc_calls) {
        if (c.type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER) {
            require(c.has_ptr && c.addr == zero_address && c.range == 16 && c.format == VK_FORMAT_R8G8B8A8_UNORM,
                    "L3: uniform texel null fallback uses zero_address");
            require((addr_usage[c.addr] & VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT) != 0,
                    "L3: zero_address buffer has uniform texel usage");
            saw_utb = true;
        }
        if (c.type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
            require(c.has_ptr && c.addr == zero_address && c.range == 16 && c.format == VK_FORMAT_R8G8B8A8_UNORM,
                    "L3: storage texel null fallback uses zero_address");
            require((addr_usage[c.addr] & VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT) != 0,
                    "L3: zero_address buffer has storage texel usage");
            saw_stb = true;
        }
    }
    require(saw_utb && saw_stb, "L3: both texel null descriptors initialized");

    dev.null_descriptor = true;
    get_desc_calls.clear();
    null_db_ready.store(false);
    init_null_db_descriptors();
    for (const auto& c : get_desc_calls) {
        if (c.type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || c.type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) {
            require(!c.has_ptr, "nullDescriptor passes nullptr");
        }
    }
    dev.null_descriptor = false;
}

static void test_raw_caches_nvidia_and_radv() {
    using namespace mkwvk;
    uint8_t dst1[64]{}, dst2[64]{};

    // NVIDIA sizes: ub=8, sb=16, cis=4
    dev.db_ub_size = 8;
    dev.db_sb_size = 16;
    dev.db_cis_size = 4;
    get_desc_calls.clear();
    write_ub_db(ub_raw_cache(), dst1, 0x100000ull, 256);
    write_ub_db(ub_raw_cache(), dst2, 0x100000ull, 256);
    require(get_desc_calls.size() == 1 && std::memcmp(dst1, dst2, 8) == 0, "NVIDIA ub=8 hits UbRawCache");

    get_desc_calls.clear();
    write_cis_db(cis_raw_cache(), dst1, reinterpret_cast<VkSampler>(uintptr_t(10)), reinterpret_cast<VkImageView>(uintptr_t(20)), 1, 1);
    write_cis_db(cis_raw_cache(), dst2, reinterpret_cast<VkSampler>(uintptr_t(10)), reinterpret_cast<VkImageView>(uintptr_t(20)), 1, 1);
    require(get_desc_calls.size() == 1 && std::memcmp(dst1, dst2, 4) == 0, "NVIDIA cis=4 hits CisRawCache");

    // RADV / AMD sizes: ub=16, sb=16, cis=64
    dev.db_ub_size = 16;
    dev.db_sb_size = 16;
    dev.db_cis_size = 64;
    get_desc_calls.clear();
    write_ub_db(ub_raw_cache(), dst1, 0x200000ull, 512);
    write_ub_db(ub_raw_cache(), dst2, 0x200000ull, 512);
    require(get_desc_calls.size() == 1 && std::memcmp(dst1, dst2, 16) == 0, "RADV ub=16 hits UbLargeRawCache");

    get_desc_calls.clear();
    const VkSampler samp = reinterpret_cast<VkSampler>(uintptr_t(30));
    const VkImageView view = reinterpret_cast<VkImageView>(uintptr_t(40));
    write_cis_db(cis_raw_cache(), dst1, samp, view, 1, 1);
    write_cis_db(cis_raw_cache(), dst2, samp, view, 1, 1);
    require(get_desc_calls.size() == 1 && std::memcmp(dst1, dst2, 64) == 0, "RADV cis=64 hits CisRawCache");

    // Generation bump invalidates CisRawCache
    write_cis_db(cis_raw_cache(), dst2, samp, view, 2, 1);
    require(get_desc_calls.size() == 2, "CisRawCache invalidates on destroy_gen bump");
}

static void test_fallback_ubo_delta_bind() {
    using namespace mkwvk;
    uint8_t ring[4096]{};
    RecordingRes r{ring, 0x80000000ull};
    cur = &r;
    DbLayout dbl{64, {0, 16}};
    Program p;
    p.layout = reinterpret_cast<VkPipelineLayout>(uintptr_t(0xabcd));
    p.fallback = true;
    const VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t(0x1111));

    DescWriter wr;
    wr.db_shadow.assign(64, 0x55);
    wr.db_layout = &dbl;
    wr.build_id = 1;
    wr.db_gen = 1;
    wr.db_dirty = true;

    bind_buf_calls.clear();
    set_off_calls.clear();
    db_alloc_calls = 0;

    require(bind_descriptors_db(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p, wr), "fallback compute initial bind");
    require(bind_descriptors_db(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p, wr), "fallback graphics initial bind");
    require(db_alloc_calls == 1, "initial compute+graphics shares 1 db_alloc");
    require(bind_buf_calls.size() == 1, "buffer bound once");
    require(set_off_calls.size() == 2 && set_off_calls[0].off == set_off_calls[1].off, "both stages bind initial offset");

    // Simulate UBO delta update: db_shadow changes, db_gen increments, build_id stays 1.
    wr.db_shadow[0] = 0x99;
    wr.db_gen++;
    wr.db_dirty = true;
    require(bind_descriptors_db(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p, wr), "fallback compute ubo delta bind");
    require(bind_descriptors_db(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p, wr), "fallback graphics ubo delta bind");
    require(db_alloc_calls == 2, "ubo delta allocates once for compute+graphics");
    require(set_off_calls.size() == 4, "graphics stage must rebind new offset after compute clears db_dirty");
    require(set_off_calls[2].bp == VK_PIPELINE_BIND_POINT_COMPUTE &&
            set_off_calls[3].bp == VK_PIPELINE_BIND_POINT_GRAPHICS &&
            set_off_calls[2].off == set_off_calls[3].off &&
            set_off_calls[3].off != set_off_calls[1].off,
            "graphics stage receives updated UBO descriptor offset");

    // Unchanged draw skips both binds.
    require(bind_descriptors_db(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p, wr), "unchanged compute skip");
    require(bind_descriptors_db(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p, wr), "unchanged graphics skip");
    require(db_alloc_calls == 2 && set_off_calls.size() == 4, "unchanged fallback draw skips redundant binds");
}

int main() {
    test_caps();
    test_l1_layout_evict_and_reuse();
    test_l3_null_texel_descriptors();
    test_raw_caches_nvidia_and_radv();
    test_fallback_ubo_delta_bind();
    std::printf("PASS: desc_buffer caps (L2), DbLayout eviction/reuse (L1), null texel usage (L3), raw caches, and fallback UBO delta bind\n");
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--source", type=Path, default=ROOT)
    p.add_argument("--headers", type=Path, required=True)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()

    main_cpp = (a.source / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    draw_cpp = (a.source / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    prog_cpp = (a.source / "gpu/vk/vk_progcache.cpp").read_text(encoding="utf-8")
    switches_def = (a.source / "gpu/vk/switches.def").read_text(encoding="utf-8")

    if "SW(RX_VK_DESC_BUFFER, attempt, bool," not in switches_def:
        raise SystemExit("switches.def: RX_VK_DESC_BUFFER must be opt-in (attempt, default off)")
    for fn in ("void program_cache_borrow_all(", "void program_cache_borrow("):
        body = block(prog_cpp, fn)
        evict_pos = body.find("db_layout_evict(p->layout);")
        destroy_pos = body.find("vkDestroyPipelineLayout(dev.device, p->layout, nullptr);")
        if evict_pos < 0 or destroy_pos < 0 or evict_pos > destroy_pos:
            raise SystemExit(f"vk_progcache.cpp {fn}: must call db_layout_evict(p->layout) before vkDestroyPipelineLayout")

    begin_rec = block(draw_cpp, "void draw_begin_recording(")
    zb_pos = begin_rec.find("if (!zero_buffer)")
    if zb_pos < 0:
        raise SystemExit("vk_draw.cpp draw_begin_recording: !zero_buffer block missing")
    zb_block = begin_rec[zb_pos:begin_rec.find("make_dummies();", zb_pos)]
    for flag in ("VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT", "VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT"):
        if flag not in zb_block:
            raise SystemExit(f"vk_draw.cpp zero_buffer creation missing {flag} (L3)")

    db_layouts_src = "\n".join([
        block(draw_cpp, "struct DbLayout {") + ";",
        "std::mutex db_layouts_mu;",
        "std::unordered_map<VkPipelineLayout, std::unique_ptr<DbLayout>> db_layouts;",
        "std::atomic<uint64_t> db_layout_epoch{0};",
        block(draw_cpp, "struct DbLayoutEntry {") + ";",
        block(draw_cpp, "struct DbLayoutCache {") + ";",
        "TLS_OBJECT(db_layout_cache, DbLayoutCache)",
        block(draw_cpp, "const DbLayout* db_layout_of("),
        block(draw_cpp, "void db_layout_evict("),
    ])
    caches_src = "\n".join([
        block(draw_cpp, "inline void copy_desc_small("),
        block(draw_cpp, "struct Ub8Entry {") + ";",
        block(draw_cpp, "struct UbRawCache {") + ";",
        "TLS_OBJECT(ub_raw_cache, UbRawCache)",
        block(draw_cpp, "struct BufDescEntry {") + ";",
        block(draw_cpp, "struct UbLargeRawCache {") + ";",
        "TLS_OBJECT(ub_large_raw_cache, UbLargeRawCache)",
        block(draw_cpp, "struct SbRawCache {") + ";",
        "TLS_OBJECT(sb_raw_cache, SbRawCache)",
        between(draw_cpp, "template <class Cache>\ninline void write_buf_db_cached(", "\nstruct DescWriter {"),
    ])
    null_db_src = "\n".join([
        "std::mutex null_db_mu;",
        "std::atomic<bool> null_db_ready{false};",
        "uint8_t null_ub_raw[64]{};",
        "uint8_t null_sb_raw[64]{};",
        "uint8_t null_si_raw[64]{};",
        "uint8_t null_utb_raw[64]{};",
        "uint8_t null_stb_raw[64]{};",
        block(draw_cpp, "void init_null_db_descriptors("),
    ])
    db_bound_src = "\n".join([
        block(draw_cpp, "struct DbBound {") + ";",
        "TLS_OBJECT(db_bound, std::array<DbBound, 2>)",
        "thread_local VkDeviceAddress db_addr_bound = 0;",
        block(draw_cpp, "bool bind_descriptors_db("),
    ])

    src = FIXTURE
    src = src.replace("/* DESC_BUFFER_SUPPORTED */", block(main_cpp, "static bool desc_buffer_supported("))
    src = src.replace("/* DB_LAYOUTS */", db_layouts_src)
    src = src.replace("/* ENSURE_LAYOUT */", block(draw_cpp, "void ensure_layout("))
    src = src.replace("/* NULL_DB */", null_db_src)
    src = src.replace("/* CACHES */", caches_src)
    src = src.replace("/* DESC_WRITER */", block(draw_cpp, "struct DescWriter {") + ";")
    src = src.replace("/* DB_BOUND */", db_bound_src)

    with tempfile.TemporaryDirectory(prefix="vk-desc-buffer-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture.exe"
        cpp.write_text(src, encoding="utf-8")
        subprocess.run(
            [a.cxx, "-std=c++20", "-include", ENV_ON_H, "-O1", "-pthread",
             "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
             "-I" + str(a.headers), str(cpp), "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True, timeout=20)


if __name__ == "__main__":
    main()
