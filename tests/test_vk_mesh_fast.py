"""(longshot) Unit tests for RX_VK_MESH_FAST optimizations without game/GPU.

Covers:
1. Mesh prog_fast / picks TLS caching, answer_stage_mask for stages 1/6/7, and invalidations
   (registrations_generation, ub_generation, tex_gen, serial/stages, color_types, actor_turf, still_valid).
2. Task/Mesh BankCache generation rules (c2 -> tex_gen, c0 <= 0x880 -> ssbo_gen, c0 > 0x880 -> bind_gen).
3. Cached Program flags (stage_mask, writes_ssbo, ubo_delta_safe, widened native_global_bounds in c0/c2).
4. Single-resize words_append and hoisted-branch words_same_store in gpu/vk/draw_key.h.
5. has_null_sampler tracking in build_descriptors and bind_descriptors loop skip.
6. NOP_BARRIER st_barrier_flags lock skip in gpu/vk/vk_replay.cpp.

python -I tests/test_vk_mesh_fast.py [--cxx clang++] [--headers <Vulkan headers>]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h")


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def find_vulkan_headers(given):
    if given:
        return given
    env = os.environ.get("LONGSHOT_VULKAN_HEADERS")
    if env:
        return Path(env)
    for cpm in (
        os.environ.get("RX_CPM"),
        str(ROOT / "tools" / "cpm"),
        str(Path.home() / "AppData/Local/longshot-dev/tools-store/871e15b8d892/tools/cpm"),
    ):
        if not cpm:
            continue
        d = Path(cpm) / "vulkanheaders"
        if d.is_dir() and list(d.iterdir()):
            inc = sorted(d.iterdir())[-1] / "include"
            if (inc / "vulkan" / "vulkan.h").exists():
                return inc
    raise SystemExit("Vulkan headers not found (pass --headers or set RX_CPM / LONGSHOT_VULKAN_HEADERS)")


SHADER_FIXTURE = r"""
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include "flat_map.h"
#include "vk_shader.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace mkwvk {

static bool g_mesh_fast = true;
bool mesh_fast_on() { return g_mesh_fast; }

static bool g_tonemap = false;
bool scene_tonemap_on() { return g_tonemap; }

static uint64_t g_reg_gen = 1, g_ub_gen = 1;
uint64_t registrations_generation() { return g_reg_gen; }
uint64_t ub_generation() { return g_ub_gen; }

static uint32_t g_slot_ver[32]{};
uint32_t texture_slot_version(int id) { return (id >= 0 && id < 32) ? g_slot_ver[id] : 0; }

static uint32_t g_bank_handles[kNvnStages][8]{};
static uint8_t g_tex_answers[32]{};
uint32_t driver_bank_word(const NvnState&, int bank, int stage, uint32_t offset) {
    if (bank == 2 && stage >= 0 && stage < kNvnStages && (offset / 8) < 8) return g_bank_handles[stage][offset / 8];
    return 0;
}
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset) {
    return driver_bank_word(s, (int)index, st.nvn_stage, offset);
}
uint32_t stage_handle(const NvnState&, const Stage&, uint32_t, uint32_t) { return 0; }
uint8_t texture_answer(uint32_t h) { return h < 32 ? g_tex_answers[h] : 0xff; }

static int g_mesh_picks = 0;
static int g_gfx_picks = 0;
static Program* g_next_mesh = nullptr;

void logf(const char*, ...) {}

@ANSWER_FUNCS@

const Program* program_pick(const NvnState& s, ProgramKind kind, const uint8_t color_types[8], bool actor_turf);

const Program* mesh_program_for(const NvnState& s, const uint8_t color_types[8], bool actor_turf) {
    (void)s; (void)color_types; (void)actor_turf;
    g_mesh_picks++;
    return g_next_mesh;
}

struct Pick {
    const Program* p = nullptr;
    std::vector<uint32_t> handles;
};
thread_local FlatMap<uint64_t, Pick> picks;
uint64_t pick_inputs(const NvnState& s, const uint8_t color_types[8]) {
    uint64_t h = 0x9E37;
    for (int i = 0; i < 16; i++) h = h * 1099511628211ull ^ (uint64_t)s.vattr[i];
    h = h * 1099511628211ull ^ (uint64_t)s.nvattr;
    uint64_t ct = 0;
    std::memcpy(&ct, color_types, 8);
    return h * 1099511628211ull ^ ct;
}
void answer_handles(const NvnState& s, const Program& p, std::vector<uint32_t>& out) {
    out.clear();
    for (const Program::Answer& a : p.answers) {
        const uint32_t id = answer_handle(s, p, a) & 0xFFFFF;
        out.push_back(id);
        out.push_back(texture_slot_version((int)id));
    }
}
uint64_t turf_program_key(uint64_t stock_key, bool actor_turf) {
    return actor_turf ? (stock_key ^ 0xABCDEF0123456789ull) : stock_key;
}

@PROGRAM_FOR_FUNCS@

const Program* program_pick(const NvnState& s, ProgramKind kind, const uint8_t color_types[8], bool actor_turf) {
    if (kind == ProgramKind::Mesh) return mesh_program_for(s, color_types, actor_turf);
    (void)s; (void)color_types; (void)actor_turf;
    g_gfx_picks++;
    return nullptr;
}

} // namespace mkwvk

int main() {
    using namespace mkwvk;
    auto make_mesh_prog = [](bool with_answers, bool compute_stage = false, uint32_t handle_prog = ~0U, uint32_t cbuf = 2) {
        auto p = std::make_unique<Program>();
        p->mesh = true;
        Stage st6; st6.nvn_stage = 6;
        Shader::TextureDescriptor td6{}; td6.type = Shader::TextureType::Color2D; td6.count = 1;
        td6.cbuf_index = cbuf; td6.cbuf_offset = 0; td6.handle_program = handle_prog;
        st6.info.texture_descriptors.push_back(td6);
        Stage st7; st7.nvn_stage = compute_stage ? 5 : 7;
        Shader::TextureDescriptor td7{}; td7.type = Shader::TextureType::Color2D; td7.count = 1;
        td7.cbuf_index = cbuf; td7.cbuf_offset = 8; td7.handle_program = handle_prog;
        st7.info.texture_descriptors.push_back(td7);
        Stage st1; st1.nvn_stage = 1;
        Shader::TextureDescriptor td1{}; td1.type = Shader::TextureType::Color2D; td1.count = 1;
        td1.cbuf_index = cbuf; td1.cbuf_offset = 16; td1.handle_program = handle_prog;
        st1.info.texture_descriptors.push_back(td1);
        p->stages.push_back(std::move(st6));
        p->stages.push_back(std::move(st7));
        p->stages.push_back(std::move(st1));
        if (with_answers) {
            p->answers = {{0, 0, 2, false}, {1, 0, 2, false}, {2, 0, 2, false}};
        }
        program_cache_flags(*p);
        p->ready.store(true, std::memory_order_release);
        return p;
    };

    // 1. answer_stage_mask for stages 1, 6, 7 vs compute (5) and non-c2.
    {
        auto p167 = make_mesh_prog(true);
        CHECK(answer_stage_mask(*p167) == ((1u << 1) | (1u << 6) | (1u << 7)));
        auto pcomp = make_mesh_prog(true, true);
        CHECK(answer_stage_mask(*pcomp) == ~0u);
        auto php = make_mesh_prog(true, false, 4);
        CHECK(answer_stage_mask(*php) == ~0u);
        auto pc3 = make_mesh_prog(true, false, ~0U, 3);
        CHECK(answer_stage_mask(*pc3) == ~0u);
    }

    auto s = std::make_unique<NvnState>();
    s->has_prog = true;
    s->prog.serial = 100;
    s->prog.nstage = 3;
    s->prog.sd[0] = {0x1000, 0x2000};
    s->prog.sd[1] = {0x3000, 0x4000};
    s->prog.sd[2] = {0x5000, 0x6000};
    uint8_t ct[8]{1, 0, 0, 0, 0, 0, 0, 0};

    g_bank_handles[6][0] = 1; g_tex_answers[1] = 2;
    g_bank_handles[7][1] = 2; g_tex_answers[2] = 2;
    g_bank_handles[1][2] = 3; g_tex_answers[3] = 2;
    g_slot_ver[1] = 10; g_slot_ver[2] = 20; g_slot_ver[3] = 30;

    auto pA = make_mesh_prog(true);
    auto pB = make_mesh_prog(true);
    g_next_mesh = pA.get();

    // 2. RX_VK_MESH_FAST=0 bypasses prog_fast + picks directly into mesh_program_for.
    g_mesh_fast = false;
    g_mesh_picks = 0;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 2);

    // 3. RX_VK_MESH_FAST=1 uses prog_fast and picks; UBO rebinds (bind_gen++) stay on prog_fast via stages 1/6/7 tex_gen.
    g_mesh_fast = true;
    g_mesh_picks = 0;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 1);
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 1);
    s->bind_gen++;   // simulates UBO bind (tex_gen[1,6,7] unchanged)
    s->tex_gen[0]++; // unrelated stage 0 tex_gen change
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 1);

    // 4. tex_gen change on stage 6 with same texture answers stays on picks (no mesh_program_for call!).
    s->bind_gen++;
    s->tex_gen[6] = s->bind_gen;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 1);

    // 5. registrations_generation() change with same slot versions still hits picks without locking;
    //    slot version bump + answer mismatch invalidates still_valid and re-picks pB.
    g_reg_gen++;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 1);
    g_slot_ver[2]++;
    g_tex_answers[2] = 5;   // answer changed from 2 to 5 -> still_valid fails!
    g_reg_gen++;
    g_next_mesh = pB.get();
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pB.get());
    CHECK(g_mesh_picks == 2);

    // 6. ub_generation() change invalidates prog_fast, checks picks/still_valid.
    g_ub_gen++;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pB.get());
    CHECK(g_mesh_picks == 2);

    // 7. serial / stage sig / color_types / actor_turf change triggers mesh_program_for.
    s->prog.serial++;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pB.get());
    CHECK(g_mesh_picks == 3);
    ct[0] = 2;
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pB.get());
    CHECK(g_mesh_picks == 4);
    CHECK(program_for(*s, ProgramKind::Mesh, ct, true) == pB.get());
    CHECK(g_mesh_picks == 5);

    // 8. Unready or failed program is never cached in prog_fast or picks.
    s->prog.serial++;
    pA->ready.store(false, std::memory_order_release);
    g_next_mesh = pA.get();
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 6);
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 7);
    pA->ready.store(true, std::memory_order_release);
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 8);
    CHECK(program_for(*s, ProgramKind::Mesh, ct, false) == pA.get());
    CHECK(g_mesh_picks == 8);
    CHECK(g_gfx_picks == 0);

    std::printf("PASS shader prog_fast/picks\n");
    return 0;
}
"""

BANK_AND_DRAW_FIXTURE = r"""
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include <vulkan/vulkan_core.h>
#include "draw_key.h"
#include "vk_shader.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
#define FINE_SCOPE(...) ((void)0)
#define FINE_N(...) ((void)0)

namespace mkwvk {

bool mesh_fast_mode = true;
struct RecordingRes {
    VkBuffer stream = reinterpret_cast<VkBuffer>(uintptr_t(1));
    uint8_t* mapped = nullptr;
};
static uint8_t g_stream_mem[1 << 16]{};
static uint64_t g_stream_cursor = 0;
static RecordingRes g_rec{reinterpret_cast<VkBuffer>(uintptr_t(1)), g_stream_mem};
RecordingRes* cur = &g_rec;

uint64_t stream_alloc(uint64_t n, uint64_t align) {
    g_stream_cursor = (g_stream_cursor + align - 1) & ~(align - 1);
    if (g_stream_cursor + n > sizeof g_stream_mem) return UINT64_MAX;
    uint64_t at = g_stream_cursor;
    g_stream_cursor += n;
    return at;
}
int desc_reuse_level() { return 2; }
bool grid_patch_want = false;
uint64_t grid_patch_at = UINT64_MAX;
VkBuffer grid_patch_buf = VK_NULL_HANDLE;
static int g_bank_fills = 0;
static uint8_t g_ptr_byte = 0x11;
void driver_bank_fill(const NvnState& s, int bank, int stage, uint8_t* d, uint32_t n) {
    g_bank_fills++;
    std::memset(d, 0, n);
    if (bank == 2) {
        std::memset(d, (uint8_t)(s.tex_gen[stage] & 0xFF), n);
    } else if (bank == 0) {
        std::memset(d, (uint8_t)(s.ssbo_gen[stage] & 0xFF), std::min<uint32_t>(n, 0x880));
        if ((stage == 6 || stage == 7) && n > 0x880) std::memset(d + 0x880, g_ptr_byte, n - 0x880);
    }
}
uint32_t driver_bank_word(const NvnState&, int, int, uint32_t) { return 0; }
void logf(const char*, ...) {}

@BANK_CACHE@
std::array<std::array<BankCache, kNvnStages>, 2>& bank_cache() {
    static thread_local std::array<std::array<BankCache, kNvnStages>, 2> bc;
    return bc;
}

VkDescriptorBufferInfo bank_lookup(const NvnState& s, const Stage& st, uint32_t index, uint32_t used) {
    VkDescriptorBufferInfo bi{VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
    const uint64_t align = 16;
    if (index == 0 || index == 2) @BANK_BRANCH@
    return bi;
}

@PROG_FLAGS_FUNCS@

} // namespace mkwvk

int main() {
    using namespace mkwvk;

    // 1. BankCache Task/Mesh gen rules.
    {
        auto s = std::make_unique<NvnState>();
        s->bind_gen = 1;
        s->tex_gen[6] = 1; s->tex_gen[7] = 1;
        s->ssbo_gen[6] = 1; s->ssbo_gen[7] = 1;
        Stage st6; st6.nvn_stage = 6;
        Stage st7; st7.nvn_stage = 7;
        Stage st5; st5.nvn_stage = 5;

        mesh_fast_mode = true;
        g_bank_fills = 0;

        // c2 on stage 6/7: UBO bind (bind_gen++) does not refill; tex_gen++ does.
        auto b1 = bank_lookup(*s, st6, 2, 0x100);
        CHECK(g_bank_fills == 1);
        s->bind_gen++;
        auto b2 = bank_lookup(*s, st6, 2, 0x100);
        CHECK(g_bank_fills == 1 && b1.offset == b2.offset);
        s->tex_gen[6] = s->bind_gen;
        auto b3 = bank_lookup(*s, st6, 2, 0x100);
        CHECK(g_bank_fills == 2 && b3.offset != b2.offset);

        // c0 <= 0x880 on stage 7: bind_gen++ does not refill; ssbo_gen[7]++ does.
        auto c1 = bank_lookup(*s, st7, 0, 0x880);
        CHECK(g_bank_fills == 3);
        s->bind_gen++;
        auto c2 = bank_lookup(*s, st7, 0, 0x880);
        CHECK(g_bank_fills == 3 && c1.offset == c2.offset);
        s->ssbo_gen[7] = s->bind_gen;
        auto c3 = bank_lookup(*s, st7, 0, 0x880);
        CHECK(g_bank_fills == 4 && c3.offset != c2.offset);

        // c0 > 0x880 on stage 7: bind_gen++ DOES refill (pointer_table at 0x880).
        g_ptr_byte = 0x22;
        auto p1 = bank_lookup(*s, st7, 0, 0x8b0);
        CHECK(g_bank_fills == 5);
        s->bind_gen++;
        g_ptr_byte = 0x33;
        auto p2 = bank_lookup(*s, st7, 0, 0x8b0);
        CHECK(g_bank_fills == 6 && p2.offset != p1.offset);
        CHECK(g_stream_mem[p2.offset + 0x880] == 0x33);

        // FC_BANK_SAME tail safety: smaller n after larger n updates c.size to n so larger n later re-fills 0x880..0x8b0.
        g_ptr_byte = 0x44;
        // Make [0, 0x700) match p2 by keeping (ssbo_gen & 0xFF) identical while moving ssbo_gen and bind_gen:
        s->ssbo_gen[7] += 256;
        s->bind_gen = s->ssbo_gen[7];
        auto small = bank_lookup(*s, st7, 0, 0x700);
        CHECK(g_bank_fills == 7);   // filled 0x700, matched p2's [0, 0x700) via FC_BANK_SAME!
        CHECK(small.offset == p2.offset);
        auto big_after = bank_lookup(*s, st7, 0, 0x8b0);
        CHECK(g_bank_fills == 8);   // must NOT trust stale [0x700, 0x8b0) from p2!
        CHECK(g_stream_mem[big_after.offset + 0x880] == 0x44);

        // Compute stage 5 stays on bind_gen.
        (void)bank_lookup(*s, st5, 0, 0x100);
        CHECK(g_bank_fills == 9);
        s->bind_gen++;
        (void)bank_lookup(*s, st5, 0, 0x100);
        CHECK(g_bank_fills == 10);

        // RX_VK_MESH_FAST=0 restores bind_gen for Task/Mesh c2 and c0 <= 0x880.
        mesh_fast_mode = false;
        (void)bank_lookup(*s, st6, 2, 0x100);
        CHECK(g_bank_fills == 11);
        s->bind_gen++;
        (void)bank_lookup(*s, st6, 2, 0x100);
        CHECK(g_bank_fills == 12);
        mesh_fast_mode = true;
    }

    // 2. Program cached flags: ubo_delta_safe (strict vs widened native_global_bounds), writes_ssbo, stage_mask.
    {
        Program p;
        Stage st6; st6.nvn_stage = 6;
        st6.info.native_global_bounds = true;
        Shader::StorageBufferDescriptor sb0{}; sb0.cbuf_index = 0; sb0.cbuf_offset = 0x880; sb0.count = 3; sb0.is_written = false;
        st6.info.storage_buffers_descriptors.push_back(sb0);
        Shader::TextureDescriptor td6{}; td6.cbuf_index = 2; td6.handle_program = ~0U;
        st6.info.texture_descriptors.push_back(td6);
        Stage st7; st7.nvn_stage = 7;
        Stage st1; st1.nvn_stage = 1;
        p.stages.push_back(st6);
        p.stages.push_back(st7);
        p.stages.push_back(st1);
        program_cache_flags(p);

        CHECK(program_stage_mask_of(p) == ((1u << 1) | (1u << 6) | (1u << 7)));
        CHECK((program_flags_of(p) & kProgWritesSsbo) == 0);
        mesh_fast_mode = false;
        CHECK(!program_ubo_delta_safe(p));   // strict rejects native_global_bounds
        mesh_fast_mode = true;
        CHECK(program_ubo_delta_safe(p));    // widened allows native_global_bounds when SSBOs in c0 and textures in c2

        // Edge case: SSBO in c1 (or c3) with native_global_bounds -> unsafe!
        p.stages[0].info.storage_buffers_descriptors[0].cbuf_index = 1;
        program_cache_flags(p);
        CHECK(!program_ubo_delta_safe(p));

        // Edge case: texture in c0 (not c2) with native_global_bounds -> unsafe!
        p.stages[0].info.storage_buffers_descriptors[0].cbuf_index = 0;
        p.stages[0].info.texture_descriptors[0].cbuf_index = 0;
        program_cache_flags(p);
        CHECK(!program_ubo_delta_safe(p));

        // Written SSBO sets kProgWritesSsbo and disables ubo_delta_safe.
        p.stages[0].info.texture_descriptors[0].cbuf_index = 2;
        p.stages[0].info.storage_buffers_descriptors[0].is_written = true;
        program_cache_flags(p);
        CHECK((program_flags_of(p) & kProgWritesSsbo) != 0);
        CHECK(!program_ubo_delta_safe(p));
    }

    // 3. words_append and words_same_store in draw_key.h.
    {
        VkDescriptorBufferInfo b[2] = {
            {(VkBuffer)uintptr_t(10), 16, 64},
            {(VkBuffer)uintptr_t(20), 32, 128},
        };
        VkDescriptorImageInfo i[2] = {
            {(VkSampler)uintptr_t(30), (VkImageView)uintptr_t(40), VK_IMAGE_LAYOUT_GENERAL},
            {(VkSampler)uintptr_t(50), (VkImageView)uintptr_t(60), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        };
        VkBufferView tv[2] = {(VkBufferView)uintptr_t(70), (VkBufferView)uintptr_t(80)};
        VkWriteDescriptorSet w[4]{};
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; w[0].dstBinding = 0; w[0].descriptorCount = 2; w[0].pBufferInfo = b;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w[1].dstBinding = 1; w[1].descriptorCount = 2; w[1].pImageInfo = i;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; w[2].dstBinding = 2; w[2].descriptorCount = 2; w[2].pTexelBufferView = tv;
        w[3].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; w[3].dstBinding = 3; w[3].descriptorCount = 0;

        std::vector<uint64_t> words;
        std::vector<uint32_t> at;
        for (const auto& x : w) {
            at.push_back((uint32_t)words.size());
            words_append(x, words);
        }
        CHECK(words.size() == (1 + 6) + (1 + 4) + (1 + 2) + 1);
        auto same = [&](size_t idx) {
            const uint64_t* end = words.data() + (idx + 1 < at.size() ? at[idx + 1] : words.size());
            return words_same_store(w[idx], words.data() + at[idx], end);
        };
        for (size_t k = 0; k < 4; k++) CHECK(same(k) == 1);
        b[1].offset = 48;
        CHECK(same(0) == 0 && same(0) == 1);
        i[0].sampler = (VkSampler)uintptr_t(31);
        CHECK(same(1) == 0 && same(1) == 1);
        tv[1] = (VkBufferView)uintptr_t(81);
        CHECK(same(2) == 0 && same(2) == 1);
        w[0].descriptorCount = 1;
        CHECK(same(0) == -1);
    }

    std::printf("PASS bank/program_flags/draw_key\n");
    return 0;
}
"""

NULL_SAMPLER_FIXTURE = r"""
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <vulkan/vulkan_core.h>
#include "draw_key.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
#define HT_SCOPE_DRAW(...) ((void)0)
#define FINE_SCOPE(...) ((void)0)
#define FINE_N(...) ((void)0)

namespace mkwvk {

bool mesh_fast_mode = true;
struct { VkDevice device{}; } dev;
struct Program { bool push = true; VkPipelineLayout layout{}; VkDescriptorSetLayout set_layout{}; };
struct DescWriter {
    std::vector<VkWriteDescriptorSet> writes;
    bool has_null_sampler = false;
} g_dw;
DescWriter& dw() { return g_dw; }
struct RecordingRes {
    VkDescriptorPool pool{};
    std::vector<VkDescriptorPool> extra;
    uint32_t pool_sets = 0, pool_descs[6]{};
} g_rec;
RecordingRes* cur = &g_rec;
std::atomic<uint64_t> pools_extra{0};
bool g_fine = false;
enum { FC_PUSH_FULL, FC_PUSH_WRITES, FC_PUSH_DESCS, FC_PUSH_DELTA, FC_PUSH_NONE, FC_POOL_SETS, FC_POOL_DESCS };
int64_t fine_n[8]{};
bool ub_snapshot_wanted() { return false; }
int ub_snap_dedup_mode() { return 0; }
VkDescriptorPool make_pool() { return VK_NULL_HANDLE; }
static int g_pushes = 0;
void vkCmdPushDescriptorSetKHR(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkWriteDescriptorSet*) { g_pushes++; }
void vkDestroyDescriptorPool(VkDevice, VkDescriptorPool, const VkAllocationCallbacks*) {}
VkResult vkAllocateDescriptorSets(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet*) { return VK_ERROR_OUT_OF_POOL_MEMORY; }
void vkUpdateDescriptorSets(VkDevice, uint32_t, const VkWriteDescriptorSet*, uint32_t, const VkCopyDescriptorSet*) {}
void vkCmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*) {}

@PUSHED@
std::array<Pushed, 2>& pushed() { static thread_local std::array<Pushed, 2> v; return v; }
@BIND_DESCRIPTORS@

} // namespace mkwvk

int main() {
    using namespace mkwvk;
    VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t(1));
    Program p;
    p.push = true;
    p.layout = reinterpret_cast<VkPipelineLayout>(uintptr_t(2));

    VkDescriptorImageInfo imgs[2] = {
        {reinterpret_cast<VkSampler>(uintptr_t(11)), reinterpret_cast<VkImageView>(uintptr_t(21)), VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, reinterpret_cast<VkImageView>(uintptr_t(22)), VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstBinding = 0;
    w.descriptorCount = 2;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = imgs;
    g_dw.writes = {w};

    // 1. mesh_fast_mode=true, has_null_sampler=true -> detects null sampler and rejects without pushing.
    mesh_fast_mode = true;
    g_dw.has_null_sampler = true;
    g_pushes = 0;
    CHECK(!bind_descriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p));
    CHECK(g_pushes == 0);

    // 2. mesh_fast_mode=true, has_null_sampler=false -> skips verification loop (would push without walking pImageInfo).
    g_dw.has_null_sampler = false;
    CHECK(bind_descriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p));
    CHECK(g_pushes == 1);

    // 3. mesh_fast_mode=false, has_null_sampler=false -> still runs full loop and rejects null sampler.
    mesh_fast_mode = false;
    CHECK(!bind_descriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p));
    CHECK(g_pushes == 1);

    // 4. All samplers non-null -> succeeds with either mode.
    imgs[1].sampler = reinterpret_cast<VkSampler>(uintptr_t(12));
    mesh_fast_mode = true;
    g_dw.has_null_sampler = true;
    CHECK(bind_descriptors(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p));
    CHECK(g_pushes == 2);

    std::printf("PASS has_null_sampler\n");
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default=os.environ.get("CXX", "clang++"))
    p.add_argument("--headers", type=Path)
    a = p.parse_args()
    cxx = shutil.which(a.cxx) or a.cxx
    headers = find_vulkan_headers(a.headers)

    shader_src = (ROOT / "gpu" / "vk" / "vk_shader.cpp").read_text(encoding="utf-8")
    draw_src = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    replay_src = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")

    # Source-level checks for has_null_sampler & NOP_BARRIER.
    bd = block(draw_src, "void build_descriptors(const NvnState& s, const Program& p) {")
    if "out.has_null_sampler = true;" not in bd:
        raise SystemExit("FAIL: build_descriptors does not track out.has_null_sampler")
    bind = block(draw_src, "bool bind_descriptors(VkCommandBuffer cmd, VkPipelineBindPoint bp, const Program& p) {")
    if "if (!mesh_fast_mode || wr.has_null_sampler)" not in bind:
        raise SystemExit("FAIL: bind_descriptors does not gate null-sampler check on mesh_fast_mode || wr.has_null_sampler")
    barrier_start = replay_src.index("        case NOP_BARRIER:")
    barrier_end = replay_src.index("        // ---- work ----", barrier_start)
    barrier = replay_src[barrier_start:barrier_end]
    if "if (!mesh_fast_on() || call_count_on())" not in barrier:
        raise SystemExit("FAIL: NOP_BARRIER does not gate st_barrier_flags_mu on mesh_fast_on() / call_count_on()")

    answer_funcs = "\n".join(block(shader_src, m) for m in (
        "uint32_t descriptor_handle(const NvnState& s, const Stage& st, const Shader::TextureDescriptor& d)",
        "uint32_t descriptor_handle(const NvnState& s, const Stage& st, const Shader::ImageDescriptor& d)",
        "uint32_t answer_handle(",
        "uint8_t answer_of(",
        "uint8_t canonical_answer(",
        "bool still_valid(",
        "uint32_t answer_stage_mask(",
    ))
    prog_for_funcs = "\n".join([
        block(shader_src, "bool prog_same("),
        block(shader_src, "uint64_t prog_stage_sig("),
        block(shader_src, "struct ProgFast {") + ";\nthread_local ProgFast prog_fast[2];",
        block(shader_src, "const Program* program_for("),
    ])
    shader_cpp_text = SHADER_FIXTURE.replace("@ANSWER_FUNCS@", answer_funcs).replace("@PROGRAM_FOR_FUNCS@", prog_for_funcs)

    bank_cache = block(draw_src, "struct BankCache {") + ";"
    bank_branch = block(block(draw_src, "VkDescriptorBufferInfo uniform_range("), "if (index == 0 || index == 2)")
    prog_flags_funcs = "\n".join(block(draw_src, m) for m in (
        "uint8_t program_flags_of(",
        "uint8_t program_stage_mask_of(",
        "bool program_ubo_delta_safe(",
    ))
    bank_cpp_text = (BANK_AND_DRAW_FIXTURE
                     .replace("@BANK_CACHE@", bank_cache)
                     .replace("@BANK_BRANCH@", bank_branch)
                     .replace("@PROG_FLAGS_FUNCS@", prog_flags_funcs))

    pushed_def = block(draw_src, "struct Pushed {") + ";"
    null_sampler_cpp_text = (NULL_SAMPLER_FIXTURE
                             .replace("@PUSHED@", pushed_def)
                             .replace("@BIND_DESCRIPTORS@", bind))

    includes = [
        ROOT / "gpu/vk",
        ROOT / "gpu/vk/compat",
        ROOT / "gpu/compat",
        ROOT / "gpu/vk/eden",
        ROOT / "gpu/third_party/suyu",
        headers,
    ]
    inc_flags = ["-I" + str(path.resolve()) for path in includes]
    base_flags = [cxx, "-std=c++20", "-include", ENV_ON_H, "-O1", "-Wall", "-Wextra", "-Werror",
                  "-Wno-missing-field-initializers", "-DVK_NO_PROTOTYPES", "-DMKWVK_INCLUDES=2", *inc_flags]

    with tempfile.TemporaryDirectory(prefix="vk-mesh-fast-") as tmp:
        tmp = Path(tmp)
        for name, text in (("shader_test", shader_cpp_text), ("bank_test", bank_cpp_text),
                           ("null_sampler_test", null_sampler_cpp_text)):
            cpp = tmp / f"{name}.cpp"
            exe = tmp / f"{name}.exe"
            cpp.write_text(text, encoding="utf-8")
            r = subprocess.run([*base_flags, str(cpp), "-o", str(exe)], capture_output=True, text=True)
            if r.returncode:
                raise SystemExit(f"FAIL compiling {name}:\n{r.stdout}\n{r.stderr}")
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            if r.returncode:
                raise SystemExit(f"FAIL running {name}:\n{r.stdout}\n{r.stderr}")
            print(r.stdout.strip())

    print("PASS: RX_VK_MESH_FAST unit checks passed")


if __name__ == "__main__":
    main()
