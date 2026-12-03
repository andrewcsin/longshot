"""RX_VK_DRAW_DYN_LEAN (gpu/vk/draw_dyn_lean.h): the O(1) dynamic-state and vertex-stream skips, run as production has them.

Compiled from the production text, not a model of it: vk_draw.cpp's dynamic_state(), dyn_pack(), the switch's mode and check
functions, CmdBound, draw()'s pipeline bind and vertex-stream block; vk_replay.cpp's replay() cases that set the state those
read, payload() and use_queue_state(); gpu/vk/draw_dyn_lean.h whole and vk_state.h's NvnState. Only the Vulkan commands, the
buffer lookup, the bind stamp and the host are stood in: each Vulkan command is logged with its arguments.

- Directed: an identical draw packs nothing and reads no bind stamp (the fast path is taken); every replayed state op, a
  queue switch, a recording start, a masked clear, each Targets field the key holds, topology, mesh, write masks, the
  debug switches, the mods' pipeline hooks, a dump, a bind-stamp change and a fallback pipeline each make the next draw
  work its state out again, and the draw after that skip again.
- Random traces: modes 0 (legacy), 1 (on), 2 (=check) and HOS_AB flips between recordings record the same Vulkan commands
  draw by draw, and =check reports no mismatch over thousands of hits.
- Mutants: each edit of the production text in MUTANTS (undoing a fast path, dropping a key field, a missing generation
  bump) is compiled and must fail. The runs have no RX_ variable from the caller's environment.

python -I -B tests/test_vk_draw_dyn_lean.py [--cxx clang++] [--headers <Vulkan include>]
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import glob
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]
SOURCES = {
    "draw": "gpu/vk/vk_draw.cpp",
    "replay": "gpu/vk/vk_replay.cpp",
    "lean": "gpu/vk/draw_dyn_lean.h",
    "state": "gpu/vk/vk_state.h",
}
# The replay() cases that write what dyn_pack() and the vertex-stream block read (no other case may write it)
REPLAY_CASES = ("NOP_VIEWPORTS", "NOP_SCISSOR", "NOP_DEPTH_RANGE", "NOP_BIND_STATE", "NOP_BIND_VSTREAM", "NOP_BIND_VBUF",
                "NOP_STENCIL", "NOP_POLY_OFFSET", "NOP_BLEND_COLOR", "NOP_PRIMITIVE_RESTART", "NOP_DEPTH_CLAMP",
                "NOP_RASTER_DISCARD")
KEYED_FIELDS = ("viewport", "scissor", "depth_near", "depth_far", "blend", "blend_color", "color", "chmask", "ms", "poly",
                "ds", "stencil_ref", "stencil_mask", "stencil_value_mask", "poly_offset", "restart", "depth_clamp",
                "raster_discard", "vbuf", "vstream")

# (name, source, production text, what it is changed to): each must make the check fail
MUTANTS = (
    ("undo_dyn_fast_path", "draw", "if (draw_dyn_lean::tl_mode == 1 && can_skip_dyn) {", "if (false && can_skip_dyn) {"),
    ("undo_vbuf_fast_path", "draw", "if (draw_dyn_lean::tl_mode != 1 || !can_skip_vbuf) {", "if (true || !can_skip_vbuf) {"),
    ("dyn_key_ignores_generation", "draw", "cb.dyn_fast.dyn_gen == gen_now && ", ""),
    ("dyn_key_ignores_targets", "draw", "cb.dyn_fast.at_sig == at_sig &&", ""),
    ("dyn_key_ignores_topology", "draw", "cb.dyn_fast.topo_key == topo_key_now &&", ""),
    ("dyn_key_ignores_write_masks", "draw", "cb.dyn_fast.wm_key == wm_key_now &&", ""),
    ("dyn_key_ignores_mesh", "draw", "cb.dyn_fast.mesh_key == mesh_key_now;", "true;"),
    ("dyn_key_ignores_switches", "draw", "program_wm_sig(p) | (sw_sig << 48)", "program_wm_sig(p) | (sw_sig & 0)"),
    ("dyn_key_truncates_write_masks", "draw", "program_wm_sig(p) | (sw_sig << 48)", "(uint32_t)program_wm_sig(p) | (sw_sig << 48)"),
    ("targets_sig_drops_upper_colors", "lean", "for (int i = 0; i < 8; i += 2)", "for (int i = 0; i < 4; i += 2)"),
    ("targets_sig_drops_depth", "lean", "((depth ? 1ull : 0ull) << 32)", "((depth ? 0ull : 0ull) << 32)"),
    ("targets_sig_drops_depth_format", "lean", "| (uint64_t)depth_format);", "| ((uint64_t)depth_format & 0));"),
    ("targets_sig_drops_height", "lean", "| (uint64_t)height;", "| (uint64_t)(height & 0);"),
    ("vbuf_key_ignores_generation", "draw", "cb.vertex_set.vbuf_gen == vbuf_gen_now &&", ""),
    ("vbuf_key_ignores_stamp", "draw", "cb.vertex_set.stamp == fast_stamp;", "true;"),
    ("bump_dyn_does_nothing", "lean", "inline void bump_dyn() noexcept { tl_dyn_state_gen++; }",
     "inline void bump_dyn() noexcept {}"),
    ("bump_vbuf_does_nothing", "lean", "inline void bump_vbuf() noexcept { tl_vbuf_state_gen++; }",
     "inline void bump_vbuf() noexcept {}"),
    ("no_bump_viewports", "replay", "std::memcpy(s.viewport[v.first + i], v.v[i], 16);\n            draw_dyn_lean::bump_dyn();",
     "std::memcpy(s.viewport[v.first + i], v.v[i], 16);"),
    ("no_bump_scissor", "replay", "s.scissor[3] = c.h;\n            draw_dyn_lean::bump_dyn();", "s.scissor[3] = c.h;"),
    ("no_bump_depth_range", "replay", "s.depth_far = d.f;\n            draw_dyn_lean::bump_dyn();", "s.depth_far = d.f;"),
    ("no_bump_bind_state", "replay", "if (b.kind <= 5) draw_dyn_lean::bump_dyn();", ""),
    ("no_bump_stencil", "replay", "(uint32_t)st.ref;\n            }\n            draw_dyn_lean::bump_dyn();",
     "(uint32_t)st.ref;\n            }"),
    ("no_bump_poly_offset", "replay", "s.poly_offset[2] = o.clamp;\n            draw_dyn_lean::bump_dyn();",
     "s.poly_offset[2] = o.clamp;"),
    ("no_bump_blend_color", "replay", ".rgba, 16); draw_dyn_lean::bump_dyn(); break;", ".rgba, 16); break;"),
    ("no_bump_primitive_restart", "replay", "(uint32_t)r.index;\n            draw_dyn_lean::bump_dyn();", "(uint32_t)r.index;"),
    ("no_bump_depth_clamp", "replay", "s.depth_clamp = payload<nvn_p_flag>(a, avail).value != 0; draw_dyn_lean::bump_dyn();",
     "s.depth_clamp = payload<nvn_p_flag>(a, avail).value != 0;"),
    ("no_bump_raster_discard", "replay",
     "s.raster_discard = payload<nvn_p_flag>(a, avail).value != 0; draw_dyn_lean::bump_dyn();",
     "s.raster_discard = payload<nvn_p_flag>(a, avail).value != 0;"),
    ("no_bump_vstream", "replay", "s.vstream[i] = v.st[i];\n            draw_dyn_lean::bump_vbuf();", "s.vstream[i] = v.st[i];"),
    ("no_bump_vbuf", "replay", "s.vbuf[v.first + i] = v.r[i];\n            draw_dyn_lean::bump_vbuf();",
     "s.vbuf[v.first + i] = v.r[i];"),
    ("no_bump_queue_switch", "replay", "    cur_state = s;\n    draw_dyn_lean::bump_all();", "    cur_state = s;"),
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


HEAD = r"""
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan.h>
#include "compat/longshot_env.h"
#include "../render/rx_nvn.h"
#include "draw_key.h"
#include "vk_program_hooks.h"
#define FINE_N(...) ((void)0)
#define FINE_X(...) ((void)0)
#define FINE_SCOPE(...)

// gpu/vk/draw_dyn_lean.h
/* DRAW_DYN_LEAN_H */

// ---- The Vulkan commands: each call is a line of the command log, with its arguments, so that two runs of one trace
// can be compared call by call
std::string g_cmd_log;
void note(const char* name, const void* p, size_t n) {
    static const char hex[] = "0123456789abcdef";
    g_cmd_log += name;
    g_cmd_log += ' ';
    for (size_t i = 0; i < n; i++) {
        const unsigned b = static_cast<const unsigned char*>(p)[i];
        g_cmd_log += hex[b >> 4], g_cmd_log += hex[b & 15];
    }
    g_cmd_log += '\n';
}
template <class T>
void note_v(const char* name, const T& v) { note(name, &v, sizeof v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetViewportWithCount(VkCommandBuffer, uint32_t n, const VkViewport* v) { note("viewport", v, n * sizeof *v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetScissorWithCount(VkCommandBuffer, uint32_t n, const VkRect2D* r) { note("scissor", r, n * sizeof *r); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetBlendConstants(VkCommandBuffer, const float c[4]) { note("blend_constants", c, 16); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilReference(VkCommandBuffer, VkStencilFaceFlags f, uint32_t v) {
    const uint32_t a[2] = {f, v};
    note_v("stencil_reference", a);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilCompareMask(VkCommandBuffer, VkStencilFaceFlags f, uint32_t v) {
    const uint32_t a[2] = {f, v};
    note_v("stencil_compare_mask", a);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilWriteMask(VkCommandBuffer, VkStencilFaceFlags f, uint32_t v) {
    const uint32_t a[2] = {f, v};
    note_v("stencil_write_mask", a);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBias(VkCommandBuffer, float c, float clamp, float slope) {
    const float a[3] = {c, clamp, slope};
    note_v("depth_bias", a);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBiasEnable(VkCommandBuffer, VkBool32 v) { note_v("depth_bias_enable", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetLineWidth(VkCommandBuffer, float v) { note_v("line_width", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthBoundsTestEnable(VkCommandBuffer, VkBool32 v) { note_v("depth_bounds", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetCullMode(VkCommandBuffer, VkCullModeFlags v) { note_v("cull", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetFrontFace(VkCommandBuffer, VkFrontFace v) { note_v("front", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetPrimitiveTopology(VkCommandBuffer, VkPrimitiveTopology v) { note_v("topology", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetPrimitiveRestartEnable(VkCommandBuffer, VkBool32 v) { note_v("restart", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthTestEnable(VkCommandBuffer, VkBool32 v) { note_v("depth_test", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthWriteEnable(VkCommandBuffer, VkBool32 v) { note_v("depth_write", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthCompareOp(VkCommandBuffer, VkCompareOp v) { note_v("depth_op", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilTestEnable(VkCommandBuffer, VkBool32 v) { note_v("stencil_test", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetStencilOp(VkCommandBuffer, VkStencilFaceFlags f, VkStencilOp fail, VkStencilOp pass,
                                             VkStencilOp depth_fail, VkCompareOp op) {
    const uint32_t a[5] = {f, (uint32_t)fail, (uint32_t)pass, (uint32_t)depth_fail, (uint32_t)op};
    note_v("stencil_op", a);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetRasterizerDiscardEnable(VkCommandBuffer, VkBool32 v) { note_v("discard", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetPolygonModeEXT(VkCommandBuffer, VkPolygonMode v) { note_v("polygon", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetDepthClampEnableEXT(VkCommandBuffer, VkBool32 v) { note_v("clamp", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetAlphaToCoverageEnableEXT(VkCommandBuffer, VkBool32 v) { note_v("a2c", v); }
VKAPI_ATTR void VKAPI_CALL vkCmdSetColorBlendEnableEXT(VkCommandBuffer, uint32_t first, uint32_t n, const VkBool32* v) {
    note_v("blend_enable_first", first);
    note("blend_enable", v, n * sizeof *v);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetColorBlendEquationEXT(VkCommandBuffer, uint32_t first, uint32_t n,
                                                         const VkColorBlendEquationEXT* v) {
    note_v("blend_equation_first", first);
    note("blend_equation", v, n * sizeof *v);
}
VKAPI_ATTR void VKAPI_CALL vkCmdSetColorWriteMaskEXT(VkCommandBuffer, uint32_t first, uint32_t n, const VkColorComponentFlags* v) {
    note_v("write_mask_first", first);
    note("write_mask", v, n * sizeof *v);
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindVertexBuffers2(VkCommandBuffer, uint32_t first, uint32_t n, const VkBuffer* b,
                                                   const VkDeviceSize* o, const VkDeviceSize* z, const VkDeviceSize* s) {
    const uint32_t range[2] = {first, n};
    note_v("vertex_bind", range);
    note("vertex_buffers", b + first, n * sizeof *b);
    note("vertex_offsets", o + first, n * sizeof *o);
    note("vertex_sizes", z + first, n * sizeof *z);
    note("vertex_strides", s + first, n * sizeof *s);
}
VKAPI_ATTR void VKAPI_CALL vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint point, VkPipeline pl) {
    const uint64_t a[2] = {(uint64_t)point, (uint64_t)(uintptr_t)pl};
    note_v("pipeline", a);
}

namespace mkwvk {
// ---- Stand-ins: the host, the device, the debug switches, the dump and the mods' hooks, each set by the driver below
void logf(const char*, ...) {}
bool g_dump = false;
bool dump_on() { return g_dump; }
int dump_seq() { return 0; }
struct Switches {
    bool no_cull = false, no_depth = false, ignore_discard = false;
} g_sw;
const Switches& sw() { return g_sw; }
struct {
    bool eds3_blend = true, eds3_polygon = true, eds3_clamp = true, eds3_a2c = true;
    struct {
        float equal_depth_bias = 64.0f;
    } policy;
} dev;
bool depth_aspect(VkFormat f) { return f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D24_UNORM_S8_UINT; }
bool has_stencil(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT; }
int g_ab_mode = 1;   // (what HOS_AB gives the recording that starts next)
struct Host {
    int (*ab_value)(const char* name, int normal);
};
Host g_host{[](const char*, int) { return g_ab_mode; }};
Host* host = &g_host;
const program_hooks::Table* g_hooks = nullptr;
const program_hooks::Table* program_hooks_now() { return g_hooks; }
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
    bool fallback = false;
    VkShaderStageFlags push_stages = 0;
    std::vector<Stage> stages;
    mutable std::atomic<int64_t> wm_sig{-1};
};
struct Texture {};
struct Pass {
    uint32_t wm_or = 0, wm_n = 0;
} g_pass;
Pass& pass() { return g_pass; }
constexpr uint32_t kPushSize = 128;

// ---- vk_state.h
/* NVN_STATE */

// ---- vk_draw.cpp
/* TARGETS */
/* BOUND_STRUCTS */
CmdBound g_bound;
CmdBound& bound() { return g_bound; }
/* DYN_PACK */
unsigned g_packs = 0;   // (dyn_pack's calls: the work the O(1) skip saves)
int dyn_pack(const NvnState& s, const Targets& at, VkPrimitiveTopology topo, bool mesh, uint64_t wm_sig, float* fp, uint32_t* up,
             uint8_t* raw) {
    ++g_packs;
    return dyn_pack_production(s, at, topo, mesh, wm_sig, fp, up, raw);
}
/* WM */
/* LEAN_FUNCTIONS */
/* DYNAMIC_STATE */
struct BufferRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};
/* KEPT_VERTEX */
KeptVertex kept_vb[16]{};
std::atomic<uint64_t> g_bind_stamp_fast{1};
uint64_t g_stamp = 1;   // (what gpu_bind_stamp() works out: the pools, the mirrors, the submission)
unsigned g_stamp_reads = 0, g_lookups = 0;
uint64_t gpu_bind_stamp() { return ++g_stamp_reads, g_stamp; }
uint64_t lean_bind_stamp() { return gpu_bind_stamp(); }   // (RX_VK_DRAW_OVERHEAD_LEAN: =0's, the stamp itself)
constexpr uint64_t kUnmapped = 0xBAD000;   // (a buffer address no pool holds)
BufferRef gpu_buffer_bind(uint64_t addr, uint64_t, bool) {
    ++g_lookups;
    if (addr == kUnmapped) return {};
    return {reinterpret_cast<VkBuffer>(static_cast<uintptr_t>(addr | 1)), addr & 0xF0};
}
VkBuffer zero_buffer = reinterpret_cast<VkBuffer>(uintptr_t{0xDEAD0});
bool cmd_fast_on() { return true; }
/// draw()'s pipeline bind and vertex streams, as there (a fallback or mesh draw binds no stream)
bool bind_vertices(VkCommandBuffer cmd, const NvnState& s, const Program& p, VkPipeline pl, bool streams) {
    CmdBound& cb = bound();
    /* BIND_PIPELINE */
    if (p.fallback || !streams) return true;
    /* BIND_VERTICES */
    return vertex_complete;
}

// ---- vk_replay.cpp
/* PAYLOAD */
void replay_op(NvnState& s, int op, const uint8_t* a, uint32_t avail) {
    switch (op) {
/* REPLAY_CASES */
    default: break;
    }
}
void occ_state_copied(NvnState&) {}
/* QUEUE_STATES */
/* USE_QUEUE_STATE */
} // namespace mkwvk
"""

DRIVER = r"""
using namespace mkwvk;

int failures = 0;
void check(bool ok, const char* what, const char* detail = "") {
    if (ok) return;
    std::printf("FAIL: %s%s%s\n", what, *detail ? ": " : "", detail);
    ++failures;
}

template <class T>
void put(int code, const T& v) {
    replay_op(*cur_state, code, reinterpret_cast<const uint8_t*>(&v), (uint32_t)sizeof v);
}
template <class T>
void bind_state(int kind, const T& st) {
    static_assert(sizeof st <= sizeof(nvn_p_bind_state::bytes));
    nvn_p_bind_state b{};
    b.kind = kind;
    std::memcpy(b.bytes, &st, sizeof st);
    put(NOP_BIND_STATE, b);
}

// The replayed state ops, each with a small value v (so that values repeat and binds are often redundant)
constexpr int kOps = 17, kVbufOps = 15;   // (ops from kVbufOps on bind vertex streams)
const char* const kOpNames[kOps] = {"NOP_VIEWPORTS", "NOP_SCISSOR", "NOP_DEPTH_RANGE", "NOP_BIND_STATE blend",
                                    "NOP_BIND_STATE colour", "NOP_BIND_STATE channel mask", "NOP_BIND_STATE multisample",
                                    "NOP_BIND_STATE polygon", "NOP_BIND_STATE depth-stencil", "NOP_STENCIL",
                                    "NOP_POLY_OFFSET", "NOP_BLEND_COLOR", "NOP_PRIMITIVE_RESTART", "NOP_DEPTH_CLAMP",
                                    "NOP_RASTER_DISCARD", "NOP_BIND_VSTREAM", "NOP_BIND_VBUF"};
void apply_op(int k, uint32_t v) {
    switch (k) {
    case 0: {
        nvn_p_viewports p{};
        p.n = 1;
        p.v[0][0] = (float)(v & 1), p.v[0][2] = (v & 2) ? 640.0f : 1280.0f, p.v[0][3] = 720.0f;
        put(NOP_VIEWPORTS, p);
        break;
    }
    case 1: put(NOP_SCISSOR, nvn_p_scissor{(int32_t)(v & 3) * 8, 0, 1280, 720}); break;
    case 2: put(NOP_DEPTH_RANGE, nvn_p_depth_range{0.25f * (float)(v & 3), 1.0f}); break;
    case 3: {
        nvn_blend_st b{};
        b.target = v & 1, b.src_rgb = 1 + (v % 3), b.dst_rgb = 2, b.src_a = 1, b.dst_a = 1, b.eq_rgb = 1, b.eq_a = 1;
        bind_state(0, b);
        break;
    }
    case 4: {
        nvn_color_st c{};
        c.blend_en = v & 3;
        bind_state(1, c);
        break;
    }
    case 5: bind_state(2, nvn_chmask_st{0xffffffffu ^ ((v & 3) * 0x11u)}); break;
    case 6: {
        nvn_ms_st m{};
        m.a2c = v & 1;
        bind_state(3, m);
        break;
    }
    case 7: {
        nvn_poly_st p{};
        p.cull = v & 3, p.front = (v >> 2) & 1, p.mode = 2, p.offset_en = v & 1;
        bind_state(4, p);
        break;
    }
    case 8: {
        nvn_ds_st d{};
        d.dt = 1, d.dw = v & 1, d.df = 2 + (v % 3), d.st = (v >> 1) & 1, d.sf_f = 8, d.sf_b = 8;
        d.fail_f = d.zfail_f = d.zpass_f = d.fail_b = d.zfail_b = d.zpass_b = 1 + (v & 1);
        bind_state(5, d);
        break;
    }
    case 9: put(NOP_STENCIL, nvn_p_stencil{(int32_t)(1 + v % 3), (int32_t)(v * 0x11), (int32_t)(v * 0x11), (int32_t)v,
                                           (int32_t)(v % 3)}); break;
    case 10: put(NOP_POLY_OFFSET, nvn_p_poly_offset{0.0f, 2.0f * (float)(v & 1), 0.0f}); break;
    case 11: put(NOP_BLEND_COLOR, nvn_p_blend_color{{0.5f * (float)(v & 1), 0.0f, 0.0f, 1.0f}}); break;
    case 12: put(NOP_PRIMITIVE_RESTART, nvn_p_restart{(int32_t)(v & 1), 0xffff}); break;
    case 13: put(NOP_DEPTH_CLAMP, nvn_p_flag{(int32_t)(v & 1), 0}); break;
    case 14: put(NOP_RASTER_DISCARD, nvn_p_flag{(int32_t)(v & 1), 0}); break;
    case 15: {
        nvn_p_bind_vstream p{};
        p.n = 3;
        for (int i = 0; i < 3; i++) p.st[i].stride = 16 + 16 * ((v >> i) & 1);
        put(NOP_BIND_VSTREAM, p);
        break;
    }
    default: {
        nvn_p_bind_vbuf p{};
        p.first = (int32_t)(v % 3), p.n = 1;
        p.r[0].address = v == 5 ? kUnmapped : 0x10000 + 0x1000 * (v & 3);
        p.r[0].size = 256u << (v & 1);
        put(NOP_BIND_VBUF, p);
        break;
    }
    }
}

// The draws' inputs
Targets make_targets(uint32_t w, uint32_t h, int n, VkFormat depth, VkFormat c0 = VK_FORMAT_R8G8B8A8_UNORM) {
    static Texture colour[8], z;
    Targets at{};
    at.width = w, at.height = h, at.n = n;
    for (int i = 0; i < n; i++) at.color[i] = &colour[i], at.color_format[i] = c0;
    at.depth = depth ? &z : nullptr, at.depth_format = depth;
    return at;
}
constexpr int kTargets = 13;
Targets targets[kTargets];
constexpr int kProgs = 6;
Program progs[kProgs];
void program(int i, uint64_t key, uint32_t stored, uint8_t comps, bool fallback = false) {
    Program& p = progs[i];
    p.key = key, p.fallback = fallback;
    p.stages.assign(1, Stage{});
    for (int t = 0; t < 8; t++)
        if (stored >> t & 1) p.stages[0].info.stores_frag_color[t] = true, p.stages[0].info.frag_color_components[t] = comps;
}
program_hooks::Table hooks_shape, hooks_shape_next, hooks_by_program;
const program_hooks::Table* const kHooks[4] = {nullptr, &hooks_shape, &hooks_shape_next, &hooks_by_program};
void setup() {
    targets[0] = make_targets(1280, 720, 1, VK_FORMAT_D32_SFLOAT);
    targets[1] = make_targets(640, 720, 1, VK_FORMAT_D32_SFLOAT);
    targets[2] = make_targets(1280, 360, 1, VK_FORMAT_D32_SFLOAT);
    targets[3] = make_targets(1280, 720, 1, VK_FORMAT_UNDEFINED);
    targets[4] = make_targets(1280, 720, 1, VK_FORMAT_D24_UNORM_S8_UINT);
    targets[5] = make_targets(1280, 720, 2, VK_FORMAT_D32_SFLOAT);
    targets[6] = make_targets(1280, 720, 7, VK_FORMAT_D32_SFLOAT);
    targets[6].color_format[6] = VK_FORMAT_R16G16B16A16_SFLOAT;
    targets[7] = targets[6];
    targets[7].color_format[7] = VK_FORMAT_R8_UNORM;   // (past n: dyn_pack holds all 8)
    targets[8] = targets[0];
    targets[8].color_format[5] = VK_FORMAT_R16_SFLOAT;
    targets[9] = make_targets(768, 768, 0, VK_FORMAT_D32_SFLOAT);     // (a character's shadow map: the hooks' shape)
    targets[10] = make_targets(1024, 1024, 0, VK_FORMAT_D32_SFLOAT);  // (a cascade)
    targets[11] = make_targets(1280, 720, 1, VK_FORMAT_D32_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT);
    targets[12] = targets[0];
    targets[12].depth = nullptr;   // (a depth format without its texture: dyn_pack holds both)
    program(0, 0x10, 1, 0xF);
    program(1, 0x11, 1, 0xF);    // (program 0's write masks: the key holds those, not the program)
    program(2, 0x12, 3, 0x7);
    program(3, 0x13, 0x40, 0x3);
    program(4, 0x14, 0x40, 0x5);   // (program 3's but for target 6: bits past 32 of the signature)
    program(5, 0x15, 1, 0xF, true);
    program_hooks::Pipeline shadow{};
    shadow.by_shape = true;
    shadow.shape = GameTargetShape{0, 1, 1, 0, 768};
    shadow.constant = 250000.0f;
    hooks_shape.generation = 5;
    hooks_shape.pipelines = {shadow};
    hooks_shape_next = hooks_shape;
    hooks_shape_next.generation = 6;
    hooks_shape_next.pipelines[0].constant = 125000.0f;
    program_hooks::Pipeline own{};
    own.program = 0x11, own.constant = 4.0f;
    hooks_by_program.generation = 7;
    hooks_by_program.pipelines = {own};
    hooks_by_program.pipelines_by_program = true;
}

// A run: the switch's mode for each recording, and the world it draws in
int g_policy = 1;   // (0, 1, 2: that mode throughout; 3: 0 and 1 by turns; 4: 1 and 2 by turns, as HOS_AB flips)
unsigned g_recordings = 0;
void begin_recording() {   // (draw_begin_recording: the switch read for the recording, nothing known bound)
    const unsigned n = g_recordings++;
    g_ab_mode = g_policy < 3 ? g_policy : g_policy == 3 ? (int)(n & 1) : 1 + (int)(n & 1);
    draw_dyn_lean_begin_recording();
    bound().reset();
}
struct Draw {
    int at = 0, prog = 0;
    VkPrimitiveTopology topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    bool mesh = false;
} c;
void world(int policy) {
    g_policy = policy, g_recordings = 0;
    g_cmd_log.clear();
    g_bound = CmdBound{};
    for (KeptVertex& k : kept_vb) k = KeptVertex{};
    g_pass = Pass{};
    state = NvnState{};
    qstates.clear(), q_ubo_gens.clear();
    cur_state = &state, cur_ubo_gen = state_ubo_gen_arr.data();
    g_stamp = 1, g_bind_stamp_fast.store(1);
    g_sw = Switches{}, g_dump = false, g_hooks = nullptr;
    g_packs = g_stamp_reads = g_lookups = 0;
    draw_dyn_lean::tl_check_stats = {};
    c = Draw{};
    begin_recording();
}
void draw() {
    const VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(uintptr_t{0x100});
    const Program& p = progs[c.prog];
    g_pass = Pass{};
    dynamic_state(cmd, *cur_state, targets[c.at], c.topo, c.mesh && !p.fallback, p);
    const VkPipeline pl = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x1000 + p.key));
    const bool complete = bind_vertices(cmd, *cur_state, p, pl, !c.mesh);
    char line[64];
    std::snprintf(line, sizeof line, "draw wm_or %x wm_n %u complete %d\n", g_pass.wm_or, g_pass.wm_n, (int)complete);
    g_cmd_log += line;
}

// ---- Directed: the fast path is taken, and each way the state changes ends it for one draw
void redo(const char* what, bool dyn, bool streams) {
    const unsigned packs = g_packs, reads = g_stamp_reads;
    draw();
    if (dyn) check(g_packs == packs + 1, "the next draw works its dynamic state out again", what);
    if (streams) check(g_stamp_reads > reads, "the next draw compares its vertex streams again", what);
    const unsigned packs2 = g_packs, reads2 = g_stamp_reads;
    const size_t log = g_cmd_log.size();
    draw();
    check(g_packs == packs2, "the draw after it skips its dynamic state again", what);
    check(g_stamp_reads == reads2, "the draw after it skips its vertex streams again", what);
    check(g_cmd_log.compare(log, 5, "draw ") == 0, "the draw after it records no command", what);
}
void directed() {
    world(1);
    apply_op(15, 0), apply_op(16, 0);
    draw();
    {
        const unsigned packs = g_packs, reads = g_stamp_reads, lookups = g_lookups;
        const size_t log = g_cmd_log.size();
        draw();
        check(g_packs == packs, "an identical draw packs no dynamic state (the O(1) skip)");
        check(g_stamp_reads == reads && g_lookups == lookups, "an identical draw reads no bind stamp and looks no buffer up");
        check(g_cmd_log.compare(log, 5, "draw ") == 0, "an identical draw records no command");
    }
    for (int k = 0; k < kOps; k++) {
        apply_op(k, 1);
        redo(kOpNames[k], k < kVbufOps, k >= kVbufOps);
        apply_op(k, 0);
        redo(kOpNames[k], k < kVbufOps, k >= kVbufOps);
    }
    use_queue_state(7);   // (a queue seen first: its state a copy of this one)
    redo("a switch to another queue's state", true, true);
    use_queue_state(0);
    redo("a switch back to the first queue's state", true, true);
    begin_recording();
    redo("a recording start", true, true);
    bound().reset_keeping_index();
    redo("commands of something else (a masked clear)", true, true);
    const struct { int at; const char* what; } changes[] = {
        {1, "Targets width"}, {2, "Targets height"}, {3, "Targets without depth"}, {4, "Targets depth format"},
        {5, "Targets n"}, {6, "Targets n and a format"}, {7, "Targets color_format[7] past n"}, {0, "Targets back"},
        {8, "Targets color_format[5] past n"}, {11, "Targets color_format[0]"}, {12, "Targets depth texture alone"},
        {0, "Targets back again"}};
    for (const auto& t : changes) c.at = t.at, redo(t.what, true, false);
    c.at = 0;
    c.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    redo("a topology", true, false);
    c.mesh = true;
    redo("a mesh draw", true, false);
    c.mesh = false;
    redo("a draw with vertex input after a mesh draw", true, false);
    c.prog = 1;
    {
        const unsigned packs = g_packs;
        draw();
        check(g_packs == packs, "another program with the same write masks keeps the skip");
    }
    c.prog = 2;
    redo("a program's write masks", true, false);
    c.at = 6, redo("Targets of 7", true, false);
    c.prog = 3, redo("a program writing target 6", true, false);
    c.prog = 4, redo("a program writing other components of target 6 (signature bits past 32)", true, false);
    c.at = 0, c.prog = 0;
    redo("program 0 again", true, false);
    g_sw.no_cull = true, redo("RX_VK_NO_CULL", true, false);
    g_sw.no_depth = true, redo("the no-depth switch", true, false);
    g_sw.ignore_discard = true, redo("the ignore-discard switch", true, false);
    g_sw = Switches{}, redo("the switches off", true, false);
    c.at = 9;
    redo("shadow-map targets", true, false);
    g_hooks = &hooks_shape, redo("a pipeline hook by shape", true, false);
    g_hooks = &hooks_shape_next, redo("the hooks' next generation", true, false);
    g_hooks = &hooks_by_program;
    {
        const unsigned packs = g_packs;
        draw(), draw();
        check(g_packs == packs + 2, "a pipeline hook by program: every draw works its state out");
    }
    g_hooks = nullptr, redo("no hook", true, false);
    c.at = 0;
    redo("targets after the shadow map", true, false);
    g_dump = true;
    {
        const unsigned packs = g_packs;
        draw(), draw();
        check(g_packs == packs + 2, "RX_VK_DUMP: every draw works its state out");
    }
    g_dump = false, redo("the dump ended", true, false);
    ++g_stamp, g_bind_stamp_fast.store(g_stamp);
    redo("a bind stamp (pools, mirrors, a submission)", false, true);
    c.prog = 5;
    draw();
    c.prog = 0;
    {
        const size_t log = g_cmd_log.size();
        redo("an ordinary draw after a fallback pipeline", false, true);
        check(g_cmd_log.find("vertex_bind", log) != std::string::npos,
              "an ordinary draw after a fallback pipeline binds its vertex streams again");
    }
}

// ---- Random traces, the same in every mode
uint64_t next(uint64_t& x) {
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return x;
}
void trace(uint64_t seed, int steps) {
    uint64_t rng = seed;
    for (int i = 0; i < steps; i++) {
        const uint64_t r = next(rng);
        for (int n = (r & 7) ? 0 : 1 + (int)((r >> 3) % 3); n > 0; n--) {   // (state ops before one draw in eight)
            const uint64_t q = next(rng);
            int k = (int)(q % kOps);
            if (k == 14 && (q >> 20) % 8) k = 13;   // (rasterizer discard: now and then)
            apply_op(k, (uint32_t)(q >> 8) & 7);
        }
        const uint64_t e = next(rng);
        if (e % 41 == 0) use_queue_state((e >> 8) % 3);
        if (e % 127 == 1) begin_recording();
        if (e % 89 == 2) bound().reset_keeping_index();
        if (e % 13 == 3) c.at = (int)((e >> 8) % kTargets);
        if (e % 11 == 4) {
            const VkPrimitiveTopology t[3] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
                                              VK_PRIMITIVE_TOPOLOGY_POINT_LIST};
            c.topo = t[(e >> 8) % 3];
        }
        c.mesh = e % 29 == 5;   // (a mesh draw now and then)
        if (e % 7 == 1) c.prog = (int)((e >> 12) % kProgs);
        if (e % 53 == 6) g_sw = Switches{((e >> 8) & 1) != 0, ((e >> 9) & 1) != 0, ((e >> 10) & 1) != 0};
        g_dump = e % 97 == 7;   // (RX_VK_DUMP's draws, one at a time)
        if (e % 71 == 8) {
            const int h = (int)((e >> 8) % 8);
            g_hooks = kHooks[h < 4 ? h : 0];
        }
        if (e % 37 == 9) ++g_stamp, g_bind_stamp_fast.store(g_stamp);
        draw();
    }
}
struct Run {
    std::string log;
    unsigned packs, stamp_reads;
    draw_dyn_lean::CheckStats stats;
};
Run run(int policy, uint64_t seed, int steps) {
    world(policy);
    trace(seed, steps);
    return {g_cmd_log, g_packs, g_stamp_reads, draw_dyn_lean::tl_check_stats};
}
void same(const Run& a, const Run& b, const char* what) {
    if (a.log == b.log) return;
    size_t at = 0, draws = 0;
    while (at < a.log.size() && at < b.log.size() && a.log[at] == b.log[at]) {
        if (a.log.compare(at, 5, "draw ") == 0 && (at == 0 || a.log[at - 1] == '\n')) draws++;
        at++;
    }
    const size_t line = a.log.rfind('\n', at) == std::string::npos ? 0 : a.log.rfind('\n', at) + 1;
    std::printf("FAIL: %s: the Vulkan commands differ at draw %zu:\n  legacy: %.120s\n  this:   %.120s\n", what, draws,
                a.log.c_str() + line, b.log.c_str() + std::min(line, b.log.size()));
    ++failures;
}
void traces() {
    for (const uint64_t seed : {0x9e3779b97f4a7c15ull, 0x1234567887654321ull}) {
        const Run legacy = run(0, seed, 12000), on = run(1, seed, 12000), checked = run(2, seed, 12000);
        const Run flips = run(3, seed, 12000), flips_checked = run(4, seed, 12000);
        same(legacy, on, "RX_VK_DRAW_DYN_LEAN=1 against =0");
        same(legacy, checked, "RX_VK_DRAW_DYN_LEAN=check against =0");
        same(legacy, flips, "HOS_AB=RX_VK_DRAW_DYN_LEAN=0,1 against =0");
        same(legacy, flips_checked, "HOS_AB between =1 and =check against =0");
        const auto& st = checked.stats;
        check(st.dyn_checks > 10000 && st.dyn_hits > 3000, "=check compared thousands of dynamic-state hits");
        check(st.vbuf_checks > 6000 && st.vbuf_hits > 1000, "=check compared thousands of vertex-stream hits");
        // (=1 skips the work for exactly the draws =check finds a hit for: one dyn_pack, one bind stamp read each)
        check(legacy.packs - on.packs == st.dyn_hits, "=1 packs no dynamic state for each hit");
        check(legacy.stamp_reads - on.stamp_reads == st.vbuf_hits, "=1 compares no vertex streams for each hit");
        check(st.dyn_mismatches == 0, "=check: no dynamic-state hit the legacy comparison disagrees with");
        check(st.vbuf_mismatches == 0, "=check: no vertex-stream hit the legacy comparison disagrees with");
        std::printf("seed %016llx: =0 %u packs and %u stamp reads, =1 %u and %u; =check %llu/%llu dynamic hits, %llu/%llu "
                    "vertex-stream hits\n", (unsigned long long)seed, legacy.packs, legacy.stamp_reads, on.packs,
                    on.stamp_reads, (unsigned long long)st.dyn_hits, (unsigned long long)st.dyn_checks,
                    (unsigned long long)st.vbuf_hits, (unsigned long long)st.vbuf_checks);
    }
}

int main() {
    setup();
    directed();
    traces();
    if (failures) return 1;
    std::puts("PASS: RX_VK_DRAW_DYN_LEAN's production skips: directed invalidations and mode 0/1/check/HOS_AB parity");
    return 0;
}
"""


def replay_cases(replay):
    """{op: its case's text} for each top-level case of replay()'s switch"""
    body = block(replay, "void replay(VkCommandBuffer& cmd, NvnState& s,")
    starts = [(m.start(), m.group(1)) for m in re.finditer(r"(?m)^        case (NOP_\w+):", body)]
    return {name: body[at:(starts[i + 1][0] if i + 1 < len(starts) else len(body))] for i, (at, name) in enumerate(starts)}


def build(src):
    """The check's C++ from the production texts src ({key of SOURCES: text})"""
    draw, replay = src["draw"], src["replay"]
    lean = src["lean"].replace("#pragma once\n", "")
    k = draw.index("constexpr int kDynF")
    dyn_changed = re.search(r"(?m)^#define DYN_CHANGED\(f\).*$", draw).group(0)
    bound_structs = "\n".join([
        block(draw, "struct LastVb {") + ";",
        block(draw, "struct VertexSet {") + ";",
        block(draw, "struct IndexBind {") + ";",
        block(draw, "struct DynState {") + ";",
        dyn_changed,
        draw[k:draw.index("\n", k)],
        block(draw, "struct DynFast {") + ";",
        block(draw, "struct DescBound {") + ";",
        block(draw, "struct CmdBound {") + ";",
    ])
    lean_functions = "\n".join(block(draw, m) for m in (
        "int parse_draw_dyn_lean_env(", "void draw_dyn_lean_begin_recording(", "void draw_dyn_lean_log_summary(",
        "void draw_dyn_lean_dyn_check(", "void draw_dyn_lean_vbuf_check("))
    start = draw.index("    bool vertex_complete = true;")
    vertices = draw[start:draw.index("    if (g_fine) fine_ns[FT_VERTEX]", start)]
    cases = replay_cases(replay)
    k = src["state"].index("constexpr int kNvnStages")
    fill = {
        "DRAW_DYN_LEAN_H": lean,
        "NVN_STATE": src["state"][k:src["state"].index("\n", k)] + "\n" + block(src["state"], "struct NvnState {") + ";",
        "TARGETS": block(draw, "struct Targets {") + ";",
        "BOUND_STRUCTS": bound_structs,
        "DYN_PACK": block(draw, "int dyn_pack(").replace("int dyn_pack(", "int dyn_pack_production(", 1),
        "WM": block(draw, "uint32_t target_write_mask(") + "\n" + block(draw, "uint64_t program_wm_sig("),
        "LEAN_FUNCTIONS": lean_functions,
        "DYNAMIC_STATE": block(draw, "void dynamic_state(") + "\n#undef DYN_CHANGED",
        "KEPT_VERTEX": block(draw, "struct KeptVertex {") + ";",
        "BIND_PIPELINE": block(draw, "if (pl != cb.pipeline) {"),
        "BIND_VERTICES": vertices,
        "PAYLOAD": block(replay, "void payload_short(") + "\ntemplate <class T>\n" + block(replay, "T payload(const uint8_t* a,"),
        "REPLAY_CASES": "".join(cases[op] for op in REPLAY_CASES),
        "QUEUE_STATES": between(replay, "NvnState state;\n", "uint64_t* ubo_gen_for("),
        "USE_QUEUE_STATE": block(replay, "void use_queue_state(uint64_t queue) {"),
    }
    out = HEAD
    for token, text in fill.items():
        out = out.replace("/* %s */" % token, text, 1)
    return out + DRIVER


def check_wiring(src):
    """What the harness takes as given: a recording start is the switch's read and a reset of what is bound, and no
    replay() case but those it runs writes the state the keys stand for"""
    begin = block(src["draw"], "void draw_begin_recording(")
    for call in ("draw_dyn_lean_begin_recording();", "bound().reset();"):
        if call not in begin:
            fail("draw_begin_recording() no longer calls " + call)
    if 'host->ab_value("RX_VK_DRAW_DYN_LEAN", env)' not in block(src["draw"], "void draw_dyn_lean_begin_recording("):
        fail("draw_dyn_lean_begin_recording() does not read RX_VK_DRAW_DYN_LEAN through host->ab_value (HOS_AB)")
    fields = "|".join(KEYED_FIELDS)
    writes = re.compile(r"\bs\.(%s)\b(?:\[[^\]]*\])*(?:\.\w+)?\s*=(?!=)|memcpy\(\s*&?s\.(%s)\b" % (fields, fields))
    for op, text in replay_cases(src["replay"]).items():
        if op not in REPLAY_CASES and writes.search(text):
            fail(f"replay() {op} writes NvnState that dynamic_state() or the vertex streams read: bump draw_dyn_lean's "
                 "generation there and add it to REPLAY_CASES")
    switches = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_DRAW_DYN_LEAN," not in switches:
        fail("gpu/vk/switches.def has no RX_VK_DRAW_DYN_LEAN row")
    if '"RX_VK_DRAW_DYN_LEAN": "gpu/vk/vk_draw.cpp"' not in (ROOT / "tests" / "test_hos_ab.py").read_text(encoding="utf-8"):
        fail("tests/test_hos_ab.py WIRED does not list RX_VK_DRAW_DYN_LEAN")


def compile_run(cxx, headers, cpp_src, directory, name):
    """(compiled, passed, output)"""
    cpp = Path(directory) / f"{name}.cpp"
    exe = Path(directory) / (name + (".exe" if os.name == "nt" else ""))
    cpp.write_text(cpp_src, encoding="utf-8")
    # (-Wno-narrowing: the renderer builds with -Wno-everything, and dynamic_state() braces DynState's VkBool32 bias_en
    # into program_hooks::Bias's bool)
    built = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                            "-Wno-narrowing", "-I", str(ROOT / "gpu" / "vk"), "-I", str(headers), str(cpp), "-o", str(exe)],
                           capture_output=True, text=True)
    if built.returncode:
        return False, False, built.stdout + built.stderr
    # (no RX_ switch from the caller's environment: RX_VK_DRAW_DYN_LEAN, RX_VK_FOOTPRINT... are read by the cut code)
    env = {k: v for k, v in os.environ.items() if not k.startswith("RX_")}
    ran = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=120)
    return True, ran.returncode == 0, ran.stdout + ran.stderr


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--headers", type=Path, help="Vulkan headers include path")
    a = p.parse_args()
    headers = find_vulkan_headers(a.headers)
    if not headers:
        fail("Vulkan headers not found; pass --headers <path>")
    src = {key: (ROOT / path).read_text(encoding="utf-8") for key, path in SOURCES.items()}
    check_wiring(src)
    compilers = [a.cxx]
    other = "g++" if "clang" in Path(a.cxx).name else "clang++"
    if shutil.which(other):
        compilers.append(other)
    with tempfile.TemporaryDirectory(prefix="vk-draw-dyn-lean-") as tmp:
        for cxx in compilers:
            if not shutil.which(cxx):
                fail(f"compiler not found: {cxx}")
            compiled, passed, out = compile_run(cxx, headers, build(src), tmp, "production-" + Path(cxx).stem)
            print(out, end="")
            if not compiled or not passed:
                fail(f"the production skips ({cxx})")

        def mutant(m):
            name, key, old, new = m
            if src[key].count(old) != 1:
                return name, f"its production text is in {SOURCES[key]} {src[key].count(old)} times, not once: {old!r}"
            compiled, passed, out = compile_run(a.cxx, headers, build(dict(src, **{key: src[key].replace(old, new)})), tmp, name)
            if not compiled:
                return name, "does not compile:\n" + out[-2000:]
            return name, "was not caught" if passed else None

        with ThreadPoolExecutor(max_workers=max(1, min(8, (os.cpu_count() or 2) // 2))) as pool:
            survived = [(name, why) for name, why in pool.map(mutant, MUTANTS) if why]
    if survived:
        fail("mutants of the production text:\n" + "\n".join(f"  {name}: {why}" for name, why in survived))
    print(f"PASS: test_vk_draw_dyn_lean ({', '.join(compilers)}; {len(MUTANTS)} production mutants caught with {a.cxx})")


if __name__ == "__main__":
    main()
