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
//   2. each batch in order: a shape as a rounded rect (ImGui's one radius, the largest of its corners, on the corners that have
//      one) and its border, a shadow as a few rounded rects growing and fading (no Gaussian), a glyph as its page's part, an
//      image (rounded), a mesh's triangles with their own colours; each cut to its clip's scissor (its rounded part not:
//      ImGui has no rounded clip). Colours are made ImGui's (sRGB, straight alpha), so the HDR and sRGB paths are ImGui's own.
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

/// The corners a rounded rect gets from per-corner radii (top-left, top-right, bottom-right, bottom-left): ImGui's one
/// rounding (the largest) and the corners that have any
float rounding(const float r[4], ImDrawFlags* flags) {
    const float most = std::max(std::max(r[0], r[1]), std::max(r[2], r[3]));
    ImDrawFlags f = 0;
    if (r[0] > 0) f |= ImDrawFlags_RoundCornersTopLeft;
    if (r[1] > 0) f |= ImDrawFlags_RoundCornersTopRight;
    if (r[2] > 0) f |= ImDrawFlags_RoundCornersBottomRight;
    if (r[3] > 0) f |= ImDrawFlags_RoundCornersBottomLeft;
    *flags = f ? f : ImDrawFlags_RoundCornersNone;
    return most;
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

void draw_quad(ImDrawList* dl, const MkwUi2Quad& q, ImTextureData* tex) {
    const ImVec2 a(q.rect[0], q.rect[1]), b(q.rect[2], q.rect[3]);
    ImDrawFlags fl = 0;
    const float r = rounding(q.radii, &fl);
    switch (q.kind) {
    case MKW_UI2_QUAD_SHADOW: {   // (a few rounded rects growing by the blur and fading out: ImGui has no Gaussian)
        const float sigma = std::max(q.blur, 0.0f);
        constexpr int kSteps = 4;
        for (int i = kSteps; i >= 1; i--) {
            const float g = sigma * 2.0f * (float)i / kSteps;
            dl->AddRectFilled(ImVec2(a.x - g, a.y - g), ImVec2(b.x + g, b.y + g), col_of(q.color, 1.0f / kSteps), r + g, fl);
        }
        break;
    }
    case MKW_UI2_QUAD_MASK:
        if (tex) dl->AddImage(tex->GetTexRef(), a, b, ImVec2(q.uv[0], q.uv[1]), ImVec2(q.uv[2], q.uv[3]), col_of(q.color));
        break;
    case MKW_UI2_QUAD_IMAGE:
        if (tex) dl->AddImageRounded(tex->GetTexRef(), a, b, ImVec2(q.uv[0], q.uv[1]), ImVec2(q.uv[2], q.uv[3]), col_of(q.color), r, fl);
        break;
    default: {   // (a shape: its fill, then its border inside its edge)
        const ImU32 fill = col_of(q.color);
        if (fill) dl->AddRectFilled(a, b, fill, r, fl);
        const ImU32 edge = col_of(q.border_color);
        if (q.border_width > 0 && edge) {
            const float h = q.border_width * 0.5f;
            dl->AddRect(ImVec2(a.x + h, a.y + h), ImVec2(b.x - h, b.y - h), edge, std::max(r - h, 0.0f), q.border_width, fl);
        }
        break;
    }
    }
}

/// A mesh's triangles, each with its own colours, on ImGui's white texel
void draw_mesh(ImDrawList* dl, const MkwUi2Frame& f, const MkwUi2Batch& b) {
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    for (uint32_t i = 0; i + 2 < b.count; i += 3) {
        const uint32_t at = b.first + i;
        if (at + 2 >= f.nindices) break;
        dl->PrimReserve(3, 3);
        const ImDrawIdx base = (ImDrawIdx)dl->_VtxCurrentIdx;
        for (int k = 0; k < 3; k++) {
            const uint32_t vi = f.indices[at + k];
            const MkwUi2Vertex v = vi < f.nvertices ? f.vertices[vi] : MkwUi2Vertex{};
            dl->PrimWriteVtx(ImVec2(v.pos[0], v.pos[1]), uv, col_of(v.color));
        }
        dl->PrimWriteIdx(base), dl->PrimWriteIdx((ImDrawIdx)(base + 1)), dl->PrimWriteIdx((ImDrawIdx)(base + 2));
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
            draw_quad(dl, q, tex);
        }
        if (clip != UINT32_MAX) dl->PopClipRect();
    }
}

}  // namespace mkwvk
