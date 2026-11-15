// (longshot, MacPerf #7, reports/2026-11-14-load-clear.md) A render pass whose first operations clear whole attachments begins with
// those attachments' LOAD_OP_CLEAR instead of LOAD_OP_LOAD and vkCmdClearAttachments (vk_draw.cpp begin_pass, pass_settle; on by
// default on MoltenVK only: vk_vendor.h load_clear). Here the part with no Vulkan calls, which tests/test_load_clear.py runs on the CPU:
// which clear values both of MoltenVK's ways write alike, by format, and the pass's held vkCmdBeginRendering.
//
// MoltenVK (5189f8de and 1.4.2) turns both into the same MTLClearColor (MVKPixelFormats::getMTLClearColor, doubles), then writes it
// two ways. LOAD_OP_CLEAR: Metal's clear load action, given the doubles (MVKRenderPass.mm populateMTLRenderPassDescriptor), where the
// render area is each attachment whole (MVKCommandBuffer.mm beginRenderpass; otherwise MoltenVK loads and draws the clear itself, as
// for vkCmdClearAttachments). vkCmdClearAttachments: a quad whose fragment shader returns T4(float4(colour)), T the attachment's
// float, half, uint or int, and whose depth is the vertex's z (MVKCmdTransfer.mm MVKCmdClearAttachments::encode,
// MVKCommandResourceFactory.mm newClearFragFunction). So a value folds into the load op only where neither way rounds it: a float
// format's own normal values and +0 (Metal's clear and the shader's conversion may round, flush or treat -0 and NaN apart), integers
// in the channel's range and within float's 2^24 (the quad goes through a float), and for normalized formats only the values that
// convert with no rounding at all (0 and 1; -1 for signed). Anything else keeps vkCmdClearAttachments: LC-01 measures whether the
// rest would be exact too (tier B), not used here.
#pragma once

#include <cstdint>
#include <cstring>

#include <vulkan/vulkan_core.h>

namespace load_clear {

enum class Kind : uint8_t { None, Float32, Half, SmallFloat, Unorm, Srgb, Snorm, Uint, Sint };
/// A colour format as a clear writes it: its kind, which of the clear value's r, g, b, a it has (bits 0-3), and each one's bits
/// (integer formats' ranges; the small floats' mantissa bits)
struct Format {
    Kind kind = Kind::None;
    uint8_t channels = 0;
    uint8_t bits[4]{};
};
constexpr uint8_t kR = 1, kRG = 3, kRGB = 7, kRGBA = 15, kA = 8;

inline Format format_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R32_SFLOAT: return {Kind::Float32, kR, {32, 0, 0, 0}};
    case VK_FORMAT_R32G32_SFLOAT: return {Kind::Float32, kRG, {32, 32, 0, 0}};
    case VK_FORMAT_R32G32B32A32_SFLOAT: return {Kind::Float32, kRGBA, {32, 32, 32, 32}};
    case VK_FORMAT_R16_SFLOAT: return {Kind::Half, kR, {10, 0, 0, 0}};
    case VK_FORMAT_R16G16_SFLOAT: return {Kind::Half, kRG, {10, 10, 0, 0}};
    case VK_FORMAT_R16G16B16A16_SFLOAT: return {Kind::Half, kRGBA, {10, 10, 10, 10}};
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return {Kind::SmallFloat, kRGB, {6, 6, 5, 0}};   // (r, g 11 bits: 6 of mantissa; b 10: 5)
    case VK_FORMAT_R8_UNORM: return {Kind::Unorm, kR, {8, 0, 0, 0}};
    case VK_FORMAT_R8G8_UNORM: return {Kind::Unorm, kRG, {8, 8, 0, 0}};
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
        return {Kind::Unorm, kRGBA, {8, 8, 8, 8}};
    case VK_FORMAT_R16_UNORM: return {Kind::Unorm, kR, {16, 0, 0, 0}};
    case VK_FORMAT_R16G16_UNORM: return {Kind::Unorm, kRG, {16, 16, 0, 0}};
    case VK_FORMAT_R16G16B16A16_UNORM: return {Kind::Unorm, kRGBA, {16, 16, 16, 16}};
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return {Kind::Unorm, kRGBA, {10, 10, 10, 2}};
    case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: return {Kind::Unorm, kRGB, {5, 6, 5, 0}};
    case VK_FORMAT_R5G5B5A1_UNORM_PACK16: case VK_FORMAT_B5G5R5A1_UNORM_PACK16: case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
        return {Kind::Unorm, kRGBA, {5, 5, 5, 1}};
    case VK_FORMAT_R4G4B4A4_UNORM_PACK16: case VK_FORMAT_B4G4R4A4_UNORM_PACK16: case VK_FORMAT_A4R4G4B4_UNORM_PACK16:
    case VK_FORMAT_A4B4G4R4_UNORM_PACK16:
        return {Kind::Unorm, kRGBA, {4, 4, 4, 4}};
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return {Kind::Srgb, kRGBA, {8, 8, 8, 8}};
    case VK_FORMAT_R8_SNORM: return {Kind::Snorm, kR, {8, 0, 0, 0}};
    case VK_FORMAT_R8G8_SNORM: return {Kind::Snorm, kRG, {8, 8, 0, 0}};
    case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_A8B8G8R8_SNORM_PACK32: return {Kind::Snorm, kRGBA, {8, 8, 8, 8}};
    case VK_FORMAT_R16_SNORM: return {Kind::Snorm, kR, {16, 0, 0, 0}};
    case VK_FORMAT_R16G16_SNORM: return {Kind::Snorm, kRG, {16, 16, 0, 0}};
    case VK_FORMAT_R16G16B16A16_SNORM: return {Kind::Snorm, kRGBA, {16, 16, 16, 16}};
    case VK_FORMAT_R8_UINT: return {Kind::Uint, kR, {8, 0, 0, 0}};
    case VK_FORMAT_R8G8_UINT: return {Kind::Uint, kRG, {8, 8, 0, 0}};
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_A8B8G8R8_UINT_PACK32: return {Kind::Uint, kRGBA, {8, 8, 8, 8}};
    case VK_FORMAT_R16_UINT: return {Kind::Uint, kR, {16, 0, 0, 0}};
    case VK_FORMAT_R16G16_UINT: return {Kind::Uint, kRG, {16, 16, 0, 0}};
    case VK_FORMAT_R16G16B16A16_UINT: return {Kind::Uint, kRGBA, {16, 16, 16, 16}};
    case VK_FORMAT_R32_UINT: return {Kind::Uint, kR, {32, 0, 0, 0}};
    case VK_FORMAT_R32G32_UINT: return {Kind::Uint, kRG, {32, 32, 0, 0}};
    case VK_FORMAT_R32G32B32A32_UINT: return {Kind::Uint, kRGBA, {32, 32, 32, 32}};
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_A2R10G10B10_UINT_PACK32: return {Kind::Uint, kRGBA, {10, 10, 10, 2}};
    case VK_FORMAT_R8_SINT: return {Kind::Sint, kR, {8, 0, 0, 0}};
    case VK_FORMAT_R8G8_SINT: return {Kind::Sint, kRG, {8, 8, 0, 0}};
    case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_A8B8G8R8_SINT_PACK32: return {Kind::Sint, kRGBA, {8, 8, 8, 8}};
    case VK_FORMAT_R16_SINT: return {Kind::Sint, kR, {16, 0, 0, 0}};
    case VK_FORMAT_R16G16_SINT: return {Kind::Sint, kRG, {16, 16, 0, 0}};
    case VK_FORMAT_R16G16B16A16_SINT: return {Kind::Sint, kRGBA, {16, 16, 16, 16}};
    case VK_FORMAT_R32_SINT: return {Kind::Sint, kR, {32, 0, 0, 0}};
    case VK_FORMAT_R32G32_SINT: return {Kind::Sint, kRG, {32, 32, 0, 0}};
    case VK_FORMAT_R32G32B32A32_SINT: return {Kind::Sint, kRGBA, {32, 32, 32, 32}};
    default: return {};   // (anything else: vkCmdClearAttachments, as before)
    }
}

inline uint32_t bits_of(float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    return u;
}
/// +0 or a normal finite float (not -0, a denormal, an infinity or a NaN)
inline bool plain_float(float v) {
    const uint32_t u = bits_of(v), e = u >> 23 & 0xFF;
    return u == 0 || (e != 0 && e != 0xFF);
}
/// v is +0 or a normal value of a float format with `mantissa` bits of mantissa and a 5-bit exponent (half: 10, the packed 11- and
/// 10-bit floats: 6 and 5): its exponent from -14 to 15 and the mantissa's lower bits 0, so no conversion rounds it; negative
/// only where the format is signed
inline bool small_float(float v, int mantissa, bool sign) {
    const uint32_t u = bits_of(v);
    if (u == 0) return true;
    if ((u >> 31) && !sign) return false;
    const int e = (int)(u >> 23 & 0xFF) - 127;
    if (e < -14 || e > 15) return false;
    return (u & ((1u << (23 - mantissa)) - 1)) == 0;
}

/// Whether both of MoltenVK's ways write this clear value of format f alike: Metal's clear load action and its vkCmdClearAttachments
/// quad (the header's comment). The value as the clear's VkClearColorValue holds it (float32 for float and normalized formats,
/// uint32 or int32 for integer ones, as MoltenVK reads it); only the channels f has are looked at
inline bool color_value(VkFormat f, const VkClearColorValue& v) {
    const Format x = format_of(f);
    if (x.kind == Kind::None) return false;
    for (int c = 0; c < 4; c++) {
        if (!(x.channels >> c & 1)) continue;
        const float fv = v.float32[c];
        bool ok = false;
        switch (x.kind) {
        case Kind::Float32: ok = plain_float(fv); break;
        case Kind::Half: ok = small_float(fv, x.bits[c], true); break;
        case Kind::SmallFloat: ok = small_float(fv, x.bits[c], false); break;
        case Kind::Unorm: case Kind::Srgb: ok = fv == 0.0f || fv == 1.0f; break;   // (-0 too: 0 in every conversion)
        case Kind::Snorm: ok = fv == -1.0f || fv == 0.0f || fv == 1.0f; break;
        case Kind::Uint: {
            const uint64_t top = x.bits[c] >= 32 ? 0xFFFFFFFFull : (1ull << x.bits[c]) - 1;
            ok = v.uint32[c] <= top && v.uint32[c] <= (1u << 24);
            break;
        }
        case Kind::Sint: {
            const int64_t hi = x.bits[c] >= 32 ? INT32_MAX : (1ll << (x.bits[c] - 1)) - 1, lo = -hi - 1;
            const int64_t s = v.int32[c];
            ok = s >= lo && s <= hi && s >= -(1ll << 24) && s <= (1ll << 24);
            break;
        }
        case Kind::None: break;
        }
        if (!ok) return false;
    }
    return true;
}

/// The same for a depth clear's value, d as clamped to [0, 1] (vk_draw.cpp clear_depth_stencil): D32_SFLOAT's (and D32_SFLOAT_S8_UINT's)
/// +0 and normal values; the unorm depths' (D16, and D24, which MoltenVK may keep as a 32-bit float) +0 and 1. A stencil value
/// (8 bits, an integer) is written alike by both, as the quad's stencil reference
inline bool depth_value(VkFormat f, float d) {
    switch (f) {
    case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return plain_float(d) && d <= 1.0f;
    case VK_FORMAT_D16_UNORM: case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D24_UNORM_S8_UINT:
        return bits_of(d) == 0 || d == 1.0f;
    default: return false;
    }
}

/// The clear's rectangle is the render area (0, 0, w, h)
inline bool whole(const VkRect2D& r, uint32_t w, uint32_t h) {
    return r.offset.x == 0 && r.offset.y == 0 && r.extent.width == w && r.extent.height == h;
}

/// Why a pass's leading whole clear of an attachment was or was not made its load op (PerfInstr L2 counts them)
enum class Why : uint8_t {
    Folded,   // (its load op: LOAD_OP_CLEAR with its value)
    Off,      // (RX_VK_LOAD_CLEAR=0, a driver other than MoltenVK, or the bench's A arm)
    Extent,   // (an attachment of the pass is not the render area's size, multisampled, a BC slice or a raw view of BC)
    Value,    // (its value, format or channel mask: color_value, depth_value, a masked clear)
    Begun,    // (the pass's vkCmdBeginRendering was recorded already: something else came first)
};
constexpr int kWhys = 5;

/// The open pass's attachments as vkCmdBeginRendering is given them, held while only its leading whole clears have come: colour
/// 0-7, depth 8, stencil 9 (each its own struct: the depth's and the stencil's load ops may differ)
struct Held {
    VkRenderingAttachmentInfo att[10]{};
    uint32_t width = 0, height = 0;
    int n = 0;
    bool depth = false, stencil = false;
    bool held = false;   // (begun, vkCmdBeginRendering not yet recorded)

    /// The attachments of a pass, each LOAD_OP_LOAD and STORE_OP_STORE (the depth's and the stencil's STORE_OP_NONE in a read-only
    /// layout), the colours in layout GENERAL and the depth in depth_layout (as LS begins every pass)
    void set(const VkImageView* colors, int ncolors, VkImageView depth_view, bool has_depth, bool has_stencil, uint32_t w, uint32_t h,
             VkImageLayout depth_layout = VK_IMAGE_LAYOUT_GENERAL) {
        n = ncolors, width = w, height = h, depth = has_depth, stencil = has_stencil;
        const bool ro = depth_layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
        for (int i = 0; i < 10; i++) {
            att[i] = VkRenderingAttachmentInfo{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            att[i].imageView = i < 8 ? (i < ncolors ? colors[i] : VK_NULL_HANDLE) : depth_view;
            att[i].imageLayout = i < 8 ? VK_IMAGE_LAYOUT_GENERAL : depth_layout;
            att[i].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            att[i].storeOp = i < 8 || !ro ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
        }
    }
    /// A whole clear of colour i (all four channels): its load op. A later whole clear of the same attachment replaces the value, as
    /// it would have overwritten the first
    void fold_color(int i, const VkClearColorValue& v) {
        att[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att[i].clearValue.color = v;
    }
    /// A whole clear of the depth and/or stencil aspects (d as clamped, s as masked to 8 bits)
    void fold_depth_stencil(bool d_aspect, bool s_aspect, float d, uint32_t s) {
        if (d_aspect) att[8].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, att[8].clearValue.depthStencil = {d, s};
        if (s_aspect) att[9].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, att[9].clearValue.depthStencil = {d, s};
    }
    /// What vkCmdBeginRendering is given (pointing into this object)
    VkRenderingInfo info() const {
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {width, height}};
        ri.layerCount = 1;
        ri.colorAttachmentCount = (uint32_t)n;
        ri.pColorAttachments = att;
        if (depth) ri.pDepthAttachment = &att[8];
        if (stencil) ri.pStencilAttachment = &att[9];
        return ri;
    }
};

} // namespace load_clear
