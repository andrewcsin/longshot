"""RX_VK_DRAW_SELF_FAST (Wave 5A): source wiring, per-recording HOS_AB toggle, and C++ parity + broken-variant checks.

Cuts real production functions/blocks from gpu/vk/{vk_draw.cpp,vk_temporal.cpp,vk_fsr3_inputs.cpp,upscale_route.cpp,vk_replay.cpp}
and tests:
- gp_table_check_log 4096-draw steady_clock sampling + final bypass
- desc_slots_kept reg_gen fast path + samp/destroy/fp_dummy/slot mutation detection
- single desc_slots_kept evaluation (slots_ok), program_writes_ssbo TLS sidecar cache, ubo_delta copy-skip parity
- lock-free atomic (fast_cam_frame, fast_cam_area) scene-draw fast-exit & every cam.valid=false invalidation
- upscale_route::wanted() per-recording QPC cache + new want() detection + kWantNs expiry
- Targets + bare_targets + color_types_of per-rt_serial/viewport cache parity across HOS_AB flips
- NOP_BIND_BUFS & NOP_BIND_TEX/SAMP/IMG short payload copy parity without 280B memset or payload_short
- broken-variant mutation tests that must fail

python -X utf8 -I tests/test_vk_draw_self_fast.py [--cxx clang++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def fail(what):
    raise SystemExit("FAIL: " + what)


def source_checks():
    switches = (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if not re.search(r'^SW\(RX_VK_DRAW_SELF_FAST,\s*kill,\s*bool,', switches, re.M):
        fail("gpu/vk/switches.def missing SW(RX_VK_DRAW_SELF_FAST, kill, bool, ...)")

    internal_h = (ROOT / "gpu/vk/vk_internal.h").read_text(encoding="utf-8")
    if "bool draw_self_fast_on();" not in internal_h:
        fail("gpu/vk/vk_internal.h missing bool draw_self_fast_on();")

    shader_h = (ROOT / "gpu/vk/vk_shader.h").read_text(encoding="utf-8")
    prog_body = block(shader_h, "struct Program {")
    if "writes_ssbo" in prog_body:
        fail("gpu/vk/vk_shader.h must not add writes_ssbo to Program (keep sizeof(Program) unchanged)")

    hos_ab = (ROOT / "tests/test_hos_ab.py").read_text(encoding="utf-8")
    if '"RX_VK_DRAW_SELF_FAST": "gpu/vk/vk_draw.cpp"' not in hos_ab:
        fail("tests/test_hos_ab.py WIRED missing RX_VK_DRAW_SELF_FAST")

    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    fast_begin = block(draw, "void draw_self_fast_begin_recording()")
    if 'env_on_or("RX_VK_DRAW_SELF_FAST", 1)' not in fast_begin or 'ab_value("RX_VK_DRAW_SELF_FAST"' not in fast_begin:
        fail("draw_self_fast_begin_recording() does not sample RX_VK_DRAW_SELF_FAST with default 1 and host->ab_value")

    begin_rec = block(draw, "void draw_begin_recording(int slot, VkCommandBuffer cmd, uint64_t value)")
    if "draw_self_fast_begin_recording();" not in begin_rec or "upscale_route::begin_recording();" not in begin_rec:
        fail("draw_begin_recording() must invoke draw_self_fast_begin_recording() and upscale_route::begin_recording()")
    if "bare_targets_serial = ~0ull;" not in begin_rec:
        fail("draw_begin_recording() must reset bare_targets_serial when submission value changes")

    gp_log = block(draw, "void gp_table_check_log(bool final)")
    if "draw_self_fast_on()" not in gp_log or "4095" not in gp_log:
        fail("gp_table_check_log() missing draw_self_fast_on() / 4095 sampling")

    kept = block(draw, "bool desc_slots_kept(const DescBound& k, uint64_t reg_gen)")
    if kept.index("k.samp") > kept.index("k.reg == reg_gen") or kept.index("k.destroy") > kept.index("k.reg == reg_gen"):
        fail("desc_slots_kept() must check k.samp and k.destroy before k.reg == reg_gen")

    draw_fn = block(draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d)")
    if draw_fn.count("desc_slots_kept(") != 1:
        fail("draw() should call desc_slots_kept() exactly once via slots_ok")
    for needle in ("desc_slotgen_cached()", "program_writes_ssbo(p)", "targets_ref(s)", "cached_color_types"):
        if needle not in draw_fn:
            fail("draw() missing " + needle)

    temporal = (ROOT / "gpu/vk/vk_temporal.cpp").read_text(encoding="utf-8")
    tnote = block(temporal, "void temporal_note_scene_draw(")
    if tnote.index("fast_cam_frame") > tnote.index("std::lock_guard"):
        fail("vk_temporal.cpp: fast_cam_frame check must precede std::lock_guard")
    for fn_sig in ("bool stretch(", "void fg_inputs(", "bool temporal_upscale("):
        fn_body = block(temporal, fn_sig)
        if "s.cam.valid = false;" not in fn_body or "s.fast_cam_frame.store(~0ull" not in fn_body:
            fail(f"vk_temporal.cpp {fn_sig} clears s.cam.valid without invalidating s.fast_cam_frame")

    fsr3 = (ROOT / "gpu/vk/vk_fsr3_inputs.cpp").read_text(encoding="utf-8")
    fnote = block(fsr3, "void note_scene_draw(")
    if fnote.index("fast_cam_frame") > fnote.index("std::lock_guard"):
        fail("vk_fsr3_inputs.cpp: fast_cam_frame check must precede std::lock_guard")
    fprep = block(fsr3, "bool prepare(")
    if "s.fast_cam_frame.store(~0ull" not in fprep:
        fail("vk_fsr3_inputs.cpp prepare() must invalidate s.fast_cam_frame")

    route = (ROOT / "gpu/vk/upscale_route.cpp").read_text(encoding="utf-8")
    if "draw_self_fast_on()" not in block(route, "bool wanted()"):
        fail("upscale_route.cpp wanted() missing draw_self_fast_on() gate")

    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    if "read_bind_bufs(a, avail)" not in replay or "read_bind_handles(a, avail, b)" not in replay:
        fail("vk_replay.cpp missing read_bind_bufs / read_bind_handles")


def build_cuts():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    temporal = (ROOT / "gpu/vk/vk_temporal.cpp").read_text(encoding="utf-8")
    fsr3 = (ROOT / "gpu/vk/vk_fsr3_inputs.cpp").read_text(encoding="utf-8")
    route = (ROOT / "gpu/vk/upscale_route.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")

    # 1. gp_table_check_log (cut up to `next = now + ...` so we count steady_clock calls cleanly)
    gp_head = between(draw, "void gp_table_check_log(bool final) {", "    uint64_t c[5];")
    gp_head = gp_head.replace("std::chrono::steady_clock::now()", "fake_steady_now()")
    gp_head += "    (void)mode;\n    g_gp_checked++;\n}\n"

    # 2. desc_slots_kept, DescBound, program_writes_ssbo, reuse/copy-skip blocks
    desc_bound = block(draw, "struct DescBound {") + ";\n"
    desc_kept = block(draw, "bool desc_slots_kept(const DescBound& k, uint64_t reg_gen)")
    writes_ssbo = between(draw, "struct WritesSsboCache {", "void draw_self_fast_begin_recording()")

    reuse_block = between(draw, "    const bool reuse_base =", "    if (p.fallback && !same_desc")
    # Remove dump_on() / watched() / dw().build_id dependencies? No, we provide tiny stubs for them!
    copy_skip_sampled = between(draw, "    if (!same_desc && (!ubo_delta || !cmd_fast_on()))", "    if (!same_desc) {\n        cb.desc.valid")
    copy_skip_fp = between(draw, "        cb.desc.fp_on = desc_fp_on;", "        desc_stages_record(")

    # 3. Targets, color_types_of, targets_ref, bare_targets, draw target resolution block
    targets_struct = block(draw, "struct Targets {") + ";\n"
    color_types_fn = block(draw, "void color_types_of(const Targets& at, uint8_t types[8])")
    targets_cache_block = between(draw, "thread_local uint64_t targets_serial =", "/// Whether the targets of a draw")
    draw_targets_block = between(draw, "    const Targets* at_ptr = nullptr;", "    if (!at.width || !at.height) SKIP_HERE();")

    # 4. temporal_note_scene_draw + fsr3 note_scene_draw
    t_note = block(temporal, "void temporal_note_scene_draw(")
    f_note = block(fsr3, "void note_scene_draw(")
    stretch_fn = block(temporal, "bool stretch(")
    fg_fn = block(temporal, "void fg_inputs(")
    up_fn = block(temporal, "bool temporal_upscale(")
    prep_fn = block(fsr3, "bool prepare(")
    t_stretch_inv = between(stretch_fn, "    s.cam.valid = false;   // (each frame's own camera)", "    if (!stretch_record(")
    t_fg_inv = between(fg_fn, "    const Camera cam = s.cam;\n    if (!temporal_off())", "    struct SkinsDone")
    t_up_inv = between(up_fn, "    const Camera cam = s.cam;\n    s.cam.valid = false;", "    struct SkinsDone")
    f_prep_inv = between(prep_fn, "    const Camera cam = s.cam;\n    s.cam.valid = false;", "    if (!in || !in_view)")

    # 5. upscale_route
    ur_tls = between(route, "thread_local bool want_cached =", "std::mutex mu;")
    ur_fns = (between(route, "void want()", "void note_scene(")
              .replace("now_ns()", "fake_ur_now_ns()"))
    ur_wanted = ur_tls + ur_fns

    # 6. vk_replay bind readers
    rb_bufs = block(replay, "nvn_p_bind_bufs read_bind_bufs(")
    rb_handles = block(replay, "void read_bind_handles(")

    return {
        "GP_CHECK": gp_head,
        "DESC_BOUND": desc_bound,
        "DESC_KEPT": desc_kept,
        "WRITES_SSBO": writes_ssbo,
        "REUSE_BLOCK": reuse_block,
        "COPY_SKIP_SAMPLED": copy_skip_sampled,
        "COPY_SKIP_FP": copy_skip_fp,
        "TARGETS_STRUCT": targets_struct,
        "COLOR_TYPES_FN": color_types_fn,
        "TARGETS_CACHE": targets_cache_block,
        "DRAW_TARGETS": draw_targets_block,
        "T_NOTE": t_note,
        "F_NOTE": f_note,
        "T_STRETCH_INV": t_stretch_inv,
        "T_FG_INV": t_fg_inv,
        "T_UP_INV": t_up_inv,
        "F_PREP_INV": f_prep_inv,
        "UR_WANTED": ur_wanted,
        "RB_BUFS": rb_bufs,
        "RB_HANDLES": rb_handles,
    }


FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #cond); g_fail++; } } while (0)

// ---- Minimal Vulkan & Shader stubs ----
using VkBuffer = uint64_t;
using VkImage = uint64_t;
using VkImageView = uint64_t;
using VkDeviceAddress = uint64_t;
using VkCommandBuffer = uint64_t;
constexpr uint64_t VK_NULL_HANDLE = 0;

enum VkFormat {
    VK_FORMAT_UNDEFINED = 0,
    VK_FORMAT_R8_UINT = 13,
    VK_FORMAT_R8_SINT = 14,
    VK_FORMAT_R8G8_UINT = 20,
    VK_FORMAT_R8G8_SINT = 21,
    VK_FORMAT_R8G8B8A8_UINT = 41,
    VK_FORMAT_R8G8B8A8_SINT = 42,
    VK_FORMAT_A2B10G10R10_UINT_PACK32 = 62,
    VK_FORMAT_R16_UINT = 74,
    VK_FORMAT_R16_SINT = 75,
    VK_FORMAT_R16G16_UINT = 81,
    VK_FORMAT_R16G16_SINT = 82,
    VK_FORMAT_R16G16B16A16_UINT = 95,
    VK_FORMAT_R16G16B16A16_SINT = 96,
    VK_FORMAT_R16G16B16A16_SFLOAT = 97,
    VK_FORMAT_R32_UINT = 98,
    VK_FORMAT_R32_SINT = 99,
    VK_FORMAT_R32G32_UINT = 101,
    VK_FORMAT_R32G32_SINT = 102,
    VK_FORMAT_R32G32B32A32_UINT = 107,
    VK_FORMAT_R32G32B32A32_SINT = 108,
    VK_FORMAT_B10G11R11_UFLOAT_PACK32 = 122,
    VK_FORMAT_D32_SFLOAT = 126,
    VK_FORMAT_BC1_RGB_UNORM_BLOCK = 131,
    VK_FORMAT_BC7_SRGB_BLOCK = 146,
};
enum VkSampleCountFlagBits { VK_SAMPLE_COUNT_1_BIT = 1 };
enum VkImageAspectFlagBits {
    VK_IMAGE_ASPECT_COLOR_BIT = 1,
    VK_IMAGE_ASPECT_DEPTH_BIT = 2,
    VK_IMAGE_ASPECT_STENCIL_BIT = 4,
};
enum VkImageLayout {
    VK_IMAGE_LAYOUT_UNDEFINED = 0,
    VK_IMAGE_LAYOUT_GENERAL = 1,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL = 3,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4,
};
enum class ViewUse { Attachment };
namespace Shader {
enum class AttributeType : uint8_t { Float = 0, SignedInt = 1, UnsignedInt = 2 };
namespace Backend::SPIRV {
inline uint64_t graphics_table_loads = 1;
}
}

static bool g_fast_on = true;
bool draw_self_fast_on() { return g_fast_on; }
#define draw_self_fast_mode g_fast_on

// ---- gp_table_check_log clock spy ----
static int g_steady_calls = 0;
static int g_gp_checked = 0;
static int64_t g_fake_steady_s = 0;
static std::chrono::steady_clock::time_point fake_steady_now() {
    g_steady_calls++;
    return std::chrono::steady_clock::time_point(std::chrono::seconds(g_fake_steady_s));
}
static int draw_overhead_lean_mode = 0;   // (RX_VK_DRAW_OVERHEAD_LEAN: 1 samples this call at the draw already)
@GP_CHECK@

// ---- Replay NVN bind structs & payload_short spy ----
struct NVNbufferRange { uint64_t address; uint64_t size; };
struct nvn_p_bind_bufs { int32_t ssbo, stage, first, n; uint64_t src; NVNbufferRange r[16]; };
struct nvn_p_bind_handles { int32_t stage, first, n, pad_; uint64_t src; uint64_t h[32]; };

static int g_payload_short_calls = 0;
[[gnu::noinline]] void payload_short(void* v, const uint8_t* a, uint32_t bytes) {
    g_payload_short_calls++;
    std::memcpy(v, a, bytes);
}
template <class T>
T payload(const uint8_t* a, uint32_t bytes) {
    T v{};
    if (bytes >= sizeof v) std::memcpy(&v, a, sizeof v);
    else payload_short(&v, a, bytes);
    return v;
}
@RB_BUFS@
@RB_HANDLES@

// ---- Descriptor reuse / ubo_delta / writes_ssbo stubs & real cuts ----
struct Desc { bool is_written = false; };
struct Info { std::vector<Desc> storage_buffers_descriptors; };
struct Stage { int nvn_stage = 0; Info info; };
static int g_ssbo_scans = 0;
struct StageVec : std::vector<Stage> {
    using std::vector<Stage>::vector;
    StageVec& operator=(std::initializer_list<Stage> il) { std::vector<Stage>::operator=(il); return *this; }
    auto begin() const { g_ssbo_scans++; return std::vector<Stage>::begin(); }
    auto end() const { return std::vector<Stage>::end(); }
};
struct Program {
    uint64_t key = 0;
    bool fallback = false;
    StageVec stages;
};
@WRITES_SSBO@

@DESC_BOUND@
static uint64_t g_samp_gen = 1, g_destroy_gen = 1;
static uint32_t g_slot_vers[256]{};
static int g_slot_ver_calls = 0;
uint64_t sampler_registrations_generation() { return g_samp_gen; }
uint64_t texture_destroy_generation() { return g_destroy_gen; }
uint32_t texture_slot_version(int id) {
    g_slot_ver_calls++;
    return (id >= 0 && id < 256) ? g_slot_vers[id] : 0;
}

static int g_desc_slots_kept_calls = 0;
@DESC_KEPT@

static bool desc_slots_kept_spy(const DescBound& k, uint64_t reg_gen) {
    g_desc_slots_kept_calls++;
    return desc_slots_kept(k, reg_gen);
}

// Tracked vector wrapper to verify gfx_sampled() and cb.desc.fp vector copies are actually skipped on ubo_delta
struct TrackedTexVec : std::vector<const void*> {
    using std::vector<const void*>::vector;
    static inline int copies = 0;
    TrackedTexVec& operator=(const TrackedTexVec& o) { copies++; std::vector<const void*>::operator=(o); return *this; }
};
static TrackedTexVec g_draw_sampled, g_gfx_sampled;
static TrackedTexVec& draw_sampled() { return g_draw_sampled; }
static TrackedTexVec& gfx_sampled() { return g_gfx_sampled; }

static std::vector<uint64_t> g_desc_fp;
static std::vector<uint64_t>& desc_fp() { return g_desc_fp; }
static bool g_desc_fp_dummy = false;
static uint64_t g_desc_samp_seen = 0, g_desc_destroy_seen = 0;
#define desc_fp_dummy g_desc_fp_dummy
#define desc_samp_seen g_desc_samp_seen
#define desc_destroy_seen g_desc_destroy_seen

struct NvnStateLite {
    uint64_t bind_gen = 1;
    uint64_t tex_gen[8]{}, ssbo_gen[8]{}, ubo_gen[8]{};
};
static const uint64_t* state_ubo_gen(const NvnStateLite& s) { return s.ubo_gen; }
static bool desc_stages_match(const DescBound& k, const NvnStateLite& s, const Program&, bool allow_ubo_diff) {
    for (int i = 0; i < 8; i++) {
        if (!(k.stage_mask & (1u << i))) continue;
        if (k.tex_gen[i] != s.tex_gen[i] || k.ssbo_gen[i] != s.ssbo_gen[i]) return false;
        if (!allow_ubo_diff && k.ubo_gen[i] != state_ubo_gen(s)[i]) return false;
    }
    return true;
}
static void desc_stages_record(DescBound& k, const NvnStateLite& s, const Program& p) {
    k.stage_mask = 0;
    for (const Stage& st : p.stages) k.stage_mask |= (uint8_t)(1u << st.nvn_stage);
    for (int i = 0; i < 8; i++) k.tex_gen[i] = s.tex_gen[i], k.ssbo_gen[i] = s.ssbo_gen[i], k.ubo_gen[i] = s.ubo_gen[i];
}
struct DwStub {
    const Program* prog = nullptr;
    uint64_t build_id = 0;
    bool ubo_delta_safe = true;
    std::vector<int> ubo_entries{1};
};
static DwStub g_dw;
static DwStub& dw() { return g_dw; }
struct CbStub {
    DescBound desc;
    void reset() { desc.valid = false; }
};
static bool g_desc_delta_on = true;
static bool desc_delta_on() { return g_desc_delta_on; }
// (RX_VK_CMD_FAST, on by default since #2949: the gfx_sampled copy skipped on ubo_delta is its, not this switch's)
static bool g_cmd_fast_on = true;
static bool cmd_fast_on() { return g_cmd_fast_on; }
static bool dump_on() { return false; }
static bool watched(uint64_t) { return false; }
struct DummyVec : std::vector<const void*> {} g_depth_sampled;
static DummyVec& gfx_depth_sampled() { return g_depth_sampled; }

struct DrawEval {
    bool same_desc = false;
    bool ubo_delta = false;
};
static DrawEval eval_reuse_step(CbStub& cb, const NvnStateLite& s, const Program& p,
                                bool no_reuse, bool early_rebind, bool prev_depth_fb, bool may_depth_fb,
                                bool slotgen, uint64_t reg_gen, uint64_t ub_gen, uint64_t dgen,
                                bool desc_fp_on, bool pre_recorded) {
    // Route desc_slots_kept through spy inside REUSE_BLOCK
    const uint64_t pgen = 0;   // (the texture packs' generation: the same on every step here)
    #define desc_slots_kept desc_slots_kept_spy
@REUSE_BLOCK@
    #undef desc_slots_kept
    if (!same_desc && !ubo_delta) {
        static uint64_t seq = 0;
        g_dw.prog = &p;
        g_dw.build_id = ++seq;
        g_draw_sampled = {&p, (const void*)(uintptr_t)(seq + 1)};
        g_desc_fp = {seq * 10 + 1, seq * 10 + 2};
        g_desc_fp_dummy = false;
        g_desc_samp_seen = g_samp_gen;
        g_desc_destroy_seen = g_destroy_gen;
    }
    const Program* dummy_at_color = nullptr; (void)dummy_at_color;
    // Evaluate COPY_SKIP_SAMPLED
    auto gfx_depth_clear_noop = [&] {
        (void)0;
    };
    (void)gfx_depth_clear_noop;
    // Exact copy-skip cut (without temporal_pre_bloom body)
@COPY_SKIP_SAMPLED@
    if (!same_desc) {
        cb.desc.valid = false;
    }
    if (pre_recorded) cb.reset();
    if (!same_desc || pre_recorded) {
        cb.desc.valid = true;
        cb.desc.prog = &p;
        cb.desc.bind = s.bind_gen;
        cb.desc.reg = reg_gen;
        cb.desc.ub = ub_gen;
        cb.desc.dgen = dgen;
        cb.desc.depth_feedback = false;
        cb.desc.build_id = g_dw.build_id;
@COPY_SKIP_FP@
        desc_stages_record(cb.desc, s, p);
    }
    return {same_desc, ubo_delta};
}

// ---- Targets + bare_targets + color_types_of ----
struct nvn_tex { uint32_t id = 0; VkFormat format = VK_FORMAT_B10G11R11_UFLOAT_PACK32; uint32_t w = 1280, h = 720; uint32_t aspect = VK_IMAGE_ASPECT_COLOR_BIT; int nvn_fmt = 1; VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT; };
struct nvn_view { bool set_format = false; VkFormat format = VK_FORMAT_UNDEFINED; uint32_t level = 0; uint32_t layer = 0; };
struct nvn_p_set_rt {
    int32_t n = 0;
    const nvn_tex* color[8]{};
    nvn_view cview[8]{};
    uint8_t has_cview[8]{};
    const nvn_tex* depth = nullptr;
    nvn_view dview{};
    uint8_t has_dview = 0;
};
struct NvnState {
    nvn_p_set_rt rt{};
    uint64_t rt_serial = 1;
    float viewport[16][4]{};
};
struct Texture {
    uint32_t id = 0;
    VkFormat format = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    uint32_t width = 1280, height = 720;
    uint32_t aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkImageView view = 0;
    uint64_t gpu = 0;
};
static Texture g_tex_pool[16];
static int g_targets_resolve_calls = 0;
static Texture* texture_get(const nvn_tex* t, bool) {
    g_targets_resolve_calls++;
    if (!t || t->id >= 16) return nullptr;
    Texture& tx = g_tex_pool[t->id];
    tx.id = t->id;
    tx.format = t->format;
    tx.width = t->w;
    tx.height = t->h;
    tx.aspect = t->aspect;
    tx.samples = t->samples;
    tx.view = 1000u + t->id;
    return &tx;
}
struct AttRes { VkImageView view; VkFormat f; VkImage blocks; };
static AttRes texture_attachment(Texture* tex, const nvn_tex*, const nvn_view* v) {
    VkFormat f = (v && v->set_format) ? v->format : tex->format;
    return {tex->view + (v ? v->layer * 100u : 0u), f, VK_NULL_HANDLE};
}
static VkImageView texture_view(Texture* tex, const nvn_tex*, const nvn_view*, int, ViewUse, VkFormat* f) {
    if (f) *f = tex->format;
    return tex->view;
}
constexpr int VK_IMAGE_VIEW_TYPE_2D = 1;
static int view_nvn_format(const nvn_tex* t, const nvn_view* v) { return v && v->set_format ? (int)v->format : t->nvn_fmt; }
static uint32_t image_level(const Texture*, uint32_t l) { return l; }
static uint32_t view_level(const nvn_view* v) { return v ? v->level : 0; }
static uint32_t view_layer(const nvn_view* v) { return v ? v->layer : 0; }

@TARGETS_STRUCT@
@COLOR_TYPES_FN@
@TARGETS_CACHE@
static Targets resolve_draw_targets_cut(NvnState& s, uint8_t out_types[8]) {
    struct DrawArgs { int dummy = 0; } d; (void)d;
    auto skip_noop = [] {}; (void)skip_noop;
    #define SKIP_HERE() return Targets{}
@DRAW_TARGETS@
    #undef SKIP_HERE
    std::memcpy(out_types, types, 8);
    return at;
}
static void reset_targets_for_submission() {
    targets_serial = ~0ull;
    bare_targets_serial = ~0ull;
}

// ---- Lock-free scene draw fast-exit (vk_temporal.cpp & vk_fsr3_inputs.cpp) ----
namespace temporal_test {
static uint64_t g_frame_no = 0;
static uint64_t texture_frame_no() { return g_frame_no; }
static uint64_t texture_destroy_generation() { return 1; }
static bool g_wanted = true, g_off = false, g_fg = false;
static bool temporal_wanted() { return g_wanted; }
static bool temporal_off() { return g_off; }
static bool temporal_fg_inputs() { return g_fg; }
static bool world_depth_wanted() { return false; }   // (the mods' World roots and world layer, screen effects: none here)
static bool world_layer_any() { return false; }
static bool fx_depth_wanted() { return false; }
static bool sharpen_depth_wanted() { return false; }   // (the Sharpness row's own scene: none here)
static bool temporal_sharpen_pair(VkFormat, VkFormat) { return false; }
static bool temporal_scene_size(uint32_t w, uint32_t h) { return w >= 640 && h >= 360; }
static bool temporal_scene_format(VkFormat f) { return f == VK_FORMAT_B10G11R11_UFLOAT_PACK32; }
static bool pre_bloom_wanted(int) { return false; }
static int temporal_mode() { return 1; }
namespace reshade { inline std::atomic<bool> depth_requested{false}; }
static int g_mem_reads = 0;
static float g_cam_buf[0x230 / 4]{};
static bool memory_read_as_submitted(uint64_t addr, void* dst, uint64_t n) {
    g_mem_reads++;
    if (!addr) return false;
    std::memcpy(dst, g_cam_buf, (size_t)n);
    return true;
}
struct SpyMutex {
    std::mutex m;
    int locks = 0;
    void lock() { locks++; m.lock(); }
    void unlock() { m.unlock(); }
};
struct Camera {
    float current[16]{}, projection[16]{}, jitter[2]{};
    float near_z = 0, far_z = 0, fov_y = 0;
    uint32_t width = 0, height = 0;
    Texture* depth = nullptr;
    uint64_t depth_gen = 0, frame = 0;
    VkFormat scene_format = VK_FORMAT_UNDEFINED;
    const Texture* color = nullptr;
    bool valid = false;
};
struct Pre { void reset() {} };
struct State {
    SpyMutex mu;
    Camera cam, world_cam;
    std::atomic<uint64_t> fast_cam_frame{~0ull};
    std::atomic<uint64_t> fast_cam_area{0};
    struct { Texture* t; uint32_t w, h; uint64_t g, f; } reshade_depth{};
    std::atomic<uint32_t> out_w{1280}, out_h{720};
    uint64_t pre_frame = 0;
    struct {} pre;
    std::atomic<uint64_t> pre_scene_frame{0};
    std::atomic<const Texture*> pre_scene{nullptr};
};
static State g_st;
static State& st() { return g_st; }
@T_NOTE@
static void stretch_invalidate() {
    State& s = st();
    std::lock_guard<SpyMutex> lk(s.mu);
@T_STRETCH_INV@
}
static void fg_inputs_invalidate() {
    State& s = st();
    std::lock_guard<SpyMutex> lk(s.mu);
@T_FG_INV@
    (void)cam;
}
static void upscale_invalidate() {
    State& s = st();
    std::lock_guard<SpyMutex> lk(s.mu);
@T_UP_INV@
    (void)cam;
}
} // namespace temporal_test

namespace fsr3_test {
static uint64_t g_frame_no = 0;
static uint64_t texture_frame_no() { return g_frame_no; }
static uint64_t texture_destroy_generation() { return 1; }
static bool wanted() { return true; }
static bool scene_format(VkFormat f) { return f == VK_FORMAT_B10G11R11_UFLOAT_PACK32; }
static int g_mem_reads = 0;
static float g_cam_buf[0x230 / 4]{};
static bool memory_read_as_submitted(uint64_t addr, void* dst, uint64_t n) {
    g_mem_reads++;
    if (!addr) return false;
    std::memcpy(dst, g_cam_buf, (size_t)n);
    return true;
}
struct SpyMutex {
    std::mutex m;
    int locks = 0;
    void lock() { locks++; m.lock(); }
    void unlock() { m.unlock(); }
};
struct Camera {
    float current[16]{}, projection[16]{}, jitter[2]{};
    uint32_t width = 0, height = 0;
    Texture* depth = nullptr;
    uint64_t depth_gen = 0, frame = 0;
    bool valid = false;
};
struct State {
    SpyMutex mu;
    Camera cam;
    std::atomic<uint64_t> fast_cam_frame{~0ull};
    std::atomic<uint64_t> fast_cam_area{0};
};
static State g_st;
static State& st() { return g_st; }
static void free_dead() {}
@F_NOTE@
static void prepare_invalidate() {
    State& s = st();
    std::lock_guard<SpyMutex> lk(s.mu);
    free_dead();
@F_PREP_INV@
    (void)cam;
}
} // namespace fsr3_test

// ---- upscale_route::wanted() ----
namespace upscale_route_test {
constexpr int64_t kWantNs = 1000000000;
static int64_t g_ur_now_ns = 10000000000LL;
static int g_ur_clock_calls = 0;
static int64_t fake_ur_now_ns() { g_ur_clock_calls++; return g_ur_now_ns; }
inline std::atomic<int64_t> g_wanted_at{0};
struct Sample {};
@UR_WANTED@
} // namespace upscale_route_test

// ---- Tests ----
static void test_gp_table_log() {
    g_fast_on = true;
    g_steady_calls = 0;
    g_gp_checked = 0;
    g_fake_steady_s = 0;
    for (int i = 0; i < 4096; i++) gp_table_check_log(false);
    // Draws 1..4095 skipped; draw 4096 hits steady_clock::now() (once for static `next` init, once for `now`; <30s so no log)
    CHECK(g_gp_checked == 0 && g_steady_calls == 2);
    // Another 4096 draws past 30s triggers the log
    g_fake_steady_s = 31;
    for (int i = 0; i < 4096; i++) gp_table_check_log(false);
    CHECK(g_gp_checked == 1 && g_steady_calls == 3);
    gp_table_check_log(true);
    CHECK(g_gp_checked == 2 && g_steady_calls == 4);
    g_fast_on = false;
    for (int i = 0; i < 10; i++) gp_table_check_log(false);
    CHECK(g_gp_checked == 2 && g_steady_calls == 14);
    // RX_VK_DRAW_OVERHEAD_LEAN=1's draw calls it once in 4096 draws already: no second sampling on top
    g_fast_on = true;
    draw_overhead_lean_mode = 1;
    for (int i = 0; i < 10; i++) gp_table_check_log(false);
    CHECK(g_gp_checked == 2 && g_steady_calls == 24);
    draw_overhead_lean_mode = 0;
}

static void test_desc_slots_kept() {
    g_fast_on = true;
    g_samp_gen = 10;
    g_destroy_gen = 20;
    g_slot_vers[1] = 3;
    g_slot_vers[2] = 4;
    DescBound k;
    k.samp = 10;
    k.destroy = 20;
    k.reg = 50;
    k.fp = {(3ull << 20) | 1u, (4ull << 20) | 2u};
    k.fp_dummy = false;

    // Fast path: k.reg == reg_gen returns true without reading texture_slot_version
    g_slot_ver_calls = 0;
    CHECK(desc_slots_kept(k, 50) == true);
    CHECK(g_slot_ver_calls == 0);

    // Sampler registration still invalidates even when k.reg == reg_gen
    g_samp_gen = 11;
    CHECK(desc_slots_kept(k, 50) == false);
    g_samp_gen = 10;

    // Destroy generation still invalidates even when k.reg == reg_gen
    g_destroy_gen = 21;
    CHECK(desc_slots_kept(k, 50) == false);
    g_destroy_gen = 20;

    // Unsampled slot registration bumps reg_gen -> falls through to per-slot check -> still valid
    g_slot_ver_calls = 0;
    CHECK(desc_slots_kept(k, 51) == true);
    CHECK(g_slot_ver_calls == 2);

    // Dummy handle with reg_gen moved -> false
    k.fp_dummy = true;
    CHECK(desc_slots_kept(k, 51) == false);
    k.fp_dummy = false;

    // Sampled slot mutation -> false
    g_slot_vers[2] = 5;
    CHECK(desc_slots_kept(k, 51) == false);
    g_slot_vers[2] = 4;

    // With draw_self_fast_on() == false, k.reg == reg_gen walks k.fp
    g_fast_on = false;
    g_slot_ver_calls = 0;
    CHECK(desc_slots_kept(k, 50) == true);
    CHECK(g_slot_ver_calls == 2);
}

static void test_reuse_and_ubo_delta_parity() {
    // 1. Single desc_slots_kept evaluation when same_desc misses on ub_gen and ubo_delta evaluates
    g_fast_on = true;
    g_samp_gen = 1;
    g_destroy_gen = 1;
    g_slot_vers[0] = 7;

    Program p_ro; p_ro.key = 1; p_ro.stages = {{0, {{ {false} }}}};
    Program p_wr; p_wr.key = 2; p_wr.stages = {{1, {{ {true} }}}};

    // Program writes_ssbo cache + HOS_AB toggle
    g_ssbo_scans = 0;
    for (int i = 0; i < 20; i++) CHECK(!program_writes_ssbo(p_ro));
    CHECK(g_ssbo_scans == 1);
    CHECK(program_writes_ssbo(p_wr));
    CHECK(g_ssbo_scans == 2);
    g_fast_on = false;
    CHECK(!program_writes_ssbo(p_ro));
    CHECK(program_writes_ssbo(p_wr));
    CHECK(g_ssbo_scans == 4);
    g_fast_on = true;

    // Verify 200 distinct Program objects don't corrupt each other under direct-mapped collisions
    std::vector<Program> progs(200);
    for (int i = 0; i < 200; i++) {
        progs[i].key = (uint64_t)(i + 10);
        progs[i].stages = {{0, {{ {(i % 3) == 0} }}}};
    }
    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 200; i++) CHECK(program_writes_ssbo(progs[i]) == ((i % 3) == 0));
    }

    // Randomized parity between g_fast_on=true and g_fast_on=false
    auto run_seq = [](bool fast, int& fp_copies_out, int& samp_copies_out, int& kept_calls_out) {
        g_fast_on = fast;
        g_samp_gen = 1; g_destroy_gen = 1;
        for (int i = 0; i < 8; i++) g_slot_vers[i] = 1;
        g_dw = {};
        g_draw_sampled.clear();
        g_gfx_sampled.clear();
        g_desc_fp.clear();
        TrackedTexVec::copies = 0;
        g_desc_slots_kept_calls = 0;
        CbStub cb;
        NvnStateLite s;
        Program pA; pA.key = 0xAA; pA.stages = {{0, {{ {false} }}}};
        Program pB; pB.key = 0xBB; pB.stages = {{0, {{ {true} }}}};
        uint64_t reg = 1, ub = 1, dg = 1;
        std::vector<uint64_t> digest;
        int fp_copies = 0;
        uint32_t rng = 0x12345678u;
        auto next = [&] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; };
        for (int step = 0; step < 250; step++) {
            const uint32_t r = next();
            const Program& p = (r & 1) ? pA : pB;
            if ((r >> 1) % 5 == 0) ub++;
            if ((r >> 4) % 7 == 0) s.bind_gen++, s.ubo_gen[0] = s.bind_gen;
            if ((r >> 7) % 13 == 0) s.bind_gen++, s.tex_gen[0] = s.bind_gen;
            if ((r >> 11) % 17 == 0) reg++;
            if ((r >> 15) % 23 == 0) g_slot_vers[0]++, reg++;
            if ((r >> 19) % 29 == 0) cb.reset();
            const std::vector<uint64_t> prev_fp = cb.desc.fp;
            const auto ev = eval_reuse_step(cb, s, p, false, false, false, false, true, reg, ub, dg, true, false);
            if (ev.ubo_delta && fast) CHECK(cb.desc.fp == prev_fp);
            if (!ev.same_desc && (!fast || !ev.ubo_delta)) fp_copies++;
            digest.push_back((uint64_t)ev.same_desc | ((uint64_t)ev.ubo_delta << 1) |
                             ((uint64_t)cb.desc.fp.size() << 2) | ((uint64_t)g_gfx_sampled.size() << 8) |
                             (cb.desc.reg << 16));
        }
        fp_copies_out = fp_copies;
        samp_copies_out = TrackedTexVec::copies;
        kept_calls_out = g_desc_slots_kept_calls;
        return digest;
    };

    int fast_fp = 0, slow_fp = 0, fast_samp = 0, slow_samp = 0, fast_kept = 0, slow_kept = 0;
    const auto d_fast = run_seq(true, fast_fp, fast_samp, fast_kept);
    const auto d_slow = run_seq(false, slow_fp, slow_samp, slow_kept);
    CHECK(d_fast == d_slow);
    CHECK(fast_samp == slow_samp);   // (the gfx_sampled skip is RX_VK_CMD_FAST's: this switch leaves it alone)
    CHECK(fast_fp < slow_fp);
    CHECK(fast_kept <= 250 && slow_kept <= 250);
}

static void test_scene_draw_fast_exits() {
    // 1. vk_temporal.cpp lock-free fast-exit + invalidation
    g_fast_on = true;
    temporal_test::g_st.cam = {};
    temporal_test::g_st.fast_cam_frame.store(~0ull);
    temporal_test::g_st.fast_cam_area.store(0);
    temporal_test::g_st.mu.locks = 0;
    temporal_test::g_mem_reads = 0;

    Texture col{1, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1280, 720, VK_IMAGE_ASPECT_COLOR_BIT, VK_SAMPLE_COUNT_1_BIT, 1, 0};
    Texture dep{2, VK_FORMAT_D32_SFLOAT, 1280, 720, VK_IMAGE_ASPECT_DEPTH_BIT, VK_SAMPLE_COUNT_1_BIT, 2, 0};

    // Frame 0 initial state must NOT falsely fast-exit (sentinel is ~0ull)
    temporal_test::g_frame_no = 0;
    std::memset(temporal_test::g_cam_buf, 0, sizeof temporal_test::g_cam_buf);
    temporal_test::g_cam_buf[0x120 / 4] = 1280.0f;
    temporal_test::g_cam_buf[0x124 / 4] = 720.0f;
    temporal_test::g_cam_buf[0xa8 / 4] = -1.0f;
    temporal_test::temporal_note_scene_draw(&col, 1280, 720, &dep, 0x1000, 0x230);
    CHECK(temporal_test::g_st.cam.valid);
    CHECK(temporal_test::g_st.mu.locks == 1);
    CHECK(temporal_test::g_st.fast_cam_frame.load() == 0);
    CHECK(temporal_test::g_st.fast_cam_area.load() == 1280ull * 720ull);

    // Same frame, <= area: lock-free early exit!
    temporal_test::temporal_note_scene_draw(&col, 1280, 720, &dep, 0x1000, 0x230);
    temporal_test::temporal_note_scene_draw(&col, 640, 360, &dep, 0x1000, 0x230);
    CHECK(temporal_test::g_st.mu.locks == 1);
    CHECK(temporal_test::g_mem_reads == 1);

    // Same frame, LARGER area: enters lock and updates
    temporal_test::g_cam_buf[0x120 / 4] = 1920.0f;
    temporal_test::g_cam_buf[0x124 / 4] = 1080.0f;
    temporal_test::temporal_note_scene_draw(&col, 1920, 1080, &dep, 0x1000, 0x230);
    CHECK(temporal_test::g_st.mu.locks == 2);
    CHECK(temporal_test::g_st.fast_cam_area.load() == 1920ull * 1080ull);

    // Invalidation via upscale_invalidate() must clear fast_cam_frame so same frame re-captures
    temporal_test::upscale_invalidate();
    CHECK(temporal_test::g_st.fast_cam_frame.load() == ~0ull);
    temporal_test::temporal_note_scene_draw(&col, 1920, 1080, &dep, 0x1000, 0x230);
    CHECK(temporal_test::g_st.mu.locks == 4); // 1 from upscale_invalidate + 1 from re-capture

    // Invalidation via stretch_invalidate()
    temporal_test::stretch_invalidate();
    CHECK(temporal_test::g_st.fast_cam_frame.load() == ~0ull);
    temporal_test::temporal_note_scene_draw(&col, 1920, 1080, &dep, 0x1000, 0x230);
    CHECK(temporal_test::g_st.mu.locks == 6);

    // fg_inputs_invalidate with temporal_off() == true keeps camera; with temporal_off() == false invalidates
    temporal_test::g_off = true;
    temporal_test::fg_inputs_invalidate();
    CHECK(temporal_test::g_st.fast_cam_frame.load() == 0);
    temporal_test::g_off = false;
    temporal_test::fg_inputs_invalidate();
    CHECK(temporal_test::g_st.fast_cam_frame.load() == ~0ull);

    // Next frame captures normally
    temporal_test::g_frame_no = 5;
    temporal_test::temporal_note_scene_draw(&col, 1920, 1080, &dep, 0x1000, 0x230);
    CHECK(temporal_test::g_st.fast_cam_frame.load() == 5);

    // 2. vk_fsr3_inputs.cpp lock-free fast-exit + prepare() invalidation
    fsr3_test::g_st.cam = {};
    fsr3_test::g_st.fast_cam_frame.store(~0ull);
    fsr3_test::g_st.fast_cam_area.store(0);
    fsr3_test::g_st.mu.locks = 0;
    fsr3_test::g_mem_reads = 0;
    fsr3_test::g_frame_no = 0;
    std::memset(fsr3_test::g_cam_buf, 0, sizeof fsr3_test::g_cam_buf);
    fsr3_test::g_cam_buf[0x120 / 4] = 1280.0f;
    fsr3_test::g_cam_buf[0x124 / 4] = 720.0f;
    fsr3_test::g_cam_buf[0xa8 / 4] = -1.0f;

    fsr3_test::note_scene_draw(&col, 1280, 720, &dep, 0x2000, 0x230);
    CHECK(fsr3_test::g_st.mu.locks == 1 && fsr3_test::g_st.fast_cam_frame.load() == 0);
    fsr3_test::note_scene_draw(&col, 1280, 720, &dep, 0x2000, 0x230);
    CHECK(fsr3_test::g_st.mu.locks == 1 && fsr3_test::g_mem_reads == 1);
    fsr3_test::prepare_invalidate();
    CHECK(fsr3_test::g_st.fast_cam_frame.load() == ~0ull);
    fsr3_test::note_scene_draw(&col, 1280, 720, &dep, 0x2000, 0x230);
    CHECK(fsr3_test::g_st.mu.locks == 3);

    // 3. upscale_route::wanted() per-recording QPC cache
    g_fast_on = true;
    upscale_route_test::begin_recording();
    upscale_route_test::g_wanted_at.store(0);
    upscale_route_test::g_ur_clock_calls = 0;
    CHECK(!upscale_route_test::wanted());
    CHECK(upscale_route_test::g_ur_clock_calls == 0);

    upscale_route_test::g_ur_now_ns = 10000000000LL;
    upscale_route_test::want();
    CHECK(upscale_route_test::g_ur_clock_calls == 1);
    for (int i = 0; i < 50; i++) CHECK(upscale_route_test::wanted());
    CHECK(upscale_route_test::g_ur_clock_calls == 2); // Only 1 clock call for all 50 queries in same recording

    // A new want() from display thread mid-recording busts cached_at immediately
    upscale_route_test::g_ur_now_ns += 250000000LL;
    upscale_route_test::want();
    CHECK(upscale_route_test::wanted());
    CHECK(upscale_route_test::g_ur_clock_calls == 4);

    // Expiry past kWantNs (1s) is seen after begin_recording(): the request is cleared (wanted_fast() reads 0 again)
    upscale_route_test::g_ur_now_ns += 1500000000LL;
    CHECK(upscale_route_test::wanted()); // still cached within same recording
    upscale_route_test::begin_recording();
    for (int i = 0; i < 20; i++) CHECK(!upscale_route_test::wanted());
    CHECK(upscale_route_test::g_ur_clock_calls == 5);
    CHECK(upscale_route_test::g_wanted_at.load() == 0);
}

static void test_targets_cache_parity() {
    nvn_tex c0{1, VK_FORMAT_R8_UINT, 640, 360, VK_IMAGE_ASPECT_COLOR_BIT, 10, VK_SAMPLE_COUNT_1_BIT};
    nvn_tex c1{2, VK_FORMAT_R16G16B16A16_SFLOAT, 640, 360, VK_IMAGE_ASPECT_COLOR_BIT, 11, VK_SAMPLE_COUNT_1_BIT};
    nvn_tex c2{3, VK_FORMAT_R32_SINT, 640, 360, VK_IMAGE_ASPECT_COLOR_BIT, 12, VK_SAMPLE_COUNT_1_BIT};
    nvn_tex dep{4, VK_FORMAT_D32_SFLOAT, 640, 360, VK_IMAGE_ASPECT_DEPTH_BIT, 13, VK_SAMPLE_COUNT_1_BIT};

    NvnState s;
    s.viewport[0][0] = 0; s.viewport[0][1] = 0; s.viewport[0][2] = 1280; s.viewport[0][3] = 720;

    auto cmp = [&](const Targets& a, const Targets& b, const uint8_t ta[8], const uint8_t tb[8]) {
        CHECK(a.n == b.n && a.width == b.width && a.height == b.height && a.depth == b.depth && a.depth_view == b.depth_view);
        for (int i = 0; i < 8; i++) {
            CHECK(a.color[i] == b.color[i] && a.color_view[i] == b.color_view[i] && a.color_format[i] == b.color_format[i]);
            CHECK(ta[i] == tb[i]);
        }
    };

    // Test fast vs slow across normal targets, duplicate views, trailing nulls, bare targets + viewport changes, and HOS_AB flips
    for (int step = 0; step < 8; step++) {
        s.rt = {};
        s.rt_serial++;
        if (step == 0) {
            s.rt.n = 2; s.rt.color[0] = &c0; s.rt.color[1] = &c1; s.rt.depth = &dep;
        } else if (step == 1) {
            // duplicate views at slot 0 and 1, trailing null at slot 2
            s.rt.n = 3; s.rt.color[0] = &c0; s.rt.color[1] = &c0; s.rt.color[2] = nullptr;
        } else if (step == 2) {
            // bare target
            s.rt.n = 0;
        } else if (step == 3) {
            // bare target with DIFFERENT viewport, SAME rt_serial!
            s.rt_serial--;
            s.viewport[0][2] = 1920; s.viewport[0][3] = 1080;
        } else if (step == 4) {
            s.rt.n = 3; s.rt.color[0] = &c2; s.rt.color[1] = &c1; s.rt.color[2] = &c0;
        } else if (step == 5) {
            // view format override
            s.rt.n = 1; s.rt.color[0] = &c0; s.rt.has_cview[0] = 1; s.rt.cview[0].set_format = true;
            s.rt.cview[0].format = VK_FORMAT_R16G16B16A16_SFLOAT;
        } else {
            s.rt.n = 1; s.rt.color[0] = &c1; s.rt.depth = &dep;
        }

        reset_targets_for_submission();
        g_fast_on = false;
        uint8_t slow_t[8]{};
        const Targets slow_at = resolve_draw_targets_cut(s, slow_t);

        reset_targets_for_submission();
        g_fast_on = true;
        g_targets_resolve_calls = 0;
        uint8_t fast_t[8]{};
        const Targets fast_at1 = resolve_draw_targets_cut(s, fast_t);
        const int resolves_after_first = g_targets_resolve_calls;
        for (int rep = 0; rep < 10; rep++) {
            uint8_t fast_t2[8]{};
            const Targets fast_at2 = resolve_draw_targets_cut(s, fast_t2);
            cmp(slow_at, fast_at2, slow_t, fast_t2);
        }
        CHECK(g_targets_resolve_calls == resolves_after_first);
        cmp(slow_at, fast_at1, slow_t, fast_t);

        // Within the same submission and rt_serial, changing viewport[0] on a bare target must update width/height!
        if (step == 2) {
            s.viewport[0][2] = 1920; s.viewport[0][3] = 1080;
            uint8_t fast_t3[8]{};
            const Targets fast_at3 = resolve_draw_targets_cut(s, fast_t3);
            CHECK(fast_at3.width == 1920 && fast_at3.height == 1080);
        }
    }
}

static void test_nop_bind_short_payloads() {
    // 1. NOP_BIND_BUFS across n = 0..16 + truncated payloads
    for (int n = 0; n <= 16; n++) {
        uint8_t buf[512];
        std::memset(buf, 0xCC, sizeof buf);
        nvn_p_bind_bufs src{};
        src.ssbo = n & 1; src.stage = n % 6; src.first = n % 4; src.n = n; src.src = 0xdeadbeef0000ULL + (uint64_t)n;
        for (int i = 0; i < n; i++) src.r[i] = {0x100000ULL + (uint64_t)i * 64, 256u + (uint32_t)i};
        const uint32_t avail = (uint32_t)(offsetof(nvn_p_bind_bufs, r) + (size_t)n * sizeof(NVNbufferRange));
        std::memcpy(buf, &src, avail);

        g_fast_on = false;
        const nvn_p_bind_bufs oracle = read_bind_bufs(buf, avail);

        g_fast_on = true;
        g_payload_short_calls = 0;
        const nvn_p_bind_bufs fast = read_bind_bufs(buf, avail);
        CHECK(g_payload_short_calls == 0);
        CHECK(fast.ssbo == oracle.ssbo && fast.stage == oracle.stage && fast.first == oracle.first &&
              fast.n == oracle.n && fast.src == oracle.src);
        for (int i = 0; i < n; i++) {
            CHECK(fast.r[i].address == oracle.r[i].address && fast.r[i].size == oracle.r[i].size);
        }
    }
    // Truncated NOP_BIND_BUFS falls back safely to payload_short
    {
        uint8_t buf[32]{};
        nvn_p_bind_bufs src{};
        src.ssbo = 1; src.stage = 2; src.first = 0; src.n = 4; src.src = 0x42;
        std::memcpy(buf, &src, 28);
        g_fast_on = false;
        const nvn_p_bind_bufs oracle = read_bind_bufs(buf, 28);
        g_fast_on = true;
        g_payload_short_calls = 0;
        const nvn_p_bind_bufs fast = read_bind_bufs(buf, 28);
        CHECK(g_payload_short_calls == 1);
        CHECK(std::memcmp(&fast, &oracle, sizeof fast) == 0);
    }

    // 2. NOP_BIND_TEX/SAMP/IMG across n = 0..32 + truncated payloads
    for (int n = 0; n <= 32; n++) {
        uint8_t buf[512];
        std::memset(buf, 0xAA, sizeof buf);
        nvn_p_bind_handles src{};
        src.stage = n % 7; src.first = n % 8; src.n = n; src.src = 0xfeedface0000ULL + (uint64_t)n;
        for (int i = 0; i < n; i++) src.h[i] = 0x80000000ULL + (uint64_t)i;
        const uint32_t avail = (uint32_t)(offsetof(nvn_p_bind_handles, h) + (size_t)n * sizeof(uint64_t));
        std::memcpy(buf, &src, avail);

        g_fast_on = false;
        nvn_p_bind_handles oracle{};
        read_bind_handles(buf, avail, oracle);

        g_fast_on = true;
        nvn_p_bind_handles fast{};
        std::memset(&fast, 0x55, sizeof fast);
        read_bind_handles(buf, avail, fast);
        CHECK(fast.stage == oracle.stage && fast.first == oracle.first && fast.n == oracle.n && fast.src == oracle.src);
        for (int i = 0; i < n; i++) CHECK(fast.h[i] == oracle.h[i]);
    }
    {
        uint8_t buf[16]{};
        nvn_p_bind_handles oracle{}, fast{};
        g_fast_on = false;
        read_bind_handles(buf, 16, oracle);
        g_fast_on = true;
        read_bind_handles(buf, 16, fast);
        CHECK(std::memcmp(&fast, &oracle, sizeof fast) == 0);
    }
}

int main() {
    test_gp_table_log();
    test_desc_slots_kept();
    test_reuse_and_ubo_delta_parity();
    test_scene_draw_fast_exits();
    test_targets_cache_parity();
    test_nop_bind_short_payloads();
    std::printf("%s: %d failures\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
"""

BROKEN_VARIANTS = [
    (
        "desc_slots_kept reg_gen before k.samp",
        "    if (k.samp != sampler_registrations_generation()) return false;\n"
        "    if (k.destroy != texture_destroy_generation()) return false;   // (an eviction sweep: destroy_later retires the\n"
        "    if (draw_self_fast_on() && k.reg == reg_gen) return true;",
        "    if (draw_self_fast_on() && k.reg == reg_gen) return true;\n"
        "    if (k.samp != sampler_registrations_generation()) return false;\n"
        "    if (k.destroy != texture_destroy_generation()) return false;",
    ),
    (
        "fast_cam_frame not invalidated on upscale",
        "    s.cam.valid = false;   // (each frame's own camera)\n"
        "    s.fast_cam_frame.store(~0ull, std::memory_order_release);",
        "    s.cam.valid = false;",
    ),
    (
        "upscale_route wanted ignores changed want timestamp",
        "    if (draw_self_fast_on() && want_cached && want_cached_at == at) return true;",
        "    if (draw_self_fast_on() && want_cached) return true;",
    ),
    (
        "gp_table_check_log samples again under RX_VK_DRAW_OVERHEAD_LEAN=1",
        "draw_self_fast_on() && draw_overhead_lean_mode != 1 &&",
        "draw_self_fast_on() && draw_overhead_lean_mode >= 0 &&",
    ),
    (
        "bare_targets ignores viewport change",
        "            if (bare_targets_serial != s.rt_serial || std::memcmp(bare_targets_vp, s.viewport[0], 16) != 0) {",
        "            if (bare_targets_serial != s.rt_serial) {",
    ),
    (
        "read_bind_bufs skips avail check",
        "        if (avail >= want) [[likely]] {",
        "        if ((void)want, true) {",
    ),
]


def render_fixture(cuts):
    out = FIXTURE
    for key, val in cuts.items():
        out = out.replace(f"@{key}@", val)
    return out


def compile_and_run(cxx, tmp, name, cpp_text):
    cpp = Path(tmp) / f"{name}.cpp"
    exe = Path(tmp) / f"{name}.exe"
    cpp.write_text(cpp_text, encoding="utf-8")
    r = subprocess.run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-function", str(cpp), "-o", str(exe)],
                       capture_output=True, text=True)
    if r.returncode:
        return None, r.stdout + r.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    return run.returncode, run.stdout + run.stderr


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()

    source_checks()
    cuts = build_cuts()
    good_cpp = render_fixture(cuts)

    with tempfile.TemporaryDirectory(prefix="vk-draw-self-fast-") as tmp:
        rc, out = compile_and_run(a.cxx, tmp, "good", good_cpp)
        if rc is None:
            fail("fixture failed to compile:\n" + out)
        if rc != 0 or "PASS:" not in out:
            fail("good fixture failed:\n" + out)
        print("good fixture:", out.strip())

        for i, (label, old, new) in enumerate(BROKEN_VARIANTS):
            if good_cpp.count(old) < 1:
                fail(f"broken variant '{label}' anchor missing from fixture")
            broken_cpp = good_cpp.replace(old, new, 1)
            rc, out = compile_and_run(a.cxx, tmp, f"broken_{i}", broken_cpp)
            if rc is None:
                fail(f"broken variant '{label}' failed to compile:\n" + out)
            if rc == 0:
                fail(f"broken variant '{label}' unexpectedly PASSED")
            print(f"broken variant '{label}': caught ({out.strip().splitlines()[0]})")

    print("PASS: RX_VK_DRAW_SELF_FAST source wiring, HOS_AB toggle, all fast-paths parity, and broken-variant checks")


if __name__ == "__main__":
    main()
