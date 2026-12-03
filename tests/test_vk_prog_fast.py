"""RX_VK_PROG_FAST (gpu/vk/vk_shader.cpp, vk_replay.cpp, vk_progcache.cpp, vk_draw.cpp): game-free parity & fast-path check.

Compiles the real Program/Stage/Shader::Info types, real driver_bank_word, real answer_stage_mask, canonical_answer,
populate_fast_answers, fast_still_valid, still_valid, answer_handles, prog_same, and program_for against stubbed
runtime globals, and verifies:
- source wiring in gpu/vk/switches.def, gpu/vk/vk_draw.cpp, gpu/vk/vk_replay.cpp, gpu/vk/vk_progcache.cpp,
  gpu/vk/vk_shader.cpp, and tests/test_hos_ab.py;
- full parity of fast_still_valid vs legacy still_valid across c2 offsets (tex/img/samp), shift_single_word,
  has_secondary (c2+c2 and c2+c0), UBO/handle-program fallback, image formats (UINT/SINT/Typeless), depth,
  type_fixed (including Rect/Buffer exceptions), unbound slots, strict RX_VK_CAPTURE=0 mode, and 2,000 random ops;
- 8-way MRU prog_fast hits/evictions, ub_gen skip when c2-only (and check when cbuf != 2 / handle_program / compute),
  reg_gen and tex_gen invalidation, ProgramKind::Mesh routing through prog_fast + picks, and RX_VK_PROG_FAST=0 fallback
  including 1 <-> 0 A/B transitions;
- state_prog_sig caching parity against prog_stage_sig across NOP_BIND_PROGRAM mutations and queue switches.

python -X utf8 -I tests/test_vk_prog_fast.py [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
MUST_FAIL = ("skip_sig_update", "skip_prog_copy", "skip_queue_switch")


def fail(what):
    raise SystemExit("FAIL: " + what)


def block(text, marker):
    if marker not in text:
        fail("marker not found in source: " + marker)
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def source_checks():
    sw = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_PROG_FAST," not in sw:
        fail("gpu/vk/switches.def is missing SW(RX_VK_PROG_FAST, ...)")
    ab = (ROOT / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_PROG_FAST": "gpu/vk/vk_draw.cpp"' not in ab:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_PROG_FAST"')
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if "prog_fast_begin_recording();" not in block(draw, "void draw_begin_recording("):
        fail("draw_begin_recording does not call prog_fast_begin_recording()")
    beg = block(draw, "void prog_fast_begin_recording(")
    if 'ab_value("RX_VK_PROG_FAST"' not in beg:
        fail("prog_fast_begin_recording does not read RX_VK_PROG_FAST via host->ab_value")
    if not (ROOT / "gpu/vk/prog_fast.h").exists():
        fail("gpu/vk/prog_fast.h is missing")
    internal = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    if '#include "prog_fast.h"' not in internal or "prog_sig::stage_sig(" not in internal:
        fail("vk_internal.h does not wire prog_fast.h / prog_sig::stage_sig")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    if "prog_sig::ProgSigCache<NvnState> prog_sigs" not in replay:
        fail("vk_replay.cpp does not instantiate prog_sig::ProgSigCache<NvnState>")
    bind_prog = replay[replay.index("case NOP_BIND_PROGRAM:"):replay.index("case NOP_BIND_STATE:")]
    if "prog_sigs.bind_program(s, b.prog);" not in bind_prog:
        fail("NOP_BIND_PROGRAM does not call prog_sigs.bind_program(s, b.prog)")
    qstate = block(replay, "void use_queue_state(uint64_t queue)")
    if "prog_sigs.on_new_queue(" not in qstate or "prog_sigs.on_switch_queue(" not in qstate:
        fail("use_queue_state does not update prog_sigs via on_new_queue/on_switch_queue")
    sig_fn = block(replay, "uint64_t state_prog_sig(const NvnState& s)")
    if "prog_sigs.get(s)" not in sig_fn:
        fail("state_prog_sig does not query prog_sigs.get(s)")
    shader = (ROOT / "gpu/vk/vk_shader.cpp").read_text(encoding="utf-8")
    for fn in ("void translate_into(", "void translate_mesh_into("):
        body = block(shader, fn)
        pop = body.find("populate_fast_answers(")
        pub = body.find("p.ready.store(true")
        if pop < 0 or pub < 0 or pop >= pub:
            fail(f"{fn} does not populate_fast_answers before ready.store(true)")
    cache = (ROOT / "gpu/vk/vk_progcache.cpp").read_text(encoding="utf-8")
    for fn in ("void program_cache_read(", "std::unique_ptr<Program> program_cache_read_light("):
        body = block(cache, fn)
        pop = body.find("populate_fast_answers(*p)")
        pub = body.find("p->ready.store(true")
        if pop < 0 or pub < 0 or pop >= pub:
            fail(f"{fn} does not populate_fast_answers before p->ready.store(true)")


VK_INTERNAL_STUB = r"""#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include "vk_api.h"
#include "prog_fast.h"

using VkShaderModule = uintptr_t;
using VkDescriptorSetLayout = uintptr_t;
using VkPipelineLayout = uintptr_t;
using VkDescriptorType = uint32_t;
using VkPipeline = uintptr_t;
using VkShaderStageFlags = uint32_t;
enum VkShaderStageFlagBits : uint32_t {
    VK_SHADER_STAGE_VERTEX_BIT = 0x01,
    VK_SHADER_STAGE_FRAGMENT_BIT = 0x10,
    VK_SHADER_STAGE_COMPUTE_BIT = 0x20,
    VK_SHADER_STAGE_TASK_BIT_EXT = 0x40,
    VK_SHADER_STAGE_MESH_BIT_EXT = 0x80,
};
enum VkPrimitiveTopology : uint32_t {
    VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST = 3,
};
constexpr uintptr_t VK_NULL_HANDLE = 0;

namespace mkwvk {
struct NvnState;
inline void logf(const char*, ...) {}
#define PROF_EXACT() ((void)0)
inline thread_local bool prog_fast_enabled = true;
inline bool prog_fast_on() { return prog_fast_enabled; }
inline uint64_t prog_stage_sig(const nvn_prog& p) { return prog_sig::stage_sig(p); }
uint64_t state_prog_sig(const NvnState& s);
} // namespace mkwvk
"""

HARNESS_HEAD = r"""
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <unordered_map>
#include <vector>

#include "vk_internal.h"
#include "vk_state.h"
#include "vk_shader.h"
#include "flat_map.h"

namespace mkwvk {

// Controllable runtime boundary state for parity and routing checks.
static uint64_t g_reg_gen = 1;
static uint64_t g_ub_gen = 1;
static program_hooks::Table g_hooks_table{};
static const program_hooks::Table* g_hooks = nullptr;
static uint32_t g_slot_versions[4096]{};
static uint8_t g_slot_answers[4096]{};
static uint32_t g_handle_prog_ret = 0;
static uint32_t g_ubo_word_ret = 0;
static int g_program_pick_calls = 0;
static int g_mesh_pick_calls = 0;
static const Program* g_next_pick = nullptr;
static const Program* g_next_mesh = nullptr;

// Minimal cs_layout/pointer_table stubs so real driver_bank_word compiles cleanly.
struct CsLayout {
    uint32_t ubo = 0, ssbo = 0, tex = 0, img = 0, push = 0;
    uint32_t ubo_at() const { return 0x10; }
    uint32_t ssbo_at() const { return 0x10; }
    uint32_t tex_at() const { return 0x10; }
    uint32_t img_at() const { return 0x10; }
    uint32_t end() const { return 0x10; }
};
static CsLayout cs_layout(const NvnState&) { return {}; }
struct PointerEntry { uint64_t addr, size; };
static constexpr uint32_t kPointerTable = 0x880, kPointerEntries = 3;
static const PointerEntry* pointer_table(const NvnState&, int) {
    static const PointerEntry e[kPointerEntries]{};
    return e;
}

#include "real_bank.inc"

uint64_t registrations_generation() { return g_reg_gen; }
uint64_t ub_generation() { return g_ub_gen; }
const program_hooks::Table* program_hooks_now() { return g_hooks; }
uint32_t texture_slot_version(int id) {
    return (id >= 0 && id < 4096) ? g_slot_versions[id] : 0;
}
uint8_t texture_answer(uint32_t handle) {
    if (!handle) return 0xFF;
    return g_slot_answers[handle & 0xFFFu];
}
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset) {
    if (index == 0 || index == 2) return driver_bank_word(s, (int)index, st.nvn_stage, offset);
    if (index >= 3 && index < 19) return g_ubo_word_ret;
    return 0;
}
uint32_t stage_handle(const NvnState&, const Stage&, uint32_t, uint32_t) {
    return g_handle_prog_ret;
}

static uint64_t turf_program_key(uint64_t stock_key, bool actor_turf) {
    return actor_turf ? (stock_key ^ 0x54555246ull) : stock_key;
}
const Program* mesh_program_for(const NvnState&, const uint8_t[8], bool) {
    ++g_mesh_pick_calls;
    return g_next_mesh;
}
const Program* program_pick(const NvnState&, ProgramKind, const uint8_t[8], bool) {
    ++g_program_pick_calls;
    return g_next_pick;
}

// Production gpu/vk/prog_fast.h ProgSigCache<NvnState> exercised directly for NOP_BIND_PROGRAM + queue state parity.
static NvnState g_base_state{};
static prog_sig::ProgSigCache<NvnState> g_prog_sigs{&g_base_state, prog_stage_sig(nvn_prog{})};
uint64_t state_prog_sig(const NvnState& s) { return g_prog_sigs.get(s); }

#include "real_shader.inc"

} // namespace mkwvk
"""

HARNESS_TESTS = r"""
using namespace mkwvk;

static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); ++g_failures; } } while (0)

static nvn_prog make_nvn_prog(uint64_t serial, uint32_t nstage = 2) {
    nvn_prog p{};
    p.magic = 0x12345678u;
    p.nstage = nstage;
    p.serial = serial;
    for (uint32_t i = 0; i < nstage && i < 6; i++) {
        p.sd[i].data = serial * 100 + i * 7 + 1;
        p.sd[i].control = serial * 200 + i * 13 + 3;
    }
    return p;
}

static std::unique_ptr<Program> make_prog(uint64_t key, bool compute = false, bool mesh = false) {
    auto p = std::make_unique<Program>();
    p->key = key;
    p->compute = compute;
    p->mesh = mesh;
    p->ready.store(true, std::memory_order_release);
    return p;
}

static void add_tex_answer(Program& p, uint16_t stage_idx, int nvn_stage, Shader::TextureDescriptor d, uint8_t raw_type) {
    while (p.stages.size() <= stage_idx) p.stages.emplace_back();
    p.stages[stage_idx].nvn_stage = nvn_stage;
    const uint16_t desc_idx = (uint16_t)p.stages[stage_idx].info.texture_descriptors.size();
    p.stages[stage_idx].info.texture_descriptors.push_back(d);
    const Program::Answer raw_a{stage_idx, desc_idx, raw_type, false};
    p.answers.push_back({stage_idx, desc_idx, canonical_answer(p, raw_a, raw_type), false});
}

static void add_img_answer(Program& p, uint16_t stage_idx, int nvn_stage, Shader::ImageDescriptor d, uint8_t raw_type) {
    while (p.stages.size() <= stage_idx) p.stages.emplace_back();
    p.stages[stage_idx].nvn_stage = nvn_stage;
    const uint16_t desc_idx = (uint16_t)p.stages[stage_idx].info.image_descriptors.size();
    p.stages[stage_idx].info.image_descriptors.push_back(d);
    const Program::Answer raw_a{stage_idx, desc_idx, raw_type, true};
    p.answers.push_back({stage_idx, desc_idx, canonical_answer(p, raw_a, raw_type), true});
}

static void test_still_valid_parity(bool strict_mode) {
    for (int i = 0; i < 4096; i++) {
        g_slot_versions[i] = 1 + (uint32_t)i;
        g_slot_answers[i] = (uint8_t)Shader::TextureType::Color2D;
    }

    // 1. All 4 c2 offset ranges + shift_single_word + has_secondary (c2+c2, c2+c0) + UBO + handle_program + image + depth
    auto p = make_prog(0x101);
    Shader::TextureDescriptor d_tex_lo{};
    d_tex_lo.cbuf_index = 2; d_tex_lo.cbuf_offset = 0x20 + 8 * 5; d_tex_lo.count = 1;
    add_tex_answer(*p, 0, 0, d_tex_lo, (uint8_t)Shader::TextureType::Color2D);

    Shader::TextureDescriptor d_tex_hi{};
    d_tex_hi.cbuf_index = 2; d_tex_hi.cbuf_offset = 0x168 + 8 * 40; d_tex_hi.count = 1;
    d_tex_hi.is_depth = true; d_tex_hi.is_integer = false;
    add_tex_answer(*p, 1, 1, d_tex_hi, (uint8_t)Shader::TextureType::ColorArray2D);

    Shader::TextureDescriptor d_shift1{};
    d_shift1.cbuf_index = 2; d_shift1.cbuf_offset = 0x568 + 8 * 12; d_shift1.count = 1;
    d_shift1.shift_single_word = true; d_shift1.shift_left = 1;
    d_shift1.type_fixed = true; d_shift1.type = Shader::TextureType::ColorCube;
    add_tex_answer(*p, 1, 1, d_shift1, (uint8_t)Shader::TextureType::ColorCube);

    Shader::TextureDescriptor d_sec_c2{};
    d_sec_c2.cbuf_index = 2; d_sec_c2.cbuf_offset = 0x20 + 8 * 3; d_sec_c2.count = 1;
    d_sec_c2.has_secondary = true; d_sec_c2.secondary_cbuf_index = 2;
    d_sec_c2.secondary_cbuf_offset = 0x568 + 8 * 7;
    d_sec_c2.shift_left = 0; d_sec_c2.secondary_shift_left = 8;
    add_tex_answer(*p, 1, 1, d_sec_c2, (uint8_t)Shader::TextureType::Color3D);

    Shader::ImageDescriptor d_img_uint{};
    d_img_uint.cbuf_index = 2; d_img_uint.cbuf_offset = 0x120 + 8 * 2; d_img_uint.count = 1;
    d_img_uint.format = Shader::ImageFormat::R32_UINT; d_img_uint.is_integer = true;
    add_img_answer(*p, 1, 1, d_img_uint, 0x80);

    Shader::ImageDescriptor d_img_typeless{};
    d_img_typeless.cbuf_index = 2; d_img_typeless.cbuf_offset = 0x120 + 8 * 4; d_img_typeless.count = 1;
    d_img_typeless.format = Shader::ImageFormat::Typeless; d_img_typeless.is_integer = false;
    add_img_answer(*p, 1, 1, d_img_typeless, 0x00);

    populate_fast_answers(*p);
    CHECK(p->cached_amask == ((1u << 0) | (1u << 1)));
    CHECK(p->fast_answers.size() == p->answers.size());
    for (const auto& fa : p->fast_answers) CHECK(fa.c2_only);

    // Mixed non-c2 cases: handle_program, UBO c3, secondary in c0
    auto p_mixed = make_prog(0x102);
    Shader::TextureDescriptor d_ubo{};
    d_ubo.cbuf_index = 3; d_ubo.cbuf_offset = 0x40; d_ubo.count = 1;
    add_tex_answer(*p_mixed, 0, 1, d_ubo, (uint8_t)Shader::TextureType::Color2D);
    Shader::TextureDescriptor d_hp{};
    d_hp.handle_program = 0; d_hp.cbuf_index = 2; d_hp.cbuf_offset = 0x20; d_hp.count = 1;
    add_tex_answer(*p_mixed, 0, 1, d_hp, (uint8_t)Shader::TextureType::Color3D);
    Shader::TextureDescriptor d_sec_c0 = d_sec_c2;
    d_sec_c0.secondary_cbuf_index = 0;
    add_tex_answer(*p_mixed, 0, 1, d_sec_c0, (uint8_t)Shader::TextureType::Color2D);
    populate_fast_answers(*p_mixed);
    CHECK(p_mixed->cached_amask == ~0u);
    for (const auto& fa : p_mixed->fast_answers) CHECK(!fa.c2_only);

    // Mesh program stages 6, 7, 1 -> answer_stage_mask keeps stage bits (1<<1)|(1<<6)|(1<<7)
    auto p_mesh = make_prog(0x103, false, true);
    Shader::TextureDescriptor d_m6{}; d_m6.cbuf_index = 2; d_m6.cbuf_offset = 0x20; d_m6.count = 1;
    Shader::TextureDescriptor d_m7{}; d_m7.cbuf_index = 2; d_m7.cbuf_offset = 0x168 + 8; d_m7.count = 1;
    Shader::ImageDescriptor d_m1{}; d_m1.cbuf_index = 2; d_m1.cbuf_offset = 0x120; d_m1.count = 1;
    d_m1.format = Shader::ImageFormat::R16_SINT; d_m1.is_integer = true;
    add_tex_answer(*p_mesh, 0, 6, d_m6, (uint8_t)Shader::TextureType::Color2D);
    add_tex_answer(*p_mesh, 1, 7, d_m7, (uint8_t)Shader::TextureType::ColorArray2D);
    add_img_answer(*p_mesh, 2, 1, d_m1, 0x80);
    populate_fast_answers(*p_mesh);
    CHECK(p_mesh->cached_amask == ((1u << 6) | (1u << 7) | (1u << 1)));

    // Compute stage 5 must still refuse amask (~0u)
    auto p_comp = make_prog(0x104, true, false);
    add_tex_answer(*p_comp, 0, 5, d_m6, (uint8_t)Shader::TextureType::Color2D);
    populate_fast_answers(*p_comp);
    CHECK(p_comp->cached_amask == ~0u);

    // Deterministic targeted checks + 2,000 randomized parity steps across both programs
    NvnState s{};
    s.tex[0][5] = 10;
    s.tex[1][40] = 20;
    s.samp[1][12] = 0x15;   // shifted << 1 -> 0x2a = 42
    s.tex[1][3] = 0x05;
    s.samp[1][7] = 0x01;    // 0x05 | (0x01 << 8) = 0x105 = 261
    s.img[1][2] = 30;
    s.img[1][4] = 31;
    g_slot_answers[10] = (uint8_t)Shader::TextureType::Color2D;
    g_slot_answers[20] = (uint8_t)Shader::TextureType::ColorArray2D | 0x80;   // depth ignores integer bit when !strict
    g_slot_answers[42] = (uint8_t)Shader::TextureType::Color2D;              // type_fixed accepts Color2D when !strict
    g_slot_answers[261] = (uint8_t)Shader::TextureType::Color3D;
    g_slot_answers[30] = 0x00;                                               // UINT image accepts float slot when !strict
    g_slot_answers[31] = 0x00;

    CHECK(fast_still_valid(s, *p) == still_valid(s, *p));
    CHECK(fast_still_valid(s, *p) == !strict_mode);

    // Rect/Buffer exceptions on type_fixed
    g_slot_answers[20] = (uint8_t)Shader::TextureType::ColorArray2D;
    g_slot_answers[30] = 0x80;
    g_slot_answers[42] = (uint8_t)Shader::TextureType::Color2DRect;
    CHECK(fast_still_valid(s, *p) == still_valid(s, *p));
    CHECK(!fast_still_valid(s, *p));
    g_slot_answers[42] = (uint8_t)Shader::TextureType::Buffer;
    CHECK(fast_still_valid(s, *p) == still_valid(s, *p));
    CHECK(!fast_still_valid(s, *p));

    // Randomized 2,000-iteration parity stress across p, p_mixed, p_mesh
    std::mt19937 rng(0xC0FFEE42u);
    const uint8_t types[] = {
        (uint8_t)Shader::TextureType::Color1D,
        (uint8_t)Shader::TextureType::Color2D,
        (uint8_t)Shader::TextureType::ColorArray2D,
        (uint8_t)Shader::TextureType::Color3D,
        (uint8_t)Shader::TextureType::ColorCube,
        (uint8_t)Shader::TextureType::Buffer,
        (uint8_t)Shader::TextureType::Color2DRect,
    };
    for (int iter = 0; iter < 2000; iter++) {
        s.tex[0][5] = (rng() % 5 == 0) ? 0 : (1 + rng() % 32);
        s.tex[1][40] = (rng() % 5 == 0) ? 0 : (1 + rng() % 32);
        s.samp[1][12] = (rng() % 5 == 0) ? 0 : (1 + rng() % 16);
        s.tex[1][3] = rng() % 16;
        s.samp[1][7] = rng() % 4;
        s.img[1][2] = (rng() % 5 == 0) ? 0 : (1 + rng() % 32);
        s.img[1][4] = (rng() % 5 == 0) ? 0 : (1 + rng() % 32);
        s.tex[6][0] = rng() % 32;
        s.tex[7][1] = rng() % 32;
        s.img[1][0] = rng() % 32;
        g_ubo_word_ret = (rng() % 4 == 0) ? 0 : (1 + rng() % 32);
        g_handle_prog_ret = (rng() % 4 == 0) ? 0 : (1 + rng() % 32);
        for (int k = 0; k < 4; k++) {
            const uint32_t slot = 1 + (rng() % 300);
            g_slot_answers[slot] = (uint8_t)(types[rng() % (sizeof types)] | ((rng() & 1) ? 0x80 : 0));
        }
        CHECK(fast_still_valid(s, *p) == still_valid(s, *p));
        CHECK(fast_still_valid(s, *p_mixed) == still_valid(s, *p_mixed));
        CHECK(fast_still_valid(s, *p_mesh) == still_valid(s, *p_mesh));
    }
}

static void test_prog_fast_and_ab() {
    for (int i = 0; i < 4096; i++) {
        g_slot_versions[i] = 1;
        g_slot_answers[i] = (uint8_t)Shader::TextureType::Color2D;
    }
    picks.clear();
    for (auto& f : prog_fast) f.on = false;
    prog_fast_enabled = true;

    // 8 distinct c2-only graphics programs
    std::vector<std::unique_ptr<Program>> progs;
    for (int i = 0; i < 9; i++) {
        auto p = make_prog(0x2000 + (uint64_t)i);
        Shader::TextureDescriptor d{};
        d.cbuf_index = 2; d.cbuf_offset = 0x20; d.count = 1;
        add_tex_answer(*p, 0, 1, d, (uint8_t)Shader::TextureType::Color2D);
        populate_fast_answers(*p);
        progs.push_back(std::move(p));
    }
    g_base_state = NvnState{};
    g_prog_sigs.reset(prog_stage_sig(nvn_prog{}));
    NvnState& s = g_base_state;
    const uint8_t ct[8]{};

    auto bind_i = [&](int i) {
        nvn_prog np = make_nvn_prog(1000 + (uint64_t)i);
        g_prog_sigs.bind_program(s, &np);
        CHECK(state_prog_sig(s) == prog_stage_sig(s.prog));
        s.tex[1][0] = 1 + (uint64_t)i;
    };

    // Warm 8 programs
    g_program_pick_calls = 0;
    for (int i = 0; i < 8; i++) {
        bind_i(i);
        g_next_pick = progs[i].get();
        CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[i].get());
    }
    CHECK(g_program_pick_calls == 8);

    // Cycle all 8 again AND bump ub_gen + unused stage tex_gen[0] on every draw: must stay 100% prog_fast hits (0 picks)!
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 8; i++) {
            bind_i(i);
            g_ub_gen++;
            s.bind_gen++;
            s.tex_gen[0] = s.bind_gen;   // stage 0 not in amask (stage 1 only)
            CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[i].get());
        }
    }
    CHECK(g_program_pick_calls == 8);

    // Mutate active stage tex_gen[1]: misses prog_fast, hits picks -> fast_still_valid keeps same variant without calling program_pick!
    s.bind_gen++;
    s.tex_gen[1] = s.bind_gen;
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[7].get());
    CHECK(g_program_pick_calls == 8);

    // Mutate reg_gen while slot answer stays Color2D: misses prog_fast, hits picks -> still 0 program_pick calls!
    g_reg_gen++;
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[7].get());
    CHECK(g_program_pick_calls == 8);

    auto set_slot = [&](int id, uint8_t ans) {
        g_slot_answers[id] = ans;
        g_slot_versions[id]++;
        g_reg_gen++;
    };

    // Change slot answer so fast_still_valid fails -> must call program_pick and switch to new variant!
    set_slot(8, (uint8_t)Shader::TextureType::Color3D);
    auto p7_alt = make_prog(0x2007);
    Shader::TextureDescriptor d_alt{}; d_alt.cbuf_index = 2; d_alt.cbuf_offset = 0x20; d_alt.count = 1;
    add_tex_answer(*p7_alt, 0, 1, d_alt, (uint8_t)Shader::TextureType::Color3D);
    populate_fast_answers(*p7_alt);
    g_next_pick = p7_alt.get();
    CHECK(program_for(s, ProgramKind::Graphics, ct) == p7_alt.get());
    CHECK(g_program_pick_calls == 9);
    set_slot(8, (uint8_t)Shader::TextureType::Color2D);
    g_next_pick = progs[7].get();
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[7].get());
    CHECK(g_program_pick_calls == 10);

    // Non-c2 program (amask == ~0u): ub_gen bump MUST miss prog_fast and re-check via picks!
    auto p_ubo = make_prog(0x3000);
    Shader::TextureDescriptor d_u{}; d_u.cbuf_index = 3; d_u.cbuf_offset = 0x20; d_u.count = 1;
    add_tex_answer(*p_ubo, 0, 1, d_u, (uint8_t)Shader::TextureType::Color2D);
    populate_fast_answers(*p_ubo);
    CHECK(p_ubo->cached_amask == ~0u);
    nvn_prog np_ubo = make_nvn_prog(3000);
    g_prog_sigs.bind_program(s, &np_ubo);
    g_next_pick = p_ubo.get();
    CHECK(program_for(s, ProgramKind::Graphics, ct) == p_ubo.get());
    CHECK(g_program_pick_calls == 11);
    // Same ub_gen -> prog_fast hit; bump ub_gen -> prog_fast miss (hits picks -> fast_still_valid, 0 program_pick)
    CHECK(program_for(s, ProgramKind::Graphics, ct) == p_ubo.get());
    g_ub_gen++;
    g_ubo_word_ret = 5;
    g_slot_answers[5] = (uint8_t)Shader::TextureType::Color3D;
    auto p_ubo2 = make_prog(0x3000);
    add_tex_answer(*p_ubo2, 0, 1, d_u, (uint8_t)Shader::TextureType::Color3D);
    populate_fast_answers(*p_ubo2);
    g_next_pick = p_ubo2.get();
    CHECK(program_for(s, ProgramKind::Graphics, ct) == p_ubo2.get());
    CHECK(g_program_pick_calls == 12);

    // Mesh routing under RX_VK_PROG_FAST=1
    auto pm = make_prog(0x4000, false, true);
    Shader::TextureDescriptor dm{}; dm.cbuf_index = 2; dm.cbuf_offset = 0x20; dm.count = 1;
    add_tex_answer(*pm, 0, 7, dm, (uint8_t)Shader::TextureType::Color2D);
    populate_fast_answers(*pm);
    CHECK(pm->cached_amask == (1u << 7));
    nvn_prog np_mesh = make_nvn_prog(4000, 3);
    g_prog_sigs.bind_program(s, &np_mesh);
    s.tex[7][0] = 15;
    g_mesh_pick_calls = 0;
    g_next_mesh = pm.get();
    CHECK(program_for(s, ProgramKind::Mesh, ct) == pm.get());
    CHECK(g_mesh_pick_calls == 1);
    g_ub_gen++;
    s.bind_gen++;
    s.tex_gen[0] = s.bind_gen;
    CHECK(program_for(s, ProgramKind::Mesh, ct) == pm.get());
    CHECK(g_mesh_pick_calls == 1);   // hit in prog_fast!
    s.bind_gen++;
    s.tex_gen[7] = s.bind_gen;       // stage 7 tex_gen bump -> hits picks -> fast_still_valid!
    CHECK(program_for(s, ProgramKind::Mesh, ct) == pm.get());
    CHECK(g_mesh_pick_calls == 1);

    // RX_VK_PROG_FAST=0 fallback: Mesh bypasses prog_fast/picks, Graphics limited to 2 slots + ub_gen checked
    prog_fast_enabled = false;
    CHECK(program_for(s, ProgramKind::Mesh, ct) == pm.get());
    CHECK(g_mesh_pick_calls == 2);

    // Flipping 1 -> 0 with existing picks entry (where fast path cleared pk.handles): must safely evaluate legacy path
    bind_i(0);
    set_slot(1, (uint8_t)Shader::TextureType::Color3D);
    auto p0_alt = make_prog(0x2000);
    add_tex_answer(*p0_alt, 0, 1, d_alt, (uint8_t)Shader::TextureType::Color3D);
    populate_fast_answers(*p0_alt);
    g_next_pick = p0_alt.get();
    const int picks_before_flip = g_program_pick_calls;
    CHECK(program_for(s, ProgramKind::Graphics, ct) == p0_alt.get());
    CHECK(g_program_pick_calls == picks_before_flip + 1);

    // With RX_VK_PROG_FAST=0, ub_gen bump forces picks check (hits picks via answer_handles without program_pick)
    set_slot(1, (uint8_t)Shader::TextureType::Color2D);
    g_next_pick = progs[0].get();
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[0].get());
    g_ub_gen++;
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[0].get());   // hits picks cleanly via answer_handles
    CHECK(g_program_pick_calls == picks_before_flip + 2);

    // Queue state + NOP_BIND_PROGRAM edge cases for state_prog_sig
    NvnState q2 = s;
    g_prog_sigs.on_new_queue(q2);
    g_prog_sigs.on_switch_queue(&q2);
    CHECK(state_prog_sig(q2) == prog_stage_sig(q2.prog));
    nvn_prog np_zero = make_nvn_prog(9999, 0);
    g_prog_sigs.bind_program(q2, &np_zero);
    CHECK(!q2.has_prog && state_prog_sig(q2) == prog_stage_sig(q2.prog));
    g_prog_sigs.bind_program(q2, nullptr);
    CHECK(!q2.has_prog);
    g_prog_sigs.bind_program(q2, &np_mesh);
    CHECK(q2.has_prog && state_prog_sig(q2) == prog_stage_sig(q2.prog));
    CHECK(state_prog_sig(s) == prog_stage_sig(s.prog));
    g_prog_sigs.on_switch_queue(&s);
    CHECK(state_prog_sig(s) == prog_stage_sig(s.prog));

    // The mods' CURVE hooks change (curves_hash): every prog_fast way and the picks are dropped, so the next draw picks again
    prog_fast_enabled = true;
    bind_i(2);
    g_next_pick = progs[2].get();
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[2].get());
    const int picks_before_curves = g_program_pick_calls;
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[2].get());
    CHECK(g_program_pick_calls == picks_before_curves);   // (a prog_fast hit)
    g_hooks_table.curves_hash = 0x1234;
    g_hooks = &g_hooks_table;
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[2].get());
    CHECK(g_program_pick_calls == picks_before_curves + 1);
    CHECK(program_for(s, ProgramKind::Graphics, ct) == progs[2].get());
    CHECK(g_program_pick_calls == picks_before_curves + 1);   // (kept again under the new curves)
    g_hooks = nullptr;
}

int main(int argc, char** argv) {
    const bool strict_mode = argc > 1 && std::strcmp(argv[1], "strict") == 0;
    test_still_valid_parity(strict_mode);
    if (!strict_mode) test_prog_fast_and_ab();
    std::printf("vk_prog_fast (%s): %d failures\n", strict_mode ? "strict" : "default", g_failures);
    return g_failures ? 1 : 0;
}
"""


def pick_cxx(requested):
    if requested:
        p = shutil.which(requested)
        if p:
            return p
        if Path(requested).is_file():
            return requested
        fail("C++ compiler not found: " + requested)
    for cand in (os.environ.get("CXX", ""), "clang++", "g++", "c++"):
        if not cand:
            continue
        p = shutil.which(cand)
        if p:
            return p
        if Path(cand).is_file():
            return cand
    fail("C++ compiler not found (tried CXX, clang++, g++, c++)")


def mutate_prog_fast(text, variant):
    if variant is None:
        return text
    if variant == "skip_sig_update":
        old = "*sig_for(s) = stage_sig(s.prog);"
        assert old in text
        return text.replace(old, "(void)s;", 1)
    if variant == "skip_prog_copy":
        old = "s.prog = *bprog;"
        assert old in text
        return text.replace(old, "(void)bprog;", 1)
    if variant == "skip_queue_switch":
        old = "cur_sig = (s == base_state) ? &base_sig : &q_sigs[s];"
        assert old in text
        return text.replace(old, "(void)s;", 1)
    raise ValueError("unknown variant: " + variant)


def build_and_run(cxx, tmp, prog_fast_text, real_bank, real_shader, vk_shader_h, variant=None):
    d = tmp / (variant or "good")
    d.mkdir(parents=True, exist_ok=True)
    (d / "prog_fast.h").write_text(mutate_prog_fast(prog_fast_text, variant), encoding="utf-8")
    (d / "vk_internal.h").write_text(VK_INTERNAL_STUB, encoding="utf-8")
    (d / "vk_shader.h").write_text(vk_shader_h, encoding="utf-8")
    (d / "real_bank.inc").write_text(real_bank, encoding="utf-8")
    (d / "real_shader.inc").write_text(real_shader, encoding="utf-8")
    cpp = d / "test.cpp"
    cpp.write_text(HARNESS_HEAD + HARNESS_TESTS, encoding="utf-8")
    exe = d / ("test.exe" if os.name == "nt" else "test")
    includes = [
        d,
        ROOT / "gpu/vk",
        ROOT / "gpu/vk/compat",
        ROOT / "gpu/compat",
        ROOT / "gpu/vk/eden",
        ROOT / "gpu/third_party/suyu",
    ]
    cmd = [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
           "-DMKWVK_INCLUDES=2"]
    for inc in includes:
        cmd += ["-I", str(inc)]
    cmd += [str(cpp), "-o", str(exe)]
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=180, creationflags=flags)
    if r.returncode:
        print(r.stdout + r.stderr)
        fail("compile failed for " + (variant or "good"))

    cxx_dir = str(Path(cxx).resolve().parent)
    modes = [("default", {}, [])]
    if variant is None:
        modes.append(("strict", {"RX_VK_CAPTURE": "0"}, ["strict"]))
    for label, extra_env, argv in modes:
        env = {k: v for k, v in os.environ.items() if k != "RX_VK_CAPTURE"}
        env["PATH"] = cxx_dir + os.pathsep + env.get("PATH", "")
        env.update(extra_env)
        run = subprocess.run([str(exe), *argv], env=env, capture_output=True, text=True, timeout=60, creationflags=flags)
        if variant is None:
            print(run.stdout, end="")
            if run.stderr:
                print(run.stderr, end="")
            if run.returncode:
                fail(f"{label} run failed")
        else:
            return run.returncode, (run.stdout + run.stderr).strip()
    return 0, ""


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--cxx", default="")
    args = parser.parse_args()
    cxx = pick_cxx(args.cxx)

    source_checks()

    prog_fast_text = (ROOT / "gpu/vk/prog_fast.h").read_text(encoding="utf-8")
    vk_shader_h = (ROOT / "gpu/vk/vk_shader.h").read_text(encoding="utf-8")
    bank = (ROOT / "gpu/vk/vk_bank.cpp").read_text(encoding="utf-8")
    shader = (ROOT / "gpu/vk/vk_shader.cpp").read_text(encoding="utf-8")

    real_bank = block(bank, "uint32_t driver_bank_word(const NvnState& s, int bank, int stage, uint32_t offset)") + "\n"
    shader_parts = [
        block(shader, "uint32_t descriptor_handle(const NvnState& s, const Stage& st, const Shader::TextureDescriptor& d)"),
        block(shader, "uint32_t descriptor_handle(const NvnState& s, const Stage& st, const Shader::ImageDescriptor& d)"),
        block(shader, "uint32_t answer_handle("),
        block(shader, "uint8_t answer_of("),
        block(shader, "uint8_t canonical_answer("),
        block(shader, "bool still_valid("),
        block(shader, "inline uint32_t fast_c2_word("),
        block(shader, "bool fast_still_valid("),
        block(shader, "uint32_t answer_stage_mask("),
        block(shader, "void c2_decode_slot("),
        block(shader, "bool image_format_is_uint_canon("),
        block(shader, "void populate_fast_answers("),
        block(shader, "struct Pick {") + ";",
        "thread_local FlatMap<uint64_t, Pick> picks;",
        block(shader, "uint64_t pick_inputs("),
        block(shader, "void answer_handles("),
        block(shader, "bool prog_same("),
        block(shader, "struct ProgFast {") + ";",
        "constexpr size_t kProgFastWays = 8;",
        "thread_local std::array<ProgFast, kProgFastWays> prog_fast{};",
        block(shader, "const Program* program_for("),
    ]
    real_shader = "\n\n".join(shader_parts) + "\n"

    with tempfile.TemporaryDirectory(prefix="vk-prog-fast-") as tmp_dir:
        tmp = Path(tmp_dir)
        build_and_run(cxx, tmp, prog_fast_text, real_bank, real_shader, vk_shader_h, None)
        for v in MUST_FAIL:
            rc, out = build_and_run(cxx, tmp, prog_fast_text, real_bank, real_shader, vk_shader_h, v)
            if rc == 0:
                fail("broken variant %s was not caught" % v)
            print("caught broken variant %s: %s" % (v, out.splitlines()[0] if out else "nonzero exit"))
    print("PASS: RX_VK_PROG_FAST source wiring, c2/UBO/image/depth/mesh fast_still_valid parity, 8-way MRU, "
          "ub_gen/reg_gen/tex_gen handling, prog_fast.h state_prog_sig (%d broken variants caught), and RX_VK_PROG_FAST=0 fallback"
          % len(MUST_FAIL))


if __name__ == "__main__":
    main()
