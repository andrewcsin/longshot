// (longshot) Script mods' UI in the renderer: what it does is vk_modui.h; the channel docs/modding/ui-channel.md; the rules it keeps
// docs/dev/reference/architecture.md, Mod UI in the renderer.
//
// Each present, modui_tick takes the host's newest snapshot (MkwVkHost.ui_snapshot: a pointer, the host's until the next call)
// and, while a window has the focus and the menu is closed, its input: the keys (taken from the window's queue before the menu
// reads it), the controller (its D-pad and the buttons A and B are bound to, as the menu answers them: vk_menu_keys.h), the
// mouse (released by the window while a mod window has the focus, as the menu has it released: the menu tells the window for
// both, vk_menu.cpp) and typed text. A window has the focus only when its mod asked (mount's focus: true) or the player
// clicked it; a click outside every window gives the input back to the game, the window staying open. A click on a window
// while none has the focus reaches the renderer because the window's thread knows where the windows are (WM_APP + 13,
// MKWVK_UI_RECT_MSG: post_rects). Closing a window (its close box, Esc, the controller's back) hides it here at once; the
// host marks it closed when the event reaches it, and the mod hears `close` after, as a notice it cannot refuse. modui_draw
// then lays the surfaces out (modui_layout.h) in the 1920x1080 virtual space scaled to the window, ultrawide-aware, and
// draws them with the menu's own look (vk_ui.h). The input acts on what was last drawn (the controls' places, as the menu's
// mouse does: vk_menu_hit.h). What the player does is posted back (MkwVkHost.ui_post) for the mod's next frame; the renderer
// never changes a mod's value itself, except a text field's text while it is typed into.
//
// A mod never gets ImGui, a Vulkan handle, a font atlas or a pixel: it gets events.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "vk_modui.h"
#include "vk_internal.h"
#include "vk_imgui.h"       // (ui::fonts)
#include "vk_ui.h"          // (the menu's look)
#include "vk_menu.h"        // (opts.hud_layout, menu_is_open)
#include "vk_menu_keys.h"   // (the buttons that confirm and go back)
#include "vk_menu_hit.h"    // (to_image: the pointer in the window image's pixels)
#include "modui_layout.h"
#include "modui_icons.h"
#include "vk_world_depth.h"   // (World roots tested against the scene's depth)
#include "vk_world_layer.h"   // (World roots drawn in the scene: occlude "depth")
#include "world_depth.h"
#include "vk_ui2.h"   // (UI2's windows: their focus counts as a mod window's, ui2_captures_input)

namespace mkwvk {
HWND app_window();   // (vk_main.cpp: the windows' places for its thread, WM_APP + 13)

namespace {
using modui::Rect;

// ---- the snapshot of this present ----

const MkwVkUiSnapshot* snap = nullptr;   // (the host's until the next ui_snapshot call: never kept past it)
uint64_t snap_serial = 0;   // (the snapshot's layout adopted: MkwVkUiSnapshot.layout, 1 or more; 0 none)
std::unordered_map<uint64_t, int> by_key;   // (a node's key: its mod's serial and its id; to its index in snap)

// ---- the mods' images: a texture each, made at its first drawing, given back when no snapshot names it ----

std::unordered_map<uint32_t, ImTextureData*> textures;   // (by the image's id: one upload a file, whatever shows it)
std::unordered_map<uint32_t, int> image_at;              // (this snapshot's: an image's id to its index in snap->images)

/// The texture of a ready image, made the first time (inside an ImGui frame: drawing): null while it loads, when it failed,
/// or when ImGui has no room for more (drawn as its place, as one loading)
ImTextureData* texture_of(const MkwVkUiImage& im) {
    if (im.state != MKWVK_UI_IMAGE_READY || !im.rgba || !im.w || !im.h) return nullptr;
    if (const auto it = textures.find(im.id); it != textures.end()) return it->second;
    ImTextureData* t = ui::user_texture((int)im.w, (int)im.h, im.rgba);   // (the pixels copied: never kept past this call)
    if (t) textures[im.id] = t;
    return t;
}
/// The textures of the images this snapshot no longer names (all of them with none) given back
void textures_keep(const MkwVkUiSnapshot* s) {
    for (auto it = textures.begin(); it != textures.end();)
        if (!s || !image_at.count(it->first)) ui::user_texture_release(it->second), it = textures.erase(it);
        else ++it;
}

uint64_t key_of(int node) { return (uint64_t)snap->mods[snap->nodes[node].mod].serial << 32 | snap->nodes[node].id; }
int node_of(uint64_t key) {
    const auto it = by_key.find(key);
    return it == by_key.end() ? -1 : it->second;
}
std::string window_key(const MkwVkUiSurface& s) { return std::to_string(snap->mods[s.mod].serial) + "/" + (s.key ? s.key : ""); }
/// A surface drawn as a window: a window, or an open debug page (snapshot version 10: fullscreen, with the focus, its key
/// MKWVK_UI_DEBUG_KEY); a closed debug page (root -1) is only listed
bool is_window(const MkwVkUiSurface& s) {
    return s.kind == MKWVK_UI_SURFACE_WINDOW || (s.kind == MKWVK_UI_SURFACE_DEBUG && s.root >= 0);
}
std::string debug_back;   // (the debug page opened from the Mods tab, its window key: its close opens the menu on its page)
std::string debug_mods;   // (the mods with a debug page, their ids one a line: modui_debug_mods)

// ---- the renderer's own state, by node key (it outlives a snapshot) ----

std::unordered_map<uint64_t, float> scroll_px;   // (a Scroll's or a List's offset, virtual px; a window's body by its root)
std::unordered_map<uint64_t, int> reveal_seen;   // (a Scroll's selected child, the last one scrolled into view)
std::unordered_map<uint64_t, float> follow_most; // (a follow="end" one's most, the last time it was laid out: at its end
                                                 // then, it is kept at its end: modui::follow_offset)
std::unordered_map<uint64_t, int> tab_sel;       // (a Tabs' tab when the mod does not say)
std::unordered_map<uint64_t, std::pair<float, float>> layout_sent;   // (the size last posted to an onLayout node)
std::vector<std::string> window_order;           // (back to front)
std::unordered_map<std::string, uint64_t> window_opened;   // (each window's opening last seen: a new one comes to the front)
std::unordered_map<std::string, int> cascade_slot;         // (each window's place among the cascade's, from its first opening)
/// A window's place and size as the player left them (dragged by its title bar, resized by its grip): the renderer's until
/// the mod gives another (its x, y, width or height props changed from the ones last seen), as a text field's text is while
/// it is typed into; the mod hears where it was dropped (onMove) and its new size (onResize) and can keep them
struct WinPlace {
    bool moved = false, sized = false;
    float x = 0, y = 0, w = 0, body_h = 0;                  // (virtual px: its frame's top-left; its width and body's height)
    uint8_t mod_placed = 0;
    float mod_x = 0, mod_y = 0, mod_w = -1, mod_h = -1;     // (the props last seen; -1 none)
};
std::unordered_map<std::string, WinPlace> win_place;
struct Drag {
    std::string wk;   // ("" none)
    int part = 0;     // (modui::kTitle: moving it; modui::kResize: resizing it)
    float gx = 0, gy = 0;   // (the pointer from its frame's top-left, or from its bottom-right corner, virtual px)
    bool changed = false;
};
Drag drag;
/// A Canvas of the focused window that hears the pointer (onPointer): where it is drawn (pixels), and what of it shows
struct CanvasHit {
    uint64_t key;
    Rect r, hit;
};
std::vector<CanvasHit> canvases;
uint64_t hover_canvas = 0;       // (the Canvas the pointer is over: 0 none)
float hover_x = 0, hover_y = 0;  // (where on it, its own virtual px)
bool hover_pending = false;      // (a move not sent yet: the cap's)
int64_t hover_sent = 0;
constexpr int64_t kPointerEvery = 33000000;   // (ns: a Canvas's pointer moves at most 30 a second)
std::unordered_set<std::string> closing;         // (closed by the player: hidden until the host's snapshot hides it)
std::string focus_win;                           // (the window with the focus: "" none)
uint64_t focus_node = 0;                         // (the focused control's key; 0: choose one at the next drawing)
int focus_item = -1;                             // (a List's item, a Tabs' tab; -1: the node itself)
std::string focus_fkey;                          // (its focusKey: found again after the tree changed)
std::atomic<bool> captures{false}, text_owned{false};
// ((longshot) UI2: the pointer as modui_tick read it this present, for ui2_tick after it (one read clears its presses): -1
// not read, 0 read and not over the window, 1 read)
int pointer_read = -1;
MkwVkPointer pointer_seen{};
bool editing = false, listening = false;
uint64_t edit_key = 0;
std::string edit_text, edit_was;
size_t caret = 0;
bool edit_by_pad = false;                        // (the controller's confirm opened the field: no keyboard may be there, so
                                                 // the window's prompts say what types into it)
const char* settings_typed = nullptr;            // (the settings page's focused TextInput as the menu's field types it, its
size_t settings_caret = 0;                       // caret: modui_settings_typing; nullptr none)
std::vector<int> win_keys;                       // (the keys the focused window's mod binds: each closes it, menu_mod_keys)
std::string win_keys_for = "?";                  // (the window they were read for; "?" none: read again)
int64_t edit_keys_until = 0;                     // (the Enter or Esc that ended an edit: its queued press can come a frame
                                                 // later, and would open the field again or close the window. As the menu)

// ---- what was drawn: the input acts on it ----

struct Focusable {
    uint64_t key;
    int item;
    int type;
    Rect r;           // (pixels)
    float t0, t1;     // (a Slider's track, pixels)
    bool auto_focus;
    std::string fkey;
    Rect hit;         // (what of r shows: its clip; the mouse finds it there only, never where a Scroll hides it)
    bool keys = true; // (the arrow keys reach it: not a settings page's tab title, which the tab keys and the mouse choose)
};
std::vector<Focusable> focusables;   // (the focused window's, in reading order)
struct Scrollable {
    uint64_t key;
    Rect r;           // (pixels)
    float most;       // (the furthest it scrolls, virtual px: what it holds past its view)
};
std::vector<Scrollable> scrollables;   // (the focused window's: the wheel's)
struct DrawnWindow {
    std::string wk;
    modui::WindowFrame px;   // (its frame, title bar, close box and body as drawn, pixels)
    modui::WindowFrame vf;   // (the same, virtual px)
};
std::vector<DrawnWindow> drawn;        // (every window drawn, back to front: the mouse's clicks find them there)
float drawn_ox = 0, drawn_oy = 0;      // (where the virtual space's (0, 0) was, pixels, as last drawn)
float drawn_w = 0, drawn_h = 0;        // (the picture they were drawn on, pixels)
std::vector<int64_t> rects_told;       // (the windows' places last told to the window's thread: post_rects)
bool settings_focused = false;         // (the focusables are the settings page's, drawn focused: modui_settings_input)
int settings_root = -1;                // (the settings page drawn focused last: its root's node index)
bool settings_tabs_away = false;       // (the next settings page's first Tabs has its strip on the menu's banner)
int settings_bar = -1, settings_bar_tab = 0;   // (that Tabs as the page drawn focused last laid it out: its node, its tab)
float drawn_scale = 1;                 // (pixels per virtual px, as last drawn)

// ---- World roots behind the scene (vk_world_depth.h: the scene's depth at each root's point, a frame or more late) ----

struct Occlusion {
    float share = 1.0f;     // (of its point's taps the scene does not hide, as the last copy read said)
    float factor = 0.0f;    // (what its alpha is scaled by as drawn: easing towards its mode's target, world_depth::ease; a
                            // root starts at 0 and fades in, so one behind a wall never flashes before its first copy is read)
    bool known = false;     // (a copy has been read for it)
    bool occluded = false;  // (as last told to the host: MKWVK_UI_EVENT_OCCLUDED)
    uint64_t since = 0;     // (the present it was first tested at)
    uint64_t seen = 0;      // (the present it was last tested at)
};
std::unordered_map<uint64_t, Occlusion> occlusion;   // (a World root's key)
uint64_t occlusion_present = 0;
// (a root with no copy read for this many presents is drawn as if shown: the frame has no gameplay upscale the test can find,
// or the GPU is that far behind)
constexpr uint64_t kOcclusionUnknown = 12;
/// The share of a root's point to draw by: the copy's, or before the first, none while one may still come
float occlusion_share(const Occlusion& o) {
    return o.known ? o.share : occlusion_present - o.since > kOcclusionUnknown ? 1.0f : 0.0f;
}

// ---- World roots drawn in the scene (occlude "depth": vk_world_layer.h world_labels_*). Each present their labels are drawn
// into the world layer's atlas, a cell each kept while its size fits (world_layer::Atlas), and published with where each
// stands; the world layer draws them in the scene. A root with no cell (the atlas full, or no world layer here) is drawn over
// the picture as "hide" instead. Nothing of it before the first such root ----

struct SceneLabel {
    world_layer::Atlas::Cell cell;
    uint64_t seen = 0;   // (the present it was last drawn at: occlusion_present)
};
world_layer::Atlas scene_atlas;                         // (its cells)
std::unordered_map<uint64_t, SceneLabel> scene_labels;   // (a World root's key)
std::vector<world_layer::Label> scene_out;               // (this present's, published at its end; its room kept)
ImDrawList* scene_list = nullptr;   // (the labels' draw list, drawn into the atlas: made at the first, kept)
uint64_t scene_gen = 0;             // (the atlas's generation the cells are of)
uint64_t scene_gen_drawn = 0;       // (the generation the overlays have drawn into once: its layout is not UNDEFINED now)
uint64_t scene_gen_queued = 0;      // (the generation the last frame asked to draw into: vk_imgui.h offscreen_drawn says)
uint64_t scene_last = 0;            // (the present a root in the scene was last wanted at; 0 none since the atlas was let go)
constexpr uint64_t kSceneKeep = 600;   // (presents with none before the atlas is let go)
/// A root of occlude "depth" drawn in the scene at the last present (so not tested at its point now)
bool in_scene(uint64_t key) {
    const auto it = scene_labels.find(key);
    return it != scene_labels.end() && it->second.seen + 1 >= occlusion_present;
}
/// No root in the scene this present: nothing published; after kSceneKeep presents, the atlas and every cell let go
void scene_none() {
    world_labels_publish(nullptr, 0, 0);   // (one relaxed load when none was)
    if (!scene_last || occlusion_present - scene_last < kSceneKeep) return;
    world_labels_release();
    scene_labels.clear(), scene_atlas.clear();
    scene_gen = scene_gen_drawn = scene_gen_queued = scene_last = 0;
}

// ---- events ----

void post(uint64_t key, int kind, int value_kind = MKWVK_UI_VALUE_NONE, double a = 0, double b = 0, const std::string* text = nullptr) {
    if (!host || host->version < 52 || !host->ui_post) return;
    MkwVkUiEvent e{};
    e.mod = (uint32_t)(key >> 32), e.node = (uint32_t)key;
    e.kind = (uint8_t)kind, e.value_kind = (uint8_t)value_kind;
    e.a = a, e.b = b;
    if (text) e.text = text->data(), e.text_len = (uint32_t)text->size();
    host->ui_post(&e);
}

/// (11) The thumbnails the game side asks of the picture (longshot/capture), each handed to the present's copy once, by its
/// id (ids only grow); the copy's answer posted as MKWVK_UI_EVENT_CAPTURED with its pixels, or without them when it could
/// not be made (vk_replay.cpp thumb_ask)
uint32_t thumb_sent = 0;
void thumb_done(uint32_t id, const uint8_t* rgba, uint32_t w, uint32_t h) {
    if (!host || host->version < 52 || !host->ui_post) return;
    MkwVkUiEvent e{};
    e.node = id, e.kind = MKWVK_UI_EVENT_CAPTURED;
    if (rgba) e.value_kind = MKWVK_UI_VALUE_PIXELS, e.a = w, e.b = h, e.text = (const char*)rgba, e.text_len = w * h * 4;
    host->ui_post(&e);
}
void thumbs_tick() {
    for (uint32_t i = 0; i < snap->ncaptures && snap->captures; i++) {
        const MkwVkUiCapture& c = snap->captures[i];
        if (c.id <= thumb_sent) continue;
        thumb_sent = c.id;
        if (!thumb_ask(c.id, c.x, c.y, c.cw, c.ch, std::min(c.w, kThumbSide), std::min(c.h, kThumbSide), thumb_done))
            thumb_done(c.id, nullptr, 0, 0);
    }
}

/// Once a present (modui_tick): the World roots drawn that ask for the depth test handed to the recording (world_depth_publish:
/// none, and nothing is copied), the newest copy the GPU has done read into their shares, and the host told each root that
/// went behind the scene or came out (MKWVK_UI_EVENT_OCCLUDED, for its "mods: world:" line). Without a snapshot: none
void occlusion_tick() {
    occlusion_present++;
    static std::vector<WorldAnchor> anchors;
    anchors.clear();
    bool scene = false;   // (a root of occlude "depth" is shown)
    if (snap)
        for (uint32_t i = 0; i < snap->nsurfaces; i++) {
            const MkwVkUiSurface& sf = snap->surfaces[i];
            if (sf.kind != MKWVK_UI_SURFACE_WORLD || !sf.visible || sf.occlude == MKWVK_UI_OCCLUDE_NONE) continue;
            const uint64_t k = key_of(sf.root);
            const bool depth = sf.occlude == MKWVK_UI_OCCLUDE_DEPTH;
            scene |= depth;
            if (depth && in_scene(k)) continue;   // (drawn in the scene: each pixel tested there, not its point here)
            anchors.push_back(WorldAnchor{k, sf.fx, sf.fy, sf.depth, depth ? (uint8_t)MKWVK_UI_OCCLUDE_HIDE : sf.occlude});
            Occlusion& o = occlusion[k];
            if (!o.seen) o.since = occlusion_present;
            o.seen = occlusion_present;
        }
    world_depth_publish(anchors);
    if (!scene) scene_none();
    if (occlusion.empty()) return;
    static std::vector<std::pair<uint64_t, float>> got;
    if (world_depth_collect(got))
        for (const auto& [k, share] : got)
            if (const auto it = occlusion.find(k); it != occlusion.end()) it->second.share = share, it->second.known = true;
    for (auto it = occlusion.begin(); it != occlusion.end();) {
        Occlusion& o = it->second;
        if (o.seen != occlusion_present) {   // (not tested now: hidden by the host, unmounted, its occlude "none")
            if (o.occluded && snap) post(it->first, MKWVK_UI_EVENT_OCCLUDED, MKWVK_UI_VALUE_BOOL, 0);
            it = occlusion.erase(it);
            continue;
        }
        const bool now = o.known && world_depth::occluded(o.share);
        if (now != o.occluded) o.occluded = now, post(it->first, MKWVK_UI_EVENT_OCCLUDED, MKWVK_UI_VALUE_BOOL, now ? 1 : 0);
        ++it;
    }
}
bool wants(uint64_t key, uint32_t want) {
    const int n = node_of(key);
    return n >= 0 && (snap->nodes[n].events & want);
}

void set_focus(uint64_t key, int item, const std::string& fkey) {
    if (key == focus_node && item == focus_item) return;
    if (focus_node && wants(focus_node, MKWVK_UI_WANT_BLUR)) post(focus_node, MKWVK_UI_EVENT_BLUR);
    focus_node = key, focus_item = item, focus_fkey = fkey;
    if (key && wants(key, MKWVK_UI_WANT_FOCUS)) post(key, MKWVK_UI_EVENT_FOCUS);
}

// ---- the snapshot taken ----

void adopt() {
    by_key.clear();
    for (uint32_t i = 0; i < snap->nnodes; i++) by_key[key_of((int)i)] = (int)i;
    image_at.clear();
    for (uint32_t i = 0; i < snap->nimages; i++) image_at[snap->images[i].id] = (int)i;
    textures_keep(snap);
    // the windows: a new opening brings one to the front, with the focus only when its mod asked (mount's focus: true)
    std::vector<std::string> present;
    for (uint32_t i = 0; i < snap->nsurfaces; i++) {
        const MkwVkUiSurface& s = snap->surfaces[i];
        if (!is_window(s)) continue;
        const std::string wk = window_key(s);
        present.push_back(wk);
        auto it = window_opened.find(wk);
        if (it == window_opened.end() || it->second != s.opened) {
            window_opened[wk] = s.opened;
            closing.erase(wk);
            window_order.erase(std::remove(window_order.begin(), window_order.end(), wk), window_order.end());
            window_order.push_back(wk);
            if (!cascade_slot.count(wk)) {   // (the first free place of the cascade's, kept while it is mounted)
                int slot = 0;
                for (bool used = true; used && slot < modui::kCascadeSlots;) {
                    used = false;
                    for (const auto& c : cascade_slot) used = used || c.second == slot;
                    if (used) slot++;
                }
                cascade_slot[wk] = slot < modui::kCascadeSlots ? slot : (int)(cascade_slot.size() % modui::kCascadeSlots);
            }
            if (s.focus) {
                if (focus_win != wk) set_focus(0, -1, "");
                focus_win = wk, focus_node = 0;
            }
        }
    }
    auto gone = [&](const std::string& wk) { return std::find(present.begin(), present.end(), wk) == present.end(); };
    window_order.erase(std::remove_if(window_order.begin(), window_order.end(), gone), window_order.end());
    for (auto it = window_opened.begin(); it != window_opened.end();) it = gone(it->first) ? window_opened.erase(it) : std::next(it);
    for (auto it = closing.begin(); it != closing.end();) it = gone(*it) ? closing.erase(it) : std::next(it);
    for (auto it = cascade_slot.begin(); it != cascade_slot.end();) it = gone(it->first) ? cascade_slot.erase(it) : std::next(it);
    for (auto it = win_place.begin(); it != win_place.end();) it = gone(it->first) ? win_place.erase(it) : std::next(it);
    if (!drag.wk.empty() && gone(drag.wk)) drag = Drag{};
    if (hover_canvas && node_of(hover_canvas) < 0) hover_canvas = 0, hover_pending = false;
    // the renderer's state of nodes no longer in the snapshot: let go, so it never grows past the mods' nodes
    for (auto it = scroll_px.begin(); it != scroll_px.end();) it = by_key.count(it->first) ? std::next(it) : scroll_px.erase(it);
    for (auto it = reveal_seen.begin(); it != reveal_seen.end();) it = by_key.count(it->first) ? std::next(it) : reveal_seen.erase(it);
    for (auto it = follow_most.begin(); it != follow_most.end();) it = by_key.count(it->first) ? std::next(it) : follow_most.erase(it);
    for (auto it = tab_sel.begin(); it != tab_sel.end();) it = by_key.count(it->first) ? std::next(it) : tab_sel.erase(it);
    for (auto it = layout_sent.begin(); it != layout_sent.end();) it = by_key.count(it->first) ? std::next(it) : layout_sent.erase(it);
    // the focused control gone: found again by its focusKey at the next drawing, else the first one
    if (focus_node && node_of(focus_node) < 0) focus_node = 0;
    debug_mods.clear();
    for (uint32_t i = 0; i < snap->nsurfaces; i++)
        if (snap->surfaces[i].kind == MKWVK_UI_SURFACE_DEBUG && snap->mods[snap->surfaces[i].mod].id)
            debug_mods += std::string(snap->mods[snap->surfaces[i].mod].id) + "\n";
}

const MkwVkUiSurface* window_surface(const std::string& wk) {
    for (uint32_t i = 0; snap && i < snap->nsurfaces; i++)
        if (is_window(snap->surfaces[i]) && window_key(snap->surfaces[i]) == wk) return &snap->surfaces[i];
    return nullptr;
}


// ---- text: the menu's fonts, mod text never translated ----

struct Lines {
    ImFont* f;
    float px, wrap;
};
/// Each line of t (wrapped at wrap pixels, 0: its own lines only), as vk_ui.h para wraps
template <class Fn>
void each_line(const Lines& L, const char* t, const char* end, Fn fn) {
    const char* p = t;
    for (;;) {
        const char* le = (const char*)memchr(p, '\n', (size_t)(end - p));
        if (!le) le = end;
        if (p == le) fn(p, p);
        while (p < le) {
            const char* cut = L.wrap > 0 ? L.f->CalcWordWrapPosition(L.px, p, le, L.wrap) : le;
            if (cut <= p) {   // (a word wider than the line: a whole UTF-8 letter at least)
                cut = p + 1;
                while (cut < le && ((unsigned char)*cut & 0xC0) == 0x80) cut++;
            }
            fn(p, cut);
            p = cut;
            while (p < le && *p == ' ') p++;
        }
        if (le >= end) break;
        p = le + 1;
    }
}

void measure_text(void* user, const char* t, size_t n, float px, bool bold, float wrap, float* w, float* h) {
    const float s = *(const float*)user;
    const ui::Fonts& F = ui::fonts();
    ImFont* f = bold ? F.strong : F.body;
    *w = 0, *h = 0;
    if (!f || !t) return;
    int lines = 0;
    float most = 0;
    each_line(Lines{f, px * s, wrap * s}, t, t + n, [&](const char* b, const char* e) {
        most = std::max(most, f->CalcTextSizeA(px * s, FLT_MAX, 0, b, e).x);
        lines++;
    });
    *w = most / s;
    *h = lines ? ((float)lines * modui::kLine - 0.3f) * px : 0;
}

ImU32 color_of(const MkwVkUiNode& n, ImU32 fallback) {
    switch (n.color) {
    case MKWVK_UI_COLOR_ACCENT: return ui::kAccent;
    case MKWVK_UI_COLOR_MUTED: return ui::kDim;
    case MKWVK_UI_COLOR_DANGER: return ui::rgba(236, 110, 90);
    case MKWVK_UI_COLOR_INK: return ui::kInkBright;
    case MKWVK_UI_COLOR_RGB: return ui::rgba((int)(n.rgb >> 16 & 255), (int)(n.rgb >> 8 & 255), (int)(n.rgb & 255));
    default: return fallback;
    }
}

// ---- drawing ----

struct Draw {
    ui::Ctx k;            // (the menu's, its unit at this scale: k.s points are 1.5 virtual px)
    modui::Screen scr;
    const modui::Layout* lay;
    bool focused_window;  // (this window has the input: its focused control drawn selected)
    bool collect;         // (its controls recorded for the input)
    bool page = false;    // (a settings page the menu hosts: its Tabs are the menu's tab bar, chosen by the tab keys)
    int bar = -1;         // (the page's Tabs whose strip is on the menu's banner, modui_draw_settings_tab_bar: -1 none)
};

ImVec2 px(const Draw& d, float x, float y) { return ImVec2(d.scr.ox + x * d.scr.scale, d.scr.oy + y * d.scr.scale); }
Rect px_rect(const Draw& d, const Rect& r) {
    const ImVec2 a = px(d, r.x, r.y);
    return Rect{a.x, a.y, r.w * d.scr.scale, r.h * d.scr.scale};
}

/// A line of text cut to w pixels at px: itself when it fits, else its longest start (whole UTF-8 letters, no space at its
/// end) and an ellipsis ("..." when the font has no U+2026)
std::string ellipsized(ImFont* f, float px, const char* b, const char* e, float w) {
    if (f->CalcTextSizeA(px, FLT_MAX, 0, b, e).x <= w + 0.5f) return std::string(b, e);
    const char* dots = f->IsGlyphInFont((ImWchar)0x2026) ? "\xe2\x80\xa6" : "...";
    const float dw = f->CalcTextSizeA(px, FLT_MAX, 0, dots).x;
    const char* cut = b;
    float used = 0;
    for (const char* p = b; p < e;) {   // (the last letter's end that still fits with the dots: each letter's width added)
        const char* q = p + 1;
        while (q < e && ((unsigned char)*q & 0xC0) == 0x80) q++;
        used += f->CalcTextSizeA(px, FLT_MAX, 0, p, q).x;
        if (used + dw > w + 0.5f) break;
        cut = p = q;
    }
    while (cut > b && cut[-1] == ' ') cut--;
    return std::string(b, cut) + dots;
}

/// A Text's lines in r: wrapped to its width, or each on one line cut with an ellipsis (wrap false); align its lines across
/// (MKWVK_UI_ALIGN_START..END; DEFAULT the start)
void text_lines(const Draw& d, ImFont* f, float vpx, Rect r, ImU32 col, const char* t, size_t n, bool wrap, bool outline,
                int align = MKWVK_UI_ALIGN_START) {
    const float p = vpx * d.scr.scale;
    float y = d.scr.oy + r.y * d.scr.scale;
    const float x0 = d.scr.ox + r.x * d.scr.scale, w = r.w * d.scr.scale;
    each_line(Lines{f, p, wrap ? w + 0.5f : 0}, t, t + n, [&](const char* b0, const char* e0) {
        std::string cut;
        const char *b = b0, *e = e0;
        if (!wrap) cut = ellipsized(f, p, b0, e0, w), b = cut.data(), e = cut.data() + cut.size();
        const float lw = align == MKWVK_UI_ALIGN_CENTER || align == MKWVK_UI_ALIGN_END ? f->CalcTextSizeA(p, FLT_MAX, 0, b, e).x : 0;
        const float x = align == MKWVK_UI_ALIGN_CENTER ? x0 + (w - lw) * 0.5f : align == MKWVK_UI_ALIGN_END ? x0 + w - lw : x0;
        if (outline) {
            const float o = std::max(1.0f, d.scr.scale * 1.5f);
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    if (dx || dy) d.k.d->AddText(f, p, ImVec2(x + dx * o, y + dy * o), ui::rgba(0, 0, 0, 200), b, e);
        }
        d.k.d->AddText(f, p, ImVec2(x, y), col, b, e);
        y += p * modui::kLine;
    });
}

/// The menu's row: a name cell (its label) and a value cell beside it; returns the value cell (pixels)
Rect row_cells(const Draw& d, Rect r, const MkwVkUiNode& n, bool sel) {
    const float s = d.k.s;
    if (!n.label || !*n.label) return r;
    const float split = r.x + r.w * 0.55f;
    const ImVec2 a(r.x, r.y), b(split, r.y + r.h);
    d.k.d->AddRectFilled(a, b, sel ? ui::kCellNameSel : ui::kCellName);
    d.k.d->AddRect(a, b, ui::kEdge, 0, std::max(1.0f, s));
    if (sel) d.k.d->AddRectFilled(a, ImVec2(a.x + 4 * s, b.y), ui::kGoldHi);
    ImFont* f = sel ? d.k.f.strong : d.k.f.body;
    const float p = 18 * s;
    d.k.d->PushClipRect(a, b, true);
    d.k.d->AddText(f, p, ImVec2(a.x + 20 * s, ui::mid_top(f, p, (a.y + b.y) * 0.5f)), sel ? ui::kInkBright : ui::kInk, n.label);
    d.k.d->PopClipRect();
    return Rect{split, r.y, r.x + r.w - split, r.h};
}

void value_cell(const Draw& d, Rect v, bool sel, bool disabled) {
    const float s = d.k.s, in = 4 * s;
    const ImVec2 a(v.x, v.y), b(v.x + v.w, v.y + v.h);
    d.k.d->AddRectFilled(a, b, ui::kCellDark);
    d.k.d->AddRect(a, b, ui::kEdge, 0, std::max(1.0f, s));
    if (sel && !disabled) ui::gold(const_cast<ui::Ctx&>(d.k), a + ImVec2(in, in), b - ImVec2(in, in));
}

void cell_text(const Draw& d, Rect v, const char* t, bool sel, bool disabled, bool centre, float pad = 0) {
    const float s = d.k.s, p = 18 * s;
    ImFont* f = sel ? d.k.f.strong : d.k.f.body;
    const ImVec2 a(v.x + 4 * s + pad, v.y), b(v.x + v.w - 4 * s - pad, v.y + v.h);
    d.k.d->PushClipRect(a, b, true);
    const float w = f->CalcTextSizeA(p, FLT_MAX, 0, t).x;
    const float x = centre ? std::max(a.x, (a.x + b.x - w) * 0.5f) : a.x + 8 * s;
    d.k.d->AddText(f, p, ImVec2(x, ui::mid_top(f, p, (a.y + b.y) * 0.5f)), disabled ? ui::kDim : sel ? ui::kGoldInk : ui::kInk, t);
    d.k.d->PopClipRect();
}

/// A control the input can reach, drawn at r (pixels); the mouse finds it in what of r shows: its clip, or shown (a List's
/// row: what of it shows in the List's view, empty while it is scrolled out of it)
void focusable(Draw& d, uint64_t key, int item, const MkwVkUiNode& n, Rect r, float t0 = 0, float t1 = 0,
               const Rect* shown = nullptr) {
    if (!d.collect || (n.flags & MKWVK_UI_FLAG_DISABLED)) return;
    const int index = (int)(&n - snap->nodes);   // (n is the snapshot's: its clip is the layout's)
    const Rect hit = shown ? *shown : modui::intersect(r, px_rect(d, d.lay->out[(size_t)index].clip));
    focusables.push_back(Focusable{key, item, n.type, r, t0, t1, (n.flags & MKWVK_UI_FLAG_AUTOFOCUS) != 0,
                                   n.focus_key ? n.focus_key : "", hit});
}
bool is_focused(const Draw& d, uint64_t key, int item) { return d.focused_window && key == focus_node && item == focus_item; }

std::string number_text(double v, const char* unit) {
    char b[64];
    if (v == std::floor(v) && std::fabs(v) < 1e15) snprintf(b, sizeof b, "%.0f%s", v, unit ? unit : "");
    else snprintf(b, sizeof b, "%.2f%s", v, unit ? unit : "");
    return b;
}

/// An image's picture in the box (pixels), fit as an Image's fit says, tinted (white: as it is); cut to the box
void picture(ImDrawList* dl, ImTextureData* t, const MkwVkUiImage& im, Rect box, int fit, float scale, ImU32 tint) {
    if (box.w <= 0 || box.h <= 0) return;
    const float iw = (float)im.w, ih = (float)im.h;
    ImVec2 a(box.x, box.y), b(box.x + box.w, box.y + box.h), uv0(0, 0), uv1(1, 1);
    if (fit == MKWVK_UI_FIT_CONTAIN || fit == MKWVK_UI_FIT_NONE) {   // (all of it in the box, centred: none at its own size)
        const float k = fit == MKWVK_UI_FIT_NONE ? scale : std::min(box.w / iw, box.h / ih), w = iw * k, h = ih * k;
        a = ImVec2(box.x + (box.w - w) * 0.5f, box.y + (box.h - h) * 0.5f), b = ImVec2(a.x + w, a.y + h);
    } else if (fit == MKWVK_UI_FIT_COVER) {   // (the box all covered, the picture's middle: what passes it cut)
        const float k = std::max(box.w / iw, box.h / ih), cw = box.w / k / iw, ch = box.h / k / ih;
        uv0 = ImVec2((1 - cw) * 0.5f, (1 - ch) * 0.5f), uv1 = ImVec2(uv0.x + cw, uv0.y + ch);
    }   // (fill: stretched to the box)
    dl->PushClipRect(ImVec2(box.x, box.y), ImVec2(box.x + box.w, box.y + box.h), true);
    dl->AddImage(t->GetTexRef(), a, b, uv0, uv1, tint);
    dl->PopClipRect();
}

/// An image's place while it has no picture (loading, failed, or past ImGui's textures): a dark cell, a cross when it failed
void picture_place(ImDrawList* dl, Rect r, float s, bool failed) {
    const ImVec2 a(r.x, r.y), b(r.x + r.w, r.y + r.h);
    dl->AddRectFilled(a, b, ui::alpha(ui::kCellDark, 0.7f));
    dl->AddRect(a, b, ui::kEdge, 0, std::max(1.0f, s));
    if (failed) {
        const float m = std::min(r.w, r.h) * 0.25f, cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
        dl->AddLine(ImVec2(cx - m, cy - m), ImVec2(cx + m, cy + m), ui::kDim, std::max(1.0f, s));
        dl->AddLine(ImVec2(cx + m, cy - m), ImVec2(cx - m, cy + m), ui::kDim, std::max(1.0f, s));
    }
}

const MkwVkUiImage* image_by_id(uint32_t id) {
    const auto it = image_at.find(id);
    return it == image_at.end() ? nullptr : &snap->images[it->second];
}

/// An icon's shapes (modui_icons.cpp) into the draw list, in a square of side px at (x, y)
struct IconDraw final : modui::IconSink {
    ImDrawList* dl;
    float x, y, k;   // (pixels per icon unit)
    ImU32 col;
    std::vector<ImVec2> pts;
    IconDraw(ImDrawList* d, float x0, float y0, float side, ImU32 c) : dl(d), x(x0), y(y0), k(side / modui::kIconBox), col(c) {}
    const ImVec2* at(const float* xy, int n) {
        pts.resize((size_t)n);
        for (int i = 0; i < n; i++) pts[(size_t)i] = ImVec2(x + xy[2 * i] * k, y + xy[2 * i + 1] * k);
        return pts.data();
    }
    void fill(const float* xy, int n) override { dl->AddConcavePolyFilled(at(xy, n), n, col); }
    void stroke(const float* xy, int n, bool closed, float w) override {
        dl->AddPolyline(at(xy, n), n, col, closed ? ImDrawFlags_Closed : 0, std::max(1.0f, w * k));
    }
    void disc(float cx, float cy, float r) override { dl->AddCircleFilled(ImVec2(x + cx * k, y + cy * k), r * k, col); }
    void ring(float cx, float cy, float r, float w) override {
        dl->AddCircle(ImVec2(x + cx * k, y + cy * k), r * k, col, 0, std::max(1.0f, w * k));
    }
};

/// A draw command's colour: none (0), the canvas's ink, a token's or its own
ImU32 draw_color(uint8_t kind, uint32_t rgba, ImU32 ink) {
    switch (kind) {
    case MKWVK_UI_DRAW_NONE: return 0;
    case MKWVK_UI_COLOR_DEFAULT: return ink;
    case MKWVK_UI_COLOR_RGB: return ui::rgba((int)(rgba >> 24), (int)(rgba >> 16 & 255), (int)(rgba >> 8 & 255), (int)(rgba & 255));
    default: {
        MkwVkUiNode t{};
        t.color = kind;
        return color_of(t, ink);
    }
    }
}

// doc: docs/modding/ui.md#free-drawing-canvas (a draw list in the canvas's own virtual px, cut to its box)
/// A Canvas's draw list in its box r (pixels), at the screen's scale: its commands in order, each clip inside the last
void draw_canvas(const Draw& d, const MkwVkUiDrawList& L, Rect r, ImU32 ink) {
    ImDrawList* dl = d.k.d;
    const float k = d.scr.scale;
    const auto P = [&](float x, float y) { return ImVec2(r.x + x * k, r.y + y * k); };
    dl->PushClipRect(ImVec2(r.x, r.y), ImVec2(r.x + r.w, r.y + r.h), true);
    int clips = 0;
    std::vector<ImVec2> pts;
    for (uint32_t i = 0; i < L.ncmds; i++) {
        const MkwVkUiDrawCmd& c = L.cmds[i];
        const ImU32 fill = draw_color(c.fill, c.fill_rgba, ink), stroke = draw_color(c.stroke, c.stroke_rgba, ink);
        const float lw = std::max(1.0f, (c.line > 0 ? c.line : 1) * k);
        switch (c.op) {
        case MKWVK_UI_DRAW_RECT:
            if (fill) dl->AddRectFilled(P(c.x, c.y), P(c.x + c.w, c.y + c.h), fill, c.radius * k);
            if (stroke) dl->AddRect(P(c.x, c.y), P(c.x + c.w, c.y + c.h), stroke, c.radius * k, 0, lw);
            break;
        case MKWVK_UI_DRAW_LINE:
            if (fill) dl->AddLine(P(c.x, c.y), P(c.w, c.h), fill, lw);
            break;
        case MKWVK_UI_DRAW_CIRCLE:
            if (fill) dl->AddCircleFilled(P(c.x, c.y), c.w * k, fill);
            if (stroke) dl->AddCircle(P(c.x, c.y), c.w * k, stroke, 0, lw);
            break;
        case MKWVK_UI_DRAW_PATH: {
            if (c.first + c.count > L.npoints || c.count < 2) break;
            pts.resize(c.count);
            for (uint32_t j = 0; j < c.count; j++) pts[j] = P(L.points[2 * (c.first + j)], L.points[2 * (c.first + j) + 1]);
            if (fill && c.count >= 3) dl->AddConcavePolyFilled(pts.data(), (int)c.count, fill);
            if (stroke) dl->AddPolyline(pts.data(), (int)c.count, stroke, c.closed ? ImDrawFlags_Closed : 0, lw);
            break;
        }
        case MKWVK_UI_DRAW_TEXT: {
            if (!fill || c.first + c.count > L.ntext) break;
            ImFont* f = c.bold ? d.k.f.strong : d.k.f.body;
            const char *t0 = L.text + c.first, *t1 = t0 + c.count;
            const float px = c.line * k, w = f->CalcTextSizeA(px, FLT_MAX, 0, t0, t1).x;
            const ImVec2 at = P(c.x, c.y);
            dl->AddText(f, px, ImVec2(at.x - (c.align == 1 ? w * 0.5f : c.align == 2 ? w : 0), at.y), fill, t0, t1);
            break;
        }
        case MKWVK_UI_DRAW_IMAGE: {
            const MkwVkUiImage* im = image_by_id(c.image);
            ImTextureData* t = im ? texture_of(*im) : nullptr;
            const ImVec2 a = P(c.x, c.y);
            const Rect box{a.x, a.y, c.w * k, c.h * k};
            if (t) picture(dl, t, *im, box, c.align, k, c.fill == MKWVK_UI_DRAW_NONE ? IM_COL32_WHITE : fill);
            break;
        }
        case MKWVK_UI_DRAW_CLIP:
            dl->PushClipRect(P(c.x, c.y), P(c.x + c.w, c.y + c.h), true);
            clips++;
            break;
        case MKWVK_UI_DRAW_UNCLIP:
            if (clips) dl->PopClipRect(), clips--;
            break;
        }
    }
    while (clips--) dl->PopClipRect();
    dl->PopClipRect();
}

/// A settings page's Tabs as the menu's own tab bar (gpu/vk/vk_menu.cpp draw_options' look): the titles centred in r
/// (pixels), the shown one light on a dark inset with a gold line under it, the tab keys' caps at their ends (Q and E, a
/// controller's L and R). Too wide for r, its room and then its letters get smaller (as the menu's banner fits its name).
/// banner: drawn on the menu's banner (its ink); else in the page. clip: where the mouse finds a title (the page's view
/// of it, pixels). collect: its titles are controls for the mouse alone,
/// never the arrow keys' (keys false): the tab keys and a click choose a tab (modui_settings_tab), so the focus is
/// always on the shown tab's controls. Any mod's settings page with Tabs is drawn so
void tab_strip(ui::Ctx& k, uint64_t key, const MkwVkUiNode& n, int shown, Rect r, Rect clip, bool banner, bool collect) {
    ImDrawList* dl = k.d;
    const float s = k.s, cw = 23 * s, room = 18 * s, most = std::max(0.0f, r.w - 2 * (cw + room));
    float px = 20 * s, pad = 22 * s, total = 0;
    std::vector<float> tw;
    for (;;) {
        tw.clear(), total = 0;
        for (int c = n.first; c >= 0; c = snap->nodes[c].next) {
            const char* t = snap->nodes[c].title ? snap->nodes[c].title : "";
            tw.push_back(k.f.heading->CalcTextSizeA(px, FLT_MAX, 0, t).x + 2 * pad);
            total += tw.back();
        }
        if (total <= most || px <= 14 * s) break;
        if (pad > 10 * s) pad = std::max(10 * s, pad - 2 * s);
        else px -= 0.5f * s;
    }
    total = std::min(total, most);   // (still too wide at the least: the titles past its end cut)
    const float ty = banner ? r.y + r.h * 0.5f + s : r.y + r.h * 0.5f;
    float x = r.x + (r.w - total) * 0.5f;
    const char* const caps[2] = {k.pad ? "L" : "Q", k.pad ? "R" : "E"};
    for (int i = 0; i < 2; i++) {
        const float cx = i ? x + total + room : x - room - cw;
        dl->AddRectFilled(ImVec2(cx, ty - 11.5f * s), ImVec2(cx + cw, ty + 11.5f * s), ui::kKeyCap, 4 * s);
        ui::text_mid_centre(k, k.f.strong, 13 * s, cx + cw * 0.5f, ty, ui::kInk, caps[i]);
    }
    dl->PushClipRect(ImVec2(x, r.y), ImVec2(x + total, r.y + r.h), true);
    const Rect strip = modui::intersect(Rect{x, r.y, total, r.h}, clip);
    int i = 0;
    for (int c = n.first; c >= 0; c = snap->nodes[c].next, i++) {
        const char* t = snap->nodes[c].title ? snap->nodes[c].title : "";
        const float w = tw[(size_t)i];
        const bool sel = i == shown, hover = key == focus_node && i == focus_item;
        const ImVec2 a(x + 2 * s, r.y + (banner ? 7 : 4) * s), b(x + w - 2 * s, r.y + r.h - 3 * s);
        if (sel || hover) {
            dl->AddRectFilled(a, b, sel ? ui::kTabInset : ui::alpha(ui::kTabInset, 0.35f), 5 * s, ImDrawFlags_RoundCornersTop);
            if (sel) {
                dl->AddRect(a, b + ImVec2(0, 1), ui::kTabEdge, 5 * s, ImDrawFlags_RoundCornersTop, std::max(1.0f, s));
                dl->AddRectFilled(ImVec2(a.x + 6 * s, b.y - 3 * s), ImVec2(b.x - 6 * s, b.y), ui::kGoldHi, 1.5f * s);
            }
        }
        ui::text_mid(k, k.f.heading, px, x + pad, ty, sel ? ui::kInkBright : banner ? ui::kBannerInk : ui::kSoft, t);
        if (collect && !(n.flags & MKWVK_UI_FLAG_DISABLED)) {
            const Rect hit = modui::intersect(Rect{x, r.y, w, r.h}, strip);
            focusables.push_back(Focusable{key, i, n.type, Rect{x, r.y, w, r.h}, 0, 0, false, n.focus_key ? n.focus_key : "", hit});
            focusables.back().keys = false;
        }
        x += w;
    }
    dl->PopClipRect();
}

void draw_node(Draw& d, int node, ImU32 ink, bool bare);

void draw_children(Draw& d, int node, ImU32 ink, bool bare) {
    for (int c = snap->nodes[node].first; c >= 0; c = snap->nodes[c].next) draw_node(d, c, ink, bare);
}

void draw_node(Draw& d, int node, ImU32 ink, bool bare) {
    const modui::Laid& L = d.lay->out[(size_t)node];
    // (a settings page's controls past its view too, clipped out of the picture: the arrow keys reach them, and the page
    // then scrolls the one reached into view)
    if (!modui::drawn(L, snap->nodes[node].type == MKWVK_UI_TEXT, d.page && d.collect)) return;
    const MkwVkUiNode& n = snap->nodes[node];
    const uint64_t key = key_of(node);
    const Rect r = px_rect(d, L.box), clip = px_rect(d, L.clip);
    ImDrawList* dl = d.k.d;
    const float s = d.k.s;
    const bool disabled = (n.flags & MKWVK_UI_FLAG_DISABLED) != 0;
    const ImVec2 a(r.x, r.y), b(r.x + r.w, r.y + r.h);
    dl->PushClipRect(ImVec2(clip.x, clip.y), ImVec2(clip.x + clip.w, clip.y + clip.h), true);
    switch (n.type) {
    case MKWVK_UI_TEXT: {
        const bool wrap = modui::text_wraps(*snap, node);
        ImFont* f = (n.flags & MKWVK_UI_FLAG_BOLD) ? d.k.f.strong : d.k.f.body;
        text_lines(d, f, modui::text_px(*snap, node), L.box, color_of(n, ink), n.text ? n.text : "", n.text_len, wrap,
                   bare || (n.flags & MKWVK_UI_FLAG_OUTLINE), n.text_align ? n.text_align : (int)MKWVK_UI_ALIGN_START);
        break;
    }
    case MKWVK_UI_SECTION:
        if (n.title) {
            text_lines(d, d.k.f.strong, modui::kTextTitle, L.box, color_of(n, ui::kAccent), n.title, strlen(n.title), true, bare);
            float tw = 0, th = 0;
            float scale = d.scr.scale;
            measure_text(&scale, n.title, strlen(n.title), modui::kTextTitle, true, L.box.w, &tw, &th);
            const float y = r.y + (th + modui::kSectionGap * 0.5f) * d.scr.scale;
            dl->AddLine(ImVec2(r.x, y), ImVec2(r.x + r.w, y), ui::alpha(ui::kEdge, 0.8f), std::max(1.0f, s));
        }
        if (n.flags & MKWVK_UI_FLAG_OUTLINE) ui::box(d.k, a, b);
        draw_children(d, node, ink, bare && !(n.flags & MKWVK_UI_FLAG_OUTLINE));
        break;
    case MKWVK_UI_BADGE: {
        const ImU32 fill = n.color == MKWVK_UI_COLOR_DEFAULT ? ui::kBronze : ui::alpha(color_of(n, ui::kBronze), 0.85f);
        dl->AddRectFilled(a, b, fill, r.h * 0.5f);
        dl->AddRect(a, b, ui::kBannerEdge, r.h * 0.5f, 0, std::max(1.0f, s));
        draw_children(d, node, ui::kInkBright, false);
        break;
    }
    case MKWVK_UI_PROGRESS: {
        const double most = n.max > 0 ? n.max : 1;
        const float k = (float)std::clamp(n.value / most, 0.0, 1.0);
        dl->AddRectFilled(a, b, ui::rgba(0, 0, 0, 150), r.h * 0.5f);
        if (k > 0) dl->AddRectFilled(a, ImVec2(a.x + r.w * k, b.y), color_of(n, ui::kAccent), r.h * 0.5f);
        dl->AddRect(a, b, ui::kEdge, r.h * 0.5f, 0, std::max(1.0f, s));
        break;
    }
    case MKWVK_UI_DIVIDER: {
        const bool across = n.parent >= 0 && modui::horizontal(snap->nodes[n.parent].type);
        const ImU32 col = color_of(n, ui::alpha(ui::kEdge, 1.0f));
        if (across) dl->AddLine(ImVec2((a.x + b.x) * 0.5f, a.y), ImVec2((a.x + b.x) * 0.5f, b.y), col, std::max(1.0f, 2 * d.scr.scale));
        else dl->AddLine(ImVec2(a.x, (a.y + b.y) * 0.5f), ImVec2(b.x, (a.y + b.y) * 0.5f), col, std::max(1.0f, 2 * d.scr.scale));
        break;
    }
    case MKWVK_UI_IMAGE: {   // (the mod's PNG, decoded by the host: its texture made once; its place while it loads)
        const MkwVkUiImage* im = n.image >= 0 && (uint32_t)n.image < snap->nimages ? &snap->images[n.image] : nullptr;
        ImTextureData* t = im ? texture_of(*im) : nullptr;
        if (t) picture(dl, t, *im, r, n.fit, d.scr.scale, n.color == MKWVK_UI_COLOR_DEFAULT ? IM_COL32_WHITE : color_of(n, ink));
        else picture_place(dl, r, s, im && im->state == MKWVK_UI_IMAGE_FAILED);
        break;
    }
    case MKWVK_UI_ICON: {    // (a built-in icon's shapes, in a square centred in its box; an item's, the game's own picture)
        const float side = std::min(r.w, r.h);
        if (n.image >= 0) {   // (<Icon item>: the game's icon, decoded by the game side; nothing while it loads)
            const MkwVkUiImage* im = (uint32_t)n.image < snap->nimages ? &snap->images[n.image] : nullptr;
            const Rect sq{a.x + (r.w - side) * 0.5f, a.y + (r.h - side) * 0.5f, side, side};
            if (ImTextureData* t = im ? texture_of(*im) : nullptr)
                picture(dl, t, *im, sq, MKWVK_UI_FIT_CONTAIN, d.scr.scale,
                        n.color == MKWVK_UI_COLOR_DEFAULT ? IM_COL32_WHITE : color_of(n, ink));
            else if (im && im->state == MKWVK_UI_IMAGE_FAILED) picture_place(dl, sq, s, true);
            break;
        }
        IconDraw icon(dl, a.x + (r.w - side) * 0.5f, a.y + (r.h - side) * 0.5f, side, color_of(n, ink));
        modui::icon_shapes(n.icon, icon);
        break;
    }
    case MKWVK_UI_BUTTON_PROMPT: {
        static const ui::Glyph glyphs[] = {ui::kConfirm, ui::kBack, ui::kUpDown, ui::kLeftRight, ui::kTabs, ui::kKey};
        const ui::Prompt pr{glyphs[std::min<int>(n.prompt, 5)], "", n.key ? n.key : "?"};
        const float p = (modui::kPromptH / 1.5f - 10) * s;
        ui::glyph(d.k, p, ImVec2(a.x, a.y + (r.h - (p + 10 * s)) * 0.5f), pr, true);
        break;
    }
    case MKWVK_UI_CANVAS:   // (its draw list, the mod's commands: cut to its box)
        if (n.draw) draw_canvas(d, *n.draw, r, ink);
        if (d.collect && (n.events & MKWVK_UI_WANT_POINTER)) canvases.push_back(CanvasHit{key, r, modui::intersect(r, clip)});
        break;
    case MKWVK_UI_SPACER:
        break;
    case MKWVK_UI_BUTTON: {
        const bool sel = is_focused(d, key, -1);
        if (sel && !disabled) ui::gold(d.k, a, b);
        else dl->AddRectFilled(a, b, ui::kCellName);
        dl->AddRect(a + ImVec2(4 * s, 4 * s), b - ImVec2(4 * s, 4 * s), sel ? ui::rgba(36, 24, 8, 60) : ui::rgba(190, 154, 98, 90), 0,
                    std::max(1.0f, s));
        dl->AddRect(a, b, ui::kBannerEdge, 0, std::max(1.0f, s));
        focusable(d, key, -1, n, r);
        draw_children(d, node, disabled ? ui::kDim : sel ? ui::kGoldInk : ui::kInk, false);
        if (sel && !disabled) ui::glow(d.k, a, b);
        break;
    }
    case MKWVK_UI_TOGGLE: {
        const bool sel = is_focused(d, key, -1), on = n.value != 0;
        const Rect v = row_cells(d, r, n, sel);
        value_cell(d, v, false, disabled);
        const float xm = v.x + v.w * 0.5f, in = 4 * s;
        const ImVec2 fa = on ? ImVec2(xm, v.y + in) : ImVec2(v.x + in, v.y + in),
                     fb = on ? ImVec2(v.x + v.w - in, v.y + v.h - in) : ImVec2(xm, v.y + v.h - in);
        if (sel && !disabled) ui::gold(d.k, fa, fb);
        else dl->AddRectFilled(fa, fb, ui::kBronze);
        const ImU32 lit = sel && !disabled ? ui::kGoldInk : ui::kInk;
        ui::text_mid_centre(d.k, on ? d.k.f.body : d.k.f.strong, 18 * s, (v.x + xm) * 0.5f, v.y + v.h * 0.5f, on ? ui::kDim : lit, "Off");
        ui::text_mid_centre(d.k, on ? d.k.f.strong : d.k.f.body, 18 * s, (xm + v.x + v.w) * 0.5f, v.y + v.h * 0.5f, on ? lit : ui::kDim, "On");
        focusable(d, key, -1, n, r);
        if (sel) ui::glow(d.k, a, b);
        break;
    }
    case MKWVK_UI_CHOICE: {
        const bool sel = is_focused(d, key, -1);
        const Rect v = row_cells(d, r, n, sel);
        value_cell(d, v, sel, disabled);
        const int i = (int)n.value;
        const char* t = n.options && i >= 0 && i < n.noptions ? n.options[i] : "";
        const ImU32 arrow = sel && !disabled ? ui::kGoldInk : ui::kDim;
        if (i > 0) ui::triangle(d.k, ImVec2(v.x + 15 * s, v.y + v.h * 0.5f), 9 * s, 0, arrow);
        if (i + 1 < n.noptions) ui::triangle(d.k, ImVec2(v.x + v.w - 15 * s, v.y + v.h * 0.5f), 9 * s, 1, arrow);
        cell_text(d, v, t, sel, disabled, true, 24 * s);
        focusable(d, key, -1, n, r);
        if (sel) ui::glow(d.k, a, b);
        break;
    }
    case MKWVK_UI_SLIDER: {
        const bool sel = is_focused(d, key, -1);
        const Rect v = row_cells(d, r, n, sel);
        value_cell(d, v, sel, disabled);
        const double lo = n.min, hi = n.max > n.min ? n.max : n.min + 1;
        const float k = (float)std::clamp((n.value - lo) / (hi - lo), 0.0, 1.0), in = 4 * s;
        const float x0 = v.x + in + 24 * s, x1 = v.x + v.w - in - 24 * s, xv = x0 + (x1 - x0) * k, ty = v.y + v.h - in - 5.5f * s;
        const ImU32 done = sel ? ui::kGoldInk : ui::kAccent;
        dl->AddRectFilled(ImVec2(x0, ty - 1.5f * s), ImVec2(x1, ty + 1.5f * s), sel ? ui::rgba(36, 24, 8, 80) : ui::rgba(255, 255, 255, 40), 1.5f * s);
        dl->AddRectFilled(ImVec2(x0, ty - 1.5f * s), ImVec2(xv, ty + 1.5f * s), done, 1.5f * s);
        ui::diamond(d.k, ImVec2(xv, ty), 4.5f * s, done);
        // (12: its own value texts, one a step from min, in its number's place)
        const double stepv = n.step > 0 ? n.step : 1;
        const long at_step = std::lround((n.value - n.min) / stepv);
        const std::string t = n.noptions > 0 && at_step >= 0 && at_step < n.noptions && n.options[at_step]
                                  ? std::string(n.options[at_step]) : number_text(n.value, n.unit);
        cell_text(d, Rect{v.x, v.y - 3 * s, v.w, v.h}, t.c_str(), sel, disabled, true, 24 * s);
        const ImU32 arrow = sel ? ui::kGoldInk : ui::kDim;
        ui::triangle(d.k, ImVec2(v.x + in + 11 * s, v.y + v.h * 0.5f), 9 * s, 0, arrow);
        ui::triangle(d.k, ImVec2(v.x + v.w - in - 11 * s, v.y + v.h * 0.5f), 9 * s, 1, arrow);
        focusable(d, key, -1, n, r, x0, x1);
        if (sel) ui::glow(d.k, a, b);
        break;
    }
    case MKWVK_UI_TEXT_INPUT: {
        const bool sel = is_focused(d, key, -1), menu_typing = sel && settings_typed;   // (set for this page's draw alone)
        const bool typing = (editing && edit_key == key) || menu_typing;
        const size_t at = menu_typing ? settings_caret : caret;
        const Rect v = row_cells(d, r, n, sel);
        value_cell(d, v, sel && !typing, disabled);
        const std::string t = menu_typing ? std::string(settings_typed) : typing ? edit_text : std::string(n.text ? n.text : "", n.text_len);
        const float p = 18 * s, x0 = v.x + 16 * s, room = v.w - 32 * s;
        ImFont* f = sel ? d.k.f.strong : d.k.f.body;
        const float mid = v.y + v.h * 0.5f;
        dl->PushClipRect(ImVec2(x0 - 3 * s, v.y), ImVec2(x0 + room + 3 * s, v.y + v.h), true);
        if (t.empty() && !typing) {
            if (n.placeholder) dl->AddText(d.k.f.body, p, ImVec2(x0, ui::mid_top(d.k.f.body, p, mid)), sel ? ui::kGoldInk : ui::kDim, n.placeholder);
        } else if ((n.flags & MKWVK_UI_FLAG_MULTILINE) && !typing) {   // (12: its lines wrapped in its box, from its top)
            dl->AddText(f, p, ImVec2(x0, v.y + 8 * s), sel ? ui::kGoldInk : ui::kInk, t.c_str(), t.c_str() + t.size(), room);
        } else {
            const float cx = typing ? f->CalcTextSizeA(p, FLT_MAX, 0, t.c_str(), t.c_str() + std::min(at, t.size())).x : 0;
            const float shift = std::max(0.0f, cx - room);
            dl->AddText(f, p, ImVec2(x0 - shift, ui::mid_top(f, p, mid)), typing ? ui::kInkBright : sel ? ui::kGoldInk : ui::kInk,
                        t.c_str(), t.c_str() + t.size());
            if (typing) dl->AddRectFilled(ImVec2(x0 - shift + cx, mid - 11 * s), ImVec2(x0 - shift + cx + 2 * s, mid + 11 * s), ui::kGoldHi);
        }
        dl->PopClipRect();
        if (typing) dl->AddRect(ImVec2(v.x + 2 * s, v.y + 2 * s), ImVec2(v.x + v.w - 2 * s, v.y + v.h - 2 * s), ui::kGoldHi, 0, 2.5f * s);
        focusable(d, key, -1, n, r);
        if (sel) ui::glow(d.k, a, b);
        break;
    }
    case MKWVK_UI_KEYBIND: {
        const bool sel = is_focused(d, key, -1), wait = listening && edit_key == key;
        const Rect v = row_cells(d, r, n, sel);
        value_cell(d, v, sel && !wait, disabled);
        if (wait) {
            dl->AddRectFilled(ImVec2(v.x, v.y), ImVec2(v.x + v.w, v.y + v.h), ui::kListen);
            cell_text(d, v, "Press a key", false, false, true);
        } else {
            const ui::Prompt pr{ui::kKey, "", n.text && *n.text ? n.text : "-"};
            const float p = 17 * s, gw = ui::glyph(d.k, p, ImVec2(), pr, false);
            ui::glyph(d.k, p, ImVec2(v.x + (v.w - gw) * 0.5f, v.y + (v.h - p - 10 * s) * 0.5f), pr, true);
        }
        focusable(d, key, -1, n, r);
        if (sel) ui::glow(d.k, a, b);
        break;
    }
    case MKWVK_UI_TABS: {
        if (d.page) {   // (a settings page's: the menu's tab bar, here or, the menu's own Tabs, on its banner)
            if (node != d.bar)
                tab_strip(d.k, key, n, L.tab, Rect{r.x, r.y, r.w, modui::kTabStrip * d.scr.scale}, px_rect(d, L.clip), false,
                          d.collect);
            draw_children(d, node, ink, bare);
            break;
        }
        int i = 0;
        float x = r.x;
        const float th = modui::kTabStrip * d.scr.scale;
        for (int c = n.first; c >= 0; c = snap->nodes[c].next, i++) {
            const char* t = snap->nodes[c].title ? snap->nodes[c].title : "";
            const float w = d.k.f.strong->CalcTextSizeA(18 * s, FLT_MAX, 0, t).x + 48 * d.scr.scale;
            const ImVec2 ta(x, r.y), tb(x + w, r.y + th);
            const bool sel = is_focused(d, key, i), shown = i == L.tab;
            if (shown) ui::gold(d.k, ta, tb);
            else dl->AddRectFilled(ta, tb, ui::kTabInset);
            dl->AddRect(ta, tb, ui::kBannerEdge, 0, std::max(1.0f, s));
            dl->AddText(shown ? d.k.f.strong : d.k.f.body, 18 * s,
                        ImVec2(ta.x + 24 * d.scr.scale, ui::mid_top(d.k.f.body, 18 * s, (ta.y + tb.y) * 0.5f)),
                        shown ? ui::kGoldInk : ui::kInk, t);
            focusable(d, key, i, n, Rect{ta.x, ta.y, tb.x - ta.x, tb.y - ta.y});
            if (sel) ui::glow(d.k, ta, tb);
            x += w + 4 * s;
        }
        draw_children(d, node, ink, bare);
        break;
    }
    case MKWVK_UI_LIST: {
        // (each row's fill, its mark and its glow cut to the List's view: down, its content rect inside its top and bottom
        // padding (the rows' own clip, the layout's); across, its box. A row scrolled half out of the view is never drawn
        // over the padding or the outline, nor a row past its ends over what is above or below the List)
        int i = 0;
        for (int c = n.first; c >= 0; c = snap->nodes[c].next, i++) {
            const modui::Laid& C = d.lay->out[(size_t)c];
            if (C.hidden) continue;
            const Rect cr = px_rect(d, C.box), inner = px_rect(d, C.clip);
            const Rect view = modui::intersect(Rect{r.x, inner.y, r.w, inner.h}, clip);
            const Rect visible = modui::intersect(cr, view);
            // (every row is a control the focus can reach, shown or not: Up and Down walk the List past its view, and the
            // row reached is scrolled into it (modui::nav_focus); the mouse finds a row only where it shows)
            focusable(d, key, i, n, cr, 0, 0, &visible);
            if (visible.w <= 0 || visible.h <= 0) continue;
            const ImVec2 ca(cr.x, cr.y), cb(cr.x + cr.w, cr.y + cr.h);
            const bool sel = is_focused(d, key, i), chosen = (n.flags & MKWVK_UI_FLAG_HAS_SELECTED) && n.selected == i;
            dl->PushClipRect(ImVec2(view.x, view.y), ImVec2(view.x + view.w, view.y + view.h), true);
            dl->AddRectFilled(ca, cb, sel ? ui::kCellNameSel : chosen ? ui::kBronze : ui::alpha(ui::kCellName, 0.6f));
            if (sel) dl->AddRectFilled(ca, ImVec2(ca.x + 4 * s, cb.y), ui::kGoldHi);
            draw_node(d, c, sel ? ui::kInkBright : ink, false);
            if (sel) ui::glow(d.k, ca, cb);
            dl->PopClipRect();
        }
        [[fallthrough]];
    }
    case MKWVK_UI_SCROLL:
        if (n.type == MKWVK_UI_SCROLL) {
            if (n.flags & MKWVK_UI_FLAG_OUTLINE) ui::box(d.k, a, b);
            draw_children(d, node, ink, bare && !(n.flags & MKWVK_UI_FLAG_OUTLINE));
        }
        if (L.content_h > L.view.h + 0.5f) {   // (the scroll bar, as the menu's: what of its content shows in its view)
            // (in the middle of its right padding when it has room for it, inside its top and bottom padding: clear of
            // its outline and of what scrolls; at its right edge when it has none)
            float pad[4];
            modui::padding_of(n, pad);
            const float k = d.scr.scale;
            const bool roomy = pad[1] * k >= 4 * s + 4 * k;
            const float x1 = roomy ? b.x - (pad[1] * k - 4 * s) * 0.5f : b.x, x0 = x1 - 4 * s;
            const float top = roomy ? a.y + pad[0] * k : a.y, bottom = roomy ? b.y - pad[2] * k : b.y, span = std::max(0.0f, bottom - top);
            const float first = L.offset;
            const float y0 = top + span * first / L.content_h, y1 = top + span * std::min(1.0f, (first + L.view.h) / L.content_h);
            dl->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), ui::rgba(0, 0, 0, 140), 2 * s);
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), ui::kAccent, 2 * s);
        }
        if (d.collect) scrollables.push_back(Scrollable{key, r, modui::scroll_most(L)});   // (to the end: inside its padding)
        if (n.type == MKWVK_UI_SCROLL && (n.flags & MKWVK_UI_FLAG_HAS_SELECTED)) {
            // (its selected child kept in view: scrolled to it for the next drawing when the mod chose another, or the
            // first time it is drawn; the wheel moves it freely until the mod chooses again)
            const auto seen = reveal_seen.find(key);
            if (seen == reveal_seen.end() || seen->second != n.selected) {
                int c = n.first;
                for (int i = 0; c >= 0 && i < n.selected; i++) c = snap->nodes[c].next;
                if (c >= 0 && !d.lay->out[(size_t)c].hidden) {
                    const modui::Rect& cb = d.lay->out[(size_t)c].box;   // (virtual px, scrolled: as its view)
                    const float delta = modui::reveal_delta(cb.y, cb.h, L.view.y, L.view.h);
                    scroll_px[key] = std::clamp(L.offset + delta, 0.0f, modui::scroll_most(L));
                }
                reveal_seen[key] = n.selected;
            }
        }
        if (n.flags & MKWVK_UI_FLAG_FOLLOW_END)   // (where it was laid out, and its end then: the next frame's follow_offset)
            scroll_px[key] = L.offset, follow_most[key] = modui::scroll_most(L);
        break;
    case MKWVK_UI_COMPARE: {   // (12) before (its first child) left of the divider, after (its second) right of it
        const float k = (float)std::clamp(n.value, 0.0, 1.0);
        const float xd = r.x + r.w * k;
        int c = n.first;
        for (int i = 0; c >= 0 && i < 2; i++, c = snap->nodes[c].next) {
            const ImVec2 ca = i == 0 ? ImVec2(r.x, r.y) : ImVec2(xd, r.y), cb = i == 0 ? ImVec2(xd, b.y) : b;
            dl->PushClipRect(ca, cb, true);
            draw_node(d, c, ink, bare);
            dl->PopClipRect();
        }
        const bool sel = is_focused(d, key, -1);
        dl->AddLine(ImVec2(xd, r.y), ImVec2(xd, b.y), sel ? ui::kGoldHi : ui::kInkBright, 3 * s);
        ui::diamond(d.k, ImVec2(xd, r.y + r.h * 0.5f), 7 * s, sel ? ui::kGoldHi : ui::kInkBright);
        if (n.events & MKWVK_UI_WANT_CHANGE) focusable(d, key, -1, n, r, r.x, r.x + r.w);   // (the divider: a slider of 0..1)
        break;
    }
    case MKWVK_UI_WORLD:   // (a container: its children are the label drawn over its point, never nothing)
    default:               // (Row, Column, Stack, Grid, Tab, and the surfaces' roots)
        if (n.flags & MKWVK_UI_FLAG_OUTLINE) ui::box(d.k, a, b);
        draw_children(d, node, ink, bare && !(n.flags & MKWVK_UI_FLAG_OUTLINE));
        break;
    }
    dl->PopClipRect();
}

// ---- input ----

const char* key_name(int vk) {
    static char one[2];
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return one[0] = (char)vk, one[1] = 0, one;
    if (vk >= 0x70 && vk <= 0x87) {
        static char f[4];
        snprintf(f, sizeof f, "F%d", vk - 0x6F);
        return f;
    }
    if (vk >= 0x60 && vk <= 0x69) {
        static char nk[5];
        snprintf(nk, sizeof nk, "Num%d", vk - 0x60);
        return nk;
    }
    switch (vk) {
    case 0x08: return "Backspace";
    case 0x09: return "Tab";
    case 0x0D: return "Enter";
    case 0x10: return "Shift";
    case 0x11: return "Ctrl";
    case 0x12: return "Alt";
    case 0x20: return "Space";
    case 0x21: return "PageUp";
    case 0x22: return "PageDown";
    case 0x23: return "End";
    case 0x24: return "Home";
    case 0x25: return "Left";
    case 0x26: return "Up";
    case 0x27: return "Right";
    case 0x28: return "Down";
    case 0x2E: return "Delete";
    case 0x6A: return "Num*";
    case 0x6B: return "Num+";
    case 0x6D: return "Num-";
    case 0x6E: return "Num.";
    case 0x6F: return "Num/";
    case 0xA0: return "LShift";
    case 0xA1: return "RShift";
    case 0xA2: return "LCtrl";
    case 0xA3: return "RCtrl";
    case 0xA4: return "LAlt";
    case 0xA5: return "RAlt";
    case 0xBA: return ";";
    case 0xBB: return "=";
    case 0xBC: return ",";
    case 0xBD: return "-";
    case 0xBE: return ".";
    case 0xBF: return "/";
    case 0xC0: return "`";
    case 0xDB: return "[";
    case 0xDC: return "\\";
    case 0xDD: return "]";
    case 0xDE: return "'";
    default: return nullptr;
    }
}

void end_edit(bool keep) {
    if (!editing) return;
    if (!keep && edit_text != edit_was) {
        edit_text = edit_was;
        if (wants(edit_key, MKWVK_UI_WANT_CHANGE)) post(edit_key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_TEXT, 0, 0, &edit_text);
    }
    editing = false;
    edit_keys_until = prof_now() + 50000000LL;
    uint32_t drop[64];
    if (host && host->take_text) host->take_text(HOS_TEXT_OFF, drop, 64);
    text_owned.store(false, std::memory_order_relaxed);
}

void begin_edit(uint64_t key, int node) {
    const MkwVkUiNode& n = snap->nodes[node];
    editing = true, edit_key = key;
    edit_text.assign(n.text ? n.text : "", n.text_len);
    edit_was = edit_text, caret = edit_text.size();
    text_owned.store(true, std::memory_order_relaxed);
}

size_t utf8_back(const std::string& t, size_t at) {
    if (!at) return 0;
    do at--;
    while (at && ((unsigned char)t[at] & 0xC0) == 0x80);
    return at;
}
size_t utf8_fwd(const std::string& t, size_t at) {
    if (at >= t.size()) return t.size();
    do at++;
    while (at < t.size() && ((unsigned char)t[at] & 0xC0) == 0x80);
    return at;
}
void utf8_put(std::string& out, uint32_t c) {
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 63));
    else if (c < 0x10000) out += (char)(0xE0 | c >> 12), out += (char)(0x80 | (c >> 6 & 63)), out += (char)(0x80 | (c & 63));
    else out += (char)(0xF0 | c >> 18), out += (char)(0x80 | (c >> 12 & 63)), out += (char)(0x80 | (c >> 6 & 63)), out += (char)(0x80 | (c & 63));
}

/// A text field's keys and characters this present (confirm, back: the controller's)
void edit_tick(bool confirm, bool back, bool paste) {
    const int node = node_of(edit_key);
    if (node < 0) {
        end_edit(false);
        return;
    }
    const MkwVkUiNode& n = snap->nodes[node];
    const size_t most = n.max_length > 0 ? (size_t)n.max_length : 4096;
    uint32_t typed[64];
    const int got = host->take_text ? host->take_text(paste ? HOS_TEXT_PASTE : HOS_TEXT_ON, typed, 64) : 0;
    bool changed = false, submit = confirm, cancel = back;
    for (int i = 0; i < got; i++) {
        const uint32_t c = typed[i];
        if (c & HOS_TEXT_KEY) {
            switch ((int)(c & 0xFFFF)) {
            case VK_LEFT: caret = utf8_back(edit_text, caret); break;
            case VK_RIGHT: caret = utf8_fwd(edit_text, caret); break;
            case VK_HOME: caret = 0; break;
            case VK_END: caret = edit_text.size(); break;
            case VK_BACK:
                if (caret) {
                    const size_t from = utf8_back(edit_text, caret);
                    edit_text.erase(from, caret - from), caret = from, changed = true;
                }
                break;
            case VK_DELETE:
                if (caret < edit_text.size()) edit_text.erase(caret, utf8_fwd(edit_text, caret) - caret), changed = true;
                break;
            case VK_RETURN: submit = true; break;
            case VK_ESCAPE: cancel = true; break;
            default: break;
            }
            continue;
        }
        if (c < 0x20 || c == 0x7F || (c >= 0x80 && c < 0xA0) || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) continue;
        std::string ch;
        utf8_put(ch, c);
        if (edit_text.size() + ch.size() > most) continue;
        edit_text.insert(caret, ch), caret += ch.size(), changed = true;
    }
    if (changed && wants(edit_key, MKWVK_UI_WANT_CHANGE)) post(edit_key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_TEXT, 0, 0, &edit_text);
    if (cancel) {
        end_edit(false);
    } else if (submit) {
        if (wants(edit_key, MKWVK_UI_WANT_SUBMIT)) post(edit_key, MKWVK_UI_EVENT_SUBMIT, MKWVK_UI_VALUE_TEXT, 0, 0, &edit_text);
        end_edit(true);
    }
}

/// Whether a control shows: all do but a List's row scrolled out of its view (its hit empty), which the focus reaches only
/// from the row beside it
bool shows(const Focusable& f) { return f.type != MKWVK_UI_LIST || (f.hit.w > 0 && f.hit.h > 0); }

int focused_index() {
    for (size_t i = 0; i < focusables.size(); i++)
        if (focusables[i].key == focus_node && focusables[i].item == focus_item) return (int)i;
    return -1;
}

void change_number(uint64_t key, double v) {
    if (wants(key, MKWVK_UI_WANT_CHANGE)) post(key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_NUMBER, v);
}

/// Left (dir -1) or Right (+1) on the focused control: 1 when it took it
bool adjust(const Focusable& f, int dir) {
    const int node = node_of(f.key);
    if (node < 0) return false;
    const MkwVkUiNode& n = snap->nodes[node];
    switch (n.type) {
    case MKWVK_UI_CHOICE: {
        const int v = (int)n.value + dir;
        if (v >= 0 && v < n.noptions) change_number(f.key, v);
        return true;
    }
    case MKWVK_UI_SLIDER: {
        const double hi = n.max > n.min ? n.max : n.min + 1, step = n.step > 0 ? n.step : (hi - n.min) / 20;
        const double v = std::clamp(n.value + dir * step, n.min, hi);
        if (v != n.value) change_number(f.key, v);
        return true;
    }
    case MKWVK_UI_TOGGLE:
        if ((dir > 0) != (n.value != 0) && wants(f.key, MKWVK_UI_WANT_CHANGE))
            post(f.key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_BOOL, dir > 0);
        return true;
    case MKWVK_UI_COMPARE: {   // (12) the divider a tenth across
        const double now = n.value;
        const double v = std::clamp(now + dir * 0.1, 0.0, 1.0);
        if (v != now) change_number(f.key, v);
        return true;
    }
    default:
        return false;
    }
}

/// (12) Delete on the focused input: its default asked for (onReset)
static void reset_input(const Focusable& f) {
    if (wants(f.key, MKWVK_UI_WANT_RESET)) post(f.key, MKWVK_UI_EVENT_RESET);
}

void activate(const Focusable& f) {
    const int node = node_of(f.key);
    if (node < 0) return;
    const MkwVkUiNode& n = snap->nodes[node];
    switch (n.type) {
    case MKWVK_UI_BUTTON:
        if (n.events & MKWVK_UI_WANT_PRESS) post(f.key, MKWVK_UI_EVENT_PRESS);
        break;
    case MKWVK_UI_TOGGLE:
        if (n.events & MKWVK_UI_WANT_CHANGE) post(f.key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_BOOL, n.value == 0);
        break;
    case MKWVK_UI_CHOICE:
        if (n.noptions) change_number(f.key, ((int)n.value + 1) % n.noptions);
        break;
    case MKWVK_UI_TEXT_INPUT: begin_edit(f.key, node); break;
    case MKWVK_UI_KEYBIND: listening = true, edit_key = f.key, edit_keys_until = prof_now() + 50000000LL; break;
    case MKWVK_UI_LIST:
        if (n.events & MKWVK_UI_WANT_PRESS) post(f.key, MKWVK_UI_EVENT_PRESS, MKWVK_UI_VALUE_NUMBER, f.item);
        break;
    case MKWVK_UI_TABS:
        if (!(n.flags & MKWVK_UI_FLAG_HAS_SELECTED)) tab_sel[f.key] = f.item;
        change_number(f.key, f.item);
        break;
    default: break;
    }
}

void focus_to(const Focusable& f) {
    set_focus(f.key, f.item, f.fkey);
    const int node = node_of(f.key);   // (a List's item chosen: its selection, as the menu's lists)
    if (node >= 0 && snap->nodes[node].type == MKWVK_UI_LIST && f.item >= 0) {
        const MkwVkUiNode& n = snap->nodes[node];   // (a CHANGE only when the selection moves: the mouse over it again is none)
        if (!(n.flags & MKWVK_UI_FLAG_HAS_SELECTED) || n.selected != f.item) change_number(f.key, f.item);
    }
}

/// The window being dragged follows the pointer (vx, vy, virtual px): its frame's top-left, or its bottom-right corner
void drag_to(float vx, float vy) {
    WinPlace& wp = win_place[drag.wk];
    const DrawnWindow* dw = nullptr;
    for (const DrawnWindow& w : drawn)
        if (w.wk == drag.wk) dw = &w;
    if (!dw) return;
    if (drag.part == modui::kTitle) {
        const float x = vx - drag.gx, y = vy - drag.gy;
        if (!wp.moved || x != wp.x || y != wp.y) wp.moved = true, wp.x = x, wp.y = y, drag.changed = true;
    } else {
        float w = vx - drag.gx - dw->vf.frame.x, body_h = vy - drag.gy - dw->vf.frame.y - modui::kTitleBar;
        modui::window_size_clamp(Rect{0, 0, drawn_w / drawn_scale, drawn_h / drawn_scale}, &w, &body_h);
        if (!wp.sized || w != wp.w || body_h != wp.body_h) wp.sized = true, wp.w = w, wp.body_h = body_h, drag.changed = true;
        if (!wp.moved) wp.moved = true, wp.x = dw->vf.frame.x, wp.y = dw->vf.frame.y;   // (its corner moves, not its place)
    }
}

/// The drag over: the mod hears where the window was dropped (onMove: its frame's top-left as drawn, kept on the screen)
/// or its new size (onResize: its width and its body's height)
void drag_end() {
    const Drag d = drag;
    drag = Drag{};
    const MkwVkUiSurface* sf = window_surface(d.wk);
    if (!d.changed || !sf) return;
    const DrawnWindow* dw = nullptr;
    for (const DrawnWindow& w : drawn)
        if (w.wk == d.wk) dw = &w;
    if (!dw) return;
    const uint64_t rk = key_of(sf->root);
    WinPlace& wp = win_place[d.wk];
    wp.x = dw->vf.frame.x, wp.y = dw->vf.frame.y;   // (where it is drawn: on the screen)
    if (d.part == modui::kTitle) {
        if (wants(rk, MKWVK_UI_WANT_MOVE)) post(rk, MKWVK_UI_EVENT_MOVE, MKWVK_UI_VALUE_POINT, wp.x, wp.y);
    } else if (wants(rk, MKWVK_UI_WANT_RESIZE)) {
        post(rk, MKWVK_UI_EVENT_RESIZE, MKWVK_UI_VALUE_SIZE, wp.w, wp.body_h);
    }
}

/// The pointer over the Canvas `over` (0: none) at (x, y), its own virtual px, with the mouse's presses and held buttons:
/// "leave" to the one it left, "move" at most 30 a second (the last place kept for the next), "down" and "up" of the left
/// button, each after the move it was at
void canvas_pointer(uint64_t over, float x, float y, uint32_t pressed, uint32_t held) {
    static const std::string kMove = "move", kDown = "down", kUp = "up", kLeave = "leave";
    static bool was_held = false;
    const bool released = was_held && !(held & HOS_MOUSE_LEFT);
    was_held = (held & HOS_MOUSE_LEFT) != 0;
    if (hover_canvas && hover_canvas != over) {
        if (wants(hover_canvas, MKWVK_UI_WANT_POINTER))
            post(hover_canvas, MKWVK_UI_EVENT_POINTER, MKWVK_UI_VALUE_POINTER, hover_x, hover_y, &kLeave);
        hover_canvas = 0, hover_pending = false;
    }
    if (!over || !wants(over, MKWVK_UI_WANT_POINTER)) return;
    if (over != hover_canvas || x != hover_x || y != hover_y) hover_pending = true;
    hover_canvas = over, hover_x = x, hover_y = y;
    const int64_t t = prof_now();
    const bool button = (pressed & HOS_MOUSE_LEFT) || released;
    if (hover_pending && (button || t - hover_sent >= kPointerEvery)) {
        post(over, MKWVK_UI_EVENT_POINTER, MKWVK_UI_VALUE_POINTER, x, y, &kMove);
        hover_sent = t, hover_pending = false;
    }
    if (pressed & HOS_MOUSE_LEFT) post(over, MKWVK_UI_EVENT_POINTER, MKWVK_UI_VALUE_POINTER, x, y, &kDown);
    if (released) post(over, MKWVK_UI_EVENT_POINTER, MKWVK_UI_VALUE_POINTER, x, y, &kUp);
}

/// wk given the input ("" none: the game has it back), brought to the front
void focus_window(const std::string& wk) {
    if (wk == focus_win) return;
    if (editing) end_edit(false);
    listening = false;
    set_focus(0, -1, "");
    focus_win = wk;
    if (wk.empty()) return;
    window_order.erase(std::remove(window_order.begin(), window_order.end(), wk), window_order.end());
    window_order.push_back(wk);
}

/// The player closed wk (its close box, Esc, the controller's back): hidden here at once, whatever the mod does, and the
/// input back to the game; the host hides it too when the event reaches it, then the mod hears it (a notice)
void close_window(const std::string& wk) {
    const MkwVkUiSurface* s = window_surface(wk);
    if (!s || closing.count(wk)) return;
    if (wk == focus_win) focus_window("");
    post((uint64_t)snap->mods[s->mod].serial << 32 | snap->nodes[s->root].id, MKWVK_UI_EVENT_CLOSE);
    closing.insert(wk);
    if (wk == debug_back) {   // (a debug page opened from the Mods tab: back to its page there, vk_menu.cpp)
        debug_back.clear();
        menu_mods_debug_closed(snap->mods[s->mod].id);
    }
}

/// The windows' places told to the window's thread when they changed (MKWVK_UI_RECT_MSG): where a click while no menu has
/// the mouse is the renderer's. None while the menu is open (it has every click then) or nothing is drawn
void post_rects(bool menu_open) {
    std::vector<int64_t> now;
    if (!menu_open && drawn_w > 0 && drawn_h > 0)
        for (auto it = drawn.rbegin(); it != drawn.rend() && now.size() < MKWVK_UI_RECTS; ++it) {
            if (closing.count(it->wk)) continue;
            const Rect& r = it->px.frame;
            const auto fx = [&](float v) { return (int)std::clamp(v / drawn_w * 65535.0f, 0.0f, 65535.0f); };
            const auto fy = [&](float v) { return (int)std::clamp(v / drawn_h * 65535.0f, 0.0f, 65535.0f); };
            now.push_back(MKWVK_UI_RECT_PACK(fx(r.x), fy(r.y), fx(r.x + r.w), fy(r.y + r.h)));
        }
    if (now == rects_told || !app_window()) return;
    rects_told = now;
    if (now.empty()) PostMessageA(app_window(), MKWVK_UI_RECT_MSG, 0, 0);
    for (size_t i = 0; i < now.size(); i++)
        PostMessageA(app_window(), MKWVK_UI_RECT_MSG, (WPARAM)(i | now.size() << 8), (LPARAM)now[i]);
}

}  // namespace

// ((longshot) UI2's windows count as mod windows here: the game gets no input while one has the focus, the mouse stays
// let go, and its text field has take_text: vk_ui2.h)
bool modui_captures_input() { return captures.load(std::memory_order_relaxed) || ui2_captures_input(); }
int modui_pointer_read(MkwVkPointer* out) {
    if (pointer_read >= 0 && out) *out = pointer_seen;
    return pointer_read;
}
/// (12) The focused window leaves the game its input (passInput): its clicks are its own, the keys and the controller the game's
static bool focus_passes_input() {
    const MkwVkUiSurface* s = focus_win.empty() ? nullptr : window_surface(focus_win);
    return s && s->root >= 0 && (snap->nodes[s->root].flags & MKWVK_UI_FLAG_PASS_INPUT);
}
bool modui_window_focused() { return (snap && !focus_win.empty() && !focus_passes_input()) || ui2_window_focused(); }
bool modui_own_focus() { return snap && !focus_win.empty(); }
bool modui_owns_text() { return text_owned.load(std::memory_order_relaxed) || ui2_owns_text(); }

bool modui_shown() {
    if (!snap) return false;
    for (uint32_t i = 0; i < snap->nsurfaces; i++)
        if (snap->surfaces[i].kind == MKWVK_UI_SURFACE_HUD ||
            (snap->surfaces[i].kind == MKWVK_UI_SURFACE_WORLD && snap->surfaces[i].visible) ||
            (is_window(snap->surfaces[i]) && !closing.count(window_key(snap->surfaces[i]))))
            return true;
    return false;
}

/// Whether the shoulder buttons switch the focused window's Tabs rather than move to the next window open: in a fullscreen
/// window (it covers the others), or when no other window is open
bool tabs_by_shoulders() {
    const MkwVkUiSurface* sf = window_surface(focus_win);
    if (sf && sf->fullscreen) return true;
    int open = 0;
    for (const std::string& wk : window_order) open += window_surface(wk) && !closing.count(wk) ? 1 : 0;
    return open <= 1;
}

/// The shoulders in a window with Tabs (tabs_by_shoulders): the Tabs that holds the focused control, else the first one
/// shown, to its tab before (dir -1) or after (1), round at the ends, as a click on that tab's title. False: none shown
bool shoulder_tabs(int dir) {
    uint64_t tabs = 0;
    const int node = node_of(focus_node);
    for (int p = node >= 0 ? snap->nodes[node].parent : -1; p >= 0 && !tabs; p = snap->nodes[p].parent)
        if (snap->nodes[p].type == MKWVK_UI_TABS) tabs = key_of(p);
    if (node >= 0 && snap->nodes[node].type == MKWVK_UI_TABS) tabs = focus_node;
    for (const Focusable& f : focusables)
        if (!tabs && f.type == MKWVK_UI_TABS) tabs = f.key;
    const int t = tabs ? node_of(tabs) : -1;
    if (t < 0) return false;
    const MkwVkUiNode& n = snap->nodes[t];
    int count = 0, shown = 0;
    for (int ch = n.first; ch >= 0; ch = snap->nodes[ch].next) count++;
    if (count < 2) return true;
    if (n.flags & MKWVK_UI_FLAG_HAS_SELECTED) shown = n.selected;
    else if (const auto it = tab_sel.find(tabs); it != tab_sel.end()) shown = it->second;
    const int to = ((std::clamp(shown, 0, count - 1) + dir) % count + count) % count;
    for (const Focusable& f : focusables)   // (the focus to its title, when the focus was on the strip: it follows)
        if (f.key == tabs && f.item == to && focus_node == tabs) set_focus(f.key, f.item, f.fkey);
    if (!(n.flags & MKWVK_UI_FLAG_HAS_SELECTED)) tab_sel[tabs] = to;
    change_number(tabs, to);
    return true;
}

// doc: docs/dev/reference/architecture.md#mod-ui-in-the-renderer (rules 1 and 2: the snapshot until the next call; nothing without one)
void modui_tick() {
    pointer_read = -1;   // ((longshot) UI2: not read yet this present)
    if (!host || host->version < 52 || !host->ui_snapshot) return;   // (gate 5: with no mod UI, this call returns NULL)
    const MkwVkUiSnapshot* s = host->ui_snapshot();
    snap = s && s->version == MKWVK_UI_SNAPSHOT_VERSION ? s : nullptr;
    if (!snap) {
        if (captures.load(std::memory_order_relaxed) || editing) end_edit(false), captures.store(false), listening = false;
        if (snap_serial) {   // (the mods' UI gone, after one: nothing of it kept, so the next snapshot is adopted afresh)
            snap_serial = 0;
            by_key.clear(), scroll_px.clear(), reveal_seen.clear(), follow_most.clear(), tab_sel.clear(), layout_sent.clear();
            image_at.clear(), textures_keep(nullptr);
            window_order.clear(), window_opened.clear(), closing.clear(), cascade_slot.clear(), win_place.clear();
            debug_back.clear(), debug_mods.clear();
            drag = Drag{}, canvases.clear(), hover_canvas = 0, hover_pending = false;
            focus_win.clear(), focus_node = 0, focus_item = -1, focus_fkey.clear();
        }
        drawn.clear();
        post_rects(false);   // (no window for the window's thread to hand a click to; the mouse goes back with captures)
        if (!occlusion.empty()) occlusion.clear(), world_depth_publish({});   // (nothing tested from now on)
        if (scene_last) occlusion_present++, scene_none();   // (nothing in the scene either, and its atlas let go in time)
        return;
    }
    // (a snapshot of moved World points only has the last one's trees: the same nodes at the same indexes)
    if (snap->layout != snap_serial) snap_serial = snap->layout, adopt();
    thumbs_tick();   // (the thumbnails asked for: copied at a later present)
    occlusion_tick();   // (the World roots' depth test: what to copy at the next upscale, what the last copy said)
    if (!focus_win.empty() && (!window_surface(focus_win) || closing.count(focus_win))) focus_window("");
    const bool menu_open = menu_is_open();
    post_rects(menu_open);
    if (menu_open) {   // (the menu has every input, and the mouse: a window keeps its focus for after)
        captures.store(false, std::memory_order_relaxed);
        win_keys_for = "?";   // (the player may set the mods' keys there: read again after)
        if (!drag.wk.empty()) drag_end();
        canvas_pointer(0, 0, 0, 0, 0);
        if (editing) end_edit(false);
        listening = false;
        return;
    }
    // the mouse, first: a click on a window gives it the input (its close box closes it, focused or not), and one outside
    // every window gives the input back to the game (the windows stay open). A window without the focus gets its clicks
    // only: the window's thread hands them here by the places post_rects told it, the game keeps the rest
    MkwVkPointer ptr{};
    int mx = -1, my = -1;
    bool pointer = false, click_taken = false;
    if (host->pointer && (!focus_win.empty() || !drawn.empty()))   // ((longshot) UI2 reads what was read here: modui_pointer_read)
        pointer_read = host->pointer(&ptr) ? 1 : 0, pointer_seen = ptr;
    if (pointer_read > 0) {
        pointer = true;
        menu_hit::to_image(ptr.x, ptr.y, ptr.width, ptr.height, (int)dev.swap_extent.width, (int)dev.swap_extent.height, &mx, &my);
        if (ptr.pressed & (HOS_MOUSE_LEFT | HOS_MOUSE_RIGHT | HOS_MOUSE_MIDDLE)) {
            std::vector<modui::WindowFrame> frames;
            for (const DrawnWindow& w : drawn) frames.push_back(w.px);
            int part = modui::kOutside;
            const int at = modui::window_at(frames, (float)mx, (float)my, &part);
            const std::string wk = at >= 0 ? drawn[(size_t)at].wk : "";
            if (at < 0 || closing.count(wk)) {
                focus_window("");
                click_taken = true;
            } else if (part == modui::kClose && (ptr.pressed & HOS_MOUSE_LEFT)) {
                close_window(wk);
                click_taken = true;
            } else {
                const MkwVkUiSurface* hit = window_surface(wk);
                if ((part == modui::kTitle || part == modui::kResize) && (ptr.pressed & HOS_MOUSE_LEFT) &&
                    !(hit && hit->fullscreen)) {
                    // (its title bar drags it, its grip resizes it: the pointer's offset from what it holds; a fullscreen
                    // one stays, and has no grip)
                    const modui::WindowFrame& f = drawn[(size_t)at].vf;
                    const float vx = ((float)mx - drawn_ox) / drawn_scale, vy = ((float)my - drawn_oy) / drawn_scale;
                    drag = Drag{wk, part, part == modui::kTitle ? vx - f.frame.x : vx - (f.frame.x + f.frame.w),
                                part == modui::kTitle ? vy - f.frame.y : vy - (f.frame.y + f.frame.h), false};
                    click_taken = true;
                }
                if (wk != focus_win) {
                    focus_window(wk);
                    click_taken = true;
                }
            }
        }
    }
    if (!drag.wk.empty()) {   // (a drag goes on while the left button is held, then the mod hears where it ended)
        if (pointer && (ptr.held & HOS_MOUSE_LEFT) && window_surface(drag.wk) && !closing.count(drag.wk)) {
            drag_to(((float)mx - drawn_ox) / drawn_scale, ((float)my - drawn_oy) / drawn_scale);
            click_taken = true;
        } else {
            drag_end();
        }
    }
    const bool want = !focus_win.empty();
    captures.store(want, std::memory_order_relaxed);
    {   // a Canvas's pointer: the one it is over in the focused window, while nothing else has the pointer
        uint64_t over = 0;
        float cx = 0, cy = 0;
        if (want && pointer && !click_taken)
            for (auto it = canvases.rbegin(); it != canvases.rend(); ++it)   // (the last drawn: the one in front)
                if (mx >= it->hit.x && mx < it->hit.x + it->hit.w && my >= it->hit.y && my < it->hit.y + it->hit.h) {
                    over = it->key, cx = ((float)mx - it->r.x) / drawn_scale, cy = ((float)my - it->r.y) / drawn_scale;
                    break;
                }
        canvas_pointer(over, cx, cy, pointer ? ptr.pressed : 0u, pointer ? ptr.held : 0u);
    }
    if (!want) {
        if (editing) end_edit(false);
        listening = false;
        win_keys_for = "?";
        return;
    }
    // the keys: taken from the window's queue, so the menu never sees them (Esc closes the window, not opens the menu)
    auto key = [](int vk) { return host->take_key_press && host->take_key_press(vk) != 0; };
    // (the keys its mod binds, read as the window takes the input: the press that opened it, by one of them, dropped)
    if (focus_win != win_keys_for) {
        const MkwVkUiSurface* fs = window_surface(focus_win);
        menu_mod_keys(fs ? snap->mods[fs->mod].id : nullptr, &win_keys);
        win_keys_for = focus_win;
        for (int vk : win_keys)
            if (modui::mod_key_closes(vk)) (void)key(vk);
    }
    // (12: a passInput window takes no key and no button: they stay the game's; its clicks are its own, below)
    const bool pass = focus_passes_input() && !editing && !listening;
    const bool k_up = !pass && key(VK_UP), k_down = !pass && key(VK_DOWN), k_left = !pass && key(VK_LEFT),
               k_right = !pass && key(VK_RIGHT);
    bool k_enter = !pass && key(VK_RETURN), k_esc = !pass && key(VK_ESCAPE);
    const bool k_tab = !pass && key(VK_TAB);
    // (the keyboard's state as the system has it: only while a window of the game's is the one in front, or a key held in
    // another program would read as the game's)
    HWND fg = GetForegroundWindow();   // (a window of this process in front: the menu's own test, vk_menu.cpp)
    DWORD fg_pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &fg_pid);
    const bool front = fg && fg_pid == GetCurrentProcessId();
    auto held = [front](int vk) { return front && (GetAsyncKeyState(vk) & 0x8000) != 0; };
    if (edit_keys_until && (prof_now() < edit_keys_until || held(VK_RETURN) || held(VK_ESCAPE)))
        k_enter = k_esc = false;
    else edit_keys_until = 0;
    const bool shift = held(VK_SHIFT);
    // the controller: its D-pad, and the buttons A and B are bound to (as the menu), the shoulders between windows
    static uint32_t pad_held = 0;
    const uint32_t raw = host->pad_raw ? host->pad_raw() : 0, press = pass ? 0 : raw & ~pad_held;
    pad_held = raw;
    int confirm = menu_keys::kSouth, back = menu_keys::kEast;
    if (host->binding) menu_keys::confirm_back(host->binding(HOS_BIND_PAD, HOS_SW_A, 0), host->binding(HOS_BIND_PAD, HOS_SW_B, 0), &confirm, &back);
    const int paste_button = menu_keys::paste(confirm, back);
    auto pad = [&](int p) { return (press >> p & 1) != 0; };
    bool up = k_up || pad(HOS_PAD_UP), down = k_down || pad(HOS_PAD_DOWN), left = k_left || pad(HOS_PAD_LEFT),
         right = k_right || pad(HOS_PAD_RIGHT);
    {   // (held: repeated after 0.35 s, 12 a second, as the menu's)
        static int64_t since[4], next[4];
        const int pads[4] = {HOS_PAD_UP, HOS_PAD_DOWN, HOS_PAD_LEFT, HOS_PAD_RIGHT};
        bool* dirs[4] = {&up, &down, &left, &right};
        const int64_t t = prof_now();
        for (int i = 0; i < 4; i++) {
            if (!(raw >> pads[i] & 1)) { since[i] = 0; continue; }
            if (!since[i]) { since[i] = t, next[i] = t + 350000000LL; continue; }
            if (t >= next[i]) *dirs[i] = true, next[i] = t + 83000000LL;
        }
    }
    const bool ok = k_enter || pad(confirm), cancel = k_esc || pad(back);
    // (one of its mod's own keys: it closes the window, as the key that opened it; while a Keybind waits, it is the key
    // bound, so it is left for that; while a field is typed into, taken and dropped, the field's text has it)
    bool own = false;
    if (!listening)
        for (int vk : win_keys)
            if (modui::mod_key_closes(vk) && key(vk)) own = true;
    const modui::WindowStep step = modui::window_step(editing, listening, cancel, own);
    if (editing) {   // (a text field has the keyboard: its keys come as text, the controller's confirm and back end it,
                     // kStepEndEdit: Esc or back ends it, the window stays)
        edit_tick(pad(confirm), pad(back), pad(paste_button));
        return;
    }
    if (listening) {   // (a Keybind waits for a key: the first one pressed, Esc or back to give up)
        if (step == modui::kStepStopListening) {
            listening = false;
            return;
        }
        const int ln = node_of(edit_key);
        if (ln >= 0 && (snap->nodes[ln].flags & MKWVK_UI_FLAG_PAD)) {   // (12: a gamepad's button, by its Switch name)
            if (const char* name = modui_pad_button_name(press)) {
                const std::string t = name;
                if (wants(edit_key, MKWVK_UI_WANT_CHANGE)) post(edit_key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_TEXT, 0, 0, &t);
                listening = false;
            }
            return;
        }
        for (int vk = 0x08; vk <= 0xFE; vk++) {
            if (vk == VK_ESCAPE || vk == 0x70 /* F1: the menu's */ || vk == 0x2D /* Insert: the menu's */) continue;
            const char* name = key_name(vk);
            // (the keys taken above for the window's own use count as pressed here)
            const bool taken = (vk == VK_UP && k_up) || (vk == VK_DOWN && k_down) || (vk == VK_LEFT && k_left) ||
                               (vk == VK_RIGHT && k_right) || (vk == VK_RETURN && k_enter) || (vk == VK_TAB && k_tab);
            if (!name || !(taken || key(vk))) continue;
            const std::string t = name;
            if (wants(edit_key, MKWVK_UI_WANT_CHANGE)) post(edit_key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_TEXT, 0, 0, &t);
            listening = false;
            break;
        }
        return;
    }
    // the mouse in the focused window: over a control focuses it, a click activates it (a Slider's track sets it), a right
    // click closes the window (as back), the wheel scrolls
    if (pointer && !click_taken) {   // (the click that gave it the focus: nothing more; its controls are drawn next)
        static int last_x = -1, last_y = -1;
        const bool moved = mx != last_x || my != last_y;
        last_x = mx, last_y = my;
        auto inside = [&](const Rect& r) { return mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h; };
        for (const Focusable& f : focusables)
            if (inside(f.hit)) {
                if (moved || ptr.pressed) focus_to(f);
                if (ptr.pressed & HOS_MOUSE_LEFT) {
                    const int node = node_of(f.key);
                    if (node >= 0 && f.type == MKWVK_UI_COMPARE && f.t1 > f.t0) {   // (12: the divider to the click)
                        change_number(f.key, std::clamp((mx - f.t0) / (f.t1 - f.t0), 0.0f, 1.0f));
                    } else if (node >= 0 && f.type == MKWVK_UI_SLIDER && f.t1 > f.t0 && mx >= f.t0 - 8 && mx <= f.t1 + 8) {
                        const MkwVkUiNode& n = snap->nodes[node];
                        const double hi = n.max > n.min ? n.max : n.min + 1, step = n.step > 0 ? n.step : 0;
                        double v = n.min + (hi - n.min) * std::clamp((mx - f.t0) / (f.t1 - f.t0), 0.0f, 1.0f);
                        if (step > 0) v = n.min + std::round((v - n.min) / step) * step;
                        change_number(f.key, std::clamp(v, n.min, hi));
                    } else if (f.type == MKWVK_UI_CHOICE) {
                        adjust(f, mx < f.r.x + f.r.w * 0.775f ? -1 : 1);   // (its value cell's halves, as the menu's)
                    } else {
                        edit_by_pad = false, activate(f);   // (a click: the keyboard is there)
                    }
                }
                break;
            }
        if (ptr.pressed & HOS_MOUSE_RIGHT) {
            close_window(focus_win);
            return;
        }
        if (ptr.wheel)
            for (auto it = scrollables.rbegin(); it != scrollables.rend(); ++it)   // (the innermost under the cursor)
                if (inside(it->r)) {
                    scroll_px[it->key] = std::clamp((scroll_px.count(it->key) ? scroll_px[it->key] : 0) -
                                                    (float)ptr.wheel * 3 * modui::kRowH / 2, 0.0f, it->most);
                    break;
                }
    }
    if (step == modui::kStepClose) {   // (Back, or its mod's own key: the window closes, onClose a notice)
        close_window(focus_win);
        return;
    }
    // (the shoulders: a fullscreen window's tabs, or a lone window's; else the next window open, the player is in the mods'
    // windows. PageUp and PageDown switch the tabs from the keyboard)
    const bool pg_up = key(VK_PRIOR), pg_down = key(VK_NEXT);
    if ((pg_up || pg_down) && !pad(HOS_PAD_LSHOULDER) && !pad(HOS_PAD_RSHOULDER)) {
        shoulder_tabs(pg_down ? 1 : -1);
        return;
    }
    if ((pad(HOS_PAD_LSHOULDER) || pad(HOS_PAD_RSHOULDER)) && tabs_by_shoulders() && shoulder_tabs(pad(HOS_PAD_RSHOULDER) ? 1 : -1))
        return;
    if (pad(HOS_PAD_LSHOULDER) || pad(HOS_PAD_RSHOULDER)) {
        std::vector<std::string> can;
        for (const std::string& wk : window_order)
            if (window_surface(wk) && !closing.count(wk)) can.push_back(wk);
        // (in a fixed order, their cascade places: the front one changes with each move, so it is no order to move in)
        std::stable_sort(can.begin(), can.end(), [](const std::string& a, const std::string& b) { return cascade_slot[a] < cascade_slot[b]; });
        if (can.size() > 1) {
            auto it = std::find(can.begin(), can.end(), focus_win);
            const size_t at = it == can.end() ? 0 : (size_t)(it - can.begin());
            focus_window(can[(at + (pad(HOS_PAD_RSHOULDER) ? 1 : can.size() - 1)) % can.size()]);
        }
        return;
    }
    const int cur = focused_index();
    if (cur >= 0 && (left || right) && adjust(focusables[(size_t)cur], left ? -1 : 1)) left = right = false;
    if (cur >= 0 && ok) edit_by_pad = !k_enter, activate(focusables[(size_t)cur]);
    if (k_tab && !focusables.empty()) {   // (Tab and Shift+Tab: the controls in reading order)
        const int n = (int)focusables.size();
        focus_to(focusables[(size_t)(((cur < 0 ? (shift ? 0 : -1) : cur) + (shift ? n - 1 : 1)) % n)]);
    }
    if (up || down || left || right) {   // (a List's rows one by one, past its view too: modui::nav_focus)
        std::vector<modui::NavItem> items;
        for (const Focusable& f : focusables)
            items.push_back(modui::NavItem{f.r, shows(f), f.type == MKWVK_UI_LIST ? f.key : 0, f.item});
        const int to = modui::nav_focus(items, cur, up ? 0 : down ? 1 : left ? 2 : 3);
        if (to >= 0) focus_to(focusables[(size_t)to]);
    }
}

/// A World root of occlude "depth" laid out and drawn into its cell of the labels' atlas (taken, or kept while its size fits),
/// and listed for the world layer (scene_out) where it stands: its point, as high as it is drawn over the picture now (px at
/// 1080 lines of the picture: the same at any distance) or its metres in the world. False: no cell for it (the atlas full, or
/// it is larger than a cell can be), and it is drawn over the picture instead, tested at its point as "hide"
static bool scene_label(Draw& d, modui::Layout& lay, const MkwVkUiSurface& sf, const Rect& pic, float max_w,
                        const WorldLabelAtlas& atlas) {
    namespace wl = world_layer;
    float w = 0, h = 0;
    lay.measure(sf.root, max_w, -1, &w, &h);
    const uint64_t key = key_of(sf.root);
    const float tw = w * d.scr.scale, th = h * d.scr.scale;   // (texels: drawn at the size it is drawn at over the picture)
    if (!(tw >= 1) || !(th >= 1)) return true;   // (nothing to draw)
    SceneLabel& L = scene_labels[key];
    if (!wl::Atlas::keeps(L.cell, (int)std::ceil(tw), (int)std::ceil(th))) {
        scene_atlas.give(L.cell, occlusion_present);
        L.cell = scene_atlas.take((int)std::ceil(tw), (int)std::ceil(th), occlusion_present);
    }
    if (!L.cell.ok()) {
        scene_labels.erase(key);
        static bool told = false;
        if (!told)
            told = true, logf("vk: mods' World roots drawn in the scene: one found no room in their atlas (%d at most, %d x %d): "
                              "drawn over the picture instead; said once", wl::Atlas::kLabels, wl::Atlas::kW, wl::Atlas::kH);
        return false;
    }
    L.seen = occlusion_present;
    const float cx = (float)(L.cell.x + wl::Atlas::kPad), cy = (float)(L.cell.y + wl::Atlas::kPad);   // (texels)
    const Rect cell{((float)L.cell.x - d.scr.ox) / d.scr.scale, ((float)L.cell.y - d.scr.oy) / d.scr.scale,
                    (float)L.cell.w / d.scr.scale, (float)L.cell.h / d.scr.scale};
    lay.place(sf.root, Rect{(cx - d.scr.ox) / d.scr.scale, (cy - d.scr.oy) / d.scr.scale, w, h}, cell);
    Draw into = d;
    into.k.d = scene_list;
    draw_node(into, sf.root, ui::kInk, true);
    wl::Label l{};
    std::memcpy(l.point, sf.point, sizeof l.point);
    l.in_metres = sf.metres > 0;
    l.height = l.in_metres ? sf.metres : wl::label_px_1080(h, d.scr.scale, pic.h);
    l.aspect = w / h;
    l.uv[0] = cx / (float)atlas.w, l.uv[1] = cy / (float)atlas.h, l.uv[2] = (cx + tw) / (float)atlas.w, l.uv[3] = (cy + th) / (float)atlas.h;
    l.alpha = std::clamp(sf.alpha, 0.0f, 1.0f), l.depth = sf.depth;
    scene_out.push_back(l);
    return true;
}

// The key of a layout's measures: the snapshot (its serial), the text's scale and the tabs shown (FNV-1a over them)
static uint64_t memo_key_of(uint64_t serial, float scale, const std::vector<int>& tabs) {
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h](const void* p, size_t n) {
        for (size_t i = 0; i < n; i++) h = (h ^ ((const unsigned char*)p)[i]) * 1099511628211ull;
    };
    mix(&serial, sizeof serial), mix(&scale, sizeof scale);
    if (!tabs.empty()) mix(tabs.data(), tabs.size() * sizeof tabs[0]);
    return h;
}

void modui_draw(ui::Ctx& c, bool menu_open) {
    if (!snap || !snap->nsurfaces) return;
    // (this tree: the HUD layout is the Widescreen system mod's setting, read through the game side)
    const modui::Screen scr = modui::screen_for(c.w, c.h, host && host->game_setting_get && host->game_setting_get("hud_layout") == 1);
    drawn_scale = scr.scale;
    float scale = scr.scale;
    const modui::TextMeasure tm{&scale, measure_text};
    std::vector<float> scroll(snap->nnodes, 0.0f);
    std::vector<int> tabs(snap->nnodes, 0);
    for (uint32_t i = 0; i < snap->nnodes; i++) {
        const uint64_t k = key_of((int)i);
        if (const auto it = scroll_px.find(k); it != scroll_px.end()) scroll[i] = it->second;
        if (const auto it = tab_sel.find(k); it != tab_sel.end()) tabs[i] = it->second;
        if (snap->nodes[i].flags & MKWVK_UI_FLAG_FOLLOW_END) {   // (follow="end": at its end last time, at its end now)
            const auto most = follow_most.find(k);
            scroll[i] = modui::follow_offset(true, scroll[i], most == follow_most.end() ? -1.0f : most->second);
        }
    }
    // (what measure found, kept across presents while the snapshot, the text's scale and the tabs shown are the same:
    // modui::MeasureMemo; placing is then one walk of the tree a present)
    static modui::MeasureMemo memo;
    const uint64_t memo_key = memo_key_of(snap_serial, scale, tabs);
    if (!memo.valid || memo.key != memo_key) memo.reset(snap->nnodes, memo_key);
    modui::Layout lay(*snap, tm, modui::Inputs{scroll.data(), tabs.data()}, &memo);
    Draw d{c, scr, &lay, false, false};
    d.k.s = scr.scale * 1.5f;   // (the menu's points: 720 to the height, 1080 virtual px)
    // World roots: over the game's picture, under the HUD, display only (never a focusable), farther ones first; each
    // centred above the point the host projected for this frame (MkwVkUiSurface.fx, fy: fractions of the picture, placed
    // as the present places the picture), faded by its alpha
    {
        std::vector<int> worlds;
        for (uint32_t i = 0; i < snap->nsurfaces; i++)
            if (snap->surfaces[i].kind == MKWVK_UI_SURFACE_WORLD && snap->surfaces[i].visible) worlds.push_back((int)i);
        if (!worlds.empty()) {
            std::stable_sort(worlds.begin(), worlds.end(),
                             [](int a, int b) { return snap->surfaces[a].depth > snap->surfaces[b].depth; });
            const Rect pic = modui::picture_rect(c.w, c.h, host && host->aspect_ratio ? host->aspect_ratio() : 0.0f);
            const Rect whole{-scr.ox / scr.scale, -scr.oy / scr.scale, c.w / scr.scale, c.h / scr.scale};
            // (behind the scene's depth: its mode's target, eased over the presents, vk_world_depth.h)
            static auto last = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            const float dt = std::min(0.25f, std::chrono::duration<float>(now - last).count());
            last = now;
            // (occlude "depth": drawn in the scene, into the world layer's atlas, each a cell of it; published below)
            WorldLabelAtlas atlas{};
            bool scene = false;
            for (int i : worlds) scene |= snap->surfaces[i].occlude == MKWVK_UI_OCCLUDE_DEPTH;
            if (scene) {
                if (scene_gen_queued && ui::offscreen_drawn()) scene_gen_drawn = scene_gen_queued;   // (the last frame's is in)
                scene_gen_queued = 0;
                scene = world_labels_atlas(ui::overlay_format(), &atlas);
            }
            if (scene) {
                if (atlas.generation != scene_gen) scene_labels.clear(), scene_atlas.clear(), scene_gen = atlas.generation;
                if (!scene_list) scene_list = IM_NEW(ImDrawList)(ImGui::GetDrawListSharedData());
                scene_list->_ResetForNewFrame();
                scene_list->PushTexture(ImGui::GetIO().Fonts->TexRef);
                scene_list->PushClipRect(ImVec2(0, 0), ImVec2((float)atlas.w, (float)atlas.h), false);
                scene_out.clear();
                scene_last = occlusion_present;
            }
            for (int i : worlds) {
                const MkwVkUiSurface& sf = snap->surfaces[i];
                if (scene && sf.occlude == MKWVK_UI_OCCLUDE_DEPTH && scene_label(d, lay, sf, pic, std::min(whole.w, 960.0f), atlas))
                    continue;   // (drawn in the scene)
                float occluded_by = 1.0f;
                const uint8_t mode = sf.occlude == MKWVK_UI_OCCLUDE_DEPTH ? (uint8_t)MKWVK_UI_OCCLUDE_HIDE : sf.occlude;
                if (mode != MKWVK_UI_OCCLUDE_NONE)
                    if (const auto it = occlusion.find(key_of(sf.root)); it != occlusion.end()) {
                        Occlusion& o = it->second;
                        o.factor = world_depth::ease(o.factor, world_depth::target((world_depth::Mode)mode, occlusion_share(o)), dt);
                        occluded_by = o.factor;
                    }
                if (std::clamp(sf.alpha, 0.0f, 1.0f) * occluded_by < 0.004f) continue;   // (wholly behind the scene: not drawn)
                float w = 0, h = 0;
                lay.measure(sf.root, std::min(whole.w, 960.0f), -1, &w, &h);
                // (metres: its height in the world, smaller the farther it is; drawn at its own size, then scaled about its
                // point: its vertices and its clips, the ones it added to the frame's draw list)
                const float k = modui::world_scale(sf.metres_px, h);
                if (k <= 0) continue;   // (too small to see)
                lay.place(sf.root, modui::world_place(scr, pic, sf.fx, sf.fy, w, h), whole);
                const int v0 = c.d->VtxBuffer.Size, c0 = c.d->CmdBuffer.Size;
                draw_node(d, sf.root, ui::kInk, true);
                if (k != 1.0f) {
                    const ImVec2 o(pic.x + sf.fx * pic.w, pic.y + sf.fy * pic.h);   // (its point, pixels: world_place's)
                    const auto at = [&](float x, float y) { return ImVec2(o.x + (x - o.x) * k, o.y + (y - o.y) * k); };
                    for (int v = v0; v < c.d->VtxBuffer.Size; v++) c.d->VtxBuffer[v].pos = at(c.d->VtxBuffer[v].pos.x, c.d->VtxBuffer[v].pos.y);
                    for (int i = c0; i < c.d->CmdBuffer.Size; i++) {   // (its own clips: what it drew stays inside them)
                        ImVec4& r = c.d->CmdBuffer[i].ClipRect;
                        const ImVec2 a = at(r.x, r.y), b = at(r.z, r.w);
                        r = ImVec4(a.x, a.y, b.x, b.y);
                    }
                }
                const float alpha = std::clamp(sf.alpha, 0.0f, 1.0f) * occluded_by;
                if (alpha < 0.999f)
                    for (int v = v0; v < c.d->VtxBuffer.Size; v++) {
                        ImU32& col = c.d->VtxBuffer[v].col;
                        const ImU32 a = (ImU32)((float)((col >> IM_COL32_A_SHIFT) & 0xff) * alpha + 0.5f);
                        col = (col & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
                    }
            }
            if (scene) {
                for (auto it = scene_labels.begin(); it != scene_labels.end();)   // (roots not drawn now: their cells let go)
                    if (it->second.seen != occlusion_present) scene_atlas.give(it->second.cell, occlusion_present), it = scene_labels.erase(it);
                    else ++it;
                const bool fresh = scene_gen_drawn != atlas.generation;   // (never drawn into: UNDEFINED, nothing to show yet)
                if (!scene_out.empty()) ui::offscreen(scene_list, atlas.image, atlas.view, atlas.w, atlas.h, fresh), scene_gen_queued = atlas.generation;
                world_labels_publish(scene_out.data(), fresh ? 0 : scene_out.size(), atlas.generation);
            }
        }
    }
    // the HUD: each region's roots stacked in load order, never over each other
    for (int region = 0; region < MKWVK_UI_REGION_COUNT; region++) {
        std::vector<int> roots, anchors;
        std::vector<Rect> sizes;
        float margin = 0;
        for (uint32_t i = 0; i < snap->nsurfaces; i++) {
            const MkwVkUiSurface& s = snap->surfaces[i];
            if (s.kind != MKWVK_UI_SURFACE_HUD || s.region != region) continue;
            margin = std::max(margin, s.margin);
            roots.push_back(s.root), anchors.push_back(s.anchor);
        }
        if (roots.empty()) continue;
        const Rect cell = modui::hud_cell(region, scr.v, margin);
        for (int r : roots) {
            float w = 0, h = 0;
            lay.measure(r, cell.w, -1, &w, &h);
            sizes.push_back(Rect{0, 0, std::min(w, cell.w), h});   // (a root's own width never past its cell: the screen)
        }
        const std::vector<Rect> at = modui::hud_stack(region, cell, sizes, anchors, modui::kHudGap);
        for (size_t i = 0; i < roots.size(); i++) {
            lay.place(roots[i], at[i], cell);
            draw_node(d, roots[i], ui::kInk, true);
        }
    }
    // the windows, back to front: a frame with the game's title bar (the mod's name, never the mod's own), its body scrolling
    focusables.clear(), scrollables.clear(), canvases.clear();
    settings_focused = false;   // (a settings page drawn focused after this, by the menu, takes them: modui_draw_settings)
    drawn.clear();
    drawn_w = c.w, drawn_h = c.h;
    drawn_ox = scr.ox, drawn_oy = scr.oy;
    const char* status_help = nullptr;   // (a focused fullscreen window's: its status bar (pixels) and its control's help)
    Rect status_bar{};
    bool window_tabs = false;            // (the focused window shows a Tabs: the shoulders switch it)
    for (const std::string& wk : window_order) {
        const MkwVkUiSurface* sf = window_surface(wk);
        if (!sf || closing.count(wk)) continue;
        const MkwVkUiNode& root = snap->nodes[sf->root];
        const uint64_t rkey = key_of(sf->root);
        const float most_w = scr.v.w - 80, most_h = scr.v.h - 80;
        // (the mod's size and place adopted when they change: a window the player moved or resized keeps that until then)
        WinPlace& wp = win_place[wk];
        const float mw = (root.flags & MKWVK_UI_FLAG_HAS_WIDTH) ? root.width : -1;
        const float mh = (root.flags & MKWVK_UI_FLAG_HAS_HEIGHT) ? root.height : -1;
        if (mw != wp.mod_w || mh != wp.mod_h) wp.mod_w = mw, wp.mod_h = mh, wp.sized = false;
        if (sf->placed != wp.mod_placed || sf->x != wp.mod_x || sf->y != wp.mod_y)
            wp.mod_placed = sf->placed, wp.mod_x = sf->x, wp.mod_y = sf->y, wp.moved = false;
        // (a fullscreen one: the whole screen, whatever its props or the player's drag said)
        const bool full = sf->fullscreen != 0;
        float w = full ? scr.v.w : wp.sized ? wp.w : std::min(most_w, mw >= 0 ? mw : modui::kWindowW);
        float sized_h = wp.body_h;
        if (wp.sized && !full) modui::window_size_clamp(scr.v, &w, &sized_h);
        float cw = 0, ch = 0;
        lay.measure(sf->root, w, -1, &cw, &ch);
        // (a fullscreen one's body ends above its status bar, where the prompt strip is: the strip's height at the menu's
        // size, so the game's help and prompts are never over its content)
        const float status_h = full ? std::ceil(scr.v.y + scr.v.h - (ui::prompt_bar_top(c) - scr.oy) / scr.scale - 0.01f) : 0;
        const float body_h = full ? std::max(0.0f, scr.v.h - modui::kTitleBar - status_h)
                           : wp.sized ? sized_h : std::min(most_h - modui::kTitleBar, mh >= 0 ? mh : ch);
        // (its place: its x and y props, or where the player dropped it, kept on the screen; else its cascade place, from
        // when it opened, never its place in the order, so a click does not move it)
        const auto slot = cascade_slot.find(wk);
        const modui::WindowFrame cascade = modui::window_frame(scr.v, w, body_h, slot == cascade_slot.end() ? 0 : slot->second);
        float x = wp.moved ? wp.x : (sf->placed & MKWVK_UI_PLACED_X) ? sf->x : cascade.frame.x;
        float y = wp.moved ? wp.y : (sf->placed & MKWVK_UI_PLACED_Y) ? sf->y : cascade.frame.y;
        if (!full && !wp.moved && root.type == MKWVK_UI_WINDOW && root.text_align) {   // (12: docked at an edge, centred along it)
            const float fw = w, fh = body_h + modui::kTitleBar;
            switch (root.text_align) {
            case 1: x = scr.v.x + (scr.v.w - fw) * 0.5f, y = scr.v.y; break;
            case 2: x = scr.v.x + (scr.v.w - fw) * 0.5f, y = scr.v.y + scr.v.h - fh; break;
            case 3: x = scr.v.x, y = scr.v.y + (scr.v.h - fh) * 0.5f; break;
            default: x = scr.v.x + scr.v.w - fw, y = scr.v.y + (scr.v.h - fh) * 0.5f; break;
            }
        }
        const modui::WindowFrame vf = full ? modui::window_frame_full(scr.v, status_h)
                                           : modui::window_frame_at(scr.v, x, y, w, body_h, sf->resizable != 0);
        const Rect frame = vf.frame, body = vf.body;
        drawn.push_back(DrawnWindow{wk, modui::scaled(vf, scr.scale, scr.ox, scr.oy), vf});   // (the mouse's: modui_tick)
        float& sc = scroll_px[rkey];
        sc = std::clamp(sc, 0.0f, std::max(0.0f, ch - body_h));
        const bool focused = wk == focus_win && !menu_open;
        Draw wd = d;
        wd.focused_window = focused, wd.collect = focused;
        // the frame and the title bar
        const Rect fp = px_rect(d, frame);
        const ImVec2 fa(fp.x, fp.y), fb(fp.x + fp.w, fp.y + fp.h);
        ui::box(wd.k, fa, fb);
        const float tb = modui::kTitleBar * scr.scale, s = wd.k.s;
        c.d->AddRectFilledMultiColor(fa, ImVec2(fb.x, fa.y + tb), ui::kBannerTop, ui::kBannerTop, ui::kBanner, ui::kBanner);
        c.d->AddRectFilled(ImVec2(fa.x, fa.y + tb - 3 * s), ImVec2(fb.x, fa.y + tb), ui::kBannerEdge);
        const MkwVkUiMod& owner = snap->mods[sf->mod];   // (after the title, the mod's name: its id when it has none)
        const char* mod_name = owner.name && *owner.name ? owner.name : owner.id ? owner.id : "";
        const float cb = tb * 0.62f;   // (the close box)
        const ImVec2 ca(fb.x - tb * 0.5f - cb * 0.5f, fa.y + (tb - cb) * 0.5f - 1.5f * s), cbx(ca.x + cb, ca.y + cb);
        c.d->PushClipRect(fa, ImVec2(ca.x - 8 * s, fa.y + tb), true);
        const float mid = fa.y + tb * 0.5f - 1.5f * s;
        const float title_w = sf->title && *sf->title
                                  ? wd.k.f.heading->CalcTextSizeA(21 * s, FLT_MAX, 0, sf->title).x : 0;
        if (title_w > 0) c.d->AddText(wd.k.f.heading, 21 * s, ImVec2(fa.x + 18 * s, ui::mid_top(wd.k.f.heading, 21 * s, mid)), ui::kBannerInk, sf->title);
        c.d->AddText(wd.k.f.body, 15 * s, ImVec2(fa.x + 18 * s + title_w + (title_w > 0 ? 14 * s : 0), ui::mid_top(wd.k.f.body, 15 * s, mid)),
                     ui::alpha(ui::kBannerInk, 0.75f), mod_name);
        c.d->PopClipRect();
        c.d->AddRect(ca, cbx, ui::kBannerInk, 2 * s, 0, std::max(1.0f, 1.5f * s));
        const float xo = cb * 0.28f;
        c.d->AddLine(ImVec2(ca.x + xo, ca.y + xo), ImVec2(cbx.x - xo, cbx.y - xo), ui::kBannerInk, std::max(1.0f, 2 * s));
        c.d->AddLine(ImVec2(cbx.x - xo, ca.y + xo), ImVec2(ca.x + xo, cbx.y - xo), ui::kBannerInk, std::max(1.0f, 2 * s));
        // the body
        lay.place(sf->root, Rect{body.x, body.y - sc, w, std::max(ch, body_h)}, body);
        draw_node(wd, sf->root, ui::kInk, false);
        const Rect bp = px_rect(d, body);
        if (focused) scrollables.insert(scrollables.begin(), Scrollable{rkey, bp, std::max(0.0f, ch - body_h)});
        if (ch > body_h + 0.5f) {
            const float y0 = bp.y + bp.h * sc / ch, y1 = bp.y + bp.h * std::min(1.0f, (sc + body_h) / ch);
            c.d->AddRectFilled(ImVec2(fb.x - 6 * s, bp.y), ImVec2(fb.x - 2 * s, bp.y + bp.h), ui::rgba(0, 0, 0, 140), 2 * s);
            c.d->AddRectFilled(ImVec2(fb.x - 6 * s, y0), ImVec2(fb.x - 2 * s, y1), ui::kAccent, 2 * s);
        }
        if (vf.grip.w > 0) {   // (a resizable window's corner: three short lines across it)
            const Rect gp = px_rect(d, vf.grip);
            for (int i = 1; i <= 3; i++) {
                const float k = gp.w * 0.25f * (float)i;
                c.d->AddLine(ImVec2(gp.x + gp.w - k, gp.y + gp.h - 3 * s), ImVec2(gp.x + gp.w - 3 * s, gp.y + gp.h - k),
                             ui::alpha(ui::kInk, 0.55f), std::max(1.0f, 1.5f * s));
            }
        }
        if (!focused) {   // (a window without the input sits back, over its body too: a click gives it the input)
            c.d->AddRectFilled(fa, fb, ui::rgba(0, 0, 0, 70));
            continue;
        }
        // the focus: kept (or found again by its focusKey), else autoFocus, else the first control in reading order
        if (!focusables.empty() && focused_index() < 0) {
            int pick = -1;
            for (size_t i = 0; i < focusables.size() && pick < 0 && !focus_fkey.empty(); i++)
                if (focusables[i].fkey == focus_fkey) pick = (int)i;
            for (size_t i = 0; i < focusables.size() && pick < 0; i++)
                if (focusables[i].auto_focus) pick = (int)i;
            if (pick < 0) {   // (the first in reading order among what shows: not a List's row scrolled out of its view)
                for (size_t i = 0; i < focusables.size(); i++) {
                    if (!shows(focusables[i])) continue;
                    const Rect& q = focusables[i].r;
                    const Rect* p = pick < 0 ? nullptr : &focusables[(size_t)pick].r;
                    if (!p || q.y < p->y - 1 || (std::fabs(q.y - p->y) <= 1 && q.x < p->x)) pick = (int)i;
                }
                if (pick < 0) pick = 0;
            }
            set_focus(focusables[(size_t)pick].key, focusables[(size_t)pick].item, focusables[(size_t)pick].fkey);
        }
        // the focused control kept in view: its scrolling parent (or the window's body) moved for the next drawing
        const int fi = focused_index();
        if (fi >= 0) {
            const int node = node_of(focus_node);
            const Rect fr = focusables[(size_t)fi].r;   // (pixels)
            int sp = node >= 0 ? snap->nodes[node].parent : -1;
            if (node >= 0 && snap->nodes[node].type == MKWVK_UI_LIST) sp = node;
            while (sp >= 0 && snap->nodes[sp].type != MKWVK_UI_SCROLL && snap->nodes[sp].type != MKWVK_UI_LIST) sp = snap->nodes[sp].parent;
            // (its view: what scrolls in it shows inside its padding; the most it scrolls, to its end there)
            const Rect view = sp >= 0 ? px_rect(d, lay.out[(size_t)sp].view) : bp;
            const uint64_t sk = sp >= 0 ? key_of(sp) : rkey;
            const float delta = modui::reveal_delta(fr.y, fr.h, view.y, view.h);
            const float most = sp >= 0 ? modui::scroll_most(lay.out[(size_t)sp]) : std::max(0.0f, ch - body_h);
            if (delta != 0)
                scroll_px[sk] = std::clamp((scroll_px.count(sk) ? scroll_px[sk] : 0) + delta / scr.scale, 0.0f, most);
            // its help: a fullscreen window's in its status bar, beside the prompts (drawn with them, below); another's in
            // the menu's help box under the window (over it when there is no room)
            if (full) {
                status_help = node >= 0 && snap->nodes[node].help ? snap->nodes[node].help : "";
                status_bar = px_rect(d, vf.status);
            } else if (node >= 0 && snap->nodes[node].help && *snap->nodes[node].help) {
                const char* help = snap->nodes[node].help;
                const float hw = fp.w, pad = 24 * s, p = 18 * s;
                int lines = 0;
                each_line(Lines{wd.k.f.body, p, hw - 2 * pad}, help, help + strlen(help), [&](const char*, const char*) { lines++; });
                const float hh = 2 * pad + (lines * 1.3f - 0.3f) * p;
                float hy = fb.y + 12 * s;
                if (hy + hh > c.h - c.safe - 60 * s) hy = std::max(0.0f, fa.y - 12 * s - hh);
                ui::box(wd.k, ImVec2(fa.x, hy), ImVec2(fb.x, hy + hh));
                float ly = hy + pad;
                each_line(Lines{wd.k.f.body, p, hw - 2 * pad}, help, help + strlen(help), [&](const char* b2, const char* e2) {
                    c.d->AddText(wd.k.f.body, p, ImVec2(fa.x + pad, ly), ui::kInk, b2, e2);
                    ly += p * 1.3f;
                });
            }
        }
    }
    // onLayout: a node's laid-out size, when it changed (virtual px)
    std::unordered_map<uint64_t, std::pair<float, float>> sent;
    for (uint32_t i = 0; i < snap->nnodes; i++) {
        if (!(snap->nodes[i].events & MKWVK_UI_WANT_LAYOUT) || lay.out[i].hidden) continue;
        const uint64_t k = key_of((int)i);
        const std::pair<float, float> size{std::round(lay.out[i].box.w), std::round(lay.out[i].box.h)};
        const auto it = layout_sent.find(k);
        if (it == layout_sent.end() || it->second != size) post(k, MKWVK_UI_EVENT_LAYOUT, MKWVK_UI_VALUE_SIZE, size.first, size.second);
        sent[k] = size;
    }
    layout_sent.swap(sent);
    // the prompts of a window with the input, as the menu's strip
    if (!focus_win.empty() && !menu_open) {
        const int fi = focused_index();
        const int t = fi >= 0 ? focusables[(size_t)fi].type : 0;
        for (const Focusable& f : focusables) window_tabs |= f.type == MKWVK_UI_TABS;
        ui::Prompt list[5];
        int n = 0;
        if (editing) {
            list[n++] = {ui::kConfirm, "Done"}, list[n++] = {ui::kBack, "Cancel"};
            // (opened by the controller: the field takes text from a keyboard alone, so the prompts say so rather than wait
            // for typing that cannot come; the Mods tab's settings page types with the controller too)
            if (edit_by_pad) list[n++] = {ui::kKey, "Types here", "Keyboard"};
        } else if (listening) {   // (Back gives up the Keybind first; the window closes at the next)
            list[n++] = {ui::kBack, "Cancel"};
        } else {
            list[n++] = {ui::kUpDown, "Choose"};
            if (t == MKWVK_UI_CHOICE || t == MKWVK_UI_SLIDER || t == MKWVK_UI_TOGGLE) list[n++] = {ui::kLeftRight, "Change"};
            if (t && t != MKWVK_UI_SLIDER) list[n++] = {ui::kConfirm, t == MKWVK_UI_TEXT_INPUT ? "Type" : "Select"};
            if (window_tabs && tabs_by_shoulders()) list[n++] = {ui::kTabs, "Tab"};
            list[n++] = {ui::kBack, "Close"};
        }
        if (status_help) {   // (a fullscreen window's status bar: across the screen, its help at the left on one line)
            const float s = c.s, px = 17 * s, ph = px + 10 * s, py = c.h - c.safe - ph;
            c.d->AddRectFilled(ImVec2(status_bar.x, status_bar.y), ImVec2(status_bar.x + status_bar.w, c.h), ui::kBar);
            c.d->AddLine(ImVec2(status_bar.x, status_bar.y), ImVec2(status_bar.x + status_bar.w, status_bar.y),
                         ui::alpha(ui::kEdge, 0.8f), std::max(1.0f, s));
            const float pw = std::min(ui::prompts(c, ImVec2(0, 0), list, n, false), c.w - 2 * c.safe - 20 * s);
            const float x0 = std::max(status_bar.x, c.safe), x1 = c.w - c.safe - pw - 34 * s - 80 * s;
            if (*status_help && x1 > x0 + 40 * s) {
                const char* e = strchr(status_help, '\n');
                const std::string line = ellipsized(c.f.body, px, status_help, e ? e : status_help + strlen(status_help), x1 - x0);
                c.d->AddText(c.f.body, px, ImVec2(x0, ui::mid_top(c.f.body, px, py + ph * 0.5f)), ui::kInk, line.c_str());
            }
        }
        ui::prompt_bar(c, list, n);
    }
}

bool modui_has_settings(const char* mod_id) {
    for (uint32_t i = 0; snap && mod_id && i < snap->nsurfaces; i++)
        if (snap->surfaces[i].kind == MKWVK_UI_SURFACE_SETTINGS && snap->mods[snap->surfaces[i].mod].id &&
            !strcmp(snap->mods[snap->surfaces[i].mod].id, mod_id))
            return true;
    return false;
}

/// (10) The mod's debug page: its surface in the snapshot, open or not; nullptr none
static const MkwVkUiSurface* debug_surface(const char* mod_id) {
    for (uint32_t i = 0; snap && mod_id && i < snap->nsurfaces; i++)
        if (snap->surfaces[i].kind == MKWVK_UI_SURFACE_DEBUG && snap->mods[snap->surfaces[i].mod].id &&
            !strcmp(snap->mods[snap->surfaces[i].mod].id, mod_id))
            return &snap->surfaces[i];
    return nullptr;
}
bool modui_has_debug(const char* mod_id) { return debug_surface(mod_id) != nullptr; }
const std::string& modui_debug_mods() { return debug_mods; }
bool modui_debug_open(const char* mod_id) {
    const MkwVkUiSurface* s = debug_surface(mod_id);
    return s && s->root >= 0 && !closing.count(window_key(*s));
}
bool modui_open_debug(const char* mod_id, bool from_menu) {
    const MkwVkUiSurface* s = debug_surface(mod_id);
    if (!s || s->root >= 0) return false;   // (none, or open already)
    post((uint64_t)snap->mods[s->mod].serial << 32 | s->node, MKWVK_UI_EVENT_OPEN);
    debug_back = from_menu ? std::to_string(snap->mods[s->mod].serial) + "/" MKWVK_UI_DEBUG_KEY : std::string();
    return true;
}
void modui_close_debug(const char* mod_id) {
    const MkwVkUiSurface* s = debug_surface(mod_id);
    if (s && s->root >= 0) close_window(window_key(*s));
}

const char* modui_key_name(int vk) { return key_name(vk); }

bool modui_settings_input(bool up, bool down, bool left, bool right, bool ok) {
    if (!snap || !settings_focused || focusables.empty()) return false;
    const int cur = focused_index();
    if (cur >= 0) {
        const int t = focusables[(size_t)cur].type;
        if ((left || right) && adjust(focusables[(size_t)cur], left ? -1 : 1)) return true;
        if (ok && t != MKWVK_UI_TEXT_INPUT && t != MKWVK_UI_KEYBIND) {   // (typed and bound in a window only, for now)
            activate(focusables[(size_t)cur]);
            return true;
        }
    }
    if (up || down || left || right) {   // (among what shows: the page's Lists do not scroll in it, its rows past them never)
        std::vector<modui::NavItem> items;
        for (const Focusable& f : focusables) items.push_back(modui::NavItem{f.r, shows(f) && f.keys, 0, f.item});
        const int to = modui::nav_focus(items, cur, up ? 0 : down ? 1 : left ? 2 : 3);
        if (to >= 0) focus_to(focusables[(size_t)to]);
        return true;
    }
    return ok;
}

bool modui_settings_back() {
    if (!snap || !settings_focused) return false;
    for (const char* k : {"@no", "@back"})   // (a question's Cancel first: it is over the page)
        for (const Focusable& f : focusables)
            if (f.fkey == k && f.type == MKWVK_UI_BUTTON) {
                activate(f);
                return true;
            }
    return false;
}

bool modui_settings_tab(int dir) {
    if (!snap || !settings_focused || settings_root < 0 || (uint32_t)settings_root >= snap->nnodes || !dir) return false;
    std::vector<int> todo{settings_root};   // (the first Tabs of the page, in reading order)
    while (!todo.empty()) {
        const int i = todo.front();
        todo.erase(todo.begin());
        const MkwVkUiNode& n = snap->nodes[i];
        if (n.type == MKWVK_UI_TABS) {
            int count = 0;
            for (int c = n.first; c >= 0; c = snap->nodes[c].next) count++;
            if (count < 2) return false;
            const uint64_t key = key_of(i);
            const int now = (n.flags & MKWVK_UI_FLAG_HAS_SELECTED) ? n.selected : tab_sel.count(key) ? tab_sel[key] : 0;
            const int to = ((now + (dir < 0 ? -1 : 1)) % count + count) % count;
            if (!(n.flags & MKWVK_UI_FLAG_HAS_SELECTED)) tab_sel[key] = to;
            if (wants(key, MKWVK_UI_WANT_CHANGE)) change_number(key, to);
            // (the focus on the bar (the mouse left it on a title) let go: the next drawing gives it to the new tab's first
            // control, as a row of the tab before, gone, does; never a ring left on a title not shown)
            if (focus_node == key) set_focus(0, -1, "");
            return true;
        }
        for (int c = n.first; c >= 0; c = snap->nodes[c].next) todo.push_back(c);
    }
    return false;
}

const char* modui_settings_help() {
    if (!snap || !settings_focused) return "";
    const int cur = focused_index();
    const int node = cur >= 0 ? node_of(focusables[(size_t)cur].key) : -1;
    return node >= 0 && snap->nodes[node].help ? snap->nodes[node].help : "";
}

std::string modui_settings_title() {
    if (!snap || !settings_focused) return "";
    const int cur = focused_index();
    const int node = cur >= 0 ? node_of(focusables[(size_t)cur].key) : -1;
    if (node < 0) return "";
    const MkwVkUiNode& n = snap->nodes[node];
    if (n.label && *n.label) return n.label;
    if (n.title && *n.title) return n.title;
    std::vector<int> todo{n.first};   // (a Button's words: its first Text, in reading order)
    while (!todo.empty()) {
        const int c = todo.back();
        todo.pop_back();
        if (c < 0) continue;
        const MkwVkUiNode& t = snap->nodes[c];
        todo.push_back(t.next);
        if (t.type == MKWVK_UI_TEXT && t.text && t.text_len) return std::string(t.text, t.text_len);
        todo.push_back(t.first);
    }
    return "";
}

bool modui_settings_reset() {
    if (!snap || !settings_focused || focusables.empty()) return false;
    const int cur = focused_index();
    if (cur < 0 || !wants(focusables[(size_t)cur].key, MKWVK_UI_WANT_RESET)) return false;
    reset_input(focusables[(size_t)cur]);
    return true;
}

bool modui_settings_keybind_pad() {
    if (!modui_settings_keybind()) return false;
    const int node = node_of(focusables[(size_t)focused_index()].key);
    return node >= 0 && (snap->nodes[node].flags & MKWVK_UI_FLAG_PAD);
}

const char* modui_pad_button_name(uint32_t pressed) {
    // (the Switch button the player's own binding puts on a gamepad input pressed: the game's PadButton names)
    static const char* const names[HOS_SW_N] = {"a", "b", "x", "y", "ls", "rs", "l", "r", "zl", "zr", "plus", "minus",
                                                "dpadLeft", "dpadUp", "dpadRight", "dpadDown"};
    if (!pressed || !host || !host->binding) return nullptr;
    for (int sw = 0; sw < HOS_SW_N; sw++)
        for (int slot = 0; slot < 2; slot++) {
            const int p = host->binding(HOS_BIND_PAD, sw, slot);
            if (p >= 0 && p < 32 && (pressed >> p & 1)) return names[sw];
        }
    return nullptr;
}

bool modui_settings_pointer(int mx, int my, uint32_t pressed) {
    if (!snap || !settings_focused || mx < 0) return false;
    auto inside = [&](const Rect& r) { return mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h; };
    for (const Focusable& f : focusables) {
        if (!inside(f.hit)) continue;
        static int last_x = -1, last_y = -1;
        const bool moved = mx != last_x || my != last_y;
        last_x = mx, last_y = my;
        if (moved || pressed) focus_to(f);
        if (!(pressed & HOS_MOUSE_LEFT)) return pressed != 0;
        const int node = node_of(f.key);
        if (node >= 0 && f.type == MKWVK_UI_COMPARE && f.t1 > f.t0) {
            change_number(f.key, std::clamp((mx - f.t0) / (f.t1 - f.t0), 0.0f, 1.0f));
        } else if (node >= 0 && f.type == MKWVK_UI_SLIDER && f.t1 > f.t0 && mx >= f.t0 - 8 && mx <= f.t1 + 8) {
            const MkwVkUiNode& n = snap->nodes[node];
            const double hi = n.max > n.min ? n.max : n.min + 1, step = n.step > 0 ? n.step : 0;
            double v = n.min + (hi - n.min) * std::clamp((mx - f.t0) / (f.t1 - f.t0), 0.0f, 1.0f);
            if (step > 0) v = n.min + std::round((v - n.min) / step) * step;
            change_number(f.key, std::clamp(v, n.min, hi));
        } else if (f.type == MKWVK_UI_CHOICE) {
            adjust(f, mx < f.r.x + f.r.w * 0.775f ? -1 : 1);
        } else if (f.type != MKWVK_UI_TEXT_INPUT && f.type != MKWVK_UI_KEYBIND) {
            activate(f);
        }
        return true;
    }
    return false;
}

const char* modui_settings_focus_key() {
    if (!snap || !settings_focused) return "";
    const int cur = focused_index();
    return cur >= 0 ? focusables[(size_t)cur].fkey.c_str() : "";
}

bool modui_settings_keybind() {
    if (!snap || !settings_focused || focusables.empty()) return false;
    const int cur = focused_index();
    return cur >= 0 && focusables[(size_t)cur].type == MKWVK_UI_KEYBIND;
}
bool modui_settings_keybind_set(const char* name) {
    if (!name || !modui_settings_keybind()) return false;
    const uint64_t key = focusables[(size_t)focused_index()].key;
    const std::string t = name;
    if (wants(key, MKWVK_UI_WANT_CHANGE)) post(key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_TEXT, 0, 0, &t);
    return true;
}

/// The settings page's focused TextInput (the page drawn focused last), its node's index; -1 none
static int settings_text_node() {
    if (!snap || !settings_focused || focusables.empty()) return -1;
    const int cur = focused_index();
    if (cur < 0 || focusables[(size_t)cur].type != MKWVK_UI_TEXT_INPUT) return -1;
    return node_of(focusables[(size_t)cur].key);
}
bool modui_settings_text(std::string* text, int* max_length) {
    const int node = settings_text_node();
    if (node < 0) return false;
    const MkwVkUiNode& n = snap->nodes[node];
    if (text) text->assign(n.text ? n.text : "", n.text_len);
    if (max_length) *max_length = n.max_length;
    return true;
}
bool modui_settings_text_set(const char* text) {
    const int node = settings_text_node();
    if (node < 0 || !text) return false;
    const uint64_t key = focusables[(size_t)focused_index()].key;
    const std::string t = text;
    if (wants(key, MKWVK_UI_WANT_CHANGE)) post(key, MKWVK_UI_EVENT_CHANGE, MKWVK_UI_VALUE_TEXT, 0, 0, &t);
    if (wants(key, MKWVK_UI_WANT_SUBMIT)) post(key, MKWVK_UI_EVENT_SUBMIT, MKWVK_UI_VALUE_TEXT, 0, 0, &t);
    return true;
}
void modui_settings_typing(const char* text, size_t caret_at) { settings_typed = text, settings_caret = caret_at; }
void modui_settings_tabs_away(bool away) { settings_tabs_away = away; }

bool modui_draw_settings_tab_bar(ui::Ctx& c, float x0, float y0, float x1, float y1) {
    if (!snap || !settings_focused || settings_bar < 0 || (uint32_t)settings_bar >= snap->nnodes) return false;
    const Rect r{x0, y0, x1 - x0, y1 - y0};
    tab_strip(c, key_of(settings_bar), snap->nodes[settings_bar], settings_bar_tab, r, r, true, true);
    return true;
}

void modui_draw_settings(ui::Ctx& c, const char* mod_id, float x0, float y0, float x1, float y1, float* scroll, float* content_h,
                         bool focused) {
    struct TypedForThisDraw {   // (modui_settings_typing's text, its tabs away, are this drawing's: never a window's later)
        ~TypedForThisDraw() { settings_typed = nullptr, settings_tabs_away = false; }
    } typed_for_this_draw;
    settings_focused = false;
    settings_bar = -1;
    if (content_h) *content_h = 0;
    if (!snap || !mod_id) return;
    const MkwVkUiSurface* sf = nullptr;
    for (uint32_t i = 0; i < snap->nsurfaces && !sf; i++)
        if (snap->surfaces[i].kind == MKWVK_UI_SURFACE_SETTINGS && snap->mods[snap->surfaces[i].mod].id &&
            !strcmp(snap->mods[snap->surfaces[i].mod].id, mod_id))
            sf = &snap->surfaces[i];
    if (!sf) return;
    // (the page in the virtual space at the menu's own scale: its area's pixels are virtual px times it)
    modui::Screen scr;
    scr.scale = c.s / 1.5f, scr.ox = x0, scr.oy = y0;
    const float w = (x1 - x0) / scr.scale, h = (y1 - y0) / scr.scale;
    scr.v = Rect{0, 0, w, h};
    float scale = scr.scale;
    const modui::TextMeasure tm{&scale, measure_text};
    // (its Scrolls' and Lists' offsets, the wheel's, the focus's and selected's; an uncontrolled Tabs' tab, as in a window)
    std::vector<float> scrolled(snap->nnodes, 0.0f);
    std::vector<int> tabs(snap->nnodes, 0);
    for (uint32_t i = 0; i < snap->nnodes; i++) {
        const uint64_t k = key_of((int)i);
        if (const auto it = scroll_px.find(k); it != scroll_px.end()) scrolled[i] = it->second;
        if (const auto it = tab_sel.find(k); it != tab_sel.end()) tabs[i] = it->second;
    }
    static modui::MeasureMemo page_memo;   // (the settings page's own: another scale than the HUD's and windows')
    const uint64_t page_key = memo_key_of(snap_serial, scale, tabs);
    if (!page_memo.valid || page_memo.key != page_key) page_memo.reset(snap->nnodes, page_key);
    int bar = -1;   // (its first Tabs, in reading order, when its strip goes on the menu's banner)
    for (std::vector<int> todo{settings_tabs_away ? sf->root : -1}; !todo.empty() && bar < 0;) {
        const int i = todo.front();
        todo.erase(todo.begin());
        if (i < 0) continue;
        if (snap->nodes[i].type == MKWVK_UI_TABS) bar = i;
        for (int c = snap->nodes[i].first; c >= 0; c = snap->nodes[c].next) todo.push_back(c);
    }
    modui::Inputs inputs = modui::Inputs{scrolled.data(), tabs.data()};
    inputs.strip_away = bar;
    modui::Layout lay(*snap, tm, inputs, &page_memo);
    float cw = 0, ch = 0;
    lay.measure(sf->root, w, -1, &cw, &ch);
    if (content_h) *content_h = ch;
    const float sc = std::clamp(scroll ? *scroll : 0.0f, 0.0f, std::max(0.0f, ch - h));
    lay.place(sf->root, Rect{0, -sc, w, std::max(ch, h)}, Rect{0, 0, w, h});
    /* (focused: its controls are the input's, as a focused window's; no window has it while the menu is open) */
    const bool take = focused && focus_win.empty();
    if (take) focusables.clear(), scrollables.clear(), canvases.clear();
    Draw d{c, scr, &lay, take, take};
    d.k.s = c.s;
    d.page = true;
    d.bar = bar;
    draw_node(d, sf->root, ui::kInk, false);
    if (!take) return;
    settings_focused = true;
    settings_root = sf->root;
    settings_bar = bar, settings_bar_tab = bar >= 0 ? lay.out[(size_t)bar].tab : 0;
    if (!focusables.empty() && focused_index() < 0) {   // (the focus: kept, found again by its focusKey, autoFocus, the first)
        int pick = -1;
        for (size_t i = 0; i < focusables.size() && pick < 0 && !focus_fkey.empty(); i++)
            if (focusables[i].fkey == focus_fkey) pick = (int)i;
        for (size_t i = 0; i < focusables.size() && pick < 0; i++)
            if (focusables[i].auto_focus) pick = (int)i;
        for (size_t i = 0; i < focusables.size() && pick < 0; i++)   // (the first the arrow keys reach: never a tab title)
            if (focusables[i].keys) pick = (int)i;
        set_focus(focusables[(size_t)(pick < 0 ? 0 : pick)].key, focusables[(size_t)(pick < 0 ? 0 : pick)].item,
                  focusables[(size_t)(pick < 0 ? 0 : pick)].fkey);
    }
    // the focused control kept in view for the next drawing: its scrolling parent moved, else the page itself (*scroll), so
    // a row the keys reach below the area's end is never left off it
    const int fi = focused_index();
    if (fi < 0) return;
    const int node = node_of(focus_node);
    const Rect fr = focusables[(size_t)fi].r;   // (pixels)
    int sp = node >= 0 ? snap->nodes[node].parent : -1;
    if (node >= 0 && snap->nodes[node].type == MKWVK_UI_LIST) sp = node;
    while (sp >= 0 && snap->nodes[sp].type != MKWVK_UI_SCROLL && snap->nodes[sp].type != MKWVK_UI_LIST) sp = snap->nodes[sp].parent;
    if (sp >= 0) {
        const Rect view = px_rect(d, lay.out[(size_t)sp].view);
        const float delta = modui::reveal_delta(fr.y, fr.h, view.y, view.h);
        const uint64_t sk = key_of(sp);
        if (delta != 0)
            scroll_px[sk] = std::clamp((scroll_px.count(sk) ? scroll_px[sk] : 0) + delta / scr.scale, 0.0f,
                                       modui::scroll_most(lay.out[(size_t)sp]));
    } else if (scroll) {
        const float delta = modui::reveal_delta(fr.y, fr.h, y0, y1 - y0);
        *scroll = std::clamp(sc + delta / scr.scale, 0.0f, std::max(0.0f, ch - h));
    }
}

}  // namespace mkwvk
