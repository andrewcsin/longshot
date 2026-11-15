"""MacPerf #7 (reports/2026-11-14-load-clear.md): a render pass's leading whole clears as its attachments' LOAD_OP_CLEAR on MoltenVK.

A pass that begins with clears of whole attachments begins with those attachments' LOAD_OP_CLEAR instead of LOAD_OP_LOAD and
vkCmdClearAttachments (gpu/vk/load_clear.h, device_policy.h load_clear, RX_VK_LOAD_CLEAR). On the CPU, with LS's own code cut from the
source (vk_draw.cpp's targets, begin_pass, pass_settle, pass_on, the two clears, lead_why, load_clear_now, perf_cleared, load_cleared,
draw_pass_held, draw_pass_settle; vk_replay.cpp's keeps_lead; vk_texture.cpp's level and layer rules; vk_formats.cpp's has_stencil):
1. the fix: MoltenVK's driver alone, RX_VK_LOAD_CLEAR=0/1 over it; RX_VK_BENCH_AB=load_clear: off but in the bench's B block;
2. load_clear.h's values, format by format: which clear values both of MoltenVK's ways write alike (float32's normal values and +0,
   half's and B10G11R11's exactly representable ones, unorm and sRGB 0 and 1, snorm -1, 0 and 1, integers in range and within
   2^24, D32's normal values and +0, the unorm depths' +0 and 1), the channels a format lacks ignored, other formats never;
3. targets()' whole_extent: equal extents, a smaller and a larger depth, a mip level, multisampled, a raw view of BC, a BC slice,
   two colours of other sizes, a duplicate attachment, depth alone;
4. sequences of the game's operations replayed as vk_replay.cpp's replay() does (its hook and keeps_lead), with the switch off and
   on, through a model of MoltenVK's passes: its framebuffer extent is the last attachment's level-0 extent (MVKFramebuffer.mm), a
   clear load op clears each attachment whole where the render area is that extent and otherwise loads and draws the clear
   (MVKCommandBuffer.mm beginRenderpass, clearRenderArea), and a value outside load_clear.h's set is written apart by the load action
   (so that a fold the value guard should have refused shows). With the switch on: the same memory at the end, Vulkan's rules kept
   (nothing drawn or cleared outside a pass, none begun inside one, no barrier inside one, every pass ended), the same commands but
   the clears that became load ops, and the held begin in the command buffer its pass began in. Fixed sequences check the commands
   one by one; 6000 random ones (16 render target sets, values of both kinds, partial clears, channel masks, other operations
   between) check the rest. PerfInstr's L2 fates are counted as named;
5. the source: keeps_lead's operations record nothing (their cases in replay() name no command buffer and call nothing that
   records), the replay's hook before its switch and after its op hook, held taken again after each clear; end_pass settles right
   before vkCmdEndRendering; vkCmdBeginRendering only in begin_pass and pass_settle; the switch's documentation and the bench's
   name.

    python -I -B tests/test_load_clear.py --headers <Vulkan-Headers/include> [--cxx c++]
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def block(text, marker, start_at=0):
    at = text.index(marker, start_at)
    end = text.index("{", at) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[at:end]


FIXTURE = r"""
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <vector>
#define VK_NO_PROTOTYPES   // (the fakes below are the only vkCmd* functions)
#include <vulkan/vulkan_core.h>
#include "rx_nvn.h"
#include "device_policy.h"
#include "load_clear.h"
#include "perf_lines.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace mkwvk {
// ---- what the cut code reads of LS ----
struct Texture {
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;
    VkFormat format = VK_FORMAT_UNDEFINED, view_format = VK_FORMAT_UNDEFINED;   // (view_format: texture_attachment's, UNDEFINED as format)
    uint32_t width = 0, height = 0, levels = 1, skip = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool blocks = false;   // (a BC slice: texture_attachment gives it a block image)
    uint64_t gpu = 0;
};
struct NvnState { nvn_p_set_rt rt{}; uint64_t rt_serial = 1; int32_t scissor[4]{}; };
struct ParLock { ParLock() {} explicit ParLock(bool) {} };
struct { DevicePolicy fixes; } dev;
template <class... T> void logf(const char*, T...) {}
bool env_on(const char*) { return false; }
struct TextureAttachment { VkImageView view = VK_NULL_HANDLE; VkFormat format = VK_FORMAT_UNDEFINED; VkImage blocks = VK_NULL_HANDLE; };
enum class ViewUse { Sample, Attachment, Storage };
constexpr int kTex = 20;
nvn_tex ntex[kTex];
Texture texs[kTex];
struct ViewInfo { int tex; uint32_t level; VkFormat format; };
std::map<VkImageView, ViewInfo> views;
VkImageView view_of(int t, uint32_t level, VkFormat f) {
    const VkImageView v = (VkImageView)(uintptr_t)(0x1000 + t * 16 + level);
    views[v] = {t, level, f};
    return v;
}
@VIEW_RULES@
@HAS_STENCIL@
bool depth_aspect(VkFormat f) {
    return f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_D16_UNORM_S8_UINT ||
           f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
}
Texture* texture_get(const nvn_tex* t, bool) { return t ? &texs[t - ntex] : nullptr; }
int view_nvn_format(const nvn_tex*, const nvn_view*) { return 0; }
TextureAttachment texture_attachment(Texture* tex, const nvn_tex*, const nvn_view* v) {
    const int t = (int)(tex - texs);
    const VkFormat f = tex->view_format ? tex->view_format : tex->format;
    return {view_of(t, image_level(tex, view_level(v)), f), f, tex->blocks ? (VkImage)(uintptr_t)(0x9000 + t) : VK_NULL_HANDLE};
}
VkImageView texture_view(Texture* tex, const nvn_tex*, const nvn_view* v, VkImageViewType, ViewUse, VkFormat* f = nullptr,
                         VkFormat = VK_FORMAT_UNDEFINED) {
    if (f) *f = tex->format;
    return view_of((int)(tex - texs), image_level(tex, view_level(v)), tex->format);
}

// ---- the command buffer: what was recorded, and Vulkan's rules ----
struct Att { VkImageView view = VK_NULL_HANDLE; VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_LOAD; VkClearValue cv{}; };
struct Cmd {
    std::string op;   // begin, end, clear, masked, draw, barrier, blockcopy
    VkCommandBuffer cb = VK_NULL_HANDLE;
    std::vector<Att> colors;
    bool has_d = false, has_s = false;
    Att d, s;
    VkRect2D rect{};   // (begin: the render area; clear, masked: the rectangle)
    std::vector<VkClearAttachment> clears;
    int index = -1;
    uint32_t mask = 0, draw = 0;
    float rgba[4]{};
};
std::vector<Cmd> cmds;
bool rendering = false;
int violations = 0;
std::string last_violation;
void violate(const char* what) { violations++, last_violation = what; }
void vkCmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo* ri) {
    if (rendering) violate("a pass begun inside a pass");
    rendering = true;
    Cmd c;
    c.op = "begin", c.cb = cb, c.rect = ri->renderArea;
    if (ri->layerCount != 1) violate("layerCount");
    for (uint32_t i = 0; i < ri->colorAttachmentCount; i++) {
        const VkRenderingAttachmentInfo& a = ri->pColorAttachments[i];
        if (a.sType != VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO || a.imageLayout != VK_IMAGE_LAYOUT_GENERAL ||
            a.storeOp != VK_ATTACHMENT_STORE_OP_STORE || a.pNext)
            violate("a colour attachment's struct");
        c.colors.push_back({a.imageView, a.loadOp, a.clearValue});
    }
    if (ri->pDepthAttachment) c.has_d = true, c.d = {ri->pDepthAttachment->imageView, ri->pDepthAttachment->loadOp, ri->pDepthAttachment->clearValue};
    if (ri->pStencilAttachment)
        c.has_s = true, c.s = {ri->pStencilAttachment->imageView, ri->pStencilAttachment->loadOp, ri->pStencilAttachment->clearValue};
    if (c.has_d && c.has_s && c.d.view != c.s.view) violate("the depth's and the stencil's views differ");
    cmds.push_back(c);
}
void vkCmdEndRendering(VkCommandBuffer cb) {
    if (!rendering) violate("a pass ended with none begun");
    rendering = false;
    Cmd c;
    c.op = "end", c.cb = cb;
    cmds.push_back(c);
}
void vkCmdClearAttachments(VkCommandBuffer cb, uint32_t n, const VkClearAttachment* a, uint32_t nr, const VkClearRect* r) {
    if (!rendering) violate("vkCmdClearAttachments outside a pass");
    if (nr != 1 || r[0].baseArrayLayer != 0 || r[0].layerCount != 1) violate("a clear's rectangles");
    Cmd c;
    c.op = "clear", c.cb = cb, c.rect = r[0].rect, c.clears.assign(a, a + n);
    cmds.push_back(c);
}
VkRect2D scissor_now{};
float push_now[4]{};
int masked_index = -1;
uint32_t masked_mask = 0;
void vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline) {}
void vkCmdSetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*) {}
void vkCmdSetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D* r) { scissor_now = *r; }
void vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t, const void* p) { std::memcpy(push_now, p, 16); }
void vkCmdDraw(VkCommandBuffer cb, uint32_t, uint32_t, uint32_t, uint32_t) {   // (only the masked clear's triangle draws through it here)
    if (!rendering) violate("a draw outside a pass");
    Cmd c;
    c.op = "masked", c.cb = cb, c.rect = scissor_now, c.index = masked_index, c.mask = masked_mask;
    std::memcpy(c.rgba, push_now, 16);
    cmds.push_back(c);
}
void barrier_cmd(VkCommandBuffer cb) {
    if (rendering) violate("a barrier inside a pass");
    Cmd c;
    c.op = "barrier", c.cb = cb;
    cmds.push_back(c);
}
void full_barrier(VkCommandBuffer cb, const char* = nullptr) { barrier_cmd(cb); }
void pass_start_barrier(VkCommandBuffer cb) { barrier_cmd(cb); }
void copy_block_attachment(VkCommandBuffer cb, const Texture&, VkImage, uint32_t, uint32_t, bool) {
    if (rendering) violate("a copy inside a pass");
    Cmd c;
    c.op = "blockcopy", c.cb = cb;
    cmds.push_back(c);
}
bool work_since_barrier = false;
int64_t st_passes = 0;
bool texture_marked(const Texture*) { return true; }
void texture_written(Texture*, const char* = "?") {}
void texture_rendered(Texture*) {}
bool perf_timeline_on() { return false; }
void gprof_begin(VkCommandBuffer) {}
void end_pass(VkCommandBuffer cmd);

@TARGETS_STRUCT@;
thread_local uint64_t targets_serial = ~0ull;
thread_local Targets cached_targets;
void perf_pass_begins(VkCommandBuffer, const Targets&) {
    if (perf_lines::lines()) perf_lines::pass_begin(0, 0, false);   // (L2's pass state: the real one counts its bytes too)
}
@TARGETS@
@PASS_STRUCT@;
Pass& pass() { static Pass p; return p; }
@CLEAR_RECT@
@PASS_ON@
@PASS_SETTLE@
// (Integration 39: Widen8's look ahead, which begin_pass calls for each new pass. Its widening is a dispatch: it must be recorded
// outside any pass and before the pass's begin, held or not, with nothing recorded between it and that begin, so that the folded
// clears, the begin's load ops, still come first in the pass)
uint64_t w8_serial = 0;
struct WidenCall { size_t at; bool rendering, held; };
std::vector<WidenCall> widen_calls;
void widen8_before_pass(VkCommandBuffer, uint64_t) { widen_calls.push_back({cmds.size(), rendering, pass().lead.held}); }
// (Integration 39: MeshBatch. A fallback draw's begin_pass (mesh_batch_opens, as draw() sets it) opens a batch: its pass is recorded in
// segments and its rendering begun at the emission, with the info begin_pass gave it. Here the emission is recorded where the batch
// opens, its segments in the command buffer. A batch's begin must load every attachment (no clear is folded into it), it never opens
// on a held begin or inside a pass, and begin_pass records no begin of its own for it)
bool mesh_batch_opens = false;
struct MeshBatchPass {
    std::vector<VkCommandBuffer> segs{VK_NULL_HANDLE};
    struct { void draw(uint32_t, uint32_t, bool) {} } st;
};
MeshBatchPass& mesh_bp() { static MeshBatchPass b; return b; }
int batch_bad = 0;
int64_t batches = 0;
bool mesh_batch_open(VkCommandBuffer cmd, const Targets&, const VkRenderingInfo& ri) {
    if (!mesh_batch_opens) return false;
    batches++;
    batch_bad += rendering || pass().lead.held;
    for (uint32_t i = 0; i < ri.colorAttachmentCount; i++) batch_bad += ri.pColorAttachments[i].loadOp != VK_ATTACHMENT_LOAD_OP_LOAD;
    if (ri.pDepthAttachment) batch_bad += ri.pDepthAttachment->loadOp != VK_ATTACHMENT_LOAD_OP_LOAD;
    if (ri.pStencilAttachment) batch_bad += ri.pStencilAttachment->loadOp != VK_ATTACHMENT_LOAD_OP_LOAD;
    vkCmdBeginRendering(cmd, &ri);   // (its emission)
    return true;
}
VkCommandBuffer mesh_batch_cmd(VkCommandBuffer cmd) { return cmd; }
@BEGIN_PASS@
int64_t st_clears, st_masked_clears, st_load_clears;
@CLEAR_AFTER_DRAWS@
@LOAD_CLEAR_NOW@
@LEAD_WHY@
@PERF_CLEARED@
@LOAD_CLEARED@
// (the masked clear's pipeline: what it was made for, used by the model's vkCmdDraw)
void pcache_init() {}
int format_kind(VkFormat) { return 0; }
VkPipelineLayout clear_layout = VK_NULL_HANDLE;
VkPipeline clear_pipeline(const Targets&, int index, uint32_t mask, int) {
    masked_index = index, masked_mask = mask;
    return (VkPipeline)(uintptr_t)0x77;
}
bool last_dyn_valid, last_desc_valid, last_vb_valid;
VkPipeline last_pipeline;
struct { bool on = false; } vertex_set;
void descriptors_disturbed() {}
@CLEAR_COLOR@
@CLEAR_DS@
// (end_pass as the real one ends a pass: its settle and vkCmdEndRendering; its dumps, probes and traces are not this test's; the
// source check below holds the real one to the same order)
void end_pass(VkCommandBuffer cmd) {
    Pass& ps = pass();
    if (perf_lines::lines()) perf_lines::pass_end(ps.open);
    if (!ps.open) return;
    pass_settle(ps);
    vkCmdEndRendering(cmd);
    ps.open = false;
}
@DRAW_PASS_HELD@
@DRAW_PASS_SETTLE@
@KEEPS_LEAD@
} // namespace mkwvk
using namespace mkwvk;

// ---- the game's operations, replayed as vk_replay.cpp's replay() does ----
struct Op {
    uint32_t nop = NOP_END;
    int rt = 0;              // (NOP_SET_RT: the set)
    int index = 0;           // (NOP_CLEAR_COLOR)
    float rgba[4]{};
    uint32_t mask = 0xF;
    float depth = 1.0f;      // (NOP_CLEAR_DS)
    bool dmask = true;
    uint32_t stencil = 0, smask = 0xFF;
    int32_t sc[4]{};         // (NOP_SCISSOR)
};
nvn_p_set_rt rts[16];
int nrts = 0;
const VkCommandBuffer kCmd = (VkCommandBuffer)(uintptr_t)0xC0DE;
uint32_t draws = 0;
void game_draw(VkCommandBuffer cmd, NvnState& s) {   // (draw(): its pass, then its command)
    const Targets at = targets(s);
    if (!at.n && !at.depth) return;
    begin_pass(cmd, at);
    if (!rendering) violate("a draw outside a pass");
    Cmd c;
    c.op = "draw", c.cb = cmd, c.draw = ++draws;
    cmds.push_back(c);
    pass().draws++;
}
void replay(VkCommandBuffer cmd, NvnState& s, const std::vector<Op>& ops) {
    bool held = draw_pass_held();
    for (const Op& o : ops) {
        if (held && !keeps_lead(o.nop)) held = false, draw_pass_settle();   // (replay()'s hook, as the source check holds it)
        switch (o.nop) {
        case NOP_SET_RT: s.rt = rts[o.rt], s.rt_serial++; break;
        case NOP_SCISSOR: std::memcpy(s.scissor, o.sc, sizeof s.scissor); break;
        case NOP_CLEAR_COLOR: clear_color_target(cmd, s, o.index, o.rgba, o.mask), held = draw_pass_held(); break;
        case NOP_CLEAR_DS: clear_depth_stencil(cmd, s, o.depth, o.dmask, o.stencil, o.smask), held = draw_pass_held(); break;
        case NOP_DRAW: game_draw(cmd, s); break;
        case NOP_DRAW_MESH:   // (Integration 39: a fallback draw: its dispatches end the pass, then its begin_pass may open a batch)
            end_pass(cmd), full_barrier(cmd);
            mesh_batch_opens = true, game_draw(cmd, s), mesh_batch_opens = false;
            break;
        case NOP_BARRIER: end_pass(cmd), full_barrier(cmd); break;
        default: break;   // (NOP_UPDATE_UB, NOP_BIND_STATE, NOP_REPORT_COUNTER: nothing recorded here)
        }
    }
    end_pass(cmd);   // (the recording's end)
}

// ---- MoltenVK's passes, as a model (memory per view; a texel is four words: colour, or depth bits and stencil) ----
using Texel = std::array<uint32_t, 4>;
struct Image { uint32_t w = 0, h = 0, base_w = 0, base_h = 0; VkFormat f = VK_FORMAT_UNDEFINED; bool depth = false; std::vector<Texel> px; };
std::map<VkImageView, Image> mem;
Image make_image(VkImageView v) {
    const ViewInfo& vi = views.at(v);
    const Texture& t = texs[vi.tex];
    Image im;
    im.base_w = t.width, im.base_h = t.height;
    im.w = std::max(1u, t.width >> vi.level), im.h = std::max(1u, t.height >> vi.level);
    if (t.view_format && t.format >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && t.format <= VK_FORMAT_BC7_SRGB_BLOCK)
        im.w = (im.w + 3) / 4, im.h = (im.h + 3) / 4, im.base_w = (t.width + 3) / 4, im.base_h = (t.height + 3) / 4;
    im.f = vi.format, im.depth = (t.aspect & VK_IMAGE_ASPECT_COLOR_BIT) == 0;
    im.px.resize((size_t)im.w * im.h);
    for (size_t i = 0; i < im.px.size(); i++)   // (what the memory held: a pattern, not any clear value)
        im.px[i] = {0xA5000000u ^ (uint32_t)(i * 2654435761u) ^ (uint32_t)(uintptr_t)v, (uint32_t)i, 0x5A5A0000u + (uint32_t)i, 7};
    return im;
}
uint32_t bits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
void fill(Image& im, const VkRect2D& r, int word_from, int nwords, const uint32_t* w, uint32_t mask = 0xF) {
    const uint32_t x1 = std::min<uint32_t>(im.w, (uint32_t)r.offset.x + r.extent.width), y1 = std::min<uint32_t>(im.h, (uint32_t)r.offset.y + r.extent.height);
    for (uint32_t y = (uint32_t)r.offset.y; y < y1; y++)
        for (uint32_t x = (uint32_t)r.offset.x; x < x1; x++)
            for (int k = 0; k < nwords; k++)
                if (mask >> (word_from + k) & 1) im.px[(size_t)y * im.w + x][word_from + k] = w[k];
}
struct Gpu {
    std::map<VkImageView, Image> tile;
    std::vector<VkImageView> color;
    VkImageView ds = VK_NULL_HANDLE;
    void begin(const Cmd& c) {
        tile.clear(), color.clear(), ds = VK_NULL_HANDLE;
        VkImageView last = VK_NULL_HANDLE;   // (MVKFramebuffer: the extent of the last attachment it iterates, colours then depth, stencil)
        for (const Att& a : c.colors) {
            color.push_back(a.view);
            if (a.view) last = a.view;
        }
        if (c.has_d) ds = c.d.view, last = c.d.view;
        if (c.has_s) ds = c.s.view, last = c.s.view;
        for (VkImageView v : color)
            if (v) tile[v] = mem.at(v);
        if (ds) tile[ds] = mem.at(ds);
        const Image* fb = last ? &tile.at(last) : nullptr;
        const bool entire = fb && c.rect.offset.x == 0 && c.rect.offset.y == 0 && c.rect.extent.width == fb->base_w &&
                            c.rect.extent.height == fb->base_h;   // (MVKCommandBuffer.mm beginRenderpass, the level-0 extent)
        for (const Att& a : c.colors) {
            if (!a.view || a.load != VK_ATTACHMENT_LOAD_OP_CLEAR) continue;
            Image& im = tile.at(a.view);
            uint32_t w[4];
            std::memcpy(w, a.cv.color.uint32, 16);
            if (entire) {   // (Metal's clear load action: the whole attachment; a value it may write apart, written apart)
                if (!load_clear::color_value(im.f, a.cv.color)) w[0] ^= 1;
                fill(im, {{0, 0}, {im.w, im.h}}, 0, 4, w);
            } else {   // (clearRenderArea: loaded, then the clear drawn over the render area, as vkCmdClearAttachments)
                fill(im, c.rect, 0, 4, w);
            }
        }
        for (const Att* a : {c.has_d ? &c.d : nullptr, c.has_s ? &c.s : nullptr}) {
            if (!a || a->load != VK_ATTACHMENT_LOAD_OP_CLEAR) continue;
            Image& im = tile.at(a->view);
            const bool depth = a == &c.d;
            uint32_t w = depth ? bits(a->cv.depthStencil.depth) : a->cv.depthStencil.stencil;
            if (entire) {
                if (depth && !load_clear::depth_value(im.f, a->cv.depthStencil.depth)) w ^= 1;
                fill(im, {{0, 0}, {im.w, im.h}}, depth ? 0 : 1, 1, &w);
            } else {
                fill(im, c.rect, depth ? 0 : 1, 1, &w);
            }
        }
    }
    void run(const Cmd& c) {
        if (c.op == "begin") begin(c);
        if (c.op == "clear")
            for (const VkClearAttachment& a : c.clears) {
                if (a.aspectMask & VK_IMAGE_ASPECT_COLOR_BIT) fill(tile.at(color.at(a.colorAttachment)), c.rect, 0, 4, a.clearValue.color.uint32);
                const uint32_t d = bits(a.clearValue.depthStencil.depth), st = a.clearValue.depthStencil.stencil;
                if (a.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) fill(tile.at(ds), c.rect, 0, 1, &d);
                if (a.aspectMask & VK_IMAGE_ASPECT_STENCIL_BIT) fill(tile.at(ds), c.rect, 1, 1, &st);
            }
        if (c.op == "masked") {
            uint32_t w[4];
            std::memcpy(w, c.rgba, 16);
            fill(tile.at(color.at(c.index)), c.rect, 0, 4, w, c.mask);
        }
        if (c.op == "draw") {   // (a draw's own texels: colour 0 and the depth, at places of its own)
            for (VkImageView v : {color.empty() ? VK_NULL_HANDLE : color[0], ds}) {
                if (!v) continue;
                Image& im = tile.at(v);
                const uint32_t at = (c.draw * 97u) % (uint32_t)im.px.size();
                im.px[at] = {0xD0000000u + c.draw, 0xD1000000u + c.draw, c.draw, c.draw};
            }
        }
        if (c.op == "end")
            for (auto& [v, im] : tile) mem[v] = im;
    }
};

// ---- the render target sets (16) ----
nvn_tex* nt(int t) { return &ntex[t]; }
int set_rt(std::initializer_list<int> colors, int depth, int level = -1) {
    nvn_p_set_rt r{};
    r.n = (int32_t)colors.size();
    int i = 0;
    for (int c : colors) {
        r.color[i] = c >= 0 ? nt(c) : nullptr;
        if (level >= 0 && i == 0) r.has_cview[i] = 1, r.cview[i].set_levels = 1, r.cview[i].base_level = (uint8_t)level;
        i++;
    }
    r.depth = depth >= 0 ? nt(depth) : nullptr;
    rts[nrts] = r;
    return nrts++;
}
void textures() {
    auto t = [](int i, VkFormat f, uint32_t w, uint32_t h) {
        texs[i] = Texture{};
        texs[i].format = f, texs[i].width = w, texs[i].height = h, texs[i].gpu = 0x100000ull * (i + 1);
        texs[i].aspect = depth_aspect(f) || f == VK_FORMAT_S8_UINT ? (VkImageAspectFlags)(VK_IMAGE_ASPECT_DEPTH_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
    };
    t(0, VK_FORMAT_R8G8B8A8_UNORM, 64, 32);
    t(1, VK_FORMAT_D32_SFLOAT_S8_UINT, 64, 32);
    t(2, VK_FORMAT_D32_SFLOAT_S8_UINT, 48, 32);
    t(3, VK_FORMAT_R8G8B8A8_UNORM, 128, 64), texs[3].levels = 2;
    t(4, VK_FORMAT_R16G16B16A16_SFLOAT, 64, 32);
    t(5, VK_FORMAT_R32_UINT, 64, 32);
    t(6, VK_FORMAT_D24_UNORM_S8_UINT, 64, 32);
    t(7, VK_FORMAT_R8G8B8A8_UNORM, 64, 32), texs[7].samples = VK_SAMPLE_COUNT_4_BIT;
    t(8, VK_FORMAT_D32_SFLOAT, 64, 32);
    t(9, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 32);
    t(10, VK_FORMAT_D16_UNORM, 64, 32);
    t(11, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 256, 128), texs[11].view_format = VK_FORMAT_R32G32_UINT;   // (a raw view: 64 x 32 blocks)
    t(12, VK_FORMAT_R8G8B8A8_UNORM, 64, 32), texs[12].blocks = true;
    t(13, VK_FORMAT_R8_SNORM, 64, 32);
    t(14, VK_FORMAT_R8G8B8A8_SRGB, 64, 32);
    t(15, VK_FORMAT_R32_SFLOAT, 64, 32);
    t(16, VK_FORMAT_R8G8B8A8_UNORM, 32, 32);
    t(17, VK_FORMAT_D32_SFLOAT_S8_UINT, 128, 32);
    t(18, VK_FORMAT_D32_SFLOAT_S8_UINT, 64, 32), texs[18].samples = VK_SAMPLE_COUNT_4_BIT;
    t(19, VK_FORMAT_R16G16B16A16_SFLOAT, 64, 32);
    for (int i = 0; i < kTex; i++) ntex[i].gpu = texs[i].gpu;
}
enum Rt { A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P };
void rt_sets() {
    nrts = 0;
    set_rt({0}, 1);              // A: RGBA8 + D32S8, 64 x 32
    set_rt({4, 5}, 6);           // B: RGBA16F, R32UI + D24S8
    set_rt({0}, 2);              // C: the depth 48 wide (the render area): MoltenVK's clear load action would clear colour 0 past it
    set_rt({3}, 1, 1);           // D: colour level 1 of 128 x 64 + depth 64 x 32 (the framebuffer extent the depth's: entire)
    set_rt({3}, -1, 1);          // E: colour level 1 alone (MoltenVK's extent the level 0's: not entire, its own clear)
    set_rt({7}, -1);             // F: multisampled colour
    set_rt({9, 13, 14}, 10);     // G: B10G11R11, R8 snorm, RGBA8 sRGB + D16
    set_rt({}, 8);               // H: depth alone
    set_rt({11}, -1);            // I: a raw view of BC
    set_rt({12}, -1);            // J: a BC slice
    set_rt({0, 0}, 1);           // K: the same texture twice (the second left unattached)
    set_rt({0, 16}, -1);         // L: two colours of other sizes
    set_rt({0}, 17);             // M: a depth larger than the colour
    set_rt({15, 19}, 18);        // N: a multisampled depth
    set_rt({15, -1, 19}, 8);     // O: a hole between colours
    set_rt({4}, -1);             // P: RGBA16F alone
}

// ---- a run: one sequence with the switch off or on ----
struct Run { std::map<VkImageView, Image> mem; std::vector<Cmd> cmds; int violations = 0; int64_t folds = 0, clears = 0; std::string why; int w8_bad = 0, batch_bad = 0; };
Run run(const std::vector<Op>& ops, bool on) {
    dev.policy.load_clear = on;
    pass() = Pass{};
    targets_serial = ~0ull;
    cmds.clear(), views.clear(), rendering = false, violations = 0, last_violation.clear(), draws = 0, widen_calls.clear(), batch_bad = 0;
    const int64_t folds0 = st_load_clears;
    NvnState s;
    s.rt = rts[0];
    replay(kCmd, s, ops);
    Run r;
    r.violations = violations + (rendering ? 1 : 0), r.why = last_violation, r.cmds = cmds, r.folds = st_load_clears - folds0;
    // (Integration 39) one widening a pass begun, each outside a pass with no begin held, the pass's begin the next command recorded
    size_t begins = 0;
    for (const Cmd& c : cmds) begins += c.op == "begin";
    r.w8_bad = widen_calls.size() != begins, r.batch_bad = batch_bad;
    for (const WidenCall& w : widen_calls)
        r.w8_bad += w.rendering || w.held || w.at >= cmds.size() || cmds[w.at].op != "begin";
    for (const Cmd& c : cmds) {
        if (c.cb != kCmd) r.violations++, r.why = "a command in another command buffer";
        r.clears += c.op == "clear";
    }
    mem.clear();
    for (const auto& [v, vi] : views) mem[v] = make_image(v);
    Gpu g;
    for (const Cmd& c : cmds) g.run(c);
    r.mem = mem;
    return r;
}
std::string shape(const Cmd& c) {   // (a command without its load ops and clear values: what both runs must share)
    std::string s = c.op;
    if (c.op == "begin") {
        for (const Att& a : c.colors) s += " " + std::to_string((uintptr_t)a.view);
        s += c.has_d ? " d" + std::to_string((uintptr_t)c.d.view) : "";
        s += c.has_s ? " s" + std::to_string((uintptr_t)c.s.view) : "";
        s += " " + std::to_string(c.rect.extent.width) + "x" + std::to_string(c.rect.extent.height);
    }
    if (c.op == "draw") s += " " + std::to_string(c.draw);
    return s;
}
/// Off and on: the same memory, Vulkan's rules, the same commands but the folded clears; returns the folds
int64_t check_pair(const Run& off, const Run& on, const char* what) {
    if (off.violations || on.violations) std::fprintf(stderr, "%s: %s\n", what, off.violations ? off.why.c_str() : on.why.c_str());
    CHECK(off.violations == 0 && on.violations == 0);
    if (off.w8_bad || on.w8_bad) std::fprintf(stderr, "%s: Widen8's widening not right before its pass's begin\n", what);
    CHECK(off.w8_bad == 0 && on.w8_bad == 0);
    if (off.batch_bad || on.batch_bad) std::fprintf(stderr, "%s: a mesh batch opened on a held begin, in a pass or with a clear in it\n", what);
    CHECK(off.batch_bad == 0 && on.batch_bad == 0);
    CHECK(off.folds == 0);
    bool same = off.mem.size() == on.mem.size();
    for (const auto& [v, im] : off.mem) same = same && on.mem.count(v) && on.mem.at(v).px == im.px;
    if (!same) std::fprintf(stderr, "%s: the memory differs\n", what);
    CHECK(same);
    std::vector<std::string> a, b;
    for (const Cmd& c : off.cmds)
        if (c.op != "clear") a.push_back(shape(c));
    for (const Cmd& c : on.cmds)
        if (c.op != "clear") b.push_back(shape(c));
    CHECK(a == b);
    CHECK(on.clears + on.folds == off.clears);   // (each fold one vkCmdClearAttachments fewer)
    return on.folds;
}
int64_t compare(const std::vector<Op>& ops, const char* what) {
    const Run off = run(ops, false), on = run(ops, true);
    return check_pair(off, on, what);
}

Op set(int rt) { Op o; o.nop = NOP_SET_RT, o.rt = rt; return o; }
Op cc(int index, float r, float g, float b, float a, uint32_t mask = 0xF) {
    Op o;
    o.nop = NOP_CLEAR_COLOR, o.index = index, o.rgba[0] = r, o.rgba[1] = g, o.rgba[2] = b, o.rgba[3] = a, o.mask = mask;
    return o;
}
Op cu(int index, uint32_t r, uint32_t g = 0, uint32_t b = 0, uint32_t a = 0) {
    Op o = cc(index, 0, 0, 0, 0);
    const uint32_t w[4] = {r, g, b, a};
    std::memcpy(o.rgba, w, 16);
    return o;
}
Op cds(float d, bool dm = true, uint32_t st = 0, uint32_t sm = 0xFF) {
    Op o;
    o.nop = NOP_CLEAR_DS, o.depth = d, o.dmask = dm, o.stencil = st, o.smask = sm;
    return o;
}
Op sc(int32_t x, int32_t y, int32_t w, int32_t h) { Op o; o.nop = NOP_SCISSOR, o.sc[0] = x, o.sc[1] = y, o.sc[2] = w, o.sc[3] = h; return o; }
Op op(uint32_t n) { Op o; o.nop = n; return o; }
std::string ops_of(const Run& r) {
    std::string s;
    for (const Cmd& c : r.cmds) {
        s += s.empty() ? "" : ",";
        if (c.op == "begin") {
            s += "begin(";
            for (const Att& a : c.colors) s += a.view ? (a.load == VK_ATTACHMENT_LOAD_OP_CLEAR ? "C" : "L") : "-";
            if (c.has_d) s += c.d.load == VK_ATTACHMENT_LOAD_OP_CLEAR ? "dC" : "dL";
            if (c.has_s) s += c.s.load == VK_ATTACHMENT_LOAD_OP_CLEAR ? "sC" : "sL";
            s += ")";
        } else {
            s += c.op;
        }
    }
    return s;
}
void expect(const std::vector<Op>& ops, const char* off_want, const char* on_want, int64_t folds, const char* what) {
    const Run off = run(ops, false), on = run(ops, true);
    if (ops_of(off) != off_want || ops_of(on) != on_want)
        std::fprintf(stderr, "%s:\n  off %s (want %s)\n  on  %s (want %s)\n", what, ops_of(off).c_str(), off_want, ops_of(on).c_str(), on_want);
    CHECK(ops_of(off) == off_want && ops_of(on) == on_want);
    CHECK(compare(ops, what) == folds);
}

struct Rng {
    uint64_t s;
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    uint32_t below(uint32_t n) { return (uint32_t)(next() % n); }
};
float fval(Rng& r) {   // (values of both kinds: ones that fold for some format, ones no rounding-free format takes)
    static const float pool[] = {0.0f, 1.0f, -0.0f, 0.5f, -1.0f, 0.25f, 1.0f / 3.0f, 2.0f, 0.1f, 1e-40f, 65504.0f, 1.0f + 1.0f / 1024.0f,
                                 1.0f + 1.0f / 2048.0f, -2.0f, 1.0f / 255.0f, std::numeric_limits<float>::quiet_NaN(),
                                 std::numeric_limits<float>::infinity(), 0.75f};
    return pool[r.below(sizeof pool / sizeof pool[0])];
}

/// A random sequence: a render target set, then clears (whole and partial, masked, values of both kinds, integers), depth-stencil
/// clears, scissors, draws, barriers, other sets and other operations (kept ones and ones that record)
std::vector<Op> random_ops(Rng& rng) {
    static const uint32_t others[] = {NOP_UPDATE_UB, NOP_BIND_STATE, NOP_BIND_PROGRAM, NOP_REPORT_COUNTER, NOP_RESET_COUNTER, NOP_BIND_TEX,
                                      NOP_VIEWPORTS, NOP_PUSH_CONST, NOP_COPY_B2B, NOP_WAIT_EVENT, NOP_RENDER_COND, NOP_DISCARD};
    std::vector<Op> ops{set((int)rng.below((uint32_t)nrts))};
    const int n = 1 + (int)rng.below(24);
    for (int i = 0; i < n; i++) {
        const uint32_t pick = rng.below(100);
        if (pick < 30) {
            Op o = cc((int)rng.below(4), fval(rng), fval(rng), fval(rng), fval(rng), rng.below(5) ? 0xFu : rng.below(16));
            if (rng.below(3) == 0) {   // (an integer target's value)
                const uint32_t w[4] = {rng.below(3) ? rng.below(300) : (uint32_t)rng.next(), rng.below(70000), 16777216u + rng.below(3), 0};
                std::memcpy(o.rgba, w, 16);
            }
            ops.push_back(o);
        } else if (pick < 45) {
            ops.push_back(cds(fval(rng), rng.below(4) != 0, rng.below(300), rng.below(4) ? 0xFFu : rng.below(256)));
        } else if (pick < 55) {
            const bool whole = rng.below(2);
            ops.push_back(whole ? sc(0, 0, 0, 0) : sc((int32_t)rng.below(40), (int32_t)rng.below(20), (int32_t)rng.below(70), (int32_t)rng.below(40)));
        } else if (pick < 70) {
            ops.push_back(op(rng.below(4) ? NOP_DRAW : NOP_DRAW_MESH));   // (Integration 39: a fallback draw, which may open a batch)
        } else if (pick < 78) {
            ops.push_back(op(NOP_BARRIER));
        } else if (pick < 86) {
            ops.push_back(set((int)rng.below((uint32_t)nrts)));
        } else {
            ops.push_back(op(others[rng.below(sizeof others / sizeof others[0])]));
        }
    }
    return ops;
}

int normal_main() {
    textures();
    rt_sets();
    using load_clear::color_value;
    using load_clear::depth_value;
    // 1. the fix's devices, the switch, the bench's arm
    auto fix_for = [](VkDriverId driver, uint32_t vendor, const char* setting) {
        VendorFacts f;
        f.vendor_id = vendor, f.driver_id = driver, f.device_type = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, f.driver_info = "";
        DevicePolicy x = device_policy(f);
        device_policy_fixes_env(x, [&](const char* name) -> const char* { return setting && !std::strcmp(name, "RX_VK_LOAD_CLEAR") ? setting : nullptr; });
        return x.load_clear;
    };
    // (Integration 40: off by default on every driver, MoltenVK's too: the E-series measured it under the noise; =1 turns it on)
    CHECK(!fix_for(VK_DRIVER_ID_MOLTENVK, 0x106B, nullptr));
    CHECK(fix_for(VK_DRIVER_ID_MOLTENVK, 0x106B, "1"));
    CHECK(!fix_for(VK_DRIVER_ID_MESA_KOSMICKRISP, 0x106B, nullptr));
    CHECK(!fix_for(VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, nullptr));
    CHECK(!fix_for(VK_DRIVER_ID_AMD_PROPRIETARY, 0x1002, nullptr));
    CHECK(!fix_for(VK_DRIVER_ID_MESA_RADV, 0x1002, nullptr));
    CHECK(!fix_for(VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, 0x8086, nullptr));
    CHECK(!fix_for(VK_DRIVER_ID_MOLTENVK, 0x106B, "0"));
    CHECK(fix_for(VK_DRIVER_ID_NVIDIA_PROPRIETARY, 0x10DE, "1"));
    CHECK(!fix_for(VK_DRIVER_ID_MOLTENVK, 0x106B, ""));
    dev.policy.load_clear = true;
    CHECK(load_clear_now());   // (no bench named: the device's)
    dev.policy.load_clear = false;
    CHECK(!load_clear_now());

    // 2. the values (load_clear.h)
    auto cv = [](float r, float g, float b, float a) { VkClearColorValue v; v.float32[0] = r, v.float32[1] = g, v.float32[2] = b, v.float32[3] = a; return v; };
    auto cu4 = [](uint32_t r, uint32_t g, uint32_t b, uint32_t a) { VkClearColorValue v; v.uint32[0] = r, v.uint32[1] = g, v.uint32[2] = b, v.uint32[3] = a; return v; };
    auto ci4 = [](int32_t r, int32_t g, int32_t b, int32_t a) { VkClearColorValue v; v.int32[0] = r, v.int32[1] = g, v.int32[2] = b, v.int32[3] = a; return v; };
    const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    for (VkFormat f : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB,
                       VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R5G5B5A1_UNORM_PACK16,
                       VK_FORMAT_A4B4G4R4_UNORM_PACK16}) {
        CHECK(color_value(f, cv(0, 0, 0, 0)) && color_value(f, cv(1, 1, 1, 1)) && color_value(f, cv(0, 0, 0, 1)) && color_value(f, cv(-0.0f, 1, 0, 1)));
        CHECK(!color_value(f, cv(0.5f, 0, 0, 1)) && !color_value(f, cv(0, 0, 0, 2)) && !color_value(f, cv(0, nan, 0, 1)) &&
              !color_value(f, cv(1.0f / 255.0f, 0, 0, 1)) && !color_value(f, cv(0, 0, -1, 1)) && !color_value(f, cv(0, 0, 0, 0.999f)));
    }
    CHECK(color_value(VK_FORMAT_R5G6B5_UNORM_PACK16, cv(0, 1, 0, 0.5f)));   // (no alpha: its value is not looked at)
    CHECK(!color_value(VK_FORMAT_R5G6B5_UNORM_PACK16, cv(0, 1, 0.5f, 1)));
    CHECK(color_value(VK_FORMAT_R8_UNORM, cv(1, 0.3f, nan, 5)) && !color_value(VK_FORMAT_R8_UNORM, cv(0.3f, 1, 1, 1)));
    CHECK(color_value(VK_FORMAT_R8G8_UNORM, cv(1, 0, 0.3f, 0.7f)) && !color_value(VK_FORMAT_R8G8_UNORM, cv(1, 0.3f, 0, 0)));
    for (VkFormat f : {VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R16G16B16A16_SNORM}) {
        CHECK(color_value(f, cv(-1, 0, 1, -0.0f)) && !color_value(f, cv(-0.5f, 0, 0, 0)) && !color_value(f, cv(0, 0, 0, -2)));
    }
    CHECK(color_value(VK_FORMAT_R8_SNORM, cv(-1, 7, 7, 7)) && !color_value(VK_FORMAT_R8_SNORM, cv(0.5f, 0, 0, 0)));
    for (VkFormat f : {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT}) {
        CHECK(color_value(f, cv(0.1f, -2.5f, FLT_MAX, FLT_MIN)) && color_value(f, cv(0, 1, -1, 1e30f)));
        CHECK(!color_value(f, cv(-0.0f, 0, 0, 0)) && !color_value(f, cv(1e-40f, 0, 0, 0)) && !color_value(f, cv(inf, 0, 0, 0)) &&
              !color_value(f, cv(nan, 0, 0, 0)));
    }
    CHECK(color_value(VK_FORMAT_R32_SFLOAT, cv(1, nan, -0.0f, 1e-40f)) && !color_value(VK_FORMAT_R32G32_SFLOAT, cv(1, nan, 0, 0)));
    for (VkFormat f : {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT}) {
        CHECK(color_value(f, cv(0.5f, 65504.0f, -2.0f, 1.0f + 1.0f / 1024.0f)) && color_value(f, cv(0, 6.103515625e-05f, -65504.0f, 0.25f)));
        CHECK(!color_value(f, cv(1.0f / 3.0f, 0, 0, 0)) && !color_value(f, cv(65520.0f, 0, 0, 0)) && !color_value(f, cv(3.0517578125e-05f, 0, 0, 0)) &&
              !color_value(f, cv(1.0f + 1.0f / 2048.0f, 0, 0, 0)) && !color_value(f, cv(-0.0f, 0, 0, 0)) && !color_value(f, cv(inf, 0, 0, 0)) &&
              !color_value(f, cv(nan, 0, 0, 0)) && !color_value(f, cv(0.1f, 0, 0, 0)));
    }
    const VkFormat rg11 = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    CHECK(color_value(rg11, cv(1.0f + 1.0f / 64.0f, 1.0f + 1.0f / 64.0f, 1.0f + 1.0f / 32.0f, -1)));   // (no alpha)
    CHECK(!color_value(rg11, cv(1.0f + 1.0f / 128.0f, 0, 0, 0)) && !color_value(rg11, cv(0, 0, 1.0f + 1.0f / 64.0f, 0)) &&
          !color_value(rg11, cv(-1, 0, 0, 0)) && !color_value(rg11, cv(0, 0, 0.1f, 0)) && color_value(rg11, cv(65024.0f, 0.5f, 2, 0)));
    CHECK(color_value(VK_FORMAT_R8_UINT, cu4(255, 999, 999, 999)) && !color_value(VK_FORMAT_R8_UINT, cu4(256, 0, 0, 0)));
    CHECK(color_value(VK_FORMAT_R8G8B8A8_UINT, cu4(0, 1, 254, 255)) && !color_value(VK_FORMAT_R8G8B8A8_UINT, cu4(0, 0, 0, 300)));
    CHECK(color_value(VK_FORMAT_R16_UINT, cu4(65535, 0, 0, 0)) && !color_value(VK_FORMAT_R16_UINT, cu4(65536, 0, 0, 0)));
    CHECK(color_value(VK_FORMAT_R32_UINT, cu4(16777216u, 0xFFFFFFFFu, 0, 0)) && !color_value(VK_FORMAT_R32_UINT, cu4(16777217u, 0, 0, 0)) &&
          !color_value(VK_FORMAT_R32_UINT, cu4(0xFFFFFFFFu, 0, 0, 0)));
    CHECK(color_value(VK_FORMAT_R32G32B32A32_UINT, cu4(0, 1, 16777215u, 16777216u)) && !color_value(VK_FORMAT_R32G32B32A32_UINT, cu4(0, 0, 0, 1u << 25)));
    CHECK(color_value(VK_FORMAT_A2B10G10R10_UINT_PACK32, cu4(1023, 1023, 1023, 3)) && !color_value(VK_FORMAT_A2B10G10R10_UINT_PACK32, cu4(0, 0, 0, 4)) &&
          !color_value(VK_FORMAT_A2B10G10R10_UINT_PACK32, cu4(1024, 0, 0, 0)));
    CHECK(color_value(VK_FORMAT_R8_SINT, ci4(-128, 0, 0, 0)) && color_value(VK_FORMAT_R8_SINT, ci4(127, 0, 0, 0)) &&
          !color_value(VK_FORMAT_R8_SINT, ci4(128, 0, 0, 0)) && !color_value(VK_FORMAT_R8_SINT, ci4(-129, 0, 0, 0)));
    CHECK(color_value(VK_FORMAT_R16G16_SINT, ci4(-32768, 32767, INT32_MIN, 0)) && !color_value(VK_FORMAT_R16G16_SINT, ci4(0, 32768, 0, 0)));
    CHECK(color_value(VK_FORMAT_R32_SINT, ci4(-16777216, 0, 0, 0)) && color_value(VK_FORMAT_R32_SINT, ci4(16777216, 0, 0, 0)) &&
          !color_value(VK_FORMAT_R32_SINT, ci4(16777217, 0, 0, 0)) && !color_value(VK_FORMAT_R32_SINT, ci4(INT32_MIN, 0, 0, 0)));
    for (VkFormat f : {VK_FORMAT_R64_SFLOAT, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_UNDEFINED,
                       VK_FORMAT_D32_SFLOAT, VK_FORMAT_R8G8B8_UNORM})
        CHECK(!color_value(f, cv(0, 0, 0, 0)));
    for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        CHECK(depth_value(f, 0.0f) && depth_value(f, 1.0f) && depth_value(f, 0.5f) && depth_value(f, 1.0f / 3.0f) && depth_value(f, FLT_MIN));
        CHECK(!depth_value(f, -0.0f) && !depth_value(f, 1e-40f) && !depth_value(f, nan) && !depth_value(f, 2.0f));
    }
    for (VkFormat f : {VK_FORMAT_D16_UNORM, VK_FORMAT_D16_UNORM_S8_UINT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT}) {
        CHECK(depth_value(f, 0.0f) && depth_value(f, 1.0f));
        CHECK(!depth_value(f, 0.5f) && !depth_value(f, -0.0f) && !depth_value(f, 1e-40f) && !depth_value(f, nan));
    }
    CHECK(!depth_value(VK_FORMAT_S8_UINT, 0.0f) && !depth_value(VK_FORMAT_R32_SFLOAT, 0.0f));
    CHECK(load_clear::whole({{0, 0}, {64, 32}}, 64, 32) && !load_clear::whole({{1, 0}, {63, 32}}, 64, 32) && !load_clear::whole({{0, 0}, {64, 31}}, 64, 32));

    // 3. targets()' whole_extent
    auto whole_extent = [](int rt) {
        NvnState s;
        s.rt = rts[rt], s.rt_serial = 100 + rt;
        targets_serial = ~0ull;
        const Targets at = targets(s);
        return at.whole_extent;
    };
    const bool want[16] = {true, true, false, true, true, false, true, true, false, false, true, false, false, false, true, true};
    for (int rt = 0; rt < nrts; rt++) {
        if (whole_extent(rt) != want[rt]) std::fprintf(stderr, "render target set %c: whole_extent %d\n", 'A' + rt, (int)whole_extent(rt));
        CHECK(whole_extent(rt) == want[rt]);
    }

    // 4a. fixed sequences: the commands one by one
    const uint32_t D = NOP_DRAW, BAR = NOP_BARRIER, UB = NOP_UPDATE_UB;
    expect({set(A), cc(0, 0, 0, 0, 1), cds(1.0f), op(D), op(BAR)},
           "barrier,begin(LdLsL),clear,clear,draw,end,barrier", "barrier,begin(CdCsC),draw,end,barrier", 2, "colour and depth-stencil, whole");
    expect({set(A), cc(0, 0.5f, 0, 0, 1), op(D)}, "barrier,begin(LdLsL),clear,draw,end", "barrier,begin(LdLsL),clear,draw,end", 0,
           "a value Metal's clear may write apart (0.5 in RGBA8)");
    expect({set(A), cc(0, 0, 0, 0, 1), sc(0, 0, 16, 16), cc(0, 1, 1, 1, 1), op(D)}, "barrier,begin(LdLsL),clear,clear,draw,end",
           "barrier,begin(CdLsL),clear,draw,end", 1, "a whole clear, then a partial one");
    expect({set(A), sc(0, 0, 16, 16), cc(0, 1, 1, 1, 1), sc(0, 0, 0, 0), cc(0, 0, 0, 0, 1), op(D)}, "barrier,begin(LdLsL),clear,clear,draw,end",
           "barrier,begin(LdLsL),clear,clear,draw,end", 0, "a partial clear first: the pass is begun");
    expect({set(A), cc(0, 0, 0, 0, 1), op(UB), cds(1.0f), op(D)}, "barrier,begin(LdLsL),clear,clear,draw,end",
           "barrier,begin(CdLsL),clear,draw,end", 1, "a uniform update between: the pass begun before it");
    expect({set(A), cc(0, 0, 0, 0, 1), sc(0, 0, 0, 0), op(NOP_BIND_STATE), op(NOP_REPORT_COUNTER), op(NOP_RENDER_COND), cds(0.0f, true, 3), op(D)},
           "barrier,begin(LdLsL),clear,clear,draw,end", "barrier,begin(CdCsC),draw,end", 2, "state and reports between: held");
    expect({set(C), cc(0, 0, 0, 0, 1), cds(1.0f), op(D)}, "barrier,begin(LdLsL),clear,clear,draw,end", "barrier,begin(LdLsL),clear,clear,draw,end", 0,
           "a depth narrower than the colour: no fold");
    expect({set(A), cc(0, 0, 0, 0, 1, 0x7), op(D)}, "barrier,begin(LdLsL),masked,draw,end", "barrier,begin(LdLsL),masked,draw,end", 0,
           "a channel mask: the masked clear");
    expect({set(A), cc(0, 0, 0, 0, 1), cc(0, 1, 1, 1, 1), op(D)}, "barrier,begin(LdLsL),clear,clear,draw,end", "barrier,begin(CdLsL),draw,end", 2,
           "two whole clears of one attachment: the last value");
    expect({set(A), cc(0, 0, 0, 0, 1), set(P), cc(0, 1, 1, 1, 1), op(D)}, "barrier,begin(LdLsL),clear,end,barrier,begin(L),clear,draw,end",
           "barrier,begin(CdLsL),end,barrier,begin(C),draw,end", 2, "a clear on other targets: the held pass begins and ends");
    expect({set(A), cc(0, 0, 0, 0, 1)}, "barrier,begin(LdLsL),clear,end", "barrier,begin(CdLsL),end", 1, "clears only, then the recording's end");
    expect({set(A), op(D), cc(0, 0, 0, 0, 1), op(D)}, "barrier,begin(LdLsL),draw,end,barrier,begin(LdLsL),clear,draw,end",
           "barrier,begin(LdLsL),draw,end,barrier,begin(CdLsL),draw,end", 1, "a clear after draws: a pass of its own, its load op");
    expect({set(A), cds(0.5f, true, 9, 0), op(D)}, "barrier,begin(LdLsL),clear,draw,end", "barrier,begin(LdCsL),draw,end", 1, "the depth alone");
    expect({set(A), cds(0.5f, false, 9), op(D)}, "barrier,begin(LdLsL),clear,draw,end", "barrier,begin(LdLsC),draw,end", 1, "the stencil alone");
    expect({set(A), cds(-0.0f), op(D)}, "barrier,begin(LdLsL),clear,draw,end", "barrier,begin(LdLsL),clear,draw,end", 0, "a depth of -0");
    expect({set(B), cc(0, 0.5f, 0.25f, 0, 1), cu(1, 16777216u), cds(1.0f, true, 255), op(D)}, "barrier,begin(LLdLsL),clear,clear,clear,draw,end",
           "barrier,begin(CCdCsC),draw,end", 3, "RGBA16F, R32UI, D24S8");
    expect({set(B), cu(1, 16777217u), cds(0.5f), op(D)}, "barrier,begin(LLdLsL),clear,clear,draw,end", "barrier,begin(LLdLsL),clear,clear,draw,end", 0,
           "past float's 2^24, a D24 depth of 0.5");
    expect({set(Rt::D), cc(0, 1, 1, 1, 1), cds(1.0f), op(D)}, "barrier,begin(LdLsL),clear,clear,draw,end", "barrier,begin(CdCsC),draw,end", 2,
           "a mip level the depth's size");
    expect({set(E), cc(0, 1, 1, 1, 1), op(D)}, "barrier,begin(L),clear,draw,end", "barrier,begin(C),draw,end", 1,
           "a mip level alone (MoltenVK draws that clear itself)");
    expect({set(F), cc(0, 0, 0, 0, 0), op(D)}, "barrier,begin(L),clear,draw,end", "barrier,begin(L),clear,draw,end", 0, "multisampled");
    expect({set(J), cc(0, 0, 0, 0, 0), op(D)}, "barrier,blockcopy,barrier,begin(L),clear,draw,end", "barrier,blockcopy,barrier,begin(L),clear,draw,end",
           0, "a BC slice");
    expect({set(K), cc(0, 0, 0, 0, 1), cc(1, 1, 1, 1, 1), op(D)}, "barrier,begin(LdLsL),clear,draw,end", "barrier,begin(CdLsL),draw,end", 1,
           "the same texture twice: the second not attached (and trailing, so gone), its clear left out");
    expect({set(O), cc(0, 1, 0, 0, 0), cc(2, 0.5f, 0, 0, 0), cds(1.0f), op(D)}, "barrier,begin(L-LdL),clear,clear,clear,draw,end",
           "barrier,begin(C-CdC),draw,end", 3, "a hole between colours, R32F, RGBA16F and D32");
    expect({set(G), cc(0, 1, 0.5f, 2, 0), cc(1, -1, 0, 0, 0), cc(2, 1, 1, 1, 1), cds(1.0f), op(D)},
           "barrier,begin(LLLdL),clear,clear,clear,clear,draw,end", "barrier,begin(CCCdC),draw,end", 4, "B10G11R11, R8 snorm, sRGB, D16");
    expect({set(H), cds(0.25f), op(D)}, "barrier,begin(dL),clear,draw,end", "barrier,begin(dC),draw,end", 1, "a depth alone");

    // 4c. random sequences, the switch off and on
    Rng rng{0x10AD'C1EA'2026'1114ull};
    int64_t folds = 0;
    for (int k = 0; k < 6000; k++) folds += compare(random_ops(rng), "a random sequence");
    std::printf("random sequences: 6000, %lld clears made load ops\n", (long long)folds);
    CHECK(folds > 1000);
    std::printf("mesh batches opened in them (Integration 39): %lld, each with every attachment loaded, none on a held begin\n",
                (long long)batches);
    CHECK(batches > 1000);
    std::printf("PASS: a pass's leading whole clears are its load ops on MoltenVK alone, where both of MoltenVK's ways write alike\n");
    return 0;
}

/// RX_VK_BENCH_AB=load_clear (its name set before load_clear_now's first call, which reads it once): off but in the bench's B block,
/// whatever the device; PerfInstr L2's fates; random sequences through the two arms
int bench_main() {
    const uint32_t D = NOP_DRAW;
    dev.policy.load_clear = true;
    CHECK(!load_clear_now() && !run({set(A), cc(0, 0, 0, 0, 1), op(D)}, true).folds);
    perf_lines::g_bench_b = true;
    dev.policy.load_clear = false;
    CHECK(load_clear_now() && run({set(A), cc(0, 0, 0, 0, 1), op(D)}, false).folds == 1);
    perf_lines::g_bench_b = false;
    // (L2: what each leading whole clear became)
    perf_lines::g_lines = true;
    perf_lines::g_bench_b = true;
    run({set(A), cc(0, 0, 0, 0, 1), cds(1.0f), op(D)}, true);                                  // (two folded)
    run({set(A), cc(0, 0.5f, 0, 0, 1), op(D)}, true);                                          // (a value)
    run({set(C), cc(0, 0, 0, 0, 1), op(D)}, true);                                             // (an extent)
    run({set(A), sc(0, 0, 8, 8), cc(0, 1, 1, 1, 1), sc(0, 0, 0, 0), cds(1.0f), op(D)}, true);  // (begun)
    perf_lines::g_bench_b = false;
    run({set(A), cc(0, 0, 0, 0, 1), op(D)}, true);                                             // (off: the bench's A arm)
    perf_lines::g_lines = false;
    const auto n = [](int i) { return perf_lines::g.leads[i].load(); };
    std::printf("L2 fates: folded %lld, off %lld, extent %lld, value %lld, begun %lld\n", (long long)n(0), (long long)n(1), (long long)n(2),
                (long long)n(3), (long long)n(4));
    CHECK(n(0) == 2 && n(1) == 1 && n(2) == 1 && n(3) == 1 && n(4) == 1);
    // (random sequences: A against B on the same sequence)
    Rng rng{0xBE7C'4A0B'2026'1114ull};
    int64_t folds = 0;
    for (int k = 0; k < 2000; k++) {
        const std::vector<Op> ops = random_ops(rng);
        perf_lines::g_bench_b = false;
        const Run a = run(ops, true);
        perf_lines::g_bench_b = true;
        const Run b = run(ops, false);
        perf_lines::g_bench_b = false;
        folds += check_pair(a, b, "a random sequence through the bench's arms");
    }
    std::printf("bench arms: 2000 random sequences, %lld clears made load ops in B\n", (long long)folds);
    CHECK(folds > 300);
    std::printf("PASS: RX_VK_BENCH_AB=load_clear: A the clears in the pass, B the load ops\n");
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "bench")) {
        std::strcpy(perf_lines::g_bench_ab, "load_clear");   // (before load_clear_now's first call)
        textures();
        rt_sets();
        return bench_main();
    }
    return normal_main();
}
"""


def case_body(replay, op):
    """The body of op's case in replay()'s switch (its label to the next case or default label of the switch)"""
    at = replay.index("case %s:" % op)
    nxt = re.compile(r"\n        (?:case NOP_|default:)").search(replay, at + 1)
    if nxt is None:
        raise SystemExit("replay(): no label after %s" % op)
    return replay[at:nxt.start()]


def inside(text, pos, part):
    """pos falls inside part, a piece of text"""
    return text.index(part) <= pos < text.index(part) + len(part)


def check_source():
    bad = []
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay_cpp = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    vendor = (VK / "device_policy.h").read_text(encoding="utf-8")
    for text in ("bool load_clear = false;", "x.load_clear = false;", 'over("RX_VK_LOAD_CLEAR", x.load_clear);'):
        if text not in vendor:
            bad.append("device_policy.h: no %s" % text)
    # (the replay: its hook right after the op hook and before the switch; held again after each clear)
    rep = block(replay_cpp, "void replay(VkCommandBuffer& cmd, NvnState& s, const uint8_t* p, const uint8_t* end = nullptr) {")
    hook = "if (held && !keeps_lead(h.op)) [[unlikely]] held = false, draw_pass_settle();"
    if rep.count(hook) != 1 or not (rep.index("draw_perf_op(s, h.op, a, avail);") < rep.index(hook) < rep.index("switch (h.op) {")):
        bad.append("replay(): the settle hook is not once, after the op hook and before the switch")
    if "bool held = !dry && draw_pass_held();" not in rep or rep.index("bool held = !dry && draw_pass_held();") > rep.index("for (;;) {"):
        bad.append("replay(): held is not read before its loop")
    for op, call in (("NOP_CLEAR_COLOR", "clear_color_target("), ("NOP_CLEAR_DS", "clear_depth_stencil(")):
        body = case_body(rep, op)
        if not re.search(re.escape(call) + r".*\);\n\s*held = draw_pass_held\(\);", body):
            bad.append("replay(): %s does not take held again after %s" % (op, call))
    if rep.count("held = draw_pass_held();") != 2:
        bad.append("replay(): held taken other than after the two clears")
    # (keeps_lead's operations record nothing: their cases name no command buffer and call nothing that records)
    keeps = block(replay_cpp, "bool keeps_lead(uint32_t op) {")
    kept = re.findall(r"op_bit\((NOP_\w+)\)", keeps)
    if len(kept) < 30 or "return op < 64 && (kept >> op & 1);" not in keeps:
        bad.append("keeps_lead: not the set of bits it reads")
    if set(kept) & {"NOP_DRAW", "NOP_DRAW_IDX", "NOP_DRAW_INDIRECT", "NOP_DRAW_MESH", "NOP_DISPATCH", "NOP_DISPATCH_INDIRECT", "NOP_BARRIER",
                    "NOP_UPDATE_UB", "NOP_SIGNAL_EVENT", "NOP_WAIT_EVENT", "NOP_COPY_B2B", "NOP_COPY_B2T", "NOP_COPY_T2B", "NOP_COPY_T2T",
                    "NOP_CLEAR_TEX", "NOP_CLEAR_BUF"}:
        bad.append("keeps_lead: an operation that records or admits")
    records = re.compile(r"\bcmd\b|end_pass|full_barrier|op_admit|texture_admit|maybe_split|vkCmd|draw\(|dispatch\(|gpu_write|replay_admit")
    for op in kept:
        if op in ("NOP_CLEAR_COLOR", "NOP_CLEAR_DS"):
            continue
        if "case %s:" % op not in rep:
            continue   # (no case: default, nothing done)
        body = case_body(rep, op)
        if op in ("NOP_END", "NOP_BEGIN", "NOP_JUMP", "NOP_CALL"):
            body = body.split("\n")[0]
        found = records.search(body)
        if found:
            bad.append("replay(): %s, which keeps_lead keeps, records: %s" % (op, found.group(0)))
    # (vk_draw.cpp: vkCmdBeginRendering only in begin_pass, pass_settle and (Integration 39) MeshBatch's emission, a batch's pass, which
    # begin_pass opens only for a fallback draw (mesh_batch_opens) and never holds; end_pass settles right before it ends the pass, its
    # batch's emission between)
    begins = [m.start() for m in re.finditer(r"vkCmdBeginRendering\(", draw)]
    begin_pass = block(draw, "void begin_pass(VkCommandBuffer cmd, const Targets& at, bool lead = false) {")
    settle = block(draw, "void pass_settle(Pass& ps) {")
    emit = block(draw, "VkCommandBuffer mesh_batch_emit() {")
    if len(begins) != 3 or not any(inside(draw, p, begin_pass) for p in begins) or not any(inside(draw, p, settle) for p in begins) \
            or not any(inside(draw, p, emit) for p in begins):
        bad.append("vk_draw.cpp: vkCmdBeginRendering other than once in begin_pass, pass_settle and mesh_batch_emit")
    end = block(draw, "void end_pass(VkCommandBuffer cmd) {")
    if not re.search(r"if \(!ps\.open\) return;\n\s*pass_settle\(ps\);[^\n]*\n\s*mesh_batch_owed = false;[^\n]*\n\s*//[^\n]*\n"
                     r"\s*const bool batch = mesh_bp\(\)\.st\.open;\n\s*if \(batch\) cmd = mesh_batch_emit\(\);\n\s*vkCmdEndRendering\(cmd\);", end):
        bad.append("end_pass: no pass_settle right before vkCmdEndRendering (with MeshBatch's emission between)")
    if "if (lead) {" not in begin_pass or "ps.lead.held = true, ps.lead_cmd = cmd;" not in begin_pass:
        bad.append("begin_pass: the held begin is not set for a lead clear")
    if "    } else if (rec == cmd) {\n        vkCmdBeginRendering(cmd, &ri);\n" not in begin_pass:
        bad.append("begin_pass: a held begin and a batch's are not apart")
    if len(re.findall(r"\bmesh_batch_opens = (?!false)", draw)) != 1 or "begin_pass(cmd, at);\n        mesh_batch_opens = false;" not in draw:
        bad.append("vk_draw.cpp: a batch may open for a begin_pass other than a draw's (a held clear's)")
    if "if (ps.lead.held && !lead) pass_settle(ps);" not in begin_pass:
        bad.append("begin_pass: a held pass on the same targets is not settled for another caller")
    for fn in ("void clear_color_target(", "void clear_depth_stencil("):
        body = block(draw, fn)
        if "begin_pass(cmd, at, why == load_clear::Why::Folded);" not in body or "lead_why(at, " not in body:
            bad.append("%s: not folded through lead_why" % fn)
    if "load_clear::color_value(at.color_format[index], value)" not in block(draw, "void clear_color_target(") or \
            "mask == 0xF && load_clear::whole(rect, lw, lh)" not in block(draw, "void clear_color_target("):
        bad.append("clear_color_target: the value, mask and rectangle are not all asked")
    if "load_clear::depth_value(at.depth_format, d)" not in block(draw, "void clear_depth_stencil("):
        bad.append("clear_depth_stencil: the depth's value is not asked")
    lead = block(draw, "load_clear::Why lead_why(")
    if "dev.policy.load_clear" not in block(draw, "bool load_clear_now(") or "load_clear_now()" not in lead or "at.whole_extent" not in lead:
        bad.append("lead_why: not through the switch and whole_extent")
    if 'perf_lines::bench_b("load_clear")' not in block(draw, "bool load_clear_now("):
        bad.append("load_clear_now: no bench arm")
    docs = (ROOT / "docs" / "development.md").read_text(encoding="utf-8")
    if "| `RX_VK_LOAD_CLEAR=0` or `1` |" not in docs or "`load_clear` as `RX_VK_LOAD_CLEAR=1`" not in docs:
        bad.append("docs/development.md: RX_VK_LOAD_CLEAR's row or the bench's load_clear")
    if bad:
        raise SystemExit("FAIL:\n" + "\n".join(bad))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cxx", default="c++")
    p.add_argument("--headers", required=True)
    a = p.parse_args()
    check_source()
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    replay_cpp = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    texture = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    formats = (VK / "vk_formats.cpp").read_text(encoding="utf-8")
    parts = {
        "@VIEW_RULES@": "\n".join(block(texture, m) for m in ("unsigned view_level(", "unsigned image_level(", "unsigned view_layer(")),
        "@HAS_STENCIL@": block(formats, "bool has_stencil("),
        "@TARGETS_STRUCT@": block(draw, "struct Targets {"),
        "@TARGETS@": block(draw, "Targets targets(NvnState& s) {"),
        "@PASS_STRUCT@": block(draw, "struct Pass {"),
        "@CLEAR_RECT@": block(draw, "VkRect2D clear_rect("),
        "@PASS_ON@": block(draw, "bool pass_keeps("),   # (Integration 39: Widen8's pass_keeps, the same test, is begin_pass's)
        "@PASS_SETTLE@": block(draw, "void pass_settle(Pass& ps) {"),
        "@BEGIN_PASS@": block(draw, "void begin_pass(VkCommandBuffer cmd, const Targets& at, bool lead = false) {"),
        "@CLEAR_AFTER_DRAWS@": block(draw, "void clear_after_draws("),
        "@LOAD_CLEAR_NOW@": block(draw, "bool load_clear_now("),
        "@LEAD_WHY@": block(draw, "load_clear::Why lead_why("),
        "@PERF_CLEARED@": block(draw, "void perf_cleared("),
        "@LOAD_CLEARED@": block(draw, "void load_cleared("),
        "@CLEAR_COLOR@": block(draw, "void clear_color_target("),
        "@CLEAR_DS@": block(draw, "void clear_depth_stencil("),
        "@DRAW_PASS_HELD@": block(draw, "bool draw_pass_held("),
        "@DRAW_PASS_SETTLE@": block(draw, "void draw_pass_settle("),
        "@KEEPS_LEAD@": block(replay_cpp, "constexpr uint64_t op_bit(") + "\n" + block(replay_cpp, "bool keeps_lead(uint32_t op) {"),
    }
    text = FIXTURE
    for key, value in parts.items():
        if key not in text:
            raise SystemExit("fixture: no %s" % key)
        text = text.replace(key, value)
    with tempfile.TemporaryDirectory(prefix="load-clear-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        cpp.write_text(text, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-missing-field-initializers",
                        "-I", a.headers, "-I", str(VK), "-I", str(ROOT / "gpu" / "render"), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
        subprocess.run([str(exe), "bench"], check=True)
    print("PASS: tests/test_load_clear.py")


if __name__ == "__main__":
    main()
