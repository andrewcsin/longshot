"""RX_VK_TEX_TABLE_FAST (gpu/vk/tex_table_fast.h): 128 KB L2-resident MRU non-wiping texture + handle-table memo.

Compiles gpu/vk/tex_table_fast.h verbatim against Vulkan (or stub) headers and stub runtime types, and verifies:
- 512 sets x 4 ways x 64 B = 128 KB geometry and way-0 MRU swap promotion (plus way-0 preservation on eviction);
- Non-wiping reg_gen validation: unrelated slot registrations keep gen_tag and reuse unchanged slots, while
  re-registered slots miss via slot_ver, and slot 0 updates slot0_ver;
- Handle-table (is_table) RLE runs; what the caller bound after its depth-comparison guard is what a hit gives back,
  kept apart by is_depth (a guarded colour texture: the dummy and a one_level=false sampler), and depth texture pass-through;
- 3,000-op randomized A/B trace with HOS_AB flips against an oracle (covering direct + table descriptors);
- Source wiring checks in switches.def, vk_draw.cpp, and tests/test_hos_ab.py;
- 6 MUST_FAIL broken variants.

python -I -B tests/test_vk_tex_table_fast.py [--cxx clang++] [--headers <Vulkan-Headers/include>]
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

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
MUST_FAIL = (
    "no_mru_promote",
    "skip_reg_slot_ver",
    "wipe_on_reg_gen",
    "key_ignores_depth",
    "skip_destroy_sync",
    "skip_samp_sync",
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
#ifdef USE_REAL_VULKAN_HEADERS
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#else
using VkSampler = uint64_t;
using VkImageView = uint64_t;
using VkFormat = int;
constexpr uint64_t VK_NULL_HANDLE = 0;
constexpr VkFormat VK_FORMAT_UNDEFINED = 0;
constexpr VkFormat VK_FORMAT_R8G8B8A8_UNORM = 37;
constexpr VkFormat VK_FORMAT_D32_SFLOAT = 126;
constexpr uint32_t VK_IMAGE_ASPECT_DEPTH_BIT = 0x00000002;
constexpr uint32_t VK_IMAGE_ASPECT_STENCIL_BIT = 0x00000004;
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
struct VkDescriptorImageInfo {
    VkSampler sampler;
    VkImageView imageView;
    VkImageLayout imageLayout;
};
#endif
inline bool is_depth_format(VkFormat f) { return f == VK_FORMAT_D32_SFLOAT; }
"""

VK_SHADER_STUB = r"""#pragma once
#include <cstdint>
#include "vk_state.h"

namespace Shader {
struct TextureDescriptor {
    uint32_t handle_program = ~0U;
    uint32_t cbuf_index = 2;
    uint32_t cbuf_offset = 0;
    uint32_t size_shift = 2;
    bool has_secondary = false;
    bool shift_single_word = false;
    uint32_t secondary_cbuf_index = 2;
    uint32_t secondary_cbuf_offset = 0;
    uint32_t shift_left = 0;
    uint32_t secondary_shift_left = 0;
    bool is_depth = false;
    uint32_t count = 1;
};
} // namespace Shader

namespace mkwvk {
struct Stage {
    int nvn_stage = 0;
};
} // namespace mkwvk
"""

VK_TEXTURE_STUB = r"""#pragma once
#include <cstdint>
#include "vk_internal.h"
namespace mkwvk {
struct Texture {
    uint32_t id = 0;
    bool gpu_written = false;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t aspect = 0;
    uint32_t levels = 1;
    uint32_t touched_epoch = 0;
};
inline bool is_depth_texture(const Texture* t) {
    return t && (t->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
}
} // namespace mkwvk
"""

HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "vk_state.h"
#include "vk_internal.h"
#include "vk_shader.h"
#include "vk_texture.h"

namespace mkwvk {

struct PointerEntry { uint64_t addr, size; };
static PointerEntry g_ptrs[16]{};
const PointerEntry* pointer_table(const NvnState&, int) { return g_ptrs; }
constexpr uint32_t kPointerTable = 0x900;
constexpr uint32_t kPointerEntries = 8;
struct CsLayout {
    uint32_t ubo_at() const { return 0x80; }
    uint32_t ssbo_at() const { return 0x180; }
    uint32_t tex_at() const { return 0x280; }
    uint32_t img_at() const { return 0x680; }
    uint32_t end() const { return 0x780; }
};
CsLayout cs_layout(const NvnState&) { return {}; }

#include "real_bank.inc"

uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset) {
    if (index == 2) return driver_bank_word(s, 2, st.nvn_stage, offset);
    if (index >= 3) return (uint32_t)(s.ubo[st.nvn_stage][index - 3].addr & 0xFFFFFFFFu);
    return 0;
}
uint32_t stage_handle(const NvnState&, const Stage&, uint32_t, uint32_t) { return 0; }

#include "real_handle_of.inc"

} // namespace mkwvk

#include "tex_table_fast.h"

namespace mkwvk {

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL(%d): %s\n", __LINE__, #cond); g_fail++; } } while (0)

static inline VkImageView make_view(uint64_t val) { return (VkImageView)(uintptr_t)val; }
static inline VkSampler make_samp(uint64_t val) { return (VkSampler)(uintptr_t)val; }

static uint64_t g_reg_gen = 1;
static uint64_t g_destroy_gen = 1;
static uint64_t g_samp_gen = 1;
static uint32_t g_tex_epoch = 1;
static uint32_t g_slot_vers[256]{};
static Texture g_textures[256]{};
static int g_slot_tex_idx[256]{};
static int g_touch_evict_at = 0;
static int g_memo_touch_calls = 0;
static uint32_t g_gone_log[256]{};
static uint64_t g_tex_view_gen[256]{};

static void bump_destroy_gen(uint32_t gone_tex_id) {
    g_destroy_gen++;
    g_gone_log[g_destroy_gen & 255u] = gone_tex_id;
    if (gone_tex_id < 256u) g_tex_view_gen[gone_tex_id]++;
}

static bool fake_still_resolved(uint32_t id, uint64_t since, uint64_t now) {
    if (!id || now - since >= 128u) return false;
    for (uint64_t g = since + 1; g <= now; g++) {
        if (g_gone_log[g & 255u] == id) return false;
    }
    return true;
}

static uint32_t fake_slot_ver(int slot) {
    return (slot >= 0 && slot < 256) ? g_slot_vers[slot] : 1;
}

static VkSampler fake_sampler_for(int id, bool is_depth, bool one_level) {
    return make_samp(0xA0000000ull + (uint64_t)g_samp_gen * 10000ull + (uint64_t)(id & 0xFFF) * 4ull +
                     (is_depth ? 2ull : 0ull) + (one_level ? 1ull : 0ull));
}

static void touch_cb(tex_table_fast::State& st, tex_table_fast::Entry& e, uint32_t build_epoch, bool defer_ok) {
    (void)defer_ok;
    g_memo_touch_calls++;
    e.tex->touched_epoch = build_epoch;
    if (g_touch_evict_at > 0 && --g_touch_evict_at == 0) {
        bump_destroy_gen(e.tex_id);
        e.destroy_gen = g_destroy_gen;
        (void)st;
    }
    e.tex_epoch = build_epoch;
}

struct OracleOut {
    VkDescriptorImageInfo img;
    Texture* sampled;
    Texture* depth_tex;
    uint64_t fp_word;
    bool fp_dummy;
    bool nonzero_dummy;
    bool has_raw_view;
    VkImageView store_view;   // (what the caller stores: after its guard, as vk_draw.cpp stores it)
    Texture* store_tex;
    VkSampler store_samp;
    bool store_depth_img;
};

static OracleOut oracle_resolve(uint32_t handle, VkImageViewType vt, bool is_depth, VkImageView dummy_view) {
    OracleOut o{};
    const uint32_t slot = handle & 0xFFFFFu;
    o.fp_word = ((uint64_t)fake_slot_ver((int)slot) << 20) | slot;
    o.fp_dummy = (handle == 0);
    Texture* tex = nullptr;
    VkImageView raw_view = VK_NULL_HANDLE;
    if (handle != 0 && slot < 256 && g_slot_tex_idx[slot] > 0) {
        tex = &g_textures[g_slot_tex_idx[slot]];
        tex->touched_epoch = g_tex_epoch;
        raw_view = make_view(0xB0000000ull + (uint64_t)tex->id * 100ull + (uint64_t)vt * 10ull +
                             (tex->id < 256u ? g_tex_view_gen[tex->id] : 0ull));
    }
    // (the caller's guard_depth_comparison, its view format's support stood in for by a colour format: binds nothing)
    if (raw_view && tex && is_depth && !is_depth_format(tex->format)) {
        raw_view = VK_NULL_HANDLE;
        tex = nullptr;
    }
    const bool depth_img = raw_view && is_depth_texture(tex);
    o.sampled = (raw_view && tex && tex->gpu_written) ? tex : nullptr;
    o.depth_tex = depth_img ? tex : nullptr;
    o.nonzero_dummy = (!raw_view && handle != 0);
    o.has_raw_view = (raw_view != VK_NULL_HANDLE);
    const VkImageView view = raw_view ? raw_view : dummy_view;
    const VkSampler samp = fake_sampler_for((int)(handle >> 20), is_depth, tex && tex->levels <= 1);
    o.img = {samp, view, depth_img ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL};
    o.store_view = raw_view;
    o.store_tex = tex;
    o.store_samp = samp;
    o.store_depth_img = depth_img;
    return o;
}

static uint32_t xorshift(uint32_t& rng) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

// Simulate one descriptor resolve (both fast path with RLE and oracle path under HOS_AB toggle).
struct SimCounts {
    uint64_t memo_lookups = 0;
    uint64_t memo_hits = 0;
    uint64_t rle_hits = 0;
};

static void run_descriptor_array(tex_table_fast::State& memo, bool fast_on, const uint32_t* handles, uint32_t count,
                                 VkImageViewType vt, bool is_depth, bool defer_ok, bool is_table,
                                 VkImageView dummy_view, SimCounts& counts) {
    uint32_t prev_handle = 0;
    bool have_prev = false;
    tex_table_fast::HitResult prev_hr{};

    for (uint32_t k = 0; k < count; k++) {
        const uint32_t handle = handles[k];
        const OracleOut want = oracle_resolve(handle, vt, is_depth, dummy_view);
        if (!fast_on) continue;

        tex_table_fast::HitResult got{};
        if (is_table && have_prev && handle == prev_handle) {
            counts.rle_hits++;
            got = prev_hr;
        } else {
            counts.memo_lookups++;
            tex_table_fast::PeekResult pr = tex_table_fast::peek(
                memo, handle, vt, is_depth, defer_ok, g_destroy_gen, true, dummy_view, fake_slot_ver, fake_still_resolved);
            bool hit = tex_table_fast::lookup(
                memo, handle, vt, is_depth, defer_ok, g_tex_epoch, g_destroy_gen, true, dummy_view, got,
                fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb);
            CHECK(!pr.hit || hit);
            if (hit) {
                counts.memo_hits++;
            } else {
                CHECK(handle != 0);
                tex_table_fast::store(
                    memo, handle, vt, is_depth, defer_ok, want.store_samp, want.store_view, want.store_tex,
                    want.store_depth_img, g_destroy_gen, g_reg_gen,
                    fake_slot_ver((int)(handle & 0xFFFFFu)), g_tex_epoch);
                got.img = want.img;
                got.sampled_tex = want.sampled;
                got.depth_tex = want.depth_tex;
                got.fp_word = want.fp_word;
                got.fp_dummy = want.fp_dummy;
                got.nonzero_dummy = want.nonzero_dummy;
                got.has_raw_view = want.has_raw_view;
            }
            if (is_table) {
                prev_handle = handle;
                prev_hr = got;
                have_prev = true;
            }
        }
        CHECK(got.img.sampler == want.img.sampler);
        CHECK(got.img.imageView == want.img.imageView);
        CHECK(got.img.imageLayout == want.img.imageLayout);
        CHECK(got.sampled_tex == want.sampled);
        CHECK(got.depth_tex == want.depth_tex);
        CHECK(got.fp_word == want.fp_word);
        CHECK(got.fp_dummy == want.fp_dummy);
        CHECK(got.nonzero_dummy == want.nonzero_dummy);
        CHECK(got.has_raw_view == want.has_raw_view);
    }
}

} // namespace mkwvk

int main() {
    using namespace mkwvk;
    static_assert(sizeof(tex_table_fast::Entry) == 64);
    static_assert(tex_table_fast::kSets == 512 && tex_table_fast::kWays == 4);
    static_assert(sizeof(((tex_table_fast::State*)nullptr)->ways) == 128u * 1024u);

    auto memo = std::make_unique<tex_table_fast::State>();
    std::memset(memo.get(), 0, sizeof(*memo));

    // 0. Check c2_handle_of == real handle_of (single, secondary, and shift_single_word)
    NvnState ns_test{};
    for (int st = 0; st < kNvnStages; st++) {
        for (int i = 0; i < 128; i++) {
            ns_test.tex[st][i] = 0x100 + st * 300 + i;
            ns_test.samp[st][i] = 0x10 + ((st + i) & 15);
        }
        for (int i = 0; i < 32; i++) ns_test.img[st][i] = 0x200 + i;
    }
    Shader::TextureDescriptor d_single{~0U, 2, 0x20, 3, false, false, 2, 0, 0, 0, false, 4};
    Shader::TextureDescriptor d_sec{~0U, 2, 0x168, 3, true, false, 2, 0x568, 0, 20, true, 4};
    Shader::TextureDescriptor d_shift{~0U, 2, 0x168, 3, false, true, 2, 0, 4, 0, false, 4};
    for (int ns = 0; ns < kNvnStages; ns++) {
        Stage st{ns};
        CHECK(tex_table_fast::c2_can_read(ns, d_single));
        CHECK(tex_table_fast::c2_can_read(ns, d_sec));
        CHECK(tex_table_fast::c2_can_read(ns, d_shift));
        for (uint32_t k = 0; k < 4; k++) {
            CHECK(tex_table_fast::c2_handle_of(ns_test, ns, d_single, k) == handle_of(ns_test, st, d_single, k));
            CHECK(tex_table_fast::c2_handle_of(ns_test, ns, d_sec, k) == handle_of(ns_test, st, d_sec, k));
            CHECK(tex_table_fast::c2_handle_of(ns_test, ns, d_shift, k) == handle_of(ns_test, st, d_shift, k));
        }
    }

    for (int i = 0; i < 256; i++) {
        g_slot_vers[i] = 1;
        g_slot_tex_idx[i] = (i % 8 == 0) ? 0 : i; // multiples of 8 are unregistered/dummy
        g_textures[i].id = (uint32_t)i;
        g_textures[i].gpu_written = (i % 3 == 0);
        g_textures[i].format = (i % 5 == 0) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
        g_textures[i].aspect = (i % 5 == 0) ? (uint32_t)VK_IMAGE_ASPECT_DEPTH_BIT : 0u;
        g_textures[i].levels = (i % 2 == 0) ? 1 : 4;
    }

    const VkImageView kDummy2D = make_view(0xDEAD0001ull);
    const VkImageView kDummyCube = make_view(0xDEAD0003ull);
    tex_table_fast::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    const uint32_t init_gen_tag = memo->gen_tag;
    CHECK(init_gen_tag != 0);

    // 1. MRU swap-to-0 promotion & way-0 preservation on victim eviction
    std::vector<uint32_t> same_set;
    const uint32_t target_set = tex_table_fast::set_index((1u << 20) | 1u);
    for (uint32_t sid = 1; same_set.size() < 5 && sid < 4096; sid++) {
        const uint32_t h = (sid << 20) | (1u + (sid % 7u));
        if (tex_table_fast::set_index(h) == target_set) same_set.push_back(h);
    }
    CHECK(same_set.size() == 5);
    for (size_t i = 0; i < 4; i++) {
        OracleOut o = oracle_resolve(same_set[i], VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
        tex_table_fast::store(*memo, same_set[i], VK_IMAGE_VIEW_TYPE_2D, false, true, o.store_samp, o.store_view,
                              o.store_tex, o.store_depth_img, g_destroy_gen, g_reg_gen,
                              fake_slot_ver((int)(same_set[i] & 0xFFFFFu)), g_tex_epoch);
    }
    CHECK(memo->ways[target_set][0].handle == same_set[3]);
    // Lookup same_set[0] (which is in way > 0) -> must promote to way 0!
    tex_table_fast::HitResult hr_mru{};
    CHECK(tex_table_fast::lookup(*memo, same_set[0], VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch,
                                 g_destroy_gen, true, kDummy2D, hr_mru, fake_slot_ver, fake_still_resolved,
                                 fake_sampler_for, touch_cb));
    CHECK(memo->ways[target_set][0].handle == same_set[0]);
    // Insert 5th handle into same set -> way 0 (same_set[0], MRU) must NOT be evicted (moves to victim way)
    OracleOut o4 = oracle_resolve(same_set[4], VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    tex_table_fast::store(*memo, same_set[4], VK_IMAGE_VIEW_TYPE_2D, false, true, o4.store_samp, o4.store_view,
                          o4.store_tex, o4.store_depth_img, g_destroy_gen, g_reg_gen,
                          fake_slot_ver((int)(same_set[4] & 0xFFFFFu)), g_tex_epoch);
    CHECK(memo->ways[target_set][0].handle == same_set[4]);
    CHECK(tex_table_fast::lookup(*memo, same_set[0], VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch,
                                 g_destroy_gen, true, kDummy2D, hr_mru, fake_slot_ver, fake_still_resolved,
                                 fake_sampler_for, touch_cb));
    CHECK(memo->ways[target_set][0].handle == same_set[0]);

    // 2. Non-wiping reg_gen: unrelated slot registration keeps gen_tag & hits unchanged slots;
    //    re-registered slot misses via slot_ver; slot 0 updates slot0_ver.
    const uint32_t h_a = (1u << 20) | 3u;
    const uint32_t h_b = (1u << 20) | 5u; // depth texture (id 5)
    OracleOut oa = oracle_resolve(h_a, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    OracleOut ob = oracle_resolve(h_b, VK_IMAGE_VIEW_TYPE_2D, true, kDummy2D);
    tex_table_fast::store(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, oa.store_samp, oa.store_view,
                          oa.store_tex, oa.store_depth_img, g_destroy_gen, g_reg_gen,
                          g_slot_vers[3], g_tex_epoch);
    tex_table_fast::store(*memo, h_b, VK_IMAGE_VIEW_TYPE_2D, true, true, ob.store_samp, ob.store_view,
                          ob.store_tex, ob.store_depth_img, g_destroy_gen, g_reg_gen,
                          g_slot_vers[5], g_tex_epoch);

    // Register unrelated slot 7
    g_slot_vers[7]++;
    g_reg_gen++;
    tex_table_fast::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    CHECK(memo->gen_tag == init_gen_tag); // MUST NOT wipe gen_tag!
    tex_table_fast::HitResult hr{};
    CHECK(tex_table_fast::lookup(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.img.imageView == oa.img.imageView);
    CHECK(memo->ways[tex_table_fast::set_index(h_a)][0].reg_seen == g_reg_gen);

    // Re-register slot 3 -> h_a MUST miss, h_b MUST still hit!
    g_slot_vers[3]++;
    g_slot_tex_idx[3] = 11;
    g_reg_gen++;
    tex_table_fast::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    CHECK(memo->gen_tag == init_gen_tag);
    CHECK(!tex_table_fast::lookup(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                  true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(tex_table_fast::lookup(*memo, h_b, VK_IMAGE_VIEW_TYPE_2D, true, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.img.imageView == ob.img.imageView);

    // Slot 0 version update across reg_gen change
    CHECK(tex_table_fast::lookup(*memo, 0, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.fp_word == ((uint64_t)g_slot_vers[0] << 20));
    g_slot_vers[0]++;
    g_reg_gen++;
    tex_table_fast::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    CHECK(tex_table_fast::lookup(*memo, 0, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.fp_word == ((uint64_t)g_slot_vers[0] << 20));

    // 3. samp_gen bump invalidates entries and resets zero_sampler
    g_samp_gen++;
    tex_table_fast::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);
    CHECK(memo->gen_tag != init_gen_tag);
    CHECK(!tex_table_fast::lookup(*memo, h_b, VK_IMAGE_VIEW_TYPE_2D, true, true, g_tex_epoch, g_destroy_gen,
                                  true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(tex_table_fast::lookup(*memo, 0, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.img.sampler == fake_sampler_for(0, false, false));

    // 4. Exact stale destroy_gen check
    g_slot_tex_idx[3] = 3;
    oa = oracle_resolve(h_a, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    tex_table_fast::store(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, oa.store_samp, oa.store_view,
                          oa.store_tex, oa.store_depth_img, g_destroy_gen, g_reg_gen,
                          g_slot_vers[3], g_tex_epoch);
    bump_destroy_gen(99);
    CHECK(tex_table_fast::lookup(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    // 4b. Touch callback on new tex_epoch (including touch eviction)
    g_tex_epoch++;
    g_touch_evict_at = 1;
    const int prev_touch = g_memo_touch_calls;
    CHECK(tex_table_fast::lookup(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(g_memo_touch_calls == prev_touch + 1);
    CHECK(g_textures[3].touched_epoch == g_tex_epoch);

    bump_destroy_gen(3);
    CHECK(!tex_table_fast::lookup(*memo, h_a, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                  true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));

    // 5. Depth-comparison guard: the caller stores what it bound. Slot 6 -> g_textures[6]: colour texture
    //    (R8G8B8A8_UNORM), gpu_written=true, levels=1. Without is_depth it binds itself; with is_depth the caller's guard
    //    bound the dummy with a one_level=false sampler, and the two stay apart by the key's is_depth
    const uint32_t h_col1 = (3u << 20) | 6u;
    OracleOut o_plain = oracle_resolve(h_col1, VK_IMAGE_VIEW_TYPE_2D, false, kDummy2D);
    CHECK(o_plain.has_raw_view && o_plain.sampled == &g_textures[6]);
    tex_table_fast::store(*memo, h_col1, VK_IMAGE_VIEW_TYPE_2D, false, true, o_plain.store_samp, o_plain.store_view,
                          o_plain.store_tex, o_plain.store_depth_img, g_destroy_gen, g_reg_gen, g_slot_vers[6], g_tex_epoch);
    OracleOut o_guarded = oracle_resolve(h_col1, VK_IMAGE_VIEW_TYPE_2D, true, kDummy2D);
    CHECK(!o_guarded.has_raw_view && o_guarded.nonzero_dummy && o_guarded.sampled == nullptr);
    CHECK(o_guarded.img.sampler == fake_sampler_for(3, true, false));
    tex_table_fast::store(*memo, h_col1, VK_IMAGE_VIEW_TYPE_2D, true, true, o_guarded.store_samp, o_guarded.store_view,
                          o_guarded.store_tex, o_guarded.store_depth_img, g_destroy_gen, g_reg_gen, g_slot_vers[6],
                          g_tex_epoch);
    CHECK(tex_table_fast::lookup(*memo, h_col1, VK_IMAGE_VIEW_TYPE_2D, false, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.img.imageView == o_plain.store_view && hr.sampled_tex == &g_textures[6] && !hr.nonzero_dummy);
    CHECK(hr.img.sampler == fake_sampler_for(3, false, true));
    CHECK(tex_table_fast::lookup(*memo, h_col1, VK_IMAGE_VIEW_TYPE_2D, true, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.img.imageView == kDummy2D && hr.img.imageLayout == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(hr.img.sampler == o_guarded.img.sampler);
    CHECK(hr.sampled_tex == nullptr && hr.depth_tex == nullptr && hr.nonzero_dummy && !hr.has_raw_view);

    // Real depth texture (slot 5) with is_depth MUST pass through!
    ob = oracle_resolve(h_b, VK_IMAGE_VIEW_TYPE_2D, true, kDummy2D);
    tex_table_fast::store(*memo, h_b, VK_IMAGE_VIEW_TYPE_2D, true, true, ob.store_samp, ob.store_view,
                          ob.store_tex, ob.store_depth_img, g_destroy_gen, g_reg_gen,
                          g_slot_vers[5], g_tex_epoch);
    CHECK(tex_table_fast::lookup(*memo, h_b, VK_IMAGE_VIEW_TYPE_2D, true, true, g_tex_epoch, g_destroy_gen,
                                 true, kDummy2D, hr, fake_slot_ver, fake_still_resolved, fake_sampler_for, touch_cb));
    CHECK(hr.img.imageView == ob.img.imageView && hr.depth_tex == &g_textures[5] && !hr.nonzero_dummy && hr.has_raw_view);

    // 6. Handle-table RLE runs
    const uint32_t tbl[8] = {h_b, h_b, h_b, h_col1, h_col1, 0u, 0u, (2u << 20) | 15u};
    SimCounts rle_counts{};
    run_descriptor_array(*memo, true, tbl, 8, VK_IMAGE_VIEW_TYPE_2D, true, true, true, kDummy2D, rle_counts);
    CHECK(rle_counts.rle_hits == 4 && rle_counts.memo_lookups == 4);

    // 7. 3,000-op randomized A/B trace with HOS_AB flips across direct and table descriptors
    uint32_t rng = 0xC0FFEE77u;
    SimCounts ab_counts{};
    for (int step = 0; step < 3000; step++) {
        if (step % 140 == 0) g_tex_epoch++;
        if (step % 37 == 0) {
            int sl = (int)(xorshift(rng) % 200u);
            g_slot_vers[sl]++;
            if (sl > 0) g_slot_tex_idx[sl] = (sl + step) % 240;
            g_reg_gen++;
        }
        if (step % 310 == 0) bump_destroy_gen((uint32_t)(1u + (xorshift(rng) % 240u)));
        if (step % 610 == 0) g_samp_gen++;
        if (step % 80 == 0) {
            int ti = 1 + (int)(xorshift(rng) % 240u);
            g_textures[ti].gpu_written = !g_textures[ti].gpu_written;
        }
        tex_table_fast::sync_generations(*memo, g_reg_gen, g_samp_gen, fake_slot_ver);

        const bool is_table = (xorshift(rng) % 3 == 0);
        const uint32_t count = is_table ? (2u + (xorshift(rng) % 10u)) : 1u;
        uint32_t handles[12]{};
        for (uint32_t k = 0; k < count; k++) {
            if (is_table && k > 0 && (xorshift(rng) % 2 == 0)) {
                handles[k] = handles[k - 1]; // RLE run
            } else {
                const uint32_t slot = (xorshift(rng) % 10 == 0) ? 0u : (1u + (xorshift(rng) % 180u));
                const uint32_t sid = slot ? (xorshift(rng) % 8u) : 0u;
                handles[k] = slot ? ((sid << 20) | slot) : 0u;
            }
        }
        const VkImageViewType vt = (xorshift(rng) % 3 == 0) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
        const bool is_depth = (xorshift(rng) % 4 == 0);
        const bool defer_ok = (xorshift(rng) % 5 != 0);
        const VkImageView dummy = (vt == VK_IMAGE_VIEW_TYPE_2D) ? kDummy2D : kDummyCube;
        const bool fast_on = ((step / 25) % 2) == 0; // HOS_AB flip between recordings
        run_descriptor_array(*memo, fast_on, handles, count, vt, is_depth, defer_ok, is_table, dummy, ab_counts);
    }
    CHECK(ab_counts.memo_hits > 0 && ab_counts.rle_hits > 0);

    if (g_fail) {
        std::printf("FAILED: %d checks\n", g_fail);
        return 1;
    }
    std::printf("OK: 128KB MRU swap-to-0, non-wiping reg_gen, RLE, depth-compare guard, 3000-op A/B trace (%llu hits, %llu rle)\n",
                (unsigned long long)ab_counts.memo_hits, (unsigned long long)ab_counts.rle_hits);
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def mutate_header(src_text, variant):
    if variant is None:
        return src_text
    if variant == "no_mru_promote":
        old = "            if (w > 0) {"
        assert src_text.count(old) == 1
        return src_text.replace(old, "            if (false && w > 0) {", 1)
    if variant == "skip_reg_slot_ver":
        old = "if (e.slot_ver != slot_ver_fn((int)(handle & 0xFFFFFu))) {"
        assert src_text.count(old) == 1
        return src_text.replace(old, "if (((void)slot_ver_fn, false)) {", 1)
    if variant == "wipe_on_reg_gen":
        old = "if (st.gen_tag == 0 || st.samp_gen != samp_gen) [[unlikely]] {"
        assert src_text.count(old) == 1
        return src_text.replace(old, "if (st.gen_tag == 0 || st.samp_gen != samp_gen || st.reg_gen != reg_gen) [[unlikely]] {", 1)
    if variant == "key_ignores_depth":
        old = "(is_depth ? 8u : 0u)"
        assert src_text.count(old) == 1
        return src_text.replace(old, "(is_depth ? 0u : 0u)", 1)
    if variant == "skip_destroy_sync":
        old = "if (e.destroy_gen != cur_destroy_gen) [[unlikely]] {"
        assert src_text.count(old) == 1
        return src_text.replace(old, "if (((void)cur_destroy_gen, (void)exact_stale, (void)still_resolved_fn, false)) [[unlikely]] {", 1)
    if variant == "skip_samp_sync":
        old = "st.samp_gen != samp_gen"
        assert src_text.count(old) == 1
        return src_text.replace(old, "((void)samp_gen, false)", 1)
    raise ValueError("unknown variant: " + variant)


def source_checks(src):
    sw = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_TEX_TABLE_FAST," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_TEX_TABLE_FAST, ...)")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "tex_table_fast.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "tex_table_fast.h"')
    if "tex_table_fast_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fail("draw_begin_recording does not call tex_table_fast_begin_recording()")
    tdm_hdr = (src / "gpu/vk/tex_desc_memo.h").read_text(encoding="utf-8")
    if "struct SsboState {" not in tdm_hdr:
        fail("gpu/vk/tex_desc_memo.h does not define separate SsboState")
    tdm_begin = block(draw, "void tex_desc_memo_begin_recording() {")
    if "tex_desc_memo_tls(" in tdm_begin or "tex_desc_ssbo_tls(" not in tdm_begin:
        fail("tex_desc_memo_begin_recording must allocate tex_desc_ssbo_tls, not legacy tex_desc_memo_tls")
    ttf_begin = block(draw, "void tex_table_fast_begin_recording() {")
    if 'host->ab_value("RX_VK_TEX_TABLE_FAST"' not in ttf_begin or "tex_desc_memo_tls(" in ttf_begin:
        fail("tex_table_fast_begin_recording must query RX_VK_TEX_TABLE_FAST and not allocate tex_desc_memo_tls")
    bd = block(draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    for needle in (
        "tex_table_fast::sync_generations(",
        "tex_table_fast::lookup(",
        "tex_table_fast::store(",
        "tex_table_fast::peek(",
        "have_prev && handle == prev_handle",
        "guard_depth_comparison(raw_view, tex, last_view_format, d.is_depth, is_table, p.key, k);",
        "tex_table_checks++",
        "!log_img_wanted(p.key)",
        "tex_desc_memo::SsboState* sm_st = sm_mode != 0 ? &tex_desc_ssbo_tls() : nullptr;",
        "if (tm_mode != 0 && tf_mode == 0)",
    ):
        if needle not in bd:
            fail("build_descriptors is missing required wiring: " + needle)
    ab_test = (src / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_TEX_TABLE_FAST": "gpu/vk/vk_draw.cpp"' not in ab_test:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_TEX_TABLE_FAST"')


def build_and_run(cxx, headers, src, tmp, variant=None):
    vdir = tmp / (variant or "good")
    vdir.mkdir(parents=True, exist_ok=True)
    bank = (src / "gpu/vk/vk_bank.cpp").read_text(encoding="utf-8")
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    (vdir / "real_bank.inc").write_text(
        block(bank, "uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset)") + "\n",
        encoding="utf-8",
    )
    (vdir / "real_handle_of.inc").write_text(
        block(draw, "template <class D>\nuint32_t handle_of(const NvnState& s, const Stage& st, const D& d, uint32_t k)") + "\n",
        encoding="utf-8",
    )
    (vdir / "vk_state.h").write_text(VK_STATE_STUB, encoding="utf-8")
    (vdir / "vk_internal.h").write_text(VK_INTERNAL_STUB, encoding="utf-8")
    (vdir / "vk_shader.h").write_text(VK_SHADER_STUB, encoding="utf-8")
    (vdir / "vk_texture.h").write_text(VK_TEXTURE_STUB, encoding="utf-8")
    hdr_text = (src / "gpu/vk/tex_table_fast.h").read_text(encoding="utf-8")
    (vdir / "tex_table_fast.h").write_text(mutate_header(hdr_text, variant), encoding="utf-8")
    cpp = vdir / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8")
    exe = vdir / ("tex_table_fast_test.exe" if os.name == "nt" else "tex_table_fast_test")
    extra = []
    if headers:
        extra = ["-DUSE_REAL_VULKAN_HEADERS", "-isystem", str(headers)]
    quiet = ["-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-but-set-variable"] if variant else []
    cmd = [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
           *extra, *quiet, "-I" + str(vdir), str(cpp), "-o", str(exe)]
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("compile failed for " + (variant or "good"))
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, creationflags=flags)
    return r.returncode, (r.stdout + r.stderr).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    parser.add_argument("--headers", type=Path, default=None, help="Vulkan-Headers include directory")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    src = args.source
    if not (src / "gpu/vk/tex_table_fast.h").exists():
        fail("gpu/vk/tex_table_fast.h is missing")
    source_checks(src)
    with tempfile.TemporaryDirectory(prefix="longshot-tex-table-fast-") as folder:
        tmp = Path(folder)
        rc, out = build_and_run(cxx, args.headers, src, tmp, None)
        print(out)
        if rc != 0:
            fail("tex_table_fast verification failed")
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, args.headers, src, tmp, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))
    print("PASS: gpu/vk/tex_table_fast.h passed 128KB MRU, non-wiping reg_gen, RLE, depth-compare guard, "
          "3000-op A/B trace, source wiring, and %d MUST_FAIL variants" % len(MUST_FAIL))


if __name__ == "__main__":
    main()
