"""RX_VK_PUSH_DESC_FAST (gpu/vk/push_desc_fast.h, gpu/vk/vk_recorder.h, gpu/vk/vk_draw.cpp): no GPU or game data.

Tests:
1. PushedFast full / delta / >64-write / ub_every / -1 word-count-mismatch / reset parity against real draw_key.h
   words_append + words_same_store oracle over targeted cases and a 3,000-op randomized A/B trace.
2. Compact POD vkCmdPushDescriptorSetKHR ring encoding in real vk_recorder.h (THREAD mode): round-trip with caller memory
   poisoning, ring wrap-around, n==0, over-cap fallback (n>64, total_descs>256, pNext!=null, unknown type, non-null
   dstSet), and live g_push_desc_fast toggling (HOS_AB-style flip).
3. Source wiring checks (switches.def, vk_draw.cpp, vk_recorder.h, test_hos_ab.py).
4. 4 MUST_FAIL broken variants catching real bugs in push_desc_fast.h and vk_recorder.h.

python -X utf8 -I tests/test_vk_push_desc_fast.py --cxx clang++ --headers <Vulkan-Headers/include>
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_recorder_sync as recsync  # noqa: E402
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

MUST_FAIL = (
    "ignore_image_view",
    "ignore_buffer_offset",
    "ignore_header_binding",
    "pod_ring_bad_img_copy",
)

NVN_STUB = r"""#pragma once
#include <cstdint>
enum {
    NVN_BLEND_FUNC_ZERO = 1, NVN_BLEND_FUNC_ONE = 2, NVN_BLEND_FUNC_SRC_COLOR = 3,
    NVN_BLEND_FUNC_ONE_MINUS_SRC_COLOR = 4, NVN_BLEND_FUNC_SRC_ALPHA = 5,
    NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA = 6, NVN_BLEND_FUNC_DST_ALPHA = 7,
    NVN_BLEND_FUNC_ONE_MINUS_DST_ALPHA = 8, NVN_BLEND_FUNC_DST_COLOR = 9,
    NVN_BLEND_FUNC_ONE_MINUS_DST_COLOR = 10, NVN_BLEND_FUNC_SRC_ALPHA_SATURATE = 11,
    NVN_BLEND_FUNC_CONSTANT_COLOR = 12, NVN_BLEND_FUNC_CONSTANT_ALPHA = 13,
    NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_COLOR = 14, NVN_BLEND_FUNC_ONE_MINUS_CONSTANT_ALPHA = 15,
    NVN_BLEND_FUNC_SRC1_COLOR = 16, NVN_BLEND_FUNC_SRC1_ALPHA = 17,
    NVN_BLEND_FUNC_ONE_MINUS_SRC1_COLOR = 18, NVN_BLEND_FUNC_ONE_MINUS_SRC1_ALPHA = 19,
};
enum { NVN_BLEND_EQUATION_ADD = 1, NVN_BLEND_EQUATION_SUB = 2, NVN_BLEND_EQUATION_REVERSE_SUB = 3, NVN_BLEND_EQUATION_MIN = 4, NVN_BLEND_EQUATION_MAX = 5 };
enum {
    NVN_DRAW_PRIMITIVE_POINTS = 0, NVN_DRAW_PRIMITIVE_LINES = 1, NVN_DRAW_PRIMITIVE_LINE_STRIP = 3,
    NVN_DRAW_PRIMITIVE_TRIANGLES = 4, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP = 5, NVN_DRAW_PRIMITIVE_TRIANGLE_FAN = 6,
    NVN_DRAW_PRIMITIVE_QUADS = 7, NVN_DRAW_PRIMITIVE_POLYGON = 9, NVN_DRAW_PRIMITIVE_LINES_ADJACENCY = 10,
    NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY = 11, NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY = 12,
    NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY = 13, NVN_DRAW_PRIMITIVE_PATCHES = 14,
};
enum {
    NVN_FORMAT_RGB10A2 = 0x37, NVN_FORMAT_RGB10A2UI = 0x38, NVN_FORMAT_RGB10A2SN = 0x39,
    NVN_FORMAT_RGB10A2I = 0x3a, NVN_FORMAT_RGB10A2_UI2F = 0x69, NVN_FORMAT_RGB10A2_I2F = 0x6a,
    NVN_FORMAT_R11G11B10F = 0x42, NVN_FORMAT_BGRA8 = 0x45, NVN_FORMAT_BGRX8 = 0x46, NVN_FORMAT_RGBX8 = 0x47,
};
"""

HARNESS = r"""#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "vk_work.h"
#include "draw_key.h"
#include "push_desc_fast.h"

namespace mkwvk {
thread_local uint64_t work_epoch = 0;
thread_local bool other_work_since_barrier = true;
bool gprof_glue_on() { return false; }
GprofGlue::GprofGlue(VkCommandBuffer c, const char* l) : cmd(c), label(l) {}
GprofGlue::~GprofGlue() {}
const char* const call_kind_names[kCallKinds] = {};
std::atomic<uint64_t> call_counts[kCallKinds];
bool call_count_on() { return false; }
void logf(const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    std::printf("LOG: %s\n", b);
}
} // namespace mkwvk

static int g_fail = 0;
#define CHECK(x) do { if (!(x)) { if (g_fail++ < 25) std::printf("FAIL:%d %s\n", __LINE__, #x); } } while (0)

template <class H>
static H Hnd(uint64_t v) {
    return (H)v;
}

// ---- Fake ::vkx::vkCmdPushDescriptorSetKHR log ----
struct LoggedPush {
    VkCommandBuffer cb;
    VkPipelineBindPoint bp;
    VkPipelineLayout layout;
    uint32_t set;
    uint32_t n;
    std::vector<uint64_t> words;
};
static std::mutex g_push_mu;
static std::vector<LoggedPush> g_push_log;

static void VKAPI_CALL fake_vkCmdPushDescriptorSetKHR(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout,
                                                      uint32_t set, uint32_t n, const VkWriteDescriptorSet* w) {
    LoggedPush rec{cb, bp, layout, set, n, {}};
    for (uint32_t i = 0; i < n; i++) {
        rec.words.push_back((uint64_t)w[i].sType);
        rec.words.push_back((uint64_t)(w[i].pNext != nullptr));
        rec.words.push_back((uint64_t)w[i].dstSet);
        rec.words.push_back(w[i].dstBinding);
        rec.words.push_back(w[i].dstArrayElement);
        rec.words.push_back(w[i].descriptorCount);
        rec.words.push_back((uint64_t)w[i].descriptorType);
        const int k = mkwvk::rec::write_kind(w[i].descriptorType);
        if (k == 1 && w[i].pImageInfo) {
            for (uint32_t j = 0; j < w[i].descriptorCount; j++) {
                rec.words.push_back((uint64_t)w[i].pImageInfo[j].sampler);
                rec.words.push_back((uint64_t)w[i].pImageInfo[j].imageView);
                rec.words.push_back((uint64_t)w[i].pImageInfo[j].imageLayout);
            }
        } else if (k == 2 && w[i].pBufferInfo) {
            for (uint32_t j = 0; j < w[i].descriptorCount; j++) {
                rec.words.push_back((uint64_t)w[i].pBufferInfo[j].buffer);
                rec.words.push_back(w[i].pBufferInfo[j].offset);
                rec.words.push_back(w[i].pBufferInfo[j].range);
            }
        } else if (k == 3 && w[i].pTexelBufferView) {
            for (uint32_t j = 0; j < w[i].descriptorCount; j++) {
                rec.words.push_back((uint64_t)w[i].pTexelBufferView[j]);
            }
        }
    }
    std::lock_guard lk(g_push_mu);
    g_push_log.push_back(std::move(rec));
}

namespace vkx {
#define VKX_NULL(f) PFN_##f f = nullptr;
VKX_GLOBAL(VKX_NULL)
VKX_INSTANCE(VKX_NULL)
VKX_DEVICE(VKX_NULL)
VKX_DEVICE2(VKX_NULL)
VKX_DEVICE3(VKX_NULL)
#undef VKX_NULL
} // namespace vkx

struct LegacyPushed {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    size_t n = 0;
    std::vector<uint64_t> words;
    std::vector<uint32_t> at;
};

struct WriteSet {
    std::vector<VkWriteDescriptorSet> writes;
    std::vector<VkDescriptorBufferInfo> bufs;
    std::vector<VkDescriptorImageInfo> imgs;
    std::vector<VkBufferView> views;
    void fixup(const std::vector<uint32_t>& offsets, const std::vector<uint8_t>& kinds) {
        for (size_t i = 0; i < writes.size(); i++) {
            writes[i].pBufferInfo = nullptr;
            writes[i].pImageInfo = nullptr;
            writes[i].pTexelBufferView = nullptr;
            if (kinds[i] == 1) writes[i].pBufferInfo = bufs.data() + offsets[i];
            else if (kinds[i] == 2) writes[i].pImageInfo = imgs.data() + offsets[i];
            else if (kinds[i] == 3) writes[i].pTexelBufferView = views.data() + offsets[i];
        }
    }
};

static uint32_t xorshift(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static WriteSet make_writes(uint32_t& rng, uint32_t n_writes, uint32_t max_arr, bool mutate_layout_only = false) {
    WriteSet ws;
    std::vector<uint32_t> offs(n_writes);
    std::vector<uint8_t> kinds(n_writes);
    ws.bufs.reserve(n_writes * max_arr);
    ws.imgs.reserve(n_writes * max_arr);
    ws.views.reserve(n_writes * max_arr);
    for (uint32_t i = 0; i < n_writes; i++) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstBinding = i;
        w.dstArrayElement = (i % 5 == 0) ? 1 : 0;
        const uint32_t cnt = (i % 7 == 6) ? 0 : (1 + (xorshift(rng) % max_arr));
        w.descriptorCount = cnt;
        const uint32_t kind_pick = i % 5;
        if (kind_pick == 0) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            kinds[i] = 1;
            offs[i] = (uint32_t)ws.bufs.size();
            for (uint32_t k = 0; k < cnt; k++) {
                ws.bufs.push_back({Hnd<VkBuffer>(0x1000 + (xorshift(rng) % 8)), (xorshift(rng) % 4) * 256ull, 256ull + (xorshift(rng) % 3) * 64ull});
            }
        } else if (kind_pick == 1) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            kinds[i] = 1;
            offs[i] = (uint32_t)ws.bufs.size();
            for (uint32_t k = 0; k < cnt; k++) {
                ws.bufs.push_back({Hnd<VkBuffer>(0x2000 + (xorshift(rng) % 6)), (xorshift(rng) % 4) * 16ull, 4096ull});
            }
        } else if (kind_pick == 2) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            kinds[i] = 2;
            offs[i] = (uint32_t)ws.imgs.size();
            for (uint32_t k = 0; k < cnt; k++) {
                const VkImageLayout lay = mutate_layout_only ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
                ws.imgs.push_back({Hnd<VkSampler>(0x3000 + (xorshift(rng) % 6)), Hnd<VkImageView>(0x4000 + (xorshift(rng) % 10)), lay});
            }
        } else if (kind_pick == 3) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            kinds[i] = 2;
            offs[i] = (uint32_t)ws.imgs.size();
            for (uint32_t k = 0; k < cnt; k++) {
                ws.imgs.push_back({VK_NULL_HANDLE, Hnd<VkImageView>(0x5000 + (xorshift(rng) % 6)), VK_IMAGE_LAYOUT_GENERAL});
            }
        } else {
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            kinds[i] = 3;
            offs[i] = (uint32_t)ws.views.size();
            for (uint32_t k = 0; k < cnt; k++) {
                ws.views.push_back(Hnd<VkBufferView>(0x6000 + (xorshift(rng) % 8)));
            }
        }
        ws.writes.push_back(w);
    }
    ws.fixup(offs, kinds);
    return ws;
}

static bool same_write_vec(const std::vector<VkWriteDescriptorSet>& a, const std::vector<VkWriteDescriptorSet>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i].dstBinding != b[i].dstBinding || a[i].dstArrayElement != b[i].dstArrayElement ||
            a[i].descriptorCount != b[i].descriptorCount || a[i].descriptorType != b[i].descriptorType ||
            a[i].pBufferInfo != b[i].pBufferInfo || a[i].pImageInfo != b[i].pImageInfo ||
            a[i].pTexelBufferView != b[i].pTexelBufferView)
            return false;
    }
    return true;
}

static void test_pushed_fast() {
    using namespace mkwvk;
    using namespace mkwvk::push_desc_fast;
    uint32_t rng = 0x12345678u;
    LegacyPushed leg;
    PushedFast fast;

    // 1. Targeted -1 word-count mismatch test (must leave fast untouched)
    {
        WriteSet a = make_writes(rng, 4, 2);
        VkCommandBuffer cb = Hnd<VkCommandBuffer>(0xA00);
        VkPipelineLayout lay = Hnd<VkPipelineLayout>(0xB00);
        leg.cmd = cb, leg.layout = lay, leg.n = a.writes.size();
        leg.words.clear(), leg.at.clear();
        for (const auto& w : a.writes) leg.at.push_back((uint32_t)leg.words.size()), words_append(w, leg.words);
        fast.store_full(cb, lay, a.writes.data(), a.writes.size());
        CHECK(fast.words_match_legacy(leg.words, leg.at, leg.n));

        std::vector<uint64_t> words_before = fast.words;
        WriteSet b = make_writes(rng, 4, 2);
        b.writes[2].descriptorCount += 1;
        b.imgs.resize(b.imgs.size() + 2);
        const int lr = words_same_store(b.writes[2], leg.words.data() + leg.at[2],
                                        leg.words.data() + (3 < leg.at.size() ? leg.at[3] : leg.words.size()));
        const int fr = fast.compare_and_store_write(2, b.writes[2]);
        CHECK(lr == -1 && fr == -1);
        CHECK(fast.words == words_before);
    }

    // 2. Targeted imageLayout ignored in PushedFast (matches words_same_store)
    {
        WriteSet a = make_writes(rng, 5, 2, false);
        VkCommandBuffer cb = Hnd<VkCommandBuffer>(0xA01);
        VkPipelineLayout lay = Hnd<VkPipelineLayout>(0xB01);
        leg.cmd = cb, leg.layout = lay, leg.n = a.writes.size();
        leg.words.clear(), leg.at.clear();
        for (const auto& w : a.writes) leg.at.push_back((uint32_t)leg.words.size()), words_append(w, leg.words);
        fast.store_full(cb, lay, a.writes.data(), a.writes.size());
        // Flip imageLayout on index 2 (COMBINED_IMAGE_SAMPLER) without changing sampler or view
        for (auto& im : a.imgs) im.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        const uint64_t* end = leg.words.data() + (3 < leg.at.size() ? leg.at[3] : leg.words.size());
        const int lr = words_same_store(a.writes[2], leg.words.data() + leg.at[2], end);
        const int fr = fast.compare_and_store_write(2, a.writes[2]);
        CHECK(lr == 1 && fr == 1);

        // Changing dstBinding or descriptorType (same word_count) MUST return 0 (changed), not 1
        a.writes[0].dstBinding += 10;
        const uint64_t* end0 = leg.words.data() + (1 < leg.at.size() ? leg.at[1] : leg.words.size());
        const int lr0 = words_same_store(a.writes[0], leg.words.data() + leg.at[0], end0);
        const int fr0 = fast.compare_and_store_write(0, a.writes[0]);
        CHECK(lr0 == 0 && fr0 == 0);
        CHECK(fast.words_match_legacy(leg.words, leg.at, leg.n));
    }

    // 3. >64 writes heap fallback + 3,000-op randomized A/B trace with ub_every & ubo_delta
    leg = LegacyPushed{};
    fast = PushedFast{};
    for (int step = 0; step < 3000; step++) {
        const VkCommandBuffer cb = Hnd<VkCommandBuffer>(0x100 + ((step / 120) % 2));
        const VkPipelineLayout lay = Hnd<VkPipelineLayout>(0x200 + ((step / 15) % 4));
        const uint32_t nw = (step % 40 == 0) ? 72u : (uint32_t)(1 + ((step / 15) % 12));
        WriteSet ws = make_writes(rng, nw, 3, (step & 1) != 0);
        const bool ub_every = ((step / 30) % 2) == 1;
        const bool ubo_delta = (step % 3) == 1;
        const bool disturb = (step % 97) == 0;
        if (disturb) {
            leg.cmd = VK_NULL_HANDLE;
            fast.invalidate();
        }

        const bool leg_full = (leg.cmd != cb || leg.layout != lay || leg.n != ws.writes.size());
        const bool fast_full = (fast.cmd != cb || fast.layout != lay || fast.n_writes != ws.writes.size());
        CHECK(leg_full == fast_full);

        if (leg_full) {
            leg.cmd = cb, leg.layout = lay, leg.n = ws.writes.size();
            leg.words.clear(), leg.at.clear();
            for (const auto& w : ws.writes) leg.at.push_back((uint32_t)leg.words.size()), words_append(w, leg.words);
            fast.store_full(cb, lay, ws.writes.data(), ws.writes.size());
            CHECK(fast.words_match_legacy(leg.words, leg.at, leg.n));
            continue;
        }

        std::vector<VkWriteDescriptorSet> l_chg, f_chg;
        if (ubo_delta) {
            std::vector<uint32_t> dirty;
            for (uint32_t i = 0; i < nw; i++)
                if (ws.writes[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && (xorshift(rng) % 2 == 0))
                    dirty.push_back(i);
            for (uint32_t wi : dirty) {
                const uint64_t* end = leg.words.data() + (wi + 1 < leg.at.size() ? leg.at[wi + 1] : leg.words.size());
                const int ls = words_same_store(ws.writes[wi], leg.words.data() + leg.at[wi], end);
                const int fs = fast.compare_and_store_write(wi, ws.writes[wi]);
                CHECK(ls == fs);
                if (!ls) l_chg.push_back(ws.writes[wi]);
                if (!fs) f_chg.push_back(ws.writes[wi]);
            }
            if (ub_every && !l_chg.empty()) {
                l_chg.clear(), f_chg.clear();
                for (size_t i = 0; i < nw; i++) {
                    if (ws.writes[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) continue;
                    const uint64_t* end = leg.words.data() + (i + 1 < leg.at.size() ? leg.at[i + 1] : leg.words.size());
                    const int ls = words_same_store(ws.writes[i], leg.words.data() + leg.at[i], end);
                    const int fs = fast.compare_and_store_write(i, ws.writes[i]);
                    CHECK(ls == fs);
                    l_chg.push_back(ws.writes[i]);
                    f_chg.push_back(ws.writes[i]);
                }
            }
        } else {
            for (size_t i = 0; i < nw; i++) {
                const uint64_t* end = leg.words.data() + (i + 1 < leg.at.size() ? leg.at[i + 1] : leg.words.size());
                const int ls = words_same_store(ws.writes[i], leg.words.data() + leg.at[i], end);
                const int fs = fast.compare_and_store_write(i, ws.writes[i]);
                CHECK(ls == fs);
                if (!ls || (ub_every && ws.writes[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)) l_chg.push_back(ws.writes[i]);
                if (!fs || (ub_every && ws.writes[i].descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)) f_chg.push_back(ws.writes[i]);
            }
        }
        CHECK(same_write_vec(l_chg, f_chg));
        CHECK(fast.words_match_legacy(leg.words, leg.at, leg.n));
    }
}

static void poison_ws(WriteSet& ws) {
    if (!ws.writes.empty()) std::memset(ws.writes.data(), 0xCD, ws.writes.size() * sizeof(VkWriteDescriptorSet));
    if (!ws.bufs.empty()) std::memset(ws.bufs.data(), 0xCD, ws.bufs.size() * sizeof(VkDescriptorBufferInfo));
    if (!ws.imgs.empty()) std::memset(ws.imgs.data(), 0xCD, ws.imgs.size() * sizeof(VkDescriptorImageInfo));
    if (!ws.views.empty()) std::memset(ws.views.data(), 0xCD, ws.views.size() * sizeof(VkBufferView));
}

static void test_pod_ring() {
    using namespace mkwvk;
    vkx::vkCmdPushDescriptorSetKHR = fake_vkCmdPushDescriptorSetKHR;
    rec::g_stats_log = false;
    rec::g_ring_bytes = 16u << 10;   // small 16 KB ring to exercise wrap-around and backpressure
    rec::g_poison.store(true, std::memory_order_relaxed);
    rec::set_mode(rec::OFF);

    std::vector<LoggedPush> direct_log;
    auto run_sequence = [&](bool thread_mode) {
        g_push_log.clear();
        static rec::DrainingMutex mu;
        uint32_t rng = 0xDEADBEEFu;
        std::unique_lock<rec::DrainingMutex> lk(mu, std::defer_lock);
        if (thread_mode) lk.lock();
        const VkCommandBuffer cb = Hnd<VkCommandBuffer>(0x100);
        const VkPipelineLayout lay = Hnd<VkPipelineLayout>(0x300);

        for (int step = 0; step < 300; step++) {
            if (thread_mode) {
                // Simulate HOS_AB flipping g_push_desc_fast between recordings/batches
                rec::g_push_desc_fast.store((step / 25) % 2 == 0, std::memory_order_relaxed);
            }
            if (step % 50 == 1) {
                // n == 0
                vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay, 0, 0, nullptr);
            } else if (step % 50 == 2) {
                // n > 64 (over-cap fallback -> Enc)
                WriteSet ws = make_writes(rng, 70, 1);
                vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay, 0, (uint32_t)ws.writes.size(), ws.writes.data());
                if (thread_mode) poison_ws(ws);
            } else if (step % 50 == 3) {
                // total_descs > 256 (over-cap fallback -> Enc)
                WriteSet ws = make_writes(rng, 4, 70);
                vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay, 0, (uint32_t)ws.writes.size(), ws.writes.data());
                if (thread_mode) poison_ws(ws);
            } else if (step % 50 == 4) {
                // pNext != nullptr (fallback)
                int next_dummy = 42;
                VkDescriptorBufferInfo bi{Hnd<VkBuffer>(0xB1), 0, 64};
                VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &next_dummy, VK_NULL_HANDLE, 0, 0, 1,
                                       VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi, nullptr};
                vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, lay, 0, 1, &w);
                if (thread_mode) std::memset(&w, 0xCD, sizeof w), std::memset(&bi, 0xCD, sizeof bi);
            } else if (step % 50 == 5) {
                // Non-null dstSet (over-cap guard -> Enc)
                VkDescriptorImageInfo im{Hnd<VkSampler>(0x55), Hnd<VkImageView>(0x66), VK_IMAGE_LAYOUT_GENERAL};
                VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, Hnd<VkDescriptorSet>(0x77), 2, 0, 1,
                                       VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &im, nullptr, nullptr};
                vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, lay, 0, 1, &w);
                if (thread_mode) std::memset(&w, 0xCD, sizeof w), std::memset(&im, 0xCD, sizeof im);
            } else {
                // Normal POD fast path case
                WriteSet ws = make_writes(rng, 1 + (step % 12), 4);
                vkCmdPushDescriptorSetKHR(cb, (step & 1) ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS,
                                          lay, (uint32_t)(step & 3), (uint32_t)ws.writes.size(), ws.writes.data());
                if (thread_mode) poison_ws(ws);
            }
        }
        if (thread_mode) lk.unlock();
        return g_push_log;
    };

    direct_log = run_sequence(false);
    rec::set_mode(rec::THREAD);
    std::vector<LoggedPush> thread_log = run_sequence(true);
    rec::g_rec.stop();

    CHECK(direct_log.size() == thread_log.size());
    for (size_t i = 0; i < std::min(direct_log.size(), thread_log.size()); i++) {
        CHECK(direct_log[i].cb == thread_log[i].cb);
        CHECK(direct_log[i].bp == thread_log[i].bp);
        CHECK(direct_log[i].layout == thread_log[i].layout);
        CHECK(direct_log[i].set == thread_log[i].set);
        CHECK(direct_log[i].n == thread_log[i].n);
        CHECK(direct_log[i].words == thread_log[i].words);
    }
}

int main() {
    test_pushed_fast();
    test_pod_ring();
    if (g_fail) {
        std::printf("FAILED: %d checks\n", g_fail);
        return 1;
    }
    std::printf("OK: PushedFast 3000-op oracle and POD ring round-trip/wrap/fallback passed\n");
    return 0;
}
"""


def fail(msg):
    print("FAIL: " + msg)
    raise SystemExit(1)


def mutate_sources(pdf_text, rec_text, variant):
    if variant is None:
        return pdf_text, rec_text
    if variant == "ignore_image_view":
        old = "const uint64_t v1 = (uint64_t)im[k].imageView;"
        assert old in pdf_text
        return pdf_text.replace(old, "const uint64_t v1 = dst[1]; (void)im;", 1), rec_text
    if variant == "ignore_buffer_offset":
        old = "const uint64_t v1 = b[k].offset;"
        assert old in pdf_text
        return pdf_text.replace(old, "const uint64_t v1 = dst[1]; (void)b;", 1), rec_text
    if variant == "ignore_header_binding":
        old = "uint64_t diff = m.header ^ hdr;"
        assert old in pdf_text
        return pdf_text.replace(old, "uint64_t diff = 0;", 1), rec_text
    if variant == "pod_ring_bad_img_copy":
        old = "if (cnt) std::memcpy(imgs + img_at, w[i].pImageInfo, (size_t)cnt * sizeof(VkDescriptorImageInfo));"
        assert old in rec_text
        return pdf_text, rec_text.replace(old, "(void)imgs; (void)img_at;", 1)
    raise ValueError("unknown variant: " + variant)


def source_checks():
    sw = (VK / "switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_PUSH_DESC_FAST," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_PUSH_DESC_FAST, ...)")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "push_desc_fast.h"' not in draw:
        fail('gpu/vk/vk_draw.cpp does not #include "push_desc_fast.h"')
    if "push_desc_fast_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fail("draw_begin_recording does not call push_desc_fast_begin_recording()")
    if "pushed_fast()[0].cmd = pushed_fast()[1].cmd = VK_NULL_HANDLE;" not in block(draw, "void descriptors_disturbed() {"):
        fail("descriptors_disturbed does not invalidate pushed_fast")
    bd = block(draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    if bd.count("out.push_sampled(") != 3:
        fail("build_descriptors must note every COMBINED_IMAGE_SAMPLER image through out.push_sampled (3 paths, not STORAGE_IMAGE)")
    bind_fn = block(draw, "bool bind_descriptors(VkCommandBuffer cmd, VkPipelineBindPoint bp, const Program& p) {")
    if "wr.has_unbindable_image" not in bind_fn or "pf.compare_and_store_write(" not in bind_fn:
        fail("bind_descriptors is missing has_unbindable_image or PushedFast wiring")
    ubo_fn = block(draw, "bool bind_descriptors_ubo_delta(VkCommandBuffer cmd, VkPipelineBindPoint bp, const Program& p,")
    if "pf.compare_and_store_write(" not in ubo_fn:
        fail("bind_descriptors_ubo_delta is missing PushedFast wiring")
    rec = (VK / "vk_recorder.h").read_text(encoding="utf-8")
    if ("g_push_desc_fast" not in rec or "case OP_vkCmdPushDescriptorSetKHR: pod_push_desc_dispatch(p); break;" not in rec
            or "finish_fast(g, hdr, OP_vkCmdPushDescriptorSetKHR, at.need);" not in rec):
        fail("vk_recorder.h is missing g_push_desc_fast or the POD packet's dispatch_fast case / finish_fast encoding")
    ab_test = (ROOT / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_PUSH_DESC_FAST": "gpu/vk/vk_draw.cpp"' not in ab_test:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_PUSH_DESC_FAST"')


def build_and_run(cxx, headers, tmp, variant=None):
    vdir = tmp / (variant or "good")
    vdir.mkdir(parents=True, exist_ok=True)
    (vdir / "vk_loader.h").write_text(recsync.test_loader(), encoding="utf-8")
    (vdir / "vk_work.h").write_text((VK / "vk_work.h").read_text(encoding="utf-8"), encoding="utf-8")
    for h in ("gpu_wait_stats.h", "vk_new.h"):
        shutil.copyfile(VK / h, vdir / h)
    vk_sub = vdir / "vk"
    vk_sub.mkdir(exist_ok=True)
    shutil.copyfile(VK / "draw_key.h", vk_sub / "draw_key.h")
    render_dir = vdir / "render"
    render_dir.mkdir(exist_ok=True)
    (render_dir / "nvn_api.h").write_text(NVN_STUB, encoding="utf-8")
    pdf_text = (VK / "push_desc_fast.h").read_text(encoding="utf-8")
    rec_text = (VK / "vk_recorder.h").read_text(encoding="utf-8")
    pdf_mut, rec_mut = mutate_sources(pdf_text, rec_text, variant)
    (vdir / "push_desc_fast.h").write_text(pdf_mut, encoding="utf-8")
    (vdir / "vk_recorder.h").write_text(rec_mut, encoding="utf-8")
    cpp = vdir / "test.cpp"
    cpp.write_text(HARNESS, encoding="utf-8")
    exe = vdir / ("push_desc_fast_test.exe" if os.name == "nt" else "push_desc_fast_test")
    cmd = [
        cxx, "-std=c++20", "-include", recsync.ENV_ON_H, "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-Wno-missing-field-initializers", "-DVK_NO_PROTOTYPES",
        "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(vdir), "-I" + str(vk_sub), "-I" + str(headers), str(cpp), "-o", str(exe),
    ]
    if os.name != "nt":
        cmd.append("-pthread")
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
    parser.add_argument("--headers", type=Path, required=True)
    args = parser.parse_args()
    cxx = shutil.which(args.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + args.cxx)
    if not (VK / "push_desc_fast.h").exists():
        fail("gpu/vk/push_desc_fast.h is missing")
    source_checks()
    with tempfile.TemporaryDirectory(prefix="longshot-push-desc-fast-") as folder:
        tmp = Path(folder)
        rc, out = build_and_run(cxx, args.headers, tmp, None)
        print(out)
        if rc != 0:
            fail("push_desc_fast verification failed")
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, args.headers, tmp, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))
    print("PASS: push_desc_fast.h, vk_recorder.h POD ring, vk_draw.cpp wiring, and %d broken variants" % len(MUST_FAIL))


if __name__ == "__main__":
    main()
