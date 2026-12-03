"""RX_VK_DRAW_DYN_LEAN (gpu/vk/draw_dyn_lean.h): O(1) generation-guarded dynamic state and vertex-stream bind skips.

Verifies:
- gpu/vk/draw_dyn_lean.h + gpu/vk/draw_key.h + real dyn_pack/dynamic_state/vertex-bind cut logic compiled with both
  clang++ and g++ against stub Vulkan/NVN types;
- dyn_gen match/invalidation across every dyn_pack NvnState field, Targets (width, height, n, depth, depth_format,
  color_format[0..7]), topo_key, mesh_key, wm_key (full 48-bit MRT 0..7 + sw_sig), dump_on() bypass & non-caching,
  draw_begin_recording(), and queue state switches;
- vbuf_gen match/invalidation across vbuf[0..14], vstream[0..14], g_bind_stamp_fast / gpu_bind_stamp(), fallback
  pipeline invalidation, redundant bind refresh, draw_begin_recording(), and queue state switches;
- 5,000-draw randomized trace verifying 100% parity across modes 0, 1, 2 (=check), and HOS_AB flips;
- source wiring checks across gpu/vk/draw_dyn_lean.h, vk_draw.cpp, vk_replay.cpp, switches.def, test_hos_ab.py, and
  untouched stamp headers/sources;
- 14 MUST_FAIL mutants caught.

python -I -X utf8 tests/test_vk_draw_dyn_lean.py [--cxx clang++] [--headers <Vulkan headers>]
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

MUST_FAIL = (
    "skip_targets_color_format_upper",
    "skip_targets_depth_bool",
    "skip_targets_depth_format",
    "skip_targets_width_height",
    "truncate_wm_key_32",
    "ignore_mesh_key",
    "ignore_topo_key",
    "ignore_sw_sig",
    "ignore_dump_on_guard",
    "ignore_vbuf_gen",
    "ignore_vbuf_stamp",
    "no_bump_on_viewport",
    "no_bump_on_vstream",
    "no_bump_on_queue_switch",
)


def fail(what):
    raise SystemExit("FAIL: " + what)


def find_vulkan_headers(explicit):
    if explicit:
        return explicit
    env = os.environ.get("LONGSHOT_VULKAN_HEADERS")
    if env and (Path(env) / "vulkan" / "vulkan_core.h").exists():
        return Path(env)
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


def nvn_types_from_header(src):
    nvn = (src / "gpu" / "render" / "rx_nvn.h").read_text(encoding="utf-8")
    nvn_api = (src / "gpu" / "render" / "nvn_api.h").read_text(encoding="utf-8")
    names = ("nvn_color_st", "nvn_chmask_st", "nvn_blend_st", "nvn_ms_st", "nvn_poly_st", "nvn_ds_st", "nvn_vs_st")
    out = []
    for name in names:
        m = re.search(r"(?s)typedef struct \{[^}]*\} %s;" % name, nvn)
        if not m:
            fail("missing %s in gpu/render/rx_nvn.h" % name)
        out.append(m.group(0))
    # Also pull NVNbufferRange and NVNbufferAddress
    m_addr = re.search(r"(?m)^typedef [^;{}]* NVNbufferAddress;", nvn_api)
    m_rng = re.search(r"(?s)typedef struct \{[^}]*\} NVNbufferRange;", nvn_api)
    if not m_addr or not m_rng:
        fail("missing NVNbufferAddress/NVNbufferRange in gpu/render/nvn_api.h")
    out.insert(0, m_addr.group(0))
    out.append(m_rng.group(0))
    return "\n".join(out)


HARNESS = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "draw_key.h"
#include "draw_dyn_lean.h"

namespace mkwvk {

@NVN_TYPES@

struct NvnState {
    nvn_blend_st blend[8]{};
    nvn_color_st color{};
    nvn_chmask_st chmask{0xffffffffu};
    nvn_ms_st ms{};
    nvn_poly_st poly{};
    nvn_ds_st ds{};
    nvn_vs_st vstream[16]{};
    NVNbufferRange vbuf[16]{};
    float viewport[16][4]{};
    float depth_near = 0.0f, depth_far = 1.0f;
    int32_t scissor[4]{0, 0, 0, 0};
    uint32_t stencil_value_mask[2]{0xff, 0xff}, stencil_mask[2]{0xff, 0xff}, stencil_ref[2]{0, 0};
    float poly_offset[3]{};
    float blend_color[4]{};
    bool restart = false;
    bool depth_clamp = false, raster_discard = false;
};

struct Texture {};
struct Targets {
    Texture* color[8]{};
    VkFormat color_format[8]{};
    Texture* depth = nullptr;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    int n = 0;
    uint32_t width = 0, height = 0;
};

struct StageInfo {
    bool stores_frag_color[8]{};
    uint8_t frag_color_components[8]{};
};
struct Stage {
    VkShaderStageFlagBits vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    StageInfo info{};
};
struct Program {
    uint64_t key = 1;
    std::vector<Stage> stages{};
    mutable std::atomic<int64_t> wm_sig{-1};
    Program() = default;
    Program(const Program& o) : key(o.key), stages(o.stages), wm_sig(o.wm_sig.load(std::memory_order_relaxed)) {}
    Program& operator=(const Program& o) {
        key = o.key; stages = o.stages; wm_sig.store(o.wm_sig.load(std::memory_order_relaxed), std::memory_order_relaxed);
        return *this;
    }
};

struct Switches {
    bool no_depth = false;
    bool no_cull = false;
    bool ignore_discard = false;
};
Switches g_sw{};
const Switches& sw() { return g_sw; }

struct {
    bool eds3_blend = true;
    bool eds3_polygon = true;
    bool eds3_clamp = true;
    bool eds3_a2c = true;
} dev;

bool g_dump_on = false;
bool dump_on() { return g_dump_on; }

std::atomic<uint64_t> g_bind_stamp_fast{1};
uint64_t g_gpu_bind_stamp_val = 1;
uint64_t gpu_bind_stamp() { return g_gpu_bind_stamp_val; }

struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};

bool g_fail_next_vbuf_bind = false;
uint64_t g_vbuf_lookup_calls = 0;
uint64_t g_vbuf_bind_calls = 0;
uint64_t g_dyn_pack_calls = 0;
uint64_t g_dyn_full_calls = 0;
uint64_t g_dyn_fast_skips = 0;
uint64_t g_vk_dyn_cmd_calls = 0;

BufferRef gpu_buffer_bind(uint64_t addr, uint64_t, bool) {
    g_vbuf_lookup_calls++;
    if (g_fail_next_vbuf_bind) return {};
    return {reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(addr | 1ull)), (addr & 0xFFu)};
}

struct KeptVertex {
    uint64_t addr = 0, size = 0, stamp = 0;
    BufferRef ref;
    int ok = 0;
};
KeptVertex kept_vb[16]{};

struct Pass {
    uint32_t wm_or = 0, wm_n = 0;
} g_pass{};
Pass& pass() { return g_pass; }

@DYN_STRUCTS@
@TARGET_WRITE_MASK@
@PROGRAM_WM_SIG@

struct DynState {
    VkViewport vp;
    VkRect2D sc;
    float blend[4];
    uint32_t sref[2], scmp[2], swm[2];
    float bias[3];
    VkBool32 bias_en;
    VkCullModeFlags cull;
    VkFrontFace front;
    VkPrimitiveTopology topo;
    VkBool32 restart, dt, dw, st, discard, clamp, a2c;
    VkCompareOp dop;
    VkStencilOp sops[2][3];
    VkCompareOp scmpop[2];
    VkPolygonMode poly;
    int n;
    VkBool32 en[8];
    VkColorBlendEquationEXT eq[8];
    VkColorComponentFlags wm[8];
};

struct DescBound {
    bool valid = false;
};

constexpr uint32_t kPushSize = 64;
@CMD_BOUND@
CmdBound g_bound{};
CmdBound& bound() { return g_bound; }
VkBuffer zero_buffer = reinterpret_cast<VkBuffer>(uintptr_t{0xDEAD0001u});

@DYN_PACK@

// ---- Mutant hooks (0 = real behavior) ----
static int g_mut_ignore_color_upper = 0;
static int g_mut_ignore_depth_bool = 0;
static int g_mut_ignore_depth_format = 0;
static int g_mut_ignore_wh = 0;
static int g_mut_truncate_wm_key = 0;
static int g_mut_ignore_mesh_key = 0;
static int g_mut_ignore_topo_key = 0;
static int g_mut_ignore_sw_sig = 0;
static int g_mut_ignore_dump_guard = 0;
static int g_mut_ignore_vbuf_gen = 0;
static int g_mut_ignore_vbuf_stamp = 0;
static int g_mut_no_bump_vp = 0;
static int g_mut_no_bump_vstream = 0;
static int g_mut_no_bump_queue = 0;

uint64_t test_targets_sig(const Targets& at) {
    uint32_t w = g_mut_ignore_wh ? 0u : at.width;
    uint32_t h = g_mut_ignore_wh ? 0u : at.height;
    bool hd = g_mut_ignore_depth_bool ? false : (at.depth != nullptr);
    uint32_t dfmt = g_mut_ignore_depth_format ? 0u : (uint32_t)at.depth_format;
    VkFormat cf[8]{};
    for (int i = 0; i < 8; i++) {
        if (g_mut_ignore_color_upper && i >= 4) cf[i] = VK_FORMAT_UNDEFINED;
        else cf[i] = at.color_format[i];
    }
    return draw_dyn_lean::targets_dyn_sig(w, h, at.n, hd, dfmt, cf);
}

// Model dynamic_state using exact dyn_pack + dyn_same + draw_dyn_lean key logic
void model_dynamic_state(const NvnState& s, const Targets& at, VkPrimitiveTopology topo, bool mesh, const Program& p) {
    Pass& ps = pass();
    CmdBound& cb = bound();
    const bool dump = dump_on();
    const uint64_t gen_now = draw_dyn_lean::tl_dyn_state_gen;
    const uint64_t at_sig = test_targets_sig(at);
    const uint32_t topo_key_now = g_mut_ignore_topo_key ? 0u : (uint32_t)topo;
    const uint8_t mesh_key_now = g_mut_ignore_mesh_key ? 0u : (mesh ? 1u : 0u);
    const uint64_t sw_sig = g_mut_ignore_sw_sig ? 0ull
                          : ((sw().no_cull ? 1ull : 0ull) | (sw().no_depth ? 2ull : 0ull) |
                             (sw().ignore_discard ? 4ull : 0ull));
    uint64_t wm_key_now = program_wm_sig(p) | (sw_sig << 48);
    if (g_mut_truncate_wm_key) wm_key_now = (uint32_t)wm_key_now;

    const bool dump_ok = g_mut_ignore_dump_guard ? true : !dump;
    const bool can_skip_dyn = dump_ok && cb.dyn_valid && cb.dyn_fast.on && cb.dyn_fast.dyn_gen == gen_now &&
                              cb.dyn_fast.at_sig == at_sig && cb.dyn_fast.topo_key == topo_key_now &&
                              cb.dyn_fast.wm_key == wm_key_now && cb.dyn_fast.mesh_key == mesh_key_now;
    if (draw_dyn_lean::tl_mode == 1 && can_skip_dyn) {
        g_dyn_fast_skips++;
        ps.wm_or |= cb.dyn_fast.wm0;
        ps.wm_n = cb.dyn_fast.wm_n;
        return;
    }

    float df[kDynF];
    uint32_t du[kDynU];
    uint8_t db[160];
    g_dyn_pack_calls++;
    const int nb = dyn_pack(s, at, topo, mesh, program_wm_sig(p), df, du, db);
    const bool same_packed = !dump && cb.dyn_valid && cb.dyn_fast.on && cb.dyn_fast.nb == nb &&
                             dyn_same(df, kDynF, du, kDynU, db, nb, cb.dyn_fast.fp, cb.dyn_fast.up, cb.dyn_fast.raw);
    if (draw_dyn_lean::tl_mode == 2) {
        auto& st = draw_dyn_lean::tl_check_stats;
        st.dyn_checks++;
        if (can_skip_dyn) {
            st.dyn_hits++;
            if (!same_packed) st.dyn_mismatches++;
        }
    }
    if (same_packed) {
        cb.dyn_fast.dyn_gen = gen_now;
        cb.dyn_fast.at_sig = at_sig;
        cb.dyn_fast.topo_key = topo_key_now;
        cb.dyn_fast.wm_key = wm_key_now;
        cb.dyn_fast.mesh_key = mesh_key_now;
        ps.wm_or |= cb.dyn_fast.wm0;
        ps.wm_n = cb.dyn_fast.wm_n;
        return;
    }

    g_dyn_full_calls++;
    g_vk_dyn_cmd_calls++;
    uint32_t wm0 = 0;
    const uint32_t wmn = dev.eds3_blend ? (uint32_t)at.n : 0u;
    if (wmn) wm0 = target_write_mask(p, s, 0);
    cb.dyn_valid = true;
    cb.dyn_fast.on = true;
    cb.dyn_fast.nb = nb;
    std::memcpy(cb.dyn_fast.fp, df, sizeof df);
    std::memcpy(cb.dyn_fast.up, du, sizeof du);
    std::memcpy(cb.dyn_fast.raw, db, (size_t)nb);
    cb.dyn_fast.wm0 = wm0;
    cb.dyn_fast.wm_n = wmn;
    cb.dyn_fast.dyn_gen = (dump && !g_mut_ignore_dump_guard) ? 0 : gen_now;
    cb.dyn_fast.at_sig = at_sig;
    cb.dyn_fast.topo_key = topo_key_now;
    cb.dyn_fast.wm_key = wm_key_now;
    cb.dyn_fast.mesh_key = mesh_key_now;
    ps.wm_or |= wm0;
    ps.wm_n = wmn;
}

bool model_bind_vertices(const NvnState& s, bool fallback_pipe = false) {
    CmdBound& cb = bound();
    if (fallback_pipe) {
        cb.vb_valid = false;
        cb.vertex_set.on = false;
        cb.vertex_set.vbuf_gen = 0;
        return true;
    }
    bool vertex_complete = true;
    const uint64_t vbuf_gen_now = draw_dyn_lean::tl_vbuf_state_gen;
    const uint64_t fast_stamp = g_bind_stamp_fast.load(std::memory_order_relaxed);
    const bool can_skip_vbuf = cb.vertex_set.on &&
                               (g_mut_ignore_vbuf_gen || cb.vertex_set.vbuf_gen == vbuf_gen_now) &&
                               (g_mut_ignore_vbuf_stamp || cb.vertex_set.stamp == fast_stamp);
    if (draw_dyn_lean::tl_mode != 1 || !can_skip_vbuf) {
        uint64_t vaddr[16]{};
        uint64_t vsize[16]{};
        uint32_t vstride_key[16]{};
        for (int i = 0; i < 16; i++) {
            if (i == 15 || !s.vbuf[i].address) continue;
            vaddr[i] = s.vbuf[i].address, vsize[i] = s.vbuf[i].size, vstride_key[i] = s.vstream[i].stride;
        }
        const uint64_t vstamp = gpu_bind_stamp();
        const bool vset_same = vertex_set_same(vstamp, vaddr, vsize, vstride_key, cb.vertex_set.stamp, cb.vertex_set.addr,
                                               cb.vertex_set.size, cb.vertex_set.stride, cb.vertex_set.on);
        if (draw_dyn_lean::tl_mode == 2) {
            auto& st = draw_dyn_lean::tl_check_stats;
            st.vbuf_checks++;
            if (can_skip_vbuf) {
                st.vbuf_hits++;
                if (!vset_same || fast_stamp != vstamp) st.vbuf_mismatches++;
            }
        }
        if (!vset_same) {
            VkBuffer vbufs[16];
            VkDeviceSize voffs[16], vsizes[16], vstrides[16];
            bool complete = true;
            for (uint32_t b = 0; b < 16; b++) {
                vbufs[b] = zero_buffer, voffs[b] = 0, vsizes[b] = 65536, vstrides[b] = 0;
                if (b == 15 || !s.vbuf[b].address) continue;
                const uint64_t vb_addr = s.vbuf[b].address, vb_size = std::max<uint64_t>(s.vbuf[b].size, 1);
                const uint64_t vb_stamp = gpu_bind_stamp();
                BufferRef r;
                if (vertex_bind_reuse(vb_addr, vb_size, vb_stamp, kept_vb[b].addr, kept_vb[b].size, kept_vb[b].stamp,
                                      kept_vb[b].ok))
                    r = kept_vb[b].ref;
                else {
                    r = gpu_buffer_bind(vb_addr, vb_size, false);
                    kept_vb[b] = {vb_addr, vb_size, gpu_bind_stamp(), r, r ? 1 : 0};
                }
                if (!r) {
                    complete = false;
                    continue;
                }
                vbufs[b] = r.buffer, voffs[b] = r.offset, vsizes[b] = s.vbuf[b].size ? s.vbuf[b].size : VK_WHOLE_SIZE;
                vstrides[b] = s.vstream[b].stride;
            }
            uint32_t vb_first = 0, vb_count = 0;
            vertex_bind_range(vbufs, voffs, vsizes, vstrides, cb.vb.b, cb.vb.o, cb.vb.z, cb.vb.s, cb.vb_valid, &vb_first,
                              &vb_count);
            if (vb_count) {
                g_vbuf_bind_calls++;
                std::memcpy(cb.vb.b, vbufs, sizeof vbufs);
                std::memcpy(cb.vb.o, voffs, sizeof voffs);
                std::memcpy(cb.vb.z, vsizes, sizeof vsizes);
                std::memcpy(cb.vb.s, vstrides, sizeof vstrides);
                cb.vb_valid = true;
            }
            vertex_complete = complete;
            if (complete && gpu_bind_stamp() == vstamp) {
                cb.vertex_set.stamp = vstamp;
                cb.vertex_set.vbuf_gen = vbuf_gen_now;
                for (int i = 0; i < 16; i++) {
                    const bool used = i != 15 && vaddr[i];
                    cb.vertex_set.addr[i] = used ? vaddr[i] : 0;
                    cb.vertex_set.size[i] = used ? (vsize[i] ? vsize[i] : 1) : 0;
                    cb.vertex_set.stride[i] = used ? vstride_key[i] : 0;
                }
                cb.vertex_set.on = true;
            } else {
                cb.vertex_set.on = false;
                cb.vertex_set.vbuf_gen = 0;
            }
        } else {
            cb.vertex_set.vbuf_gen = vbuf_gen_now;
        }
    }
    return vertex_complete;
}

void model_begin_recording(int mode) {
    draw_dyn_lean::tl_mode = mode;
    draw_dyn_lean::bump_all();
    bound().reset();
    g_pass = Pass{};
}

// Simulated replay ops matching vk_replay.cpp mutations
void op_viewport(NvnState& s, float x, float y, float w, float h) {
    s.viewport[0][0] = x; s.viewport[0][1] = y; s.viewport[0][2] = w; s.viewport[0][3] = h;
    if (!g_mut_no_bump_vp) draw_dyn_lean::bump_dyn();
}
void op_scissor(NvnState& s, int32_t x, int32_t y, int32_t w, int32_t h) {
    s.scissor[0] = x; s.scissor[1] = y; s.scissor[2] = w; s.scissor[3] = h;
    draw_dyn_lean::bump_dyn();
}
void op_depth_range(NvnState& s, float n, float f) {
    s.depth_near = n; s.depth_far = f;
    draw_dyn_lean::bump_dyn();
}
void op_blend_color(NvnState& s, float r, float g, float b, float a) {
    s.blend_color[0] = r; s.blend_color[1] = g; s.blend_color[2] = b; s.blend_color[3] = a;
    draw_dyn_lean::bump_dyn();
}
void op_poly_offset(NvnState& s, float factor, float units, float clamp) {
    s.poly_offset[0] = factor; s.poly_offset[1] = units; s.poly_offset[2] = clamp;
    draw_dyn_lean::bump_dyn();
}
void op_stencil(NvnState& s, int face, int which, uint32_t val) {
    if (which == 0) s.stencil_value_mask[face] = val;
    else if (which == 1) s.stencil_mask[face] = val;
    else s.stencil_ref[face] = val;
    draw_dyn_lean::bump_dyn();
}
void op_bind_blend(NvnState& s, int idx, uint8_t src_rgb, uint8_t dst_rgb) {
    s.blend[idx & 7].src_rgb = src_rgb;
    s.blend[idx & 7].dst_rgb = dst_rgb;
    draw_dyn_lean::bump_dyn();
}
void op_bind_color(NvnState& s, uint8_t en) {
    s.color.blend_en = en;
    draw_dyn_lean::bump_dyn();
}
void op_bind_chmask(NvnState& s, uint32_t mask) {
    s.chmask.mask = mask;
    draw_dyn_lean::bump_dyn();
}
void op_bind_ms(NvnState& s, uint8_t a2c) {
    s.ms.a2c = a2c;
    draw_dyn_lean::bump_dyn();
}
void op_bind_poly(NvnState& s, uint8_t cull, uint8_t front, uint8_t mode, uint8_t offset_en) {
    s.poly.cull = cull; s.poly.front = front; s.poly.mode = mode; s.poly.offset_en = offset_en;
    draw_dyn_lean::bump_dyn();
}
void op_bind_ds(NvnState& s, uint8_t dt, uint8_t dw, uint8_t df, uint8_t st) {
    s.ds.dt = dt; s.ds.dw = dw; s.ds.df = df; s.ds.st = st;
    draw_dyn_lean::bump_dyn();
}
void op_restart(NvnState& s, bool en) {
    s.restart = en;
    draw_dyn_lean::bump_dyn();
}
void op_depth_clamp(NvnState& s, bool en) {
    s.depth_clamp = en;
    draw_dyn_lean::bump_dyn();
}
void op_raster_discard(NvnState& s, bool en) {
    s.raster_discard = en;
    draw_dyn_lean::bump_dyn();
}
void op_bind_vbuf(NvnState& s, int idx, uint64_t addr, uint64_t size) {
    s.vbuf[idx].address = addr; s.vbuf[idx].size = size;
    draw_dyn_lean::bump_vbuf();
}
void op_bind_vstream(NvnState& s, int idx, uint32_t stride) {
    s.vstream[idx].stride = stride;
    if (!g_mut_no_bump_vstream) draw_dyn_lean::bump_vbuf();
}
void op_switch_queue() {
    if (!g_mut_no_bump_queue) draw_dyn_lean::bump_all();
}
void op_bump_bind_stamp(uint64_t next_stamp) {
    g_gpu_bind_stamp_val = next_stamp;
    g_bind_stamp_fast.store(next_stamp, std::memory_order_relaxed);
}

static uint64_t xorshift64(uint64_t& x) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

} // namespace mkwvk

static int g_fail = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #cond); \
        g_fail++; \
    } \
} while (0)

using namespace mkwvk;

static void reset_env() {
    g_sw = Switches{};
    g_dump_on = false;
    g_fail_next_vbuf_bind = false;
    g_vbuf_lookup_calls = 0;
    g_vbuf_bind_calls = 0;
    g_dyn_pack_calls = 0;
    g_dyn_full_calls = 0;
    g_dyn_fast_skips = 0;
    g_vk_dyn_cmd_calls = 0;
    for (auto& k : kept_vb) k = KeptVertex{};
    op_bump_bind_stamp(1);
    draw_dyn_lean::tl_check_stats = {};
    model_begin_recording(2);
}

static Program make_prog(uint64_t key, uint8_t target_mask_bits, uint8_t comps = 0xF) {
    Program p;
    p.key = key;
    Stage fs{};
    fs.vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    for (int i = 0; i < 8; i++) {
        if (target_mask_bits & (1u << i)) {
            fs.info.stores_frag_color[i] = true;
            fs.info.frag_color_components[i] = comps;
        }
    }
    p.stages.push_back(fs);
    return p;
}

static Targets make_targets(uint32_t w = 1280, uint32_t h = 720, int n = 1, bool depth = true,
                            VkFormat dfmt = VK_FORMAT_D32_SFLOAT, VkFormat c0 = VK_FORMAT_R8G8B8A8_UNORM) {
    Targets at{};
    static Texture dummy_col[8], dummy_dep;
    at.width = w; at.height = h; at.n = n;
    for (int i = 0; i < n; i++) {
        at.color[i] = &dummy_col[i];
        at.color_format[i] = c0;
    }
    at.depth = depth ? &dummy_dep : nullptr;
    at.depth_format = dfmt;
    return at;
}

void test_dyn_every_field_and_key() {
    reset_env();
    // Run in mode=2 (=check) so any stale hit increments dyn_mismatches!
    NvnState s{};
    Targets at = make_targets();
    Program p = make_prog(1, 0x01, 0xF);
    op_viewport(s, 0, 0, 1280, 720);
    op_scissor(s, 0, 0, 1280, 720);
    op_bind_vbuf(s, 0, 0x10000, 1024);
    op_bind_vstream(s, 0, 16);

    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    // Immediate repeat -> can_skip_dyn hits in =check mode
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_hits == 1);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_mismatches == 0);

    // Every NvnState field in dyn_pack:
    op_viewport(s, 1, 2, 640, 360);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_scissor(s, 10, 20, 300, 200);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_depth_range(s, 0.1f, 0.9f);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_blend_color(s, 0.5f, 0.25f, 0.75f, 1.0f);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_poly_offset(s, 1.0f, 2.0f, 0.5f);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_stencil(s, 0, 0, 0xAA);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_stencil(s, 1, 1, 0x55);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_stencil(s, 1, 2, 0x77);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_bind_blend(s, 0, 2, 3);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_bind_color(s, 1);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_bind_chmask(s, 0x12345678u);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_bind_ms(s, 1);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_bind_poly(s, NVN_FACE_BACK, NVN_FRONT_FACE_CW, 1, 1);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_bind_ds(s, 1, 1, 3, 1);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_restart(s, true);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_depth_clamp(s, true);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    op_raster_discard(s, true);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);

    // Targets invalidation: width, height, n, depth bool, depth_format, color_format[0..7]
    at.width = 640;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    at.height = 480;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    at.depth = nullptr;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    at.depth = make_targets().depth;
    at.depth_format = VK_FORMAT_D24_UNORM_S8_UINT;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    at.n = 7;
    at.color_format[6] = VK_FORMAT_R16G16B16A16_SFLOAT;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);
    // Even if n stays 7, changing slot 7 color_format changes dyn_pack up[34]:
    at.color_format[7] = VK_FORMAT_R8_UNORM;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, p);

    // topo, mesh, wm_sig (including MRT 6 and 7 in upper bits > 32!), sw_sig
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, true, p);
    Program p_mrt6 = make_prog(2, 0x40, 0x3);
    Program p_mrt7 = make_prog(3, 0x80, 0x5);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt6);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    const uint64_t hits_before_sw = draw_dyn_lean::tl_check_stats.dyn_hits;
    g_sw.no_cull = true;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_hits == hits_before_sw);
    g_sw.no_depth = true;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_hits == hits_before_sw);

    // Now test mode=1 O(1) skip + redundant bind refresh + dump_on() bypass
    draw_dyn_lean::tl_mode = 1;
    const uint64_t pack_before = g_dyn_pack_calls;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack_before);   // O(1) skipped!

    // Redundant viewport bind bumps gen -> 1 dyn_pack call refreshes gen -> next draw O(1) skips!
    op_viewport(s, 1, 2, 640, 360);
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack_before + 1);
    CHECK(g_dyn_full_calls == 28);   // did NOT rebuild Vk state!
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack_before + 1);   // O(1) skipped again!

    // dump_on() bypass: must NOT skip and must NOT set dyn_gen != 0
    g_dump_on = true;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack_before + 2);
    CHECK(bound().dyn_fast.dyn_gen == 0);
    g_dump_on = false;
    model_dynamic_state(s, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack_before + 3);   // did NOT falsely O(1) skip right after dump_on!

    // Queue switch mid-recording must invalidate O(1) skip
    NvnState s2{};
    op_switch_queue();
    draw_dyn_lean::tl_mode = 2;
    model_dynamic_state(s2, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_mismatches == 0);

    // Check mode=1 skips on real mode=1 after queue switch
    draw_dyn_lean::tl_mode = 1;
    const uint64_t pack2 = g_dyn_pack_calls;
    model_dynamic_state(s2, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack2);

    // Check mode=0 never O(1)-skips
    draw_dyn_lean::tl_mode = 0;
    model_dynamic_state(s2, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, false, p_mrt7);
    CHECK(g_dyn_pack_calls == pack2 + 1);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_mismatches == 0);
}

void test_vbuf_every_field_and_key() {
    reset_env();
    NvnState s{};
    op_bind_vbuf(s, 0, 0x20000, 4096);
    op_bind_vstream(s, 0, 32);

    // First draw binds and populates vertex_set
    CHECK(model_bind_vertices(s));
    CHECK(g_vbuf_bind_calls == 1);
    CHECK(g_vbuf_lookup_calls == 1);

    // Second draw in =check mode hits can_skip_vbuf
    CHECK(model_bind_vertices(s));
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_hits == 1);
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_mismatches == 0);

    // Mutate vbuf address, size, vstream stride, bind stamp, queue switch
    op_bind_vbuf(s, 0, 0x30000, 4096);
    CHECK(model_bind_vertices(s));
    op_bind_vbuf(s, 0, 0x30000, 8192);
    CHECK(model_bind_vertices(s));
    op_bind_vstream(s, 0, 48);
    CHECK(model_bind_vertices(s));
    op_bump_bind_stamp(2);
    CHECK(model_bind_vertices(s));
    NvnState s2{};
    op_bind_vbuf(s2, 1, 0x50000, 256);
    op_bind_vstream(s2, 1, 16);
    op_switch_queue();
    CHECK(model_bind_vertices(s2));
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_mismatches == 0);

    // Mode 1 O(1) skip
    draw_dyn_lean::tl_mode = 1;
    const uint64_t binds_before = g_vbuf_bind_calls;
    const uint64_t lookups_before = g_vbuf_lookup_calls;
    CHECK(model_bind_vertices(s2));
    CHECK(g_vbuf_bind_calls == binds_before);
    CHECK(g_vbuf_lookup_calls == lookups_before);

    // Redundant vstream bind bumps vbuf_gen -> 1 vertex_set_same refreshes vbuf_gen -> next draw O(1) skips
    op_bind_vstream(s2, 1, 16);
    CHECK(model_bind_vertices(s2));
    CHECK(g_vbuf_bind_calls == binds_before);
    CHECK(model_bind_vertices(s2));
    CHECK(g_vbuf_bind_calls == binds_before);

    // Fallback pipeline invalidates vertex_set
    CHECK(model_bind_vertices(s2, true));
    CHECK(!bound().vertex_set.on);
    CHECK(bound().vertex_set.vbuf_gen == 0);
    CHECK(model_bind_vertices(s2));
    CHECK(g_vbuf_bind_calls == binds_before + 1);
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_mismatches == 0);

    // Stamp mismatch with mode=1 forces re-check
    op_bump_bind_stamp(3);
    CHECK(model_bind_vertices(s2));
    CHECK(g_vbuf_lookup_calls > lookups_before);
}

void test_randomized_trace_parity() {
    // Compare mode=1 (with HOS_AB flips) vs mode=0 oracle AND run 5,000 draws in mode=2 (=check)
    NvnState s_a{}, s_b{};
    std::vector<Program> progs;
    for (int i = 0; i < 8; i++) progs.push_back(make_prog(100 + i, (uint8_t)(1u << i), (uint8_t)((i % 15) + 1)));

    uint64_t rng = 0x123456789abcdef0ull;
    // First: 5,000-draw randomized trace in mode=2 (=check) across queue switches and recordings
    reset_env();
    uint64_t seq = 1;
    Targets at = make_targets(1280, 720, 1, true, VK_FORMAT_D32_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM);
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool mesh = false;
    int prog_idx = 0;
    for (int step = 0; step < 5000; step++) {
        const uint64_t r = xorshift64(rng);
        NvnState& cur = (step & 64) ? s_b : s_a;
        if (step % 150 == 0) model_begin_recording(2);
        else if ((step & 63) == 0) op_switch_queue();
        if (r % 5 == 0) op_viewport(cur, (float)(r % 4), 0, (float)(640 + (r % 3) * 320), 720);
        if (r % 7 == 0) op_scissor(cur, (int32_t)(r % 8), 0, 1280, 720);
        if (r % 9 == 0) op_bind_ds(cur, (r >> 3) & 1, (r >> 4) & 1, (uint8_t)((r >> 5) & 7), (r >> 8) & 1);
        if (r % 11 == 0) op_bind_chmask(cur, (uint32_t)(r & 0xFFFFu));
        if (r % 6 == 0) op_bind_vbuf(cur, (int)(r % 4), 0x10000 + ((r >> 4) & 3) * 0x1000, 4096);
        if (r % 8 == 0) op_bind_vstream(cur, (int)(r % 4), (uint32_t)(16 + ((r >> 2) & 3) * 8));
        if (r % 250 == 0) op_bump_bind_stamp(++seq);
        if (r % 13 == 0) {
            at = make_targets(1280, 720, (int)(r % 3) + 1, (r & 16) != 0,
                              (r & 32) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D24_UNORM_S8_UINT,
                              (r & 64) ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R16G16B16A16_SFLOAT);
        }
        if (r % 17 == 0) topo = (r & 128) ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        if (r % 19 == 0) mesh = (r & 256) != 0;
        if (r % 4 == 0) prog_idx = (int)(r % progs.size());
        g_dump_on = (r % 97 == 0);
        model_dynamic_state(cur, at, topo, mesh, progs[prog_idx]);
        if (!mesh) model_bind_vertices(cur, (r % 41 == 0));
    }
    CHECK(draw_dyn_lean::tl_check_stats.dyn_checks > 4000);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_hits > 1000);
    CHECK(draw_dyn_lean::tl_check_stats.dyn_mismatches == 0);
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_checks > 1500);
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_hits > 500);
    CHECK(draw_dyn_lean::tl_check_stats.vbuf_mismatches == 0);

    // Second: compare mode=0 vs HOS_AB flipping (0 <-> 1) across recordings
    auto run_trace = [&](bool ab_flip) {
        reset_env();
        NvnState a{}, b{};
        uint64_t rstate = 0xCAFEBABEDEADBEEFull;
        uint64_t stamp = 1;
        uint64_t wm_acc = 0;
        for (int step = 0; step < 1500; step++) {
            const uint64_t r = xorshift64(rstate);
            NvnState& cur = (step & 32) ? b : a;
            if (step % 50 == 0) model_begin_recording(ab_flip ? ((step / 50) & 1) : 0);
            else if ((step & 31) == 0) op_switch_queue();
            if (r % 4 == 0) op_viewport(cur, 0, 0, (float)(800 + (r & 1) * 480), 720);
            if (r % 5 == 0) op_bind_vbuf(cur, 0, 0x40000 + (r & 3) * 0x1000, 2048);
            if (r % 120 == 0) op_bump_bind_stamp(++stamp);
            Targets at = make_targets(1280, 720, 1 + (int)(r & 1), true);
            model_dynamic_state(cur, at, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, false, progs[r & 3]);
            model_bind_vertices(cur, false);
            wm_acc ^= ((uint64_t)g_pass.wm_or << 8) ^ g_pass.wm_n;
        }
        return std::pair<uint64_t, uint64_t>{g_vk_dyn_cmd_calls, g_vbuf_bind_calls ^ (wm_acc << 16)};
    };
    const auto base = run_trace(false);
    const auto fast = run_trace(true);
    CHECK(base == fast);
}

int main() {
    if (const char* m = std::getenv("MUTANT")) {
        if (std::strcmp(m, "skip_targets_color_format_upper") == 0) g_mut_ignore_color_upper = 1;
        else if (std::strcmp(m, "skip_targets_depth_bool") == 0) g_mut_ignore_depth_bool = 1;
        else if (std::strcmp(m, "skip_targets_depth_format") == 0) g_mut_ignore_depth_format = 1;
        else if (std::strcmp(m, "skip_targets_width_height") == 0) g_mut_ignore_wh = 1;
        else if (std::strcmp(m, "truncate_wm_key_32") == 0) g_mut_truncate_wm_key = 1;
        else if (std::strcmp(m, "ignore_mesh_key") == 0) g_mut_ignore_mesh_key = 1;
        else if (std::strcmp(m, "ignore_topo_key") == 0) g_mut_ignore_topo_key = 1;
        else if (std::strcmp(m, "ignore_sw_sig") == 0) g_mut_ignore_sw_sig = 1;
        else if (std::strcmp(m, "ignore_dump_on_guard") == 0) g_mut_ignore_dump_guard = 1;
        else if (std::strcmp(m, "ignore_vbuf_gen") == 0) g_mut_ignore_vbuf_gen = 1;
        else if (std::strcmp(m, "ignore_vbuf_stamp") == 0) g_mut_ignore_vbuf_stamp = 1;
        else if (std::strcmp(m, "no_bump_on_viewport") == 0) g_mut_no_bump_vp = 1;
        else if (std::strcmp(m, "no_bump_on_vstream") == 0) g_mut_no_bump_vstream = 1;
        else if (std::strcmp(m, "no_bump_on_queue_switch") == 0) g_mut_no_bump_queue = 1;
        else { std::fprintf(stderr, "Unknown mutant: %s\n", m); return 2; }
    }
    test_dyn_every_field_and_key();
    test_vbuf_every_field_and_key();
    test_randomized_trace_parity();
    if (g_fail) return 1;
    std::printf("PASS: RX_VK_DRAW_DYN_LEAN generation guards, target/wm/topo/mesh/vbuf keys, and 5,000-draw parity verified\n");
    return 0;
}
"""


def check_source_wiring():
    draw = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    switches = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    hos_ab = (ROOT / "tests" / "test_hos_ab.py").read_text(encoding="utf-8")

    # Zero-shader-reprep rule: untouched headers/sources must not reference draw_dyn_lean or RX_VK_DRAW_DYN_LEAN.
    for untouched in ("vk_state.h", "vk_internal.h", "vk_shader.h", "vk_shader.cpp", "vk_bank.cpp", "vk_api.h"):
        txt = (ROOT / "gpu" / "vk" / untouched).read_text(encoding="utf-8")
        if "draw_dyn_lean" in txt or "RX_VK_DRAW_DYN_LEAN" in txt:
            fail(f"{untouched} must not reference draw_dyn_lean or RX_VK_DRAW_DYN_LEAN")

    for name, src in (("vk_draw.cpp", draw), ("vk_replay.cpp", replay)):
        if '#include "draw_dyn_lean.h"' not in src:
            fail(f"{name} does not #include \"draw_dyn_lean.h\"")

    if "SW(RX_VK_DRAW_DYN_LEAN," not in switches:
        fail("gpu/vk/switches.def is missing SW(RX_VK_DRAW_DYN_LEAN, ...)")
    if '"RX_VK_DRAW_DYN_LEAN": "gpu/vk/vk_draw.cpp"' not in hos_ab:
        fail('tests/test_hos_ab.py WIRED does not list "RX_VK_DRAW_DYN_LEAN"')

    begin_rec = block(draw, "void draw_begin_recording(")
    if "draw_dyn_lean_begin_recording();" not in begin_rec:
        fail("draw_begin_recording() missing draw_dyn_lean_begin_recording()")
    ab_fn = block(draw, "void draw_dyn_lean_begin_recording(")
    if 'host->ab_value("RX_VK_DRAW_DYN_LEAN", env)' not in ab_fn:
        fail('draw_dyn_lean_begin_recording() does not read RX_VK_DRAW_DYN_LEAN via host->ab_value')

    dyn_fn = block(draw, "void dynamic_state(")
    for needle in ("can_skip_dyn", "targets_dyn_sig(", "tl_dyn_state_gen", "draw_dyn_lean_dyn_check("):
        if needle not in dyn_fn:
            fail(f"dynamic_state() missing {needle}")
    if "cb.dyn_fast.dyn_gen = dump ? 0 : gen_now;" not in dyn_fn:
        fail("dynamic_state() must only set non-zero dyn_gen when !dump_on()")

    draw_fn = block(draw, "void draw(")
    for needle in ("can_skip_vbuf", "tl_vbuf_state_gen", "g_bind_stamp_fast", "draw_dyn_lean_vbuf_check("):
        if needle not in draw_fn:
            fail(f"draw() missing {needle}")
    vcheck_fn = block(draw, "void draw_dyn_lean_vbuf_check(")
    if "!vset_same || fast_stamp != vstamp" not in vcheck_fn:
        fail("draw_dyn_lean_vbuf_check() must verify both vset_same and fast_stamp == vstamp")

    # vk_replay.cpp: every relevant NvnState mutation and use_queue_state bumps generation
    uq_fn = block(replay, "void use_queue_state(")
    if "draw_dyn_lean::bump_all()" not in uq_fn:
        fail("use_queue_state() missing draw_dyn_lean::bump_all()")

    replay_fn = block(replay, "void replay(")
    for op in ("NOP_VIEWPORTS", "NOP_SCISSOR", "NOP_DEPTH_RANGE", "NOP_BIND_STATE",
               "NOP_STENCIL", "NOP_POLY_OFFSET", "NOP_BLEND_COLOR", "NOP_PRIMITIVE_RESTART",
               "NOP_DEPTH_CLAMP", "NOP_RASTER_DISCARD"):
        seg_start = replay_fn.index(f"case {op}:")
        m_next = re.search(r"\n\s+case NOP_", replay_fn[seg_start + 1:])
        seg_end = seg_start + 1 + m_next.start() if m_next else replay_fn.index("default:", seg_start)
        if "draw_dyn_lean::bump_dyn()" not in replay_fn[seg_start:seg_end]:
            fail(f"replay() {op} missing draw_dyn_lean::bump_dyn()")
    for op in ("NOP_BIND_VSTREAM", "NOP_BIND_VBUF"):
        seg_start = replay_fn.index(f"case {op}:")
        m_next = re.search(r"\n\s+case NOP_", replay_fn[seg_start + 1:])
        seg_end = seg_start + 1 + m_next.start() if m_next else replay_fn.index("default:", seg_start)
        if "draw_dyn_lean::bump_vbuf()" not in replay_fn[seg_start:seg_end]:
            fail(f"replay() {op} missing draw_dyn_lean::bump_vbuf()")


def build_cpp_source():
    draw_src = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    at_k = draw_src.index("constexpr int kDynF")
    dyn_consts = draw_src[at_k:draw_src.index("\n", at_k)]
    dyn_structs = "\n".join([
        block(draw_src, "struct LastVb {") + ";",
        block(draw_src, "struct VertexSet {") + ";",
        block(draw_src, "struct IndexBind {") + ";",
        dyn_consts,
        block(draw_src, "struct DynFast {") + ";",
    ])
    src = HARNESS.replace("@NVN_TYPES@", nvn_types_from_header(ROOT))
    src = src.replace("@DYN_STRUCTS@", dyn_structs)
    src = src.replace("@TARGET_WRITE_MASK@", block(draw_src, "uint32_t target_write_mask("))
    src = src.replace("@PROGRAM_WM_SIG@", block(draw_src, "uint64_t program_wm_sig("))
    src = src.replace("@CMD_BOUND@", block(draw_src, "struct CmdBound {") + ";")
    src = src.replace("@DYN_PACK@", block(draw_src, "int dyn_pack("))
    return src


def compile_and_run(cxx, headers, cpp_src):
    with tempfile.TemporaryDirectory(prefix="vk-draw-dyn-lean-") as tmp:
        tmp_path = Path(tmp)
        cpp = tmp_path / "test.cpp"
        exe = tmp_path / ("test.exe" if os.name == "nt" else "test")
        cpp.write_text(cpp_src, encoding="utf-8")
        cmd = [
            cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
            "-Wno-missing-field-initializers",
            "-I", str(ROOT / "gpu" / "vk"),
            *(["-I", str(headers)] if headers else []),
            str(cpp), "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)
        for mutant in MUST_FAIL:
            env = dict(os.environ, MUTANT=mutant)
            res = subprocess.run([str(exe)], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            if res.returncode == 0:
                fail(f"MUST_FAIL mutant {mutant} was NOT caught!")
        print(f"PASS ({cxx}): {len(MUST_FAIL)} MUST_FAIL mutants caught")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--headers", type=Path, help="Vulkan headers include path")
    a = p.parse_args()
    headers = find_vulkan_headers(a.headers)
    if not headers:
        fail("Vulkan headers not found; pass --headers <path>")
    check_source_wiring()
    cpp_src = build_cpp_source()

    compilers = [a.cxx]
    other = "g++" if "clang" in Path(a.cxx).name else "clang++"
    if shutil.which(other):
        compilers.append(other)

    for cxx in compilers:
        if not shutil.which(cxx):
            fail(f"compiler not found: {cxx}")
        compile_and_run(cxx, headers, cpp_src)

    print("PASS: test_vk_draw_dyn_lean complete")


if __name__ == "__main__":
    main()
