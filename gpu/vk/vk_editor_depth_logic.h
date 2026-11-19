// The map editor's depth pick, the pure part (vk_editor_depth.cpp records the one-texel copy and reads it back; tests/test_editor_depth.cpp checks
// this with invented words): which formats of the scene's depth are handled and what a copy of their depth aspect yields, the texel a picture pixel
// maps to (through the same rectangle the markers use), a stored word as a depth in 0 to 1, and the world point of a depth under the calibration's
// depth convention. No Vulkan, no ImGui.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

#include "map_editor.h"

namespace mkwvk::editor_depth {

namespace me = map_editor;

/// Whether the depth pick is on, given RX_VK_EDITOR_DEPTH's text (NULL: unset). ON BY DEFAULT: only 0, off, false or no (any case) turns it off
inline bool enabled_by(const char* text) {
    if (!text || !*text) return true;
    char low[8] = {0};
    for (int i = 0; i < 7 && text[i]; i++) low[i] = (char)((text[i] >= 'A' && text[i] <= 'Z') ? text[i] + 32 : text[i]);
    return !(low[0] == '0' || !std::strcmp(low, "off") || !std::strcmp(low, "false") || !std::strcmp(low, "no"));
}

/// What a copy of the DEPTH ASPECT of an image into a buffer yields per texel (Vulkan 1.3, "Buffer and image copies"): D32_SFLOAT and
/// D32_SFLOAT_S8_UINT a 32-bit float; D24_UNORM_S8_UINT and X8_D24_UNORM_PACK32 a 32-bit word with the 24-bit unorm depth in its low bits;
/// D16_UNORM a 16-bit unorm (in the low half of the word read back). Other formats (a stencil-only one, D16_UNORM_S8_UINT) are refused.
enum class Kind { kUnsupported, kD32F, kD24, kD16 };

// (the VkFormat numbers: VK_FORMAT_D16_UNORM 124, X8_D24_UNORM_PACK32 125, D32_SFLOAT 126, S8_UINT 127, D16_UNORM_S8_UINT 128, D24_UNORM_S8_UINT 129,
// D32_SFLOAT_S8_UINT 130)
inline Kind kind_of_format(uint32_t vk_format) {
    switch (vk_format) {
    case 126: case 130: return Kind::kD32F;
    case 125: case 129: return Kind::kD24;
    case 124: return Kind::kD16;
    default: return Kind::kUnsupported;
    }
}

/// The first word of the copy as a depth in 0 to 1 as the depth buffer stores it; false for a word that is not one (a float out of range or not
/// finite, a format that is not handled)
inline bool decode_depth(Kind kind, uint32_t word, float* depth) {
    switch (kind) {
    case Kind::kD32F: {
        float f;
        std::memcpy(&f, &word, 4);
        if (!std::isfinite(f) || f < 0.0f || f > 1.0f) return false;
        return *depth = f, true;
    }
    case Kind::kD24: return *depth = (float)(word & 0xFFFFFFu) / 16777215.0f, true;
    case Kind::kD16: return *depth = (float)(word & 0xFFFFu) / 65535.0f, true;
    default: return false;
    }
}

struct Texel {
    bool ok = false;
    uint32_t x = 0, y = 0;
};

/// The texel of the scene's target (scene_w x scene_h) a window pixel is over: the picture's rectangle maps it, as the markers' pixels are made,
/// so a 1707x960 target shown in a 1280x720 picture is read at the pixel's own place in it. Outside the picture: not ok
inline Texel texel_of(float window_x, float window_y, const PresentRect& rect, uint32_t scene_w, uint32_t scene_h) {
    me::PickInput in;
    in.x = window_x, in.y = window_y, in.rect = rect, in.scene_w = scene_w, in.scene_h = scene_h;
    const me::PickResult r = me::pick(in);
    Texel t;
    if (!r.inside || !scene_w || !scene_h) return t;
    return t.ok = true, t.x = r.scene_x, t.y = r.scene_y, t;
}

struct Point {
    bool surface = false;   // false: the sky (the far end of the depth range), or a point at infinity
    me::Vec3 world;
};

/// The world point of a depth read at a window pixel, under a calibration's depth convention and the view-projection of the frame the depth
/// was copied in
inline Point world_point(float window_x, float window_y, const PresentRect& rect, uint32_t scene_w, uint32_t scene_h, float depth,
                         const me::DepthConvention& conv, const me::Mat4& view_proj) {
    me::PickInput in;
    in.x = window_x, in.y = window_y, in.rect = rect, in.scene_w = scene_w, in.scene_h = scene_h, in.has_depth = true, in.depth = depth;
    in.conv = conv, in.view_proj = view_proj;
    const me::PickResult r = me::pick(in);
    Point p;
    if (r.has_point) p.surface = true, p.world = r.point;
    return p;
}

}  // namespace mkwvk::editor_depth
