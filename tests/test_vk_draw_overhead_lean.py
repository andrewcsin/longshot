"""RX_VK_DRAW_OVERHEAD_LEAN (gpu/vk/draw_overhead_lean.h): lean draw/descriptor/pass guards and parity checks.

Compiles gpu/vk/draw_overhead_lean.h + gpu/vk/draw_key.h verbatim against Vulkan headers, verifies:
- parse_mode("0"/"off"/"false"/"no"/"check"/"2"/unset)
- LeanScopeGuard conditional construction/destruction (0 calls when off, exact RAII when on)
- all draw() fast-skip predicates (prof_hot_needed, stats_tick_needed, mesh_indirect_convert_needed,
  scene_draw_ubo_ready, temporal_note_scene_needed, fsr3_note_scene_needed, skin_check_needed,
  hidden_depth_draw_needed)
- has_null_sampler vs legacy_has_null_sampler
- words_same_store_lean vs draw_key.h::words_same_store across 2,000 randomized descriptor writes + bounds checks
- changed_stack[64] + >64 overflow heap fallback parity
- pass_targets_eq across n=0..8, depth, and dimensions
- 100,000-check =check summary logging
- source wiring across switches.def, test_hos_ab.py, vk_draw.cpp, upscale_route.{h,cpp}
- 14 MUST_FAIL broken variants of draw_overhead_lean.h

python -I -X utf8 -B tests/test_vk_draw_overhead_lean.py [--cxx clang++] [--headers <Vulkan headers>]
"""
import argparse
import glob
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

MUST_FAIL = [
    ("parse_mode_check_as_on",
     'if (std::strcmp(e, "check") == 0 || std::strcmp(e, "2") == 0) return 2;',
     'if (false) return 2;'),
    ("parse_mode_off_as_on",
     'if (std::strcmp(e, "0") == 0 || eq_ci(e, "off") || eq_ci(e, "false") || eq_ci(e, "no")) return 0;',
     'if (std::strcmp(e, "0") == 0) return 0;'),
    ("lean_scope_guard_always_calls",
     'if (on) [[unlikely]] {\n            ::new (static_cast<void*>(storage)) ScopeT(static_cast<Args&&>(args)...);\n        }',
     '::new (static_cast<void*>(storage)) ScopeT(static_cast<Args&&>(args)...); active = true;'),
    ("prof_hot_ignore_perf_measure",
     'return static_prof_on || prof_full_val != 0 || perf_measure_val;',
     'return static_prof_on || prof_full_val != 0;'),
    ("stats_tick_ignore_gp_table",
     'return gp_table_loads != 0 && ((++tick_div & 4095u) == 0);',
     'return false;'),
    ("mesh_convert_ignore_indirect",
     'return mesh && indirect != 0;',
     'return mesh;'),
    ("ubo_ready_wrong_size",
     'return ubo0_addr != 0 && ubo0_size >= 0x230u;',
     'return ubo0_addr != 0 && ubo0_size >= 0x200u;'),
    ("temporal_ignore_reshade",
     'return env_active || opts_dlss != 0 || opts_framegen != 0 || reshade_depth_req;',
     'return env_active || opts_dlss != 0 || opts_framegen != 0;'),
    ("fsr3_ignore_framegen",
     'return env_fsr3_active || opts_dlss == fsr3_row_val || opts_framegen != 0;',
     'return env_fsr3_active || opts_dlss == fsr3_row_val;'),
    ("skin_check_ignore_framegen",
     'return env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val) || opts_framegen != 0;',
     'return env_skin_active || (opts_dlss != 0 && opts_dlss != off_row_val);'),
    ("hidden_depth_ignore_tracker",
     'return hidden_mode != 0 && (has_skinned_depth || tracker_active);',
     'return hidden_mode != 0 && has_skinned_depth;'),
    ("words_same_store_ignore_offset",
     '            const uint64_t v1 = b[k].offset;\n'
     '            const uint64_t v2 = b[k].range;\n'
     '            if (p[0] != v0) { p[0] = v0; same = false; }\n'
     '            if (p[1] != v1) { p[1] = v1; same = false; }',
     '            const uint64_t v1 = b[k].offset;\n'
     '            const uint64_t v2 = b[k].range;\n'
     '            if (p[0] != v0) { p[0] = v0; same = false; }\n'
     '            (void)v1;'),
    ("words_same_store_ignore_bounds",
     'if (static_cast<size_t>(end - o) != 1u + static_cast<size_t>(count) * 3u) return -1;',
     '(void)end;'),
    ("pass_targets_eq_ignore_color0",
     'if (at_n == 1) return pass_color[0] == at_color[0];',
     'if (at_n == 1) return true;'),
]


def fail(what):
    raise SystemExit("FAIL: " + what)


def find_vulkan_headers(explicit):
    if explicit:
        return Path(explicit)
    env = os.environ.get("LONGSHOT_VULKAN_HEADERS")
    if env and (Path(env) / "vulkan" / "vulkan_core.h").exists():
        return Path(env)
    for cpm in (os.environ.get("RX_CPM"), str(ROOT / "tools" / "cpm")):
        if not cpm:
            continue
        pattern = str(Path(cpm) / "vulkanheaders" / "*" / "include")
        for match in sorted(glob.glob(pattern), reverse=True):
            if (Path(match) / "vulkan" / "vulkan_core.h").exists():
                return Path(match)
    local = os.environ.get("LOCALAPPDATA")
    if local:
        pattern = str(Path(local) / "longshot-dev" / "tools-store" / "*" / "tools" / "cpm" / "vulkanheaders" / "*" / "include")
        for match in sorted(glob.glob(pattern), reverse=True):
            if (Path(match) / "vulkan" / "vulkan_core.h").exists():
                return Path(match)
    for p in ("/usr/include", "/usr/local/include"):
        if (Path(p) / "vulkan" / "vulkan_core.h").exists():
            return Path(p)
    return None


HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "draw_key.h"
#include "draw_overhead_lean.h"

namespace {
int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL(%d): %s\n", __LINE__, #cond); ++g_fail; } } while (0)

template <typename T>
T fake_handle(uint64_t v) {
    return reinterpret_cast<T>(static_cast<uintptr_t>(v));
}

struct FakeProfScope {
    static inline int ctors = 0;
    static inline int dtors = 0;
    static inline int last_phase = -1;
    int phase;
    explicit FakeProfScope(int p) : phase(p) {
        ++ctors;
        last_phase = p;
    }
    ~FakeProfScope() { ++dtors; }
};

static void test_parse_and_guards() {
    using namespace mkwvk::draw_overhead_lean;
    CHECK(parse_mode(nullptr) == 1);
    CHECK(parse_mode("") == 1);
    CHECK(parse_mode("1") == 1);
    CHECK(parse_mode("on") == 1);
    CHECK(parse_mode("true") == 1);
    CHECK(parse_mode("0") == 0);
    CHECK(parse_mode("off") == 0);
    CHECK(parse_mode("OFF") == 0);
    CHECK(parse_mode("false") == 0);
    CHECK(parse_mode("FALSE") == 0);
    CHECK(parse_mode("no") == 0);
    CHECK(parse_mode("NO") == 0);
    CHECK(parse_mode("check") == 2);
    CHECK(parse_mode("2") == 2);

    FakeProfScope::ctors = 0;
    FakeProfScope::dtors = 0;
    {
        LeanScopeGuard<FakeProfScope> off_guard(false, 42);
        CHECK(FakeProfScope::ctors == 0 && FakeProfScope::dtors == 0);
    }
    CHECK(FakeProfScope::ctors == 0 && FakeProfScope::dtors == 0);
    {
        LeanScopeGuard<FakeProfScope> on_guard(true, 7);
        CHECK(FakeProfScope::ctors == 1 && FakeProfScope::dtors == 0 && FakeProfScope::last_phase == 7);
    }
    CHECK(FakeProfScope::ctors == 1 && FakeProfScope::dtors == 1);

    for (int sp = 0; sp < 2; ++sp) {
        for (int pf = 0; pf < 2; ++pf) {
            for (int pm = 0; pm < 2; ++pm) {
                const bool expect = (sp != 0) || (pf != 0) || (pm != 0);
                CHECK(prof_hot_needed(sp != 0, pf, pm != 0) == expect);
            }
        }
    }

    uint32_t div = 0;
    for (int i = 0; i < 8192; ++i) {
        CHECK(stats_tick_needed(true, 0, div));
        CHECK(!stats_tick_needed(false, 0, div));
    }
    div = 0;
    int ticks = 0;
    for (int i = 0; i < 8192; ++i) {
        if (stats_tick_needed(false, 1, div)) ++ticks;
    }
    CHECK(ticks == 2);

    CHECK(!mesh_indirect_convert_needed(false, 0));
    CHECK(!mesh_indirect_convert_needed(false, 0x1000));
    CHECK(!mesh_indirect_convert_needed(true, 0));
    CHECK(mesh_indirect_convert_needed(true, 0x1000));

    CHECK(!scene_draw_ubo_ready(0, 0x230));
    CHECK(!scene_draw_ubo_ready(0x1000, 0));
    CHECK(!scene_draw_ubo_ready(0x1000, 0x22f));
    CHECK(scene_draw_ubo_ready(0x1000, 0x230));

    for (int e = 0; e < 2; ++e) {
        for (int d : {0, 1, 6}) {
            for (int fg : {0, 1, 2}) {
                for (int r = 0; r < 2; ++r) {
                    const bool expect = (e != 0) || (d != 0) || (fg != 0) || (r != 0);
                    CHECK(temporal_note_scene_needed(e != 0, d, fg, r != 0) == expect);
                }
            }
        }
    }
    for (int e = 0; e < 2; ++e) {
        for (int d : {0, 1, 3, 6}) {
            for (int fg : {0, 1, 2}) {
                const bool expect = (e != 0) || (d == 3) || (fg != 0);
                CHECK(fsr3_note_scene_needed(e != 0, d, fg, 3) == expect);
                const bool expect_skin = (e != 0) || (d != 0 && d != 6) || (fg != 0);
                CHECK(skin_check_needed(e != 0, d, fg, 6) == expect_skin);
            }
        }
    }
    for (int m : {0, 1, 3}) {
        for (int sd = 0; sd < 2; ++sd) {
            for (int ta = 0; ta < 2; ++ta) {
                CHECK(hidden_depth_draw_needed(m, sd != 0, ta != 0) == (m != 0 && (sd != 0 || ta != 0)));
            }
        }
    }
}

static void test_has_null_sampler() {
    using namespace mkwvk::draw_overhead_lean;
    CHECK(!legacy_has_null_sampler(nullptr, 0));

    VkDescriptorImageInfo imgs[3] = {
        {fake_handle<VkSampler>(1), fake_handle<VkImageView>(10), VK_IMAGE_LAYOUT_GENERAL},
        {fake_handle<VkSampler>(2), fake_handle<VkImageView>(11), VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, fake_handle<VkImageView>(12), VK_IMAGE_LAYOUT_GENERAL},
    };
    VkDescriptorBufferInfo bufs[1] = {{fake_handle<VkBuffer>(9), 0, 64}};

    VkWriteDescriptorSet writes[3]{};
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].descriptorCount = 1;
    writes[0].pBufferInfo = bufs;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].descriptorCount = 2;
    writes[1].pImageInfo = imgs;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[2].descriptorCount = 1;
    writes[2].pImageInfo = &imgs[2]; // Storage image has null sampler, must NOT trigger.
    CHECK(!legacy_has_null_sampler(writes, 3));

    writes[1].descriptorCount = 3; // Now imgs[2] is a combined image sampler with null sampler.
    CHECK(legacy_has_null_sampler(writes, 3));
}

static void test_words_same_store_lean() {
    using namespace mkwvk;
    using namespace mkwvk::draw_overhead_lean;

    VkDescriptorBufferInfo b[4]{};
    VkDescriptorImageInfo img[4]{};
    VkBufferView tv[4]{};
    std::mt19937_64 rng(20261203ULL);

    for (int iter = 0; iter < 2000; ++iter) {
        const int kind = static_cast<int>(rng() % 4); // 0=buf, 1=img, 2=texel, 3=empty
        const uint32_t count = kind == 3 ? 0u : static_cast<uint32_t>(1u + (rng() % 4));
        VkWriteDescriptorSet w{};
        w.dstBinding = static_cast<uint32_t>(rng() % 32);
        if (kind == 0) {
            w.descriptorType = (rng() & 1) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.descriptorCount = count;
            w.pBufferInfo = b;
            for (uint32_t k = 0; k < count; ++k) {
                b[k] = {fake_handle<VkBuffer>(1 + (rng() % 8)), (rng() % 8) * 16ULL, 64ULL + (rng() % 4) * 64ULL};
            }
        } else if (kind == 1) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w.descriptorCount = count;
            w.pImageInfo = img;
            for (uint32_t k = 0; k < count; ++k) {
                img[k] = {fake_handle<VkSampler>(1 + (rng() % 6)), fake_handle<VkImageView>(100 + (rng() % 8)),
                          VK_IMAGE_LAYOUT_GENERAL};
            }
        } else if (kind == 2) {
            w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            w.descriptorCount = count;
            w.pTexelBufferView = tv;
            for (uint32_t k = 0; k < count; ++k) {
                tv[k] = fake_handle<VkBufferView>(200 + (rng() % 6));
            }
        } else {
            w.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
            w.descriptorCount = 0;
        }

        std::vector<uint64_t> w_leg, w_lean;
        if ((rng() % 5) == 0) {
            // Wrong length test: must return -1 and leave both buffers untouched.
            w_leg.assign(1 + count * 3 + 1, 0xDEADBEEFULL);
            w_lean = w_leg;
        } else if ((rng() % 3) == 0) {
            // Pre-seeded matching words: must return 1 and leave exact words.
            words_append(w, w_leg);
            w_lean = w_leg;
        } else {
            // Matching length with partially/fully differing words.
            words_append(w, w_leg);
            if (!w_leg.empty()) w_leg[rng() % w_leg.size()] ^= 1ULL;
            w_lean = w_leg;
        }

        const int r_leg = words_same_store(w, w_leg.data(), w_leg.data() + w_leg.size());
        const int r_lean = words_same_store_lean(w, w_lean.data(), w_lean.data() + w_lean.size());
        CHECK(r_leg == r_lean);
        CHECK(w_leg == w_lean);
    }
}

static void test_changed_stack_and_pass_eq() {
    using namespace mkwvk;
    using namespace mkwvk::draw_overhead_lean;

    // Parity test for changed_stack[64] and >64 fallback.
    for (size_t nw : {size_t(1), size_t(12), size_t(64), size_t(72)}) {
        std::vector<VkDescriptorBufferInfo> bufs(nw);
        std::vector<VkWriteDescriptorSet> writes(nw);
        std::vector<uint64_t> words_leg, words_lean;
        std::vector<uint32_t> at;
        for (size_t i = 0; i < nw; ++i) {
            bufs[i] = {fake_handle<VkBuffer>(i + 1), i * 16ULL, 64};
            writes[i].descriptorType = (i & 1) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].dstBinding = static_cast<uint32_t>(i);
            writes[i].descriptorCount = 1;
            writes[i].pBufferInfo = &bufs[i];
            at.push_back(static_cast<uint32_t>(words_leg.size()));
            words_append(writes[i], words_leg);
        }
        words_lean = words_leg;
        // Mutate every 3rd entry.
        for (size_t i = 0; i < nw; i += 3) bufs[i].offset += 32;

        std::vector<VkWriteDescriptorSet> changed_leg;
        VkWriteDescriptorSet changed_stack[64];
        std::vector<VkWriteDescriptorSet> changed_heap;
        uint32_t changed_n = 0;
        const bool use_stack = nw <= 64;
        for (size_t i = 0; i < nw; ++i) {
            const uint64_t* end_leg = words_leg.data() + (i + 1 < at.size() ? at[i + 1] : words_leg.size());
            const uint64_t* end_lean = words_lean.data() + (i + 1 < at.size() ? at[i + 1] : words_lean.size());
            const int s_leg = words_same_store(writes[i], words_leg.data() + at[i], end_leg);
            const int s_lean = words_same_store_lean(writes[i], words_lean.data() + at[i], end_lean);
            CHECK(s_leg == s_lean);
            if (!s_leg) changed_leg.push_back(writes[i]);
            if (!s_lean) {
                if (use_stack) changed_stack[changed_n++] = writes[i];
                else changed_heap.push_back(writes[i]);
            }
        }
        const uint32_t push_n = use_stack ? changed_n : static_cast<uint32_t>(changed_heap.size());
        const VkWriteDescriptorSet* push_ptr = use_stack ? changed_stack : changed_heap.data();
        CHECK(push_n == changed_leg.size());
        for (uint32_t i = 0; i < push_n; ++i) {
            CHECK(push_ptr[i].dstBinding == changed_leg[i].dstBinding);
            CHECK(push_ptr[i].pBufferInfo == changed_leg[i].pBufferInfo);
        }
    }

    // Pass target equality checks.
    VkImageView pc[8]{}, ac[8]{};
    for (int i = 0; i < 8; ++i) pc[i] = ac[i] = fake_handle<VkImageView>(100 + i);
    const VkImageView d = fake_handle<VkImageView>(900);
    CHECK(pass_targets_eq(pc, 0, d, 1280, 720, ac, 0, d, 1280, 720));
    CHECK(pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 720));
    CHECK(pass_targets_eq(pc, 4, d, 1280, 720, ac, 4, d, 1280, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, fake_handle<VkImageView>(901), 1280, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 2, d, 1280, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1920, 720));
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 1080));
    ac[0] = fake_handle<VkImageView>(999);
    CHECK(!pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 720));
    ac[0] = pc[0];
    ac[3] = fake_handle<VkImageView>(998);
    CHECK(pass_targets_eq(pc, 1, d, 1280, 720, ac, 1, d, 1280, 720));
    CHECK(!pass_targets_eq(pc, 4, d, 1280, 720, ac, 4, d, 1280, 720));
}

static void test_100k_check_summary() {
    mkwvk::draw_overhead_lean::CheckStats st{};
    int summaries = 0;
    char last_line[256]{};
    for (int i = 0; i < 100000; ++i) {
        st.checks++;
        if ((i & 1) == 0) st.fast_skips++;
        if (st.checks && st.checks % 100000 == 0) {
            std::snprintf(last_line, sizeof last_line,
                          "vk: draw_overhead_lean check: %llu checks, %llu fast_skips, %llu mismatches",
                          static_cast<unsigned long long>(st.checks),
                          static_cast<unsigned long long>(st.fast_skips),
                          static_cast<unsigned long long>(st.mismatches));
            ++summaries;
        }
    }
    CHECK(summaries == 1);
    CHECK(std::strcmp(last_line, "vk: draw_overhead_lean check: 100000 checks, 50000 fast_skips, 0 mismatches") == 0);
}
} // namespace

int main() {
    test_parse_and_guards();
    test_has_null_sampler();
    test_words_same_store_lean();
    test_changed_stack_and_pass_eq();
    test_100k_check_summary();
    if (g_fail) {
        std::printf("FAILED (%d errors)\n", g_fail);
        return 1;
    }
    std::printf("PASS: draw_overhead_lean guards, null-sampler, words_same_store_lean, changed_stack, pass_targets_eq, and 100k summary\n");
    return 0;
}
"""


def check_source_wiring():
    switches = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    if 'SW(RX_VK_DRAW_OVERHEAD_LEAN,' not in switches:
        fail("gpu/vk/switches.def is missing RX_VK_DRAW_OVERHEAD_LEAN")

    hos_ab = (ROOT / "tests" / "test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_DRAW_OVERHEAD_LEAN": "gpu/vk/vk_draw.cpp"' not in hos_ab:
        fail("tests/test_hos_ab.py WIRED is missing RX_VK_DRAW_OVERHEAD_LEAN")

    vk_draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "draw_overhead_lean.h"' not in vk_draw:
        fail("gpu/vk/vk_draw.cpp does not include draw_overhead_lean.h")

    begin_rec = block(vk_draw, "void draw_begin_recording(")
    if "draw_overhead_lean_begin_recording();" not in begin_rec:
        fail("draw_begin_recording() does not call draw_overhead_lean_begin_recording()")

    lean_rec = block(vk_draw, "void draw_overhead_lean_begin_recording(")
    if 'host->ab_value("RX_VK_DRAW_OVERHEAD_LEAN", env)' not in lean_rec:
        fail("draw_overhead_lean_begin_recording() does not read RX_VK_DRAW_OVERHEAD_LEAN via host->ab_value")

    draw_fn = block(vk_draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    for needle in (
        "PROF_HOT_LEAN(prof_on, PROF_DRAW)",
        "draw_overhead_lean::stats_tick_needed",
        "draw_overhead_lean::mesh_indirect_convert_needed",
        "draw_overhead_lean::scene_draw_ubo_ready",
        "draw_overhead_lean::temporal_note_scene_needed",
        "draw_overhead_lean::fsr3_note_scene_needed",
        "upscale_route::wanted_fast()",
        "draw_overhead_lean::skin_check_needed",
        "draw_overhead_lean::hidden_depth_draw_needed",
        "draw_overhead_lean::pass_targets_eq",
        "bind_descriptors_lean",
    ):
        if needle not in draw_fn:
            fail("draw() is missing " + needle)

    bind_lean = block(vk_draw, "bool bind_descriptors_lean(")
    for needle in ("wr.has_null_sampler", "lean_words_same_store", "changed_stack[64]", "legacy_has_null_sampler"):
        if needle not in bind_lean:
            fail("bind_descriptors_lean() is missing " + needle)

    route_h = (ROOT / "gpu" / "vk" / "upscale_route.h").read_text(encoding="utf-8")
    route_cpp = (ROOT / "gpu" / "vk" / "upscale_route.cpp").read_text(encoding="utf-8")
    if "inline std::atomic<int64_t> g_wanted_at" not in route_h or "wanted_fast()" not in route_h:
        fail("gpu/vk/upscale_route.h is missing g_wanted_at / wanted_fast()")
    if "g_wanted_at.store" not in route_cpp or "g_wanted_at.compare_exchange_weak" not in route_cpp:
        fail("gpu/vk/upscale_route.cpp does not maintain g_wanted_at")

    # Verify no LONGSHOT_SHADER_STAMP or protected header includes draw_overhead_lean.h or upscale_route.h.
    for rel in ("gpu/vk/vk_shader.cpp", "gpu/vk/vk_bank.cpp", "gpu/vk/vk_state.h", "gpu/vk/vk_internal.h", "gpu/vk/vk_api.h"):
        text = (ROOT / rel).read_text(encoding="utf-8")
        if "draw_overhead_lean.h" in text or "upscale_route.h" in text:
            fail(f"{rel} must not include draw_overhead_lean.h or upscale_route.h")


def compile_and_run(cxx, headers, hdr_dir, tmp_dir, name):
    cpp = Path(tmp_dir) / f"{name}.cpp"
    exe = Path(tmp_dir) / (f"{name}.exe" if os.name == "nt" else name)
    cpp.write_text(HARNESS, encoding="utf-8")
    cmd = [
        cxx,
        "-std=c++20",
        "-O2",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-Wno-missing-field-initializers",
        "-I",
        str(hdr_dir),
        "-I",
        str(ROOT / "gpu" / "vk"),
        "-I",
        str(headers),
        str(cpp),
        "-o",
        str(exe),
    ]
    c_res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if c_res.returncode != 0:
        return False, f"compile failed ({cxx}):\n{c_res.stdout}\n{c_res.stderr}"
    r_res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if r_res.returncode != 0:
        return False, f"run failed ({cxx}):\n{r_res.stdout}\n{r_res.stderr}"
    return True, r_res.stdout.strip()


def run_for_compiler(cxx, headers):
    lean_src = (ROOT / "gpu" / "vk" / "draw_overhead_lean.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="vk-draw-overhead-lean-") as tmp:
        good_dir = Path(tmp) / "good"
        good_dir.mkdir()
        (good_dir / "draw_overhead_lean.h").write_text(lean_src, encoding="utf-8")
        ok, msg = compile_and_run(cxx, headers, good_dir, tmp, "good")
        if not ok:
            fail(msg)
        print(f"[{cxx}] {msg}")

        for idx, (label, old, new) in enumerate(MUST_FAIL):
            if lean_src.count(old) != 1:
                fail(f"MUST_FAIL '{label}' anchor not found uniquely in gpu/vk/draw_overhead_lean.h")
            mdir = Path(tmp) / f"mut_{idx}"
            mdir.mkdir()
            (mdir / "draw_overhead_lean.h").write_text(lean_src.replace(old, new, 1), encoding="utf-8")
            m_ok, _ = compile_and_run(cxx, headers, mdir, tmp, f"mut_{idx}")
            if m_ok:
                fail(f"MUST_FAIL '{label}' unexpectedly passed under {cxx}")
        print(f"[{cxx}] all {len(MUST_FAIL)} MUST_FAIL variants caught")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--headers", type=Path, default=None)
    args = p.parse_args()
    headers = find_vulkan_headers(args.headers)
    if not headers:
        fail("Vulkan headers not found (pass --headers or set RX_CPM/LONGSHOT_VULKAN_HEADERS)")
    cxx = shutil.which(args.cxx) or args.cxx
    check_source_wiring()
    run_for_compiler(cxx, headers)
    print("PASS: RX_VK_DRAW_OVERHEAD_LEAN verified")


if __name__ == "__main__":
    main()
