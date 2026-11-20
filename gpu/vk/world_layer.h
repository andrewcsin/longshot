// (longshot) The world layer's math with no Vulkan in it (vk_world_layer.cpp draws; tests/world_layer_test.cpp runs this):
// what the renderer makes of the host's list (gpu/vk/mod_world.h) on the CPU, and the vertex and fragment shaders'
// arithmetic, mirrored here line for line so a test can check it (shaders/world.vert, shaders/world.frag: keep them equal).
//
// A frame's list becomes one array of quads (Quad, 80 bytes, the shaders' storage buffer): a line is one quad stretched
// between its ends in screen space, `size` pixels wide whatever its distance; a billboard and each letter of a text are a quad
// at its point, its corners offset in the camera's plane (sized in metres: through the projection's scale, so it is smaller
// the farther it is; in pixels: on the screen, the same at every distance). The camera is the scene's own (the gameplay
// upscale's: vk_temporal.cpp temporal_world_scene), its jitter taken out (the layer is drawn on the upscaled picture). Each
// fragment is tested against the scene's depth at its pixel, as view distances (world_depth.h's model), with a small bias.
//
// Standard library only.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "mod_world.h"

namespace world_layer {

/// One quad as the shaders read it (std430, 80 bytes)
struct Quad {
    float a[4];       // xyz: a line's from, a billboard's point; w: a line's width (px at 1080 lines), a billboard's scale
                      // (metres, or px at 1080 lines, a local unit)
    float b[4];       // a line: xyz its to. A billboard: its corners in local units from its point, x0 y0 x1 y1 (y up)
    float uv[4];      // u0 v0 u1 v1 (v down) of its texture
    float d[4];       // far, fade (metres along the view), unused, unused
    uint32_t e[4];    // x: its colour 0xRRGGBBAA (sRGB); y: its flags (kFlag*); z, w: unused
};
static_assert(sizeof(Quad) == 80, "the shaders' Quad is 80 bytes");

enum : uint32_t {
    kFlagLine = 0,           // (kind: the low 2 bits)
    kFlagQuad = 1,
    kKindMask = 3,
    kTexNone = 0 << 2,       // (its texture: bits 2-3)
    kTexMask = 1 << 2,       //   the font's coverage (one channel) times its colour
    kTexImage = 2 << 2,      //   an image's colour times its colour
    kTexBits = 3 << 2,
    kOccludeShift = 4,       // (MKWVK_WORLD_OCCLUDE_*: bits 4-5)
    kPixels = 1 << 6,        // (a billboard sized on the screen)
};

constexpr float kNear = 0.05f;        // (metres: what is nearer the camera than this is cut off)
constexpr float kFadeAlpha = 1.0f / 3.0f;   // (occlude "fade": what a fragment behind the scene keeps of its alpha)

// ---- the vertex stage ----

struct V4 {
    float x, y, z, w;
};

/// p through the row-major matrix m (clip = m * (p, 1)), then the jitter taken out: the picture's centre moved back by the
/// projection's offset (vk_temporal.cpp's Camera::jitter, in clip space)
inline V4 project(const float m[16], const float p[3], const float jitter[2]) {
    V4 c;
    c.x = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
    c.y = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
    c.z = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
    c.w = m[12] * p[0] + m[13] * p[1] + m[14] * p[2] + m[15];
    c.x -= jitter[0] * c.w, c.y -= jitter[1] * c.w;
    return c;
}

/// A line's ends cut at the near plane (w = kNear), in clip space where a line stays a line. False: all of it is behind
inline bool clip_near(V4& a, V4& b) {
    if (a.w < kNear && b.w < kNear) return false;
    const auto cut = [](V4& p, const V4& q) {
        const float t = (kNear - p.w) / (q.w - p.w);
        p = {p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.z + (q.z - p.z) * t, kNear};
    };
    if (a.w < kNear) cut(a, b);
    else if (b.w < kNear) cut(b, a);
    return true;
}

/// The six corners of a quad, two triangles: (0,0) (1,0) (1,1), (0,0) (1,1) (0,1)
inline void corner(int k, float& qx, float& qy) {
    static const float c[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
    qx = c[k % 6][0], qy = c[k % 6][1];
}

/// A line's vertex k: from a (qx 0) or b (qx 1), half its width to one side (qy 0) or the other, and half its width past
/// its end (square ends). width: px at 1080 lines; px_scale: the picture's lines / 1080; w, h: the picture in px. The
/// position stays at its end's w, so the line is as wide on the screen near as far. Degenerate (w 1, off the screen) when
/// all of it is behind the camera
inline V4 line_vertex(V4 a, V4 b, int k, float width, float px_scale, float w, float h, float* dist) {
    if (!clip_near(a, b)) return *dist = 0, V4{2, 2, 0, 1};
    float qx, qy;
    corner(k, qx, qy);
    const float ax = a.x / a.w, ay = a.y / a.w, bx = b.x / b.w, by = b.y / b.w;
    float dx = (bx - ax) * w * 0.5f, dy = (by - ay) * h * 0.5f;   // (in px)
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len > 1e-4f) dx /= len, dy /= len;
    else dx = 1, dy = 0;
    const float half = width * px_scale * 0.5f;
    const float side = qy < 0.5f ? -1.0f : 1.0f, along = qx < 0.5f ? -1.0f : 1.0f;
    const float ox = (-dy * side + dx * along) * half, oy = (dx * side + dy * along) * half;   // (px)
    const V4 c = qx < 0.5f ? a : b;
    *dist = c.w;
    return {c.x + ox / (w * 0.5f) * c.w, c.y + oy / (h * 0.5f) * c.w, 0.0f, c.w};
}

/// A billboard's vertex k: its point's clip position c with its corner (local units x0..x1, y0..y1, y up) offset in the
/// camera's plane. In metres (pixels false): scale metres a unit, through the projection's own scale (p00, p11), so it
/// shrinks with distance; in pixels: scale px (at 1080 lines) a unit, on the screen. Degenerate when its point is behind
inline V4 quad_vertex(V4 c, const float rect[4], int k, float scale, bool pixels, float p00, float p11, float px_scale,
                      float w, float h, float* dist, float uv_out[2], const float uv[4]) {
    float qx, qy;
    corner(k, qx, qy);
    uv_out[0] = uv[0] + (uv[2] - uv[0]) * qx, uv_out[1] = uv[1] + (uv[3] - uv[1]) * qy;
    if (c.w < kNear) return *dist = 0, V4{2, 2, 0, 1};
    // (qy 0 is the quad's top: its uv's v0, its rect's y1)
    const float lx = rect[0] + (rect[2] - rect[0]) * qx, ly = rect[3] + (rect[1] - rect[3]) * qy;
    float ox, oy;
    if (pixels) ox = lx * scale * px_scale / (w * 0.5f) * c.w, oy = ly * scale * px_scale / (h * 0.5f) * c.w;
    else ox = lx * scale * p00, oy = ly * scale * p11;
    *dist = c.w;
    return {c.x + ox, c.y + oy, 0.0f, c.w};
}

/// What a quad's alpha is scaled by at a view distance: 1 to `far - fade`, 0 from `far`, linear between
inline float distance_fade(float dist, float far_m, float fade) {
    if (!(dist < far_m)) return 0.0f;
    if (fade <= 0.0f) return 1.0f;
    const float t = (far_m - dist) / fade;
    return t >= 1.0f ? 1.0f : t;
}

/// sRGB to linear (the picture is linear colour: docs/modding/gfx.md's template)
inline float srgb_linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// ---- the fragment stage: the scene's depth ----

/// How much nearer than the fragment the scene must be to hide it (metres): lines lying on the ground, a billboard standing
/// on it, and a 24-bit depth far away
inline float bias(float dist) { return 0.05f + 0.004f * dist; }
/// The scene at the fragment's pixel (its view distance, from the depth there through world_depth.h's model: +inf for the
/// far plane) is in front of the fragment (its own view distance)
inline bool behind_scene(float scene, float dist) { return scene < dist - bias(dist); }
/// The fragment's alpha by its mode, where the scene is in front of it or not
inline float occluded_alpha(int mode, bool behind) {
    if (!behind || mode == MKWVK_WORLD_OCCLUDE_NONE) return 1.0f;
    return mode == MKWVK_WORLD_OCCLUDE_FADE ? kFadeAlpha : 0.0f;
}
/// The scene's depth texel under a picture pixel: the scene fills the picture (the upscale stretches it whole)
inline void scene_texel(float px, float py, float pic_w, float pic_h, float scene_w, float scene_h, int* tx, int* ty) {
    const int x = (int)std::floor(px / pic_w * scene_w), y = (int)std::floor(py / pic_h * scene_h);
    *tx = x < 0 ? 0 : x >= (int)scene_w ? (int)scene_w - 1 : x;
    *ty = y < 0 ? 0 : y >= (int)scene_h ? (int)scene_h - 1 : y;
}

// ---- text: a baked font (stb_truetype's, vk_world_layer.cpp) laid out as quads ----

/// One letter of the baked font: its box in the atlas (px), where it sits from the pen (px, y down from the baseline) and
/// how far the pen moves
struct Glyph {
    float x0, y0, x1, y1;     // in the atlas
    float xoff, yoff, advance;
};
constexpr int kFirstChar = 32, kChars = 224;   // (32 to 255: ASCII and Latin-1)

/// The code points of a UTF-8 text (anything malformed one U+FFFD, as a `?` is drawn for it)
inline void code_points(const char* s, size_t n, std::vector<uint32_t>& out) {
    out.clear();
    const auto* p = (const unsigned char*)s;
    for (size_t i = 0; i < n;) {
        const unsigned c = p[i];
        int len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!len || i + len > n) {
            out.push_back(0xFFFD), i++;
            continue;
        }
        uint32_t cp = len == 1 ? c : len == 2 ? c & 0x1F : len == 3 ? c & 0x0F : c & 0x07;
        bool ok = true;
        for (int k = 1; k < len; k++) {
            if ((p[i + k] & 0xC0) != 0x80) ok = false;
            cp = cp << 6 | (p[i + k] & 0x3F);
        }
        out.push_back(ok ? cp : 0xFFFD);
        i += ok ? len : 1;
    }
}

/// A text's letters as quads in local units of the font's px (y up from the point, which is the middle of the text's
/// bottom edge: the text centred above it), with their atlas uv; and its box (x0 y0 x1 y1) for a background. line_h: the
/// font's line height in px, ascent its ascent (px above the baseline). Letters past the font's range are `?`
struct LetterQuad {
    float rect[4], uv[4];
};
inline void layout_text(const char* s, size_t n, const Glyph* glyphs, float atlas_w, float atlas_h, float line_h, float ascent,
                        std::vector<LetterQuad>& out, float box[4]) {
    out.clear();
    std::vector<uint32_t> cps;
    code_points(s, n, cps);
    float pen = 0;
    for (uint32_t cp : cps) {
        const uint32_t c = cp >= (uint32_t)kFirstChar && cp < (uint32_t)(kFirstChar + kChars) && !(cp >= 127 && cp < 160)
                               ? cp
                               : (uint32_t)'?';
        const Glyph& g = glyphs[c - kFirstChar];
        if (g.x1 > g.x0 && g.y1 > g.y0) {
            LetterQuad q;
            // (y up: the baseline at line_h - ascent above the bottom edge)
            const float base = line_h - ascent;
            q.rect[0] = pen + g.xoff, q.rect[2] = pen + g.xoff + (g.x1 - g.x0);
            q.rect[3] = base - g.yoff, q.rect[1] = base - g.yoff - (g.y1 - g.y0);
            q.uv[0] = g.x0 / atlas_w, q.uv[1] = g.y0 / atlas_h, q.uv[2] = g.x1 / atlas_w, q.uv[3] = g.y1 / atlas_h;
            out.push_back(q);
        }
        pen += g.advance;
    }
    const float half = pen * 0.5f;
    for (LetterQuad& q : out) q.rect[0] -= half, q.rect[2] -= half;
    box[0] = -half, box[1] = 0, box[2] = half, box[3] = line_h;
}

/// The host's list as quads (the shaders' array), grouped by texture: each group's first quad and count, in out_groups as
/// (texture, first, count); texture 0 none, 1 the font, 2 + i the list's image i. An image's quad is as wide as its shape
/// (w / h of its height); a text's letters and its background are quads of the same point. glyphs NULL: no font (texts
/// are left out). At most MKWVK_WORLD_ITEMS quads
struct Group {
    uint32_t texture, first, count;
};
inline void build(const MkwVkWorldList& l, const Glyph* glyphs, float atlas_w, float atlas_h, float line_h, float ascent,
                  std::vector<Quad>& out, std::vector<Group>& groups) {
    out.clear(), groups.clear();
    const uint32_t ntex = 2 + l.nimages;
    std::vector<std::vector<Quad>> by(ntex);
    std::vector<LetterQuad> letters;
    size_t total = 0;
    const auto push = [&](uint32_t tex, const Quad& q) {
        if (total >= (size_t)MKWVK_WORLD_ITEMS) return;
        by[tex].push_back(q), total++;
    };
    for (uint32_t i = 0; i < l.nitems; i++) {
        const MkwVkWorldItem& it = l.items[i];
        Quad q;
        std::memset(&q, 0, sizeof q);
        q.d[0] = it.far_m, q.d[1] = it.fade_m;
        q.e[0] = it.color;
        const uint32_t occ = (uint32_t)(it.occlude <= MKWVK_WORLD_OCCLUDE_NONE ? it.occlude : 0) << kOccludeShift;
        std::memcpy(q.a, it.a, sizeof it.a);
        if (it.kind == MKWVK_WORLD_LINE) {
            q.a[3] = it.size;
            std::memcpy(q.b, it.b, sizeof it.b);
            q.e[1] = kFlagLine | occ;
            push(0, q);
            continue;
        }
        const uint32_t px = it.pixels ? (uint32_t)kPixels : 0u;
        if (it.kind == MKWVK_WORLD_QUAD) {
            float aspect = 1;
            uint32_t tex = 0;
            if (it.image && it.image <= l.nimages) {
                const MkwVkUiImage& im = l.images[it.image - 1];
                if (im.state != MKWVK_UI_IMAGE_READY || !im.w || !im.h) continue;
                aspect = (float)im.w / (float)im.h, tex = 1 + it.image;
            }
            // (a unit is the height: scale = size, corners -aspect/2..aspect/2 by 0..1)
            q.a[3] = it.size;
            q.b[0] = -aspect * 0.5f, q.b[1] = 0, q.b[2] = aspect * 0.5f, q.b[3] = 1;
            q.uv[0] = 0, q.uv[1] = 0, q.uv[2] = 1, q.uv[3] = 1;
            q.e[1] = kFlagQuad | occ | px | (tex ? kTexImage : kTexNone);
            push(tex, q);
            continue;
        }
        if (it.kind != MKWVK_WORLD_TEXT_ITEM || !glyphs || !line_h || it.text + (uint64_t)it.text_len > l.ntext) continue;
        float box[4];
        layout_text(l.text + it.text, it.text_len, glyphs, atlas_w, atlas_h, line_h, ascent, letters, box);
        const float scale = it.size / line_h;   // (size is the line's height: a unit is one of the font's px)
        q.a[3] = scale;
        if (it.background) {   // (a margin of a quarter of the line around it, behind the letters: drawn first)
            Quad bg = q;
            const float m = line_h * 0.25f;
            bg.b[0] = box[0] - m, bg.b[1] = box[1] - m * 0.5f, bg.b[2] = box[2] + m, bg.b[3] = box[3] + m * 0.5f;
            bg.e[0] = it.background;
            bg.e[1] = kFlagQuad | occ | px | kTexNone;
            push(0, bg);
        }
        for (const LetterQuad& lq : letters) {
            Quad g = q;
            std::memcpy(g.b, lq.rect, sizeof g.b);
            std::memcpy(g.uv, lq.uv, sizeof g.uv);
            g.e[1] = kFlagQuad | occ | px | kTexMask;
            push(1, g);
        }
    }
    for (uint32_t t = 0; t < ntex; t++) {
        if (by[t].empty()) continue;
        groups.push_back({t, (uint32_t)out.size(), (uint32_t)by[t].size()});
        out.insert(out.end(), by[t].begin(), by[t].end());
    }
}

}  // namespace world_layer
