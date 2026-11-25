// (longshot) UI2's drawer (vk_ui2.h; the contract docs/dev/reference/ui2-draw-list.md, the frame's layout gpu/vk/ui2_draw.h).
// A spike behind LONGSHOT_UI2: the game side's UI thread (game/crates/ui) lays out and paints the mods' longshot/ui/next trees
// into a draw list each present; the renderer only uploads what changed and draws it.
//
// Each present, ui2_tick (menu_tick, after modui_tick) gathers the input the way modui_tick does for the old mods' windows (the
// mouse through MkwVkHost.pointer, read once a present for both: modui_pointer_read; the controller's D-pad, confirm and back
// as the menu answers them, with its repeat; the keys from the window's queue, and typed text while a field is typed into,
// both only while the last frame said a UI2 window has the focus and no old window has it), hands it over
// (MkwVkHost.ui2_present) and keeps the frame it gets back, the host's until the next call. ui2_draw (menu_record, inside the
// overlays' ImGui frame, over the game and under the old mods' UI and the Insert menu) then draws it through ImGui's draw list,
// as the old mods' UI is drawn: no pipeline of its own (the renderer's own drawer of the contract, an SDF pass, comes with the
// renderer's swap):
//   1. the pages the frame drops, and its images, are given back (ui::user_texture_release: destroyed once no present in
//      flight samples them); a fresh page gets a kept texture (Alpha8 for coverage, RGBA32 for colour glyphs), its dirty rect
//      copied in and uploaded as only that rect; a fresh image a texture of its own. An idle frame uploads nothing;
//   2. each batch in order, as convex polygons with ImGui's anti-aliased fringe: a shape as its rounded rect (each corner its
//      own radius) filled inside its border's inner edge, the border a band between the two edges (each side its own width),
//      a shadow as a few rounded rects growing and fading (no Gaussian), a glyph as its page's part, an image (rounded), a
//      mesh's triangles with their own colours. Each is cut to its clip's scissor, and to the clip's rounded rect by
//      tessellation when it reaches one of its corners (the polygon cut by Sutherland-Hodgman, its uv and colours carried
//      along). Colours are made ImGui's (sRGB, straight alpha), so the HDR and sRGB paths are ImGui's own.
// Not done in the spike: the headless shots (menu_record_image), the Colour vision mod's correction (it applies, as ImGui's
// vertex colours do), the IME's composition and its window's place (the host gives neither).
#include "vk_ui2.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"   // (ImGui::ShadeVertsLinearUV: a polygon textured as AddImageRounded is)
#include "ui2_draw.h"
#include "vk_game_font.h"   // (the game's own menu font, for the UI's fallbacks)
#include "vk_imgui.h"       // (user_texture, user_texture_kept: the pages' and images' textures)
#include "vk_menu.h"        // (opts.menu_theme, menu_is_open)
#include "vk_menu_hit.h"    // (to_image: the pointer in the window image's pixels)
#include "vk_menu_keys.h"   // (the buttons that confirm and go back)
#include "vk_modui.h"       // (the old mods' UI: its focus, and the pointer it read this present)

namespace mkwvk {
namespace {

/// The switch, read once
bool switched_on() {
    static const bool on = env_on("LONGSHOT_UI2");
    return on;
}
bool usable() { return switched_on() && host && host->version >= 64 && host->ui2_present; }

// ---- the frame of this present, and what the UI asked ----

const MkwUi2Frame* frame = nullptr;   // (the host's until the next ui2_present: never kept past it)
std::atomic<uint32_t> asked{0};        // (MKW_UI2_OUT_* of the last frame taken)

// ---- the input's state across presents ----

uint32_t held_buttons = 0, pad_held = 0;
int64_t last_tick = 0;
bool pad_last = false;   // (the last input was the controller's: its glyphs)
bool text_on = false;    // (take_text is given HOS_TEXT_ON: the window's text input is on)
int theme_told = -1;
bool fonts_told = false;
int64_t rep_since[4], rep_next[4];   // (the D-pad held: repeated after 0.35 s, 12 a second, as the menu's)
bool told_offscreen = false, told_version = false, told_room = false;

// ---- the textures: a page's or an image's, by its id ----

std::unordered_map<uint32_t, ImTextureData*> pages, images;
uint64_t serial_taken = 0;   // (the last frame's lists whose textures were taken: a `same` frame changes none)

void let_go(std::unordered_map<uint32_t, ImTextureData*>& in, uint32_t id) {
    const auto it = in.find(id);
    if (it == in.end()) return;
    ui::user_texture_release(it->second);
    in.erase(it);
}

/// What the frame changed of the textures taken: drops, fresh pages and images, each page's dirty rect. Inside the ImGui
/// frame (the textures are ImGui's, uploaded by vk_imgui.cpp's record)
void take_textures(const MkwUi2Frame& f) {
    for (uint32_t i = 0; i < f.ndropped_pages; i++) let_go(pages, f.dropped_pages[i]);
    for (uint32_t i = 0; i < f.ndropped_images; i++) let_go(images, f.dropped_images[i]);
    for (uint32_t i = 0; i < f.npages; i++) {
        const MkwUi2Page& p = f.pages[i];
        if (p.fresh) {
            let_go(pages, p.id);
            ImTextureData* t = ui::user_texture_kept((int)p.width, (int)p.height,
                                                     p.format == MKW_UI2_FORMAT_RGBA8 ? ImTextureFormat_RGBA32 : ImTextureFormat_Alpha8);
            if (!t) {
                if (!told_room) told_room = true, logf("vk: UI2: no room for another texture (%d at most): some glyphs not drawn", ui::kUserTextures);
                continue;
            }
            pages[p.id] = t;
        }
        const auto it = pages.find(p.id);
        if (it == pages.end() || !p.dirty[2] || !p.dirty[3] || !p.pixels) continue;
        ui::user_texture_update(it->second, (int)p.dirty[0], (int)p.dirty[1], (int)p.dirty[2], (int)p.dirty[3], p.pixels);
    }
    for (uint32_t i = 0; i < f.nimages; i++) {
        const MkwUi2Image& im = f.images[i];
        if (!im.fresh || !im.rgba) continue;
        let_go(images, im.id);
        if (ImTextureData* t = ui::user_texture((int)im.width, (int)im.height, im.rgba)) images[im.id] = t;
    }
}

ImTextureData* texture_of(uint32_t code) {
    if (!code) return nullptr;
    auto& in = code & MKW_UI2_PAGE_BIT ? pages : images;
    const auto it = in.find(code & ~MKW_UI2_PAGE_BIT);
    return it == in.end() ? nullptr : it->second;
}

// ---- drawing through ImGui ----

/// A linear premultiplied colour as ImGui's (sRGB-encoded, straight alpha), times k
ImU32 col_of(const float c[4], float k = 1.0f) {
    const float a = std::clamp(c[3] * k, 0.0f, 1.0f);
    if (a <= 0.0f) return 0;
    auto enc = [&](float v) {
        const float s = std::clamp(v / c[3], 0.0f, 1.0f);
        const float e = s <= 0.0031308f ? s * 12.92f : 1.055f * std::pow(s, 1.0f / 2.4f) - 0.055f;
        return (int)(e * 255.0f + 0.5f);
    };
    return IM_COL32(enc(c[0]), enc(c[1]), enc(c[2]), (int)(a * 255.0f + 0.5f));
}

/// The clip `i` of the frame pushed as a scissor (0: the whole window), over what the caller had
void push_clip(ImDrawList* dl, const MkwUi2Frame& f, uint32_t i) {
    if (i == 0 || i >= f.nclips) {
        dl->PushClipRectFullScreen();
        return;
    }
    const MkwUi2Clip& c = f.clips[i];
    dl->PushClipRect(ImVec2(c.rect[0], c.rect[1]), ImVec2(c.rect[2], c.rect[3]), false);
}

// ---- the geometry: rounded rects as convex polygons, cut to a clip's rounded rect by Sutherland-Hodgman ----

/// A point of a polygon, with what is interpolated along it: its texture's place and its colour (linear, premultiplied)
struct Pt {
    float x, y, u, v;
    float c[4];
};
using Poly = std::vector<Pt>;

Pt lerp(const Pt& a, const Pt& b, float t) {
    Pt p{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t, {}};
    for (int k = 0; k < 4; k++) p.c[k] = a.c[k] + (b.c[k] - a.c[k]) * t;
    return p;
}

/// Segments a quarter circle of radius r takes for an error under a third of a pixel
int arc_segments(float r) {
    if (r <= 0.5f) return r > 0 ? 1 : 0;
    const float step = 2.0f * std::acos(std::max(1.0f - 0.33f / r, -1.0f));
    return std::clamp((int)std::ceil(1.5707964f / std::max(step, 1e-3f)), 2, 32);
}

/// The rounded rect r (left, top, right, bottom) with radii (top-left, top-right, bottom-right, bottom-left), each held
/// to half the shorter side, as a convex polygon clockwise from its top-left corner's top; `segments` a corner (0: each
/// its own), so two rects of the same segments have points that pair up (a border's outer and inner edges)
void round_rect(const float r[4], const float radii[4], int segments, Poly& out) {
    out.clear();
    const float half = std::max(std::min(r[2] - r[0], r[3] - r[1]) * 0.5f, 0.0f);
    const float cx[4] = {r[0], r[2], r[2], r[0]}, cy[4] = {r[1], r[1], r[3], r[3]};
    const float sx[4] = {1, -1, -1, 1}, sy[4] = {1, 1, -1, -1};   // (towards the inside, from each corner)
    const float start[4] = {3.1415927f, 4.712389f, 0.0f, 1.5707964f};
    for (int k = 0; k < 4; k++) {
        const float rad = std::clamp(radii[k], 0.0f, half);
        const int n = segments > 0 ? segments : arc_segments(rad);
        const float ox = cx[k] + sx[k] * rad, oy = cy[k] + sy[k] * rad;
        for (int i = 0; i <= n; i++) {
            const float a = start[k] + 1.5707964f * (n ? (float)i / (float)n : 0.0f);
            out.push_back(Pt{ox + std::cos(a) * rad, oy + std::sin(a) * rad, 0, 0, {}});
            if (!n) break;
        }
    }
}

/// poly cut to the convex polygon `by` (clockwise, y down): Sutherland-Hodgman, an edge of `by` at a time
void clip_poly(Poly& poly, const Poly& by) {
    Poly in;
    for (size_t e = 0; e < by.size() && poly.size() >= 3; e++) {
        const Pt& a = by[e];
        const Pt& b = by[(e + 1) % by.size()];
        const float ex = b.x - a.x, ey = b.y - a.y;
        if (ex * ex + ey * ey < 1e-8f) continue;
        auto side = [&](const Pt& p) { return ex * (p.y - a.y) - ey * (p.x - a.x); };   // (>= 0: inside, clockwise)
        in.swap(poly);
        poly.clear();
        for (size_t i = 0; i < in.size(); i++) {
            const Pt& p = in[i];
            const Pt& q = in[(i + 1) % in.size()];
            const float dp = side(p), dq = side(q);
            if (dp >= 0) poly.push_back(p);
            if ((dp >= 0) != (dq >= 0)) poly.push_back(lerp(p, q, dp / (dp - dq)));
        }
    }
    if (poly.size() < 3) poly.clear();
}

/// What a quad or a mesh is cut to beyond its scissor: the clip's rounded rect, when it has radii and `box` reaches one
/// of its corners (else null: the scissor alone is exact)
const Poly* rounded_clip(const MkwUi2Frame& f, uint32_t i, const float box[4]) {
    static Poly shape;
    static uint32_t made_for = UINT32_MAX;
    static uint64_t made_serial = 0;
    if (i == 0 || i >= f.nclips) return nullptr;
    const MkwUi2Clip& c = f.clips[i];
    if (!(c.radii[0] > 0 || c.radii[1] > 0 || c.radii[2] > 0 || c.radii[3] > 0)) return nullptr;
    const float* r = c.round;
    const bool in_tl = box[0] >= r[0] + c.radii[0] || box[1] >= r[1] + c.radii[0];
    const bool in_tr = box[2] <= r[2] - c.radii[1] || box[1] >= r[1] + c.radii[1];
    const bool in_br = box[2] <= r[2] - c.radii[2] || box[3] <= r[3] - c.radii[2];
    const bool in_bl = box[0] >= r[0] + c.radii[3] || box[3] <= r[3] - c.radii[3];
    if (in_tl && in_tr && in_br && in_bl) return nullptr;
    if (made_for != i || made_serial != f.serial) round_rect(r, c.radii, 0, shape), made_for = i, made_serial = f.serial;
    return &shape;
}

ImVec2 iv(const Pt& p) { return ImVec2(p.x, p.y); }

/// A convex polygon in one colour, its edges anti-aliased by ImGui's fringe
void fill_poly(ImDrawList* dl, const Poly& poly, ImU32 col) {
    if (poly.size() < 3 || !col) return;
    static std::vector<ImVec2> pts;
    pts.clear();
    for (const Pt& p : poly) pts.push_back(iv(p));
    dl->AddConvexPolyFilled(pts.data(), (int)pts.size(), col);
}

/// A convex polygon of the texture over `box` (its uv), in col, its edges anti-aliased (AddImageRounded's way)
void image_poly(ImDrawList* dl, const Poly& poly, ImTextureData* tex, const float box[4], const float uv[4], ImU32 col) {
    if (poly.size() < 3 || !col) return;
    dl->PushTexture(tex->GetTexRef());
    const int first = dl->VtxBuffer.Size;
    fill_poly(dl, poly, col);
    ImGui::ShadeVertsLinearUV(dl, first, dl->VtxBuffer.Size, ImVec2(box[0], box[1]), ImVec2(box[2], box[3]), ImVec2(uv[0], uv[1]),
                              ImVec2(uv[2], uv[3]), true);
    dl->PopTexture();
}

/// Triangles as they are, each vertex its own colour, on ImGui's white texel (no fringe: a mesh brings its own)
void fan(ImDrawList* dl, const Poly& poly) {
    if (poly.size() < 3) return;
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    const int n = (int)poly.size();
    dl->PrimReserve((n - 2) * 3, n);
    const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
    for (const Pt& p : poly) dl->PrimWriteVtx(iv(p), white, col_of(p.c));
    for (int i = 1; i + 1 < n; i++) dl->PrimWriteIdx(base), dl->PrimWriteIdx((ImDrawIdx)(base + i)), dl->PrimWriteIdx((ImDrawIdx)(base + i + 1));
}

/// A border's band between two rounded rects whose points pair up (outer clockwise, inner inside it): with no rounded
/// clip, a strip with a pixel's fringe each side; cut to one, each piece of it cut alone, unfringed
void ring(ImDrawList* dl, const Poly& outer, const Poly& inner, const float c[4], const Poly* cut) {
    const size_t n = outer.size();
    if (n < 3 || inner.size() != n) return;
    if (cut) {
        Poly piece;
        for (size_t i = 0; i < n; i++) {
            const size_t j = (i + 1) % n;
            piece = {outer[i], outer[j], inner[j], inner[i]};
            for (Pt& p : piece) std::copy(c, c + 4, p.c);
            clip_poly(piece, *cut);
            fan(dl, piece);
        }
        return;
    }
    // (each point's outward normal, its two edges' averaged: ImGui's own fringe's way)
    auto normals = [](const Poly& p, std::vector<ImVec2>& out) {
        const size_t m = p.size();
        out.assign(m, ImVec2(0, 0));
        auto apart = [](const Pt& u, const Pt& w) { return std::fabs(u.x - w.x) + std::fabs(u.y - w.y) > 1e-4f; };
        for (size_t i = 0; i < m; i++) {
            const Pt& b = p[i];
            size_t ia = (i + m - 1) % m, id = (i + 1) % m;   // (the nearest points apart from it: a square corner's repeats)
            for (size_t k = 0; k < m && !apart(p[ia], b); k++) ia = (ia + m - 1) % m;
            for (size_t k = 0; k < m && !apart(p[id], b); k++) id = (id + 1) % m;
            const Pt& a = p[ia];
            const Pt& d = p[id];
            auto edge = [](const Pt& from, const Pt& to) {
                const float x = to.y - from.y, y = from.x - to.x;   // (outward, for a clockwise polygon, y down)
                const float l = std::sqrt(x * x + y * y);
                return l > 1e-6f ? ImVec2(x / l, y / l) : ImVec2(0, 0);
            };
            const ImVec2 e0 = edge(a, b), e1 = edge(b, d);
            ImVec2 m2((e0.x + e1.x) * 0.5f, (e0.y + e1.y) * 0.5f);
            const float l2 = m2.x * m2.x + m2.y * m2.y;
            if (l2 > 1e-6f) m2.x /= std::max(l2, 0.25f), m2.y /= std::max(l2, 0.25f);   // (held at sharp corners)
            out[i] = m2;
        }
    };
    static std::vector<ImVec2> no, ni;
    normals(outer, no);
    normals(inner, ni);
    const ImU32 col = col_of(c), clear = col & ~IM_COL32_A_MASK;
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    dl->PrimReserve((int)n * 18, (int)n * 4);
    const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
    for (size_t i = 0; i < n; i++) {   // (four a point: outer's fringe, outer's solid, inner's solid, inner's fringe)
        const Pt& o = outer[i];
        const Pt& in = inner[i];
        dl->PrimWriteVtx(ImVec2(o.x + no[i].x * 0.5f, o.y + no[i].y * 0.5f), white, clear);
        dl->PrimWriteVtx(ImVec2(o.x - no[i].x * 0.5f, o.y - no[i].y * 0.5f), white, col);
        dl->PrimWriteVtx(ImVec2(in.x + ni[i].x * 0.5f, in.y + ni[i].y * 0.5f), white, col);
        dl->PrimWriteVtx(ImVec2(in.x - ni[i].x * 0.5f, in.y - ni[i].y * 0.5f), white, clear);
    }
    for (size_t i = 0; i < n; i++) {
        const ImDrawIdx a = (ImDrawIdx)(base + i * 4), b = (ImDrawIdx)(base + ((i + 1) % n) * 4);
        for (int k = 0; k < 3; k++) {   // (the three strips between this point's four and the next's)
            dl->PrimWriteIdx((ImDrawIdx)(a + k)), dl->PrimWriteIdx((ImDrawIdx)(b + k)), dl->PrimWriteIdx((ImDrawIdx)(b + k + 1));
            dl->PrimWriteIdx((ImDrawIdx)(a + k)), dl->PrimWriteIdx((ImDrawIdx)(b + k + 1)), dl->PrimWriteIdx((ImDrawIdx)(a + k + 1));
        }
    }
}

/// A rect as a polygon (a glyph's, an image's box), its corners' radii or none
void box_poly(const float r[4], const float radii[4], Poly& out) {
    static const float none[4] = {0, 0, 0, 0};
    round_rect(r, radii ? radii : none, 0, out);
}

void draw_quad(ImDrawList* dl, const MkwUi2Frame& f, const MkwUi2Quad& q, ImTextureData* tex) {
    static Poly poly, inner;
    const Poly* cut = rounded_clip(f, q.clip, q.rect);
    switch (q.kind) {
    case MKW_UI2_QUAD_SHADOW: {   // (a few rounded rects growing by the blur and fading out: ImGui has no Gaussian)
        const float sigma = std::max(q.blur, 0.0f);
        constexpr int kSteps = 4;
        const ImU32 col = col_of(q.color, 1.0f / kSteps);
        for (int i = kSteps; i >= 1; i--) {
            const float g = sigma * 2.0f * (float)i / kSteps;
            const float r[4] = {q.rect[0] - g, q.rect[1] - g, q.rect[2] + g, q.rect[3] + g};
            const float radii[4] = {q.radii[0] + g, q.radii[1] + g, q.radii[2] + g, q.radii[3] + g};
            round_rect(r, radii, 0, poly);
            if (const Poly* c = rounded_clip(f, q.clip, r)) clip_poly(poly, *c);
            fill_poly(dl, poly, col);
        }
        break;
    }
    case MKW_UI2_QUAD_MASK:
        if (!tex) break;
        if (!cut) {   // (the common case: a glyph's texels, whole pixels, no edge)
            dl->AddImage(tex->GetTexRef(), ImVec2(q.rect[0], q.rect[1]), ImVec2(q.rect[2], q.rect[3]), ImVec2(q.uv[0], q.uv[1]),
                         ImVec2(q.uv[2], q.uv[3]), col_of(q.color));
            break;
        }
        box_poly(q.rect, nullptr, poly);
        clip_poly(poly, *cut);
        image_poly(dl, poly, tex, q.rect, q.uv, col_of(q.color));
        break;
    case MKW_UI2_QUAD_IMAGE:
        if (!tex) break;
        box_poly(q.rect, q.radii, poly);
        if (cut) clip_poly(poly, *cut);
        image_poly(dl, poly, tex, q.rect, q.uv, col_of(q.color));
        break;
    default: {   // (a shape: its fill inside its border's inner edge, then the border's band, each side its own width)
        const bool bordered = (q.border[0] > 0 || q.border[1] > 0 || q.border[2] > 0 || q.border[3] > 0) && q.border_color[3] > 0;
        if (!bordered) {
            round_rect(q.rect, q.radii, 0, poly);
            if (cut) clip_poly(poly, *cut);
            fill_poly(dl, poly, col_of(q.color));
            break;
        }
        const float in_r[4] = {q.rect[0] + q.border[0], q.rect[1] + q.border[1], q.rect[2] - q.border[2], q.rect[3] - q.border[3]};
        const float in_radii[4] = {std::max(q.radii[0] - std::max(q.border[0], q.border[1]), 0.0f),
                                   std::max(q.radii[1] - std::max(q.border[2], q.border[1]), 0.0f),
                                   std::max(q.radii[2] - std::max(q.border[2], q.border[3]), 0.0f),
                                   std::max(q.radii[3] - std::max(q.border[0], q.border[3]), 0.0f)};
        // (both edges with the same points a corner, so they pair up: the outer corner's count)
        const float most = std::max(std::max(q.radii[0], q.radii[1]), std::max(q.radii[2], q.radii[3]));
        const int seg = std::max(arc_segments(std::min(most, std::max(std::min(q.rect[2] - q.rect[0], q.rect[3] - q.rect[1]) * 0.5f, 0.0f))), 1);
        round_rect(in_r, in_radii, seg, inner);
        if (in_r[2] > in_r[0] && in_r[3] > in_r[1] && q.color[3] > 0) {
            poly = inner;
            if (cut) clip_poly(poly, *cut);
            fill_poly(dl, poly, col_of(q.color));
        }
        round_rect(q.rect, q.radii, seg, poly);
        if (in_r[2] <= in_r[0] || in_r[3] <= in_r[1]) {   // (all border: the box filled in its colour)
            if (cut) clip_poly(poly, *cut);
            fill_poly(dl, poly, col_of(q.border_color));
            break;
        }
        ring(dl, poly, inner, q.border_color, cut);
        break;
    }
    }
}

/// A mesh's triangles, each with its own colours, on ImGui's white texel; each cut to the clip's rounded rect when it
/// reaches a corner of it
void draw_mesh(ImDrawList* dl, const MkwUi2Frame& f, const MkwUi2Batch& b) {
    static Poly tri;
    for (uint32_t i = 0; i + 2 < b.count; i += 3) {
        const uint32_t at = b.first + i;
        if (at + 2 >= f.nindices) break;
        tri.clear();
        float box[4] = {1e30f, 1e30f, -1e30f, -1e30f};
        for (int k = 0; k < 3; k++) {
            const uint32_t vi = f.indices[at + k];
            const MkwUi2Vertex v = vi < f.nvertices ? f.vertices[vi] : MkwUi2Vertex{};
            Pt p{v.pos[0], v.pos[1], 0, 0, {v.color[0], v.color[1], v.color[2], v.color[3]}};
            tri.push_back(p);
            box[0] = std::min(box[0], p.x), box[1] = std::min(box[1], p.y), box[2] = std::max(box[2], p.x), box[3] = std::max(box[3], p.y);
        }
        if (const Poly* cut = rounded_clip(f, b.clip, box)) clip_poly(tri, *cut);
        fan(dl, tri);
    }
}

/// The game's own menu font from the player's files, handed to the UI's fallbacks once (Libertinus is the game side's own)
void tell_fonts() {
    if (fonts_told || !host->ui2_font) return;
    fonts_told = true;
    const char* off = getenv("RX_VK_UI_GAME_FONT");   // (0: Libertinus whatever the game's files have, as the menu)
    if ((off && *off == '0') || !host->romfs_read) return;
    game_font::Reader reader;
    const bool open = reader.open([](const std::string& rel, std::vector<unsigned char>& out) {
        size_t n = 0;
        uint8_t* b = host->romfs_read(rel.c_str(), &n, 256u << 20);
        if (!b) return false;
        out.assign(b, b + n);
        host->romfs_free(b);
        return !out.empty();
    });
    int given = 0;
    for (const char* name : {"ClarimoUDPE-Regular", "ClarimoUDPE-DemiBold", "CetraDisplayPro-Medium"}) {
        const std::vector<unsigned char> bytes = open ? reader.read(name) : std::vector<unsigned char>{};
        if (!bytes.empty()) host->ui2_font(bytes.data(), bytes.size()), given++;   // (copied: in memory only, never written)
    }
    logf("vk: UI2: %d of the game's menu fonts given to the UI%s", given, given ? "" : " (its files have none: Libertinus alone)");
}

void utf8_put(std::string& out, uint32_t c) {
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 0x3F));
    else if (c < 0x10000) out += (char)(0xE0 | c >> 12), out += (char)(0x80 | (c >> 6 & 0x3F)), out += (char)(0x80 | (c & 0x3F));
    else out += (char)(0xF0 | c >> 18), out += (char)(0x80 | (c >> 12 & 0x3F)), out += (char)(0x80 | (c >> 6 & 0x3F)), out += (char)(0x80 | (c & 0x3F));
}

}  // namespace

bool ui2_captures_input() {
    const uint32_t a = asked.load(std::memory_order_relaxed);
    return (a & MKW_UI2_OUT_FOCUS) && !(a & MKW_UI2_OUT_PASS_INPUT);
}
bool ui2_window_focused() { return ui2_captures_input(); }
bool ui2_owns_text() { return (asked.load(std::memory_order_relaxed) & MKW_UI2_OUT_TEXT) != 0; }

void ui2_tick() {
    if (!usable()) return;
    if (dev.offscreen) {   // (headless: the shots are drawn by menu_record_image, which draws no UI2)
        if (!told_offscreen) told_offscreen = true, logf("vk: UI2: not drawn without a window (the headless shots have none)");
        return;
    }
    tell_fonts();
    if (theme_told != opts.menu_theme && host->ui2_theme) host->ui2_theme(opts.menu_theme), theme_told = opts.menu_theme;
    const uint32_t last = asked.load(std::memory_order_relaxed);
    MkwUi2Input in{};
    in.version = MKW_UI2_VERSION;
    const int64_t now = prof_now();
    in.dt = last_tick ? (float)std::min((now - last_tick) / 1e9, 0.25) : 1.0f / 60.0f;
    last_tick = now;
    std::vector<uint16_t> keys;
    std::string typed;
    const auto glyphs = [] {
        if (!pad_last) return 0u;
        switch (host->prompt_face ? host->prompt_face() : -1) {
        case HOS_PROMPT_XBOX: return 1u;
        case HOS_PROMPT_PS4: case HOS_PROMPT_PS5: return 2u;
        case HOS_PROMPT_SWITCH: return 3u;
        case HOS_PROMPT_STEAMDECK: return 4u;
        default: return 0u;
        }
    };
    if (menu_is_open()) {   // (the menu has every input: the UI hears that alone, and gives up its field's keyboard)
        in.flags = MKW_UI2_IN_MENU_OPEN;
        if (text_on && host->take_text) {
            uint32_t drop[64];
            host->take_text(HOS_TEXT_OFF, drop, 64), text_on = false;
        }
        held_buttons = 0;
    } else {
        // the mouse: what modui_tick read of it this present, or read here when it did not (one read a present clears its
        // presses: both UIs see the same ones)
        MkwVkPointer ptr{};
        int got = modui_pointer_read(&ptr);
        if (got < 0) got = host->pointer && host->pointer(&ptr) ? 1 : 0;
        if (got > 0) {
            int mx = 0, my = 0;
            menu_hit::to_image(ptr.x, ptr.y, ptr.width, ptr.height, (int)dev.swap_extent.width, (int)dev.swap_extent.height, &mx, &my);
            in.flags |= MKW_UI2_IN_POINTER_IN;
            in.pointer[0] = (float)mx, in.pointer[1] = (float)my;
            in.buttons = ptr.held & 7u;   // (HOS_MOUSE_* are MKW_UI2_BUTTON_*)
            in.pressed = ptr.pressed & 7u;
            in.wheel[1] = (float)ptr.wheel;
            if (in.pressed || ptr.wheel) pad_last = false;
        }
        in.released = held_buttons & ~in.buttons;
        held_buttons = in.buttons;
        if (modui_own_focus()) in.flags |= MKW_UI2_IN_OLD_FOCUS;   // (an old window has the input: it keeps it)
        // (the keyboard's state as the system has it, only while a window of the game's is in front, as modui_tick)
        HWND fg = GetForegroundWindow();
        DWORD fg_pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &fg_pid);
        const bool front = fg && fg_pid == GetCurrentProcessId();
        if (front && (GetAsyncKeyState(VK_SHIFT) & 0x8000)) in.flags |= MKW_UI2_IN_SHIFT;
        if (front && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) in.flags |= MKW_UI2_IN_CTRL;
        const bool ours = (last & MKW_UI2_OUT_FOCUS) && !(in.flags & MKW_UI2_IN_OLD_FOCUS);
        const bool pass = ours && (last & MKW_UI2_OUT_PASS_INPUT) && !(last & MKW_UI2_OUT_TEXT);
        const uint32_t raw = host->pad_raw ? host->pad_raw() : 0, press = raw & ~pad_held;
        pad_held = raw;
        if (ours && !pass) {
            // the controller: its D-pad (held: repeated as the menu's), the buttons A and B are bound to, the shoulders
            int confirm = menu_keys::kSouth, back = menu_keys::kEast;
            if (host->binding) menu_keys::confirm_back(host->binding(HOS_BIND_PAD, HOS_SW_A, 0), host->binding(HOS_BIND_PAD, HOS_SW_B, 0), &confirm, &back);
            const int pads[4] = {HOS_PAD_UP, HOS_PAD_DOWN, HOS_PAD_LEFT, HOS_PAD_RIGHT};
            const uint32_t dirs[4] = {MKW_UI2_NAV_UP, MKW_UI2_NAV_DOWN, MKW_UI2_NAV_LEFT, MKW_UI2_NAV_RIGHT};
            for (int i = 0; i < 4; i++) {
                if (press >> pads[i] & 1) in.nav |= dirs[i];
                if (!(raw >> pads[i] & 1)) { rep_since[i] = 0; continue; }
                if (!rep_since[i]) { rep_since[i] = now, rep_next[i] = now + 350000000LL; continue; }
                if (now >= rep_next[i]) in.nav |= dirs[i], rep_next[i] = now + 83000000LL;
            }
            if (press >> confirm & 1) in.nav |= MKW_UI2_NAV_CONFIRM;
            if (press >> back & 1) in.nav |= MKW_UI2_NAV_BACK;
            if (press >> HOS_PAD_LSHOULDER & 1) in.nav |= MKW_UI2_NAV_TAB_PREV;
            if (press >> HOS_PAD_RSHOULDER & 1) in.nav |= MKW_UI2_NAV_TAB_NEXT;
            if (press) pad_last = true;
            if (last & MKW_UI2_OUT_TEXT) {
                // a field is typed into: its characters and editing keys from the window's text input (Ctrl+V pastes)
                uint32_t got_text[64];
                const int n = host->take_text ? host->take_text(HOS_TEXT_ON, got_text, 64) : 0;
                text_on = true;
                for (int i = 0; i < n; i++) {
                    const uint32_t c = got_text[i];
                    if (c & HOS_TEXT_KEY) keys.push_back((uint16_t)(c & 0xFFFF));
                    else if (c >= 0x20 && c != 0x7F && !(c >= 0x80 && c < 0xA0) && c <= 0x10FFFF && !(c >= 0xD800 && c < 0xE000))
                        utf8_put(typed, c);
                }
                if (n) pad_last = false;
            } else if (host->take_key_press) {
                // the keys: taken from the window's queue, so neither the menu nor the game sees them (but F1 and Insert,
                // the menu's own, and the modifiers, read above)
                for (int vk = 0x08; vk <= 0xFE; vk++) {
                    if (vk == 0x70 || vk == 0x2D || (vk >= 0x10 && vk <= 0x12) || (vk >= 0xA0 && vk <= 0xA5)) continue;
                    if (!host->take_key_press(vk)) continue;
                    keys.push_back((uint16_t)vk);
                    pad_last = false;
                    switch (vk) {
                    case VK_UP: in.nav |= MKW_UI2_NAV_UP; break;
                    case VK_DOWN: in.nav |= MKW_UI2_NAV_DOWN; break;
                    case VK_LEFT: in.nav |= MKW_UI2_NAV_LEFT; break;
                    case VK_RIGHT: in.nav |= MKW_UI2_NAV_RIGHT; break;
                    case VK_RETURN: in.nav |= MKW_UI2_NAV_CONFIRM; break;
                    case VK_ESCAPE: in.nav |= MKW_UI2_NAV_BACK; break;
                    case VK_PRIOR: in.nav |= MKW_UI2_NAV_TAB_PREV; break;
                    case VK_NEXT: in.nav |= MKW_UI2_NAV_TAB_NEXT; break;
                    case VK_DELETE: in.nav |= MKW_UI2_NAV_RESET; break;
                    default: break;
                    }
                }
            }
        }
        if (text_on && !(ours && (last & MKW_UI2_OUT_TEXT)) && host->take_text) {   // (the field ended: no input method open)
            uint32_t drop[64];
            host->take_text(HOS_TEXT_OFF, drop, 64), text_on = false;
        }
        if (pad_last) in.flags |= MKW_UI2_IN_PAD;
    }
    in.glyphs = glyphs();
    in.keys = keys.data(), in.nkeys = (uint32_t)keys.size();
    in.text = (const uint8_t*)typed.data(), in.ntext = (uint32_t)typed.size();
    MkwUi2Output out{};
    frame = host->ui2_present(&in, dev.swap_extent.width, dev.swap_extent.height, &out);
    if (frame && frame->version != MKW_UI2_VERSION) {
        if (!told_version) told_version = true, logf("vk: UI2: the game side's frames are version %u, this renderer's %u: not drawn", frame->version, MKW_UI2_VERSION);
        frame = nullptr;
    }
    asked.store(out.flags, std::memory_order_relaxed);
}

bool ui2_shown() {
    const MkwUi2Frame* f = usable() ? frame : nullptr;
    return f && (f->nbatches > 0 || f->ndropped_pages > 0 || f->ndropped_images > 0 || !f->same);
}

// doc: docs/dev/reference/ui2-draw-list.md#a-renderers-checklist (only what changed is uploaded; the lists again when same)
void ui2_draw(ImDrawList* dl) {
    if (!usable() || dev.offscreen || !dl) return;
    const MkwUi2Frame* f = frame;
    if (!f) return;
    if (!f->same || f->serial != serial_taken) take_textures(*f);   // (a `same` frame says nothing new of them)
    serial_taken = f->serial;
    for (uint32_t i = 0; i < f->nbatches; i++) {
        const MkwUi2Batch& b = f->batches[i];
        if (b.kind == MKW_UI2_BATCH_MESH) {
            push_clip(dl, *f, b.clip);
            draw_mesh(dl, *f, b);
            dl->PopClipRect();
            continue;
        }
        ImTextureData* tex = texture_of(b.texture);
        uint32_t clip = UINT32_MAX;
        for (uint32_t k = 0; k < b.count && b.first + k < f->nquads; k++) {
            const MkwUi2Quad& q = f->quads[b.first + k];
            if (q.clip != clip) {
                if (clip != UINT32_MAX) dl->PopClipRect();
                clip = q.clip;
                push_clip(dl, *f, clip);
            }
            draw_quad(dl, *f, q, tex);
        }
        if (clip != UINT32_MAX) dl->PopClipRect();
    }
}

}  // namespace mkwvk
