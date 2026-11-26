// (longshot) Script mods' UI: the layout of a snapshot's trees (gpu/vk/modui_snapshot.h), apart from drawing (vk_modui.cpp) so
// that the game-free tests lay out synthetic trees with a stand-in for the fonts (tests/test_modui_scroll.py). A flexbox
// subset (spec 11.4): gap, padding, grow, width, height, align, justify, wrap, in the 1920x1080 virtual space; what each
// element is by default is the Insert menu's look (docs/modding/ui-channel.md, "Layout").
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "modui_snapshot.h"

namespace mkwvk::modui {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
};
inline Rect intersect(const Rect& a, const Rect& b) {
    const float x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    const float x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w, y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return Rect{x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0};
}

// ---- the defaults: the Insert menu's sizes at 1080 lines (its points times 1.5), in virtual px ----
constexpr float kTextBody = 27, kTextSmall = 21, kTextTitle = 32;   // (the menu's 18, 14 and 21 points)
constexpr float kLine = 1.3f;            // (lines of wrapped text, em apart: vk_ui.h para)
constexpr float kGap = 12;               // (Row, Column, Section, Tab, Grid, a window's and the settings page's column)
constexpr float kListGap = 6;
constexpr float kRowH = 60;              // (an input's row: the menu's 40 points)
constexpr float kInputW = 540;           // (an input's width with no room given: the menu's column)
constexpr float kInputMinW = 240;        // (the narrowest an input gets before a Button or a Text beside it gives up room)
constexpr float kButtonPadY = 10, kButtonPadX = 24, kButtonMinH = 56, kButtonMinW = 120;
constexpr float kBadgePadY = 4, kBadgePadX = 12, kBadgeMinH = 32;
constexpr float kWindowPad = 24, kTitleBar = 54, kWindowW = 720;
constexpr float kSectionGap = 8;         // (under a Section's title)
constexpr float kTabStrip = 52;
constexpr float kProgressH = 12, kProgressW = 240;
constexpr float kDividerT = 2, kDividerMargin = 6;
constexpr float kPromptH = 40;
constexpr float kScrollMinH = 60;        // (a Scroll or List a column shrinks to fit keeps this much)
constexpr float kHudGap = 12;
constexpr float kImagePlace = 64;      // (an Image's size while its picture loads, or when it failed, with no size given)

/// How the renderer's fonts measure text (the tests give a stand-in): w and h of text at px (virtual), wrapped at wrap (0: one
/// line per explicit line), lines kLine em apart as drawn
struct TextMeasure {
    void* user = nullptr;
    void (*size)(void* user, const char* text, size_t len, float px, bool bold, float wrap, float* w, float* h) = nullptr;
};

/// The renderer's own state that layout reads, by node index (null: all 0): a Scroll's (or List's) offset, an uncontrolled
/// Tabs' selected tab; and the Tabs whose strip is not in its box (strip_away)
struct Inputs {
    const float* scroll = nullptr;
    const int* tab = nullptr;
    int strip_away = -1;   // (a Tabs whose strip is drawn elsewhere, the menu's banner: no room kept for it; -1 none)
};

struct Laid {
    Rect box;               // the node's place: virtual px, scrolled
    Rect clip;              // what of it may show (its scrolling ancestors and its surface): w or h 0 none
    float content_h = 0;    // Scroll, List: the height of what scrolls
    Rect view;              // Scroll, List: its content rect, what scrolls shows in (its box less its padding; not clipped)
    float offset = 0;       // Scroll, List: how far it is scrolled, as laid out (Inputs.scroll held to its ends)
    int tab = 0;            // Tabs: the tab shown
    bool hidden = true;     // not laid out: a Tab not shown, or inside one, or not reached
};

/// The furthest a Scroll or a List scrolls (virtual px): what it holds past its view (its content rect, inside its padding)
inline float scroll_most(const Laid& l) { return l.content_h > l.view.h ? l.content_h - l.view.h : 0; }

/// What a Scroll or a List is scrolled by this frame (virtual px, Inputs.scroll: the layout holds it to its ends). was: where
/// the player left it (from the last frame, the wheel or the focus); was_most: scroll_most the last frame it was laid out (<0:
/// never laid out). follow_end (its follow="end", MKWVK_UI_FLAG_FOLLOW_END): while it was at its end it stays at its end,
/// whatever was added to it since (a log's newest line kept in view); scrolled back from its end, it stays where the
/// player left it until they scroll to the end again. Without it, was
constexpr float kFollowSlack = 0.5f;   // (virtual px from its end that is still at its end)
constexpr float kFollowEnd = 1e30f;    // (an offset past any end: the layout holds it to the end)
inline float follow_offset(bool follow_end, float was, float was_most) {
    return follow_end && (was_most < 0 || was >= was_most - kFollowSlack) ? kFollowEnd : was;
}

/// How far a view must scroll (its offset's change; 0 when it shows already) so the span [top, top + h) shows in the view
/// [view_top, view_top + view_h), all in one space: the nearest edge brought in, the span's top when it is taller than
/// the view. A Scroll's `selected` child (MKWVK_UI_FLAG_HAS_SELECTED) and the focused control are kept in view with it
inline float reveal_delta(float top, float h, float view_top, float view_h) {
    if (top < view_top) return top - view_top;
    if (top + h > view_top + view_h) return (top - view_top) < (top + h - view_top - view_h) ? top - view_top : top + h - view_top - view_h;
    return 0;
}

/// Whether the renderer draws a laid out node, and records its controls for the input (vk_modui.cpp draw_node): one laid
/// out, with a clip, and some of it inside the clip; a Text wholly outside it too (its lines may reach in). reach: a focused
/// settings page's (the Mods tab's, the Insert menu's body), whose controls past its view the arrow keys must reach
/// (drawn clipped out of the picture, the mouse never finding them), which nav_focus moves to and the page then scrolls
/// into view. Not a List's rows: a List walks its own past its view
inline bool drawn(const Laid& l, bool text, bool reach) {
    if (l.hidden || l.clip.w <= 0 || l.clip.h <= 0) return false;
    const Rect vis = intersect(l.box, l.clip);
    return text || reach || (vis.w > 0 && vis.h > 0);
}

/// The text size of a Text (or an Icon's), in virtual px
float text_px(const MkwVkUiSnapshot& s, int node);
/// Whether a Text wraps to its box: its wrap prop, else true, but for a Button's or a Badge's label, one line (a label cut
/// with an ellipsis when its box is narrower, never broken across lines). One that does not wrap is drawn on one line a
/// line of its text, cut with an ellipsis where it passes its box
bool text_wraps(const MkwVkUiSnapshot& s, int node);
/// Whether an element's children run along x (Row, Button, Badge) or y (the rest that hold children)
bool horizontal(int type);
/// An element's padding (top, right, bottom, left) and its gap, its own or its default
void padding_of(const MkwVkUiNode& n, float out[4]);
float gap_of(const MkwVkUiNode& n);

/// What measure found, by node and the room it was given: a node's size depends on nothing else within one snapshot, one
/// text measure and one Tabs selection, so it is asked of each (node, room) once. Without it nested Rows that overflow
/// measure each child again at a narrower width, at every level: some 2^depth calls a present. Kept across presents by the
/// renderer while its key (the snapshot's serial, the text's scale, the tabs shown) is the same (vk_modui.cpp)
struct MeasureMemo {
    struct Entry {
        float max_w, max_h, w, h;
    };
    // (rooms remembered a node; past it the oldest is asked again. A Row too wide gives each child a narrower room as well
    // as its own, so a node d levels down is asked about d + 1 rooms: 2 * MODUI_DEPTH covers the deepest tree the host
    // takes, so the calls grow with nodes times depth, never 2^depth)
    static constexpr size_t kPerNode = 128;
    std::vector<std::vector<Entry>> by_node;
    std::vector<uint8_t> next;              // (the entry a full node's next room replaces)
    uint64_t key = 0;
    bool valid = false;
    size_t calls = 0;                       // (measures that were not remembered: the tests count them)
    void reset(size_t nodes, uint64_t k) {
        by_node.assign(nodes, {});
        next.assign(nodes, 0);
        key = k, valid = true, calls = 0;
    }
};

class Layout {
public:
    /// memo: kept by the caller across presents (reset by it when its key changes); null: this layout's own
    Layout(const MkwVkUiSnapshot& s, const TextMeasure& m, const Inputs& in, MeasureMemo* memo = nullptr);
    /// The size node wants with at most max_w x max_h of room (a negative or infinite one: no limit)
    void measure(int node, float max_w, float max_h, float* w, float* h);
    /// node and its subtree placed in r (virtual px), shown within clip: into out
    void place(int node, Rect r, Rect clip);
    std::vector<Laid> out;   // (by node index)

private:
    struct Item {
        int node;
        float main, cross, grow;
        bool fixed_cross;
    };
    void flex(int node, float inner_w, float inner_h, bool definite, std::vector<Item>& items, std::vector<int>& line_end,
              std::vector<float>& line_cross);
    void text_size(int node, float max_w, float* w, float* h);
    void measure_node(int node, float max_w, float max_h, float* w, float* h);
    MeasureMemo own_;
    MeasureMemo* memo_;
    const MkwVkUiSnapshot& s_;
    TextMeasure m_;
    Inputs in_;
};

/// The virtual screen for a window of w x h pixels: its scale (pixels per virtual px), and where the virtual space's (0, 0)
/// is in pixels. On a screen wider than 16:9 the virtual space is wider than 1920 (its height 1080) and the HUD reaches the
/// screen's edges, as host/hos_wide_ui.c places the game's HUD; middle (the HUD layout row's Middle 16:9) keeps it to the
/// middle 1920x1080. On a narrower one it is taller than 1080 (its width 1920)
struct Screen {
    float scale = 1, ox = 0, oy = 0;
    Rect v;   // (the virtual space shown: from 0, 0)
};
Screen screen_for(float w, float h, bool middle);

/// The game's picture in a window of w x h pixels, as the present places it (vk_present_rect.h present_rect: the picture's
/// shape fitted in the middle, bars beside or above it): aspect the picture's width over its height (0: the game's 16:9)
Rect picture_rect(float w, float h, float aspect);
/// Where a World root of size (w, h) virtual px goes for its point (fx, fy: fractions of the picture, MkwVkUiSurface's) on
/// the screen scr of a window whose picture is pic (pixels): centred above the point, its bottom edge's middle on it
Rect world_place(const Screen& scr, const Rect& pic, float fx, float fy, float w, float h);
/// What a World root of measured height h (virtual px) is scaled by, about its point, when it gives metres (MkwVkUiSurface's
/// metres_px: that height in virtual px at its point this frame): metres_px / h, from kWorldScaleMin to kWorldScaleMax; 1
/// with no metres. 0: so small it is not drawn (under 2 virtual px high)
constexpr float kWorldScaleMin = 0.05f, kWorldScaleMax = 8.0f;
float world_scale(float metres_px, float h);

/// A HUD region's cell of the screen v: the 3x3 grid of v inside margin
Rect hud_cell(int region, Rect v, float margin);
/// HUD roots of one region stacked in their cell in load order, never over each other: from the top (top row), the middle
/// (middle row) or the bottom (bottom row); across by each one's anchor (MKWVK_UI_ALIGN_*: DEFAULT is the region's side).
/// sizes: each root's measured size (w, h). Their rects, in order
std::vector<Rect> hud_stack(int region, Rect cell, const std::vector<Rect>& sizes, const std::vector<int>& anchors, float gap);

/// A window's frame as drawn (virtual px, or pixels once scaled): the whole frame, its title bar, the close box's hit
/// area (the title bar's height square at its right end: larger than the box drawn in it) and its body
struct WindowFrame {
    Rect frame, title, close, body;
    Rect grip;     // (a resizable window's corner, inside its body's bottom right: empty when it is not resizable)
    Rect status;   // (a fullscreen window's status bar under its body: the focused control's help and the prompts; else empty)
};
/// A fullscreen window's status bar at the default menu size (the prompt strip's height, vk_ui.h prompt_bar_top: at 1080
/// lines 27 px of margin, 27 points of prompts and 12 of room, 1.5 virtual px a point), whole virtual px. A larger menu size
/// makes it taller (the renderer measures it): the body's size, as onLayout says it, is the one to use
constexpr float kStatusBar = 86;
constexpr int kCascadeSlots = 6;         // (windows open together are offset 40 px each, from the middle, in 6 places)
/// A window of width w and body height body_h in the screen's virtual space v, at its cascade slot (0 to 5: kept from
/// when it opened, never from the windows' order, so a window brought to the front by a click does not move)
WindowFrame window_frame(const Rect& v, float w, float body_h, int slot);
/// A window of width w and body height body_h with its frame's top-left at (x, y) (its x and y props, or where the player
/// dropped it), kept on the screen v: moved in so its title bar is all inside (a frame larger than the screen at its
/// top-left). resizable: with its grip
WindowFrame window_frame_at(const Rect& v, float x, float y, float w, float body_h, bool resizable);
/// A fullscreen window's frame: the whole screen v, its title bar at the top, its status bar (status_h high) at the bottom
/// and its body between them (no grip): nothing the game draws for it (the help, the prompts) is over its body
WindowFrame window_frame_full(const Rect& v, float status_h = kStatusBar);
constexpr float kGrip = 28;              // (a resizable window's corner, square)
constexpr float kWindowMinW = 320, kWindowMinBody = 120;   // (the smallest a player resizes a window to)
/// A window resized by the player to (w, body_h): kept between the smallest and the screen's room (v less 80 px each way)
void window_size_clamp(const Rect& v, float* w, float* body_h);
/// The parts of a window a point can be on (kResize: a resizable window's grip)
enum WindowPart { kOutside = 0, kBody = 1, kTitle = 2, kClose = 3, kResize = 4 };
/// The front window under (x, y) among frames, back to front, and the part of it there (part may be null): its index, or
/// -1 (and kOutside) when the point is on none
int window_at(const std::vector<WindowFrame>& frames, float x, float y, int* part);
/// A frame scaled to pixels: (ox, oy) plus scale times each place
WindowFrame scaled(const WindowFrame& f, float scale, float ox, float oy);

/// The focusable nearest from cur in a direction (0 up, 1 down, 2 left, 3 right) among rects, by the edge distance along
/// it and the overlap across it: its index, or -1 when there is none that way
int nav(const std::vector<Rect>& rects, int cur, int dir);

/// A control the focus can move to, for nav_focus: where it is drawn, whether any of it shows (a List's row scrolled out of
/// its view does not), and for a List's row its List (a key, 0 for any other control) and its index there
struct NavItem {
    Rect r;
    bool shown = true;
    uint64_t list = 0;
    int item = -1;
};
/// Where Up, Down, Left or Right (dir, as nav's) moves the focus from cur among items: its index, or -1. Up and Down from a
/// List's row go to the row before or after it in that List, shown or not (the List then scrolls it into view), so the
/// D-pad walks a List past its view; from its first or last row, and from any other control, nav() among the controls
/// that show (and cur), never to a row scrolled out of its List's view, which may lie over other controls
int nav_focus(const std::vector<NavItem>& items, int cur, int dir);

/// A window with the input closes in one place (vk_modui.cpp modui_tick): Back (Esc, the controller's B, a right click) or
/// one of its mod's own keys (the keys it binds: the one that opened it closes it again). The innermost state goes first:
/// a text field being typed into ends (Back; the mod's keys are its text then), a Keybind waiting for a key gives up (Back;
/// a mod's key is the key it binds then), and only then does the window close. No mod can keep it open: its onClose is a
/// notice
enum WindowStep { kStepNone, kStepEndEdit, kStepStopListening, kStepClose };
WindowStep window_step(bool editing, bool listening, bool back, bool own_key);
/// Whether a key a mod binds closes its window while that window has the input: not the keys the window uses itself (the
/// arrows, Enter, Esc, Tab, PageUp and PageDown) nor the menu's (F1, Insert). Windows' virtual-key codes
bool mod_key_closes(int vk);

}  // namespace mkwvk::modui
