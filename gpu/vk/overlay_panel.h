/* (longshot) The overlay panel (the control bridge's `overlay` command, docs/control.md): a short multi-line text a client
   asked for, drawn by vk_menu.cpp over the game's picture beside the FPS counter. This header holds what can be checked
   without a window: the text store (the bridge's thread sets it, the presenting thread takes it, under a lock of their own:
   never the menu's, which menu_tick holds) and where the panel goes, given the box the FPS counter fills (fps_stats.h
   column_box, published by draw_fps). tests/test_overlay_panel.cpp sweeps the layout at every counter level, corner and size,
   every Menu size and a range of windows. */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdint>
#include <mutex>
#include <string>

#include "fps_stats.h"
#include "overlay_text.h"

namespace mkwvk::overlay_panel {

using Box = fps_stats::Box;

/// The text: sizes in points of a 720-line window, times the Menu size's unit (vk_ui.h unit()), as the counter's are. The
/// counter's own small size, so its font is baked already, in the menu's font at its line pitch (ui::para's 1.3 em)
constexpr float kPx = 13.0f, kLineK = 1.3f;
constexpr float kPad = 8.0f;          // (the plate's padding)
constexpr float kMaxTextPt = 460.0f;  // (a line past this width ends in "...")
constexpr float kMinWidthPt = 220.0f; // (a panel beside the counter is cut to the room there is, down to this, its plate included)
constexpr float kGap = 8.0f;          // (clear of the counter)
constexpr float kMinK = 0.7f;         // (the smallest it is drawn at, of the size above: below, it is not drawn at all)
constexpr float kStackReach = 0.7f;  // (under the counter only while it ends in this share of the window's height from the counter's edge: below, the HUD's map)

/// The text, set from the bridge's thread and taken by the presenting thread. What is set is cleaned (overlay_text.h) again
/// here: this draws whatever it is handed. Text that is empty, null, not UTF-8 or past the caps is a clear. take() copies only
/// when the text changed since the version it was given (set again with the same text counts: a new panel)
class Store {
  public:
    void set(const char* text) {
        char clean[OVERLAY_TEXT_MAX + 1];
        int lines = 0;
        const int n = text ? overlay_text_clean(text, std::strlen(text), clean, &lines) : 0;
        std::lock_guard lk(mu_);
        text_.assign(n > 0 ? clean : "", n > 0 ? (size_t)n : 0);
        active_.store(n > 0, std::memory_order_release);
        version_.fetch_add(1, std::memory_order_release);
    }
    bool active() const { return active_.load(std::memory_order_acquire); }
    /// true, and the text in *out and its version in *seen, when it changed since *seen
    bool take(uint64_t* seen, std::string* out) const {
        if (version_.load(std::memory_order_acquire) == *seen) return false;
        std::lock_guard lk(mu_);
        *out = text_;
        *seen = version_.load(std::memory_order_relaxed);
        return true;
    }

  private:
    mutable std::mutex mu_;
    std::string text_;
    std::atomic<bool> active_{false};
    std::atomic<uint64_t> version_{0};
};

struct Size { float w, h; };   // (pixels, the plate)
struct Placed {
    bool shown = false;   // (false: no room that keeps clear of the counter: nothing is drawn)
    Box box;              // (the plate: its width may be less than asked: its lines are cut to it)
    float k = 1;          // (the share of the asked size the text is drawn at, kMinK to 1)
    bool beside = false;  // (next to the counter, not under it)
};

/// Where the panel goes in a screen_w x screen_h window, `safe` in from its edges, on the side of `corner` (the FPS counter
/// position row's: bit 0 left, bit 1 bottom). counter: the box the FPS counter fills, or null when none is drawn: the panel
/// then takes the corner. With a counter: under it (or over it, from a bottom corner), in its column and at the same edge, but
/// only while that ends within kStackReach of the window's height (the HUD's map is low in the far corner of the column: a tall
/// Breakdown column with a panel under it would sit on it), else beside it, toward the middle, at the corner's edge; each first
/// at full size, then cut to the room across (not under min_w), then at 0.9, 0.8 and 0.7 of the size. Only when none of those
/// fits is it put under the counter past the reach, rather than not at all. gap: the clearance from the counter. Never over the
/// counter, never outside the window
inline Placed place(float screen_w, float screen_h, float safe, int corner, const Box* counter, float gap, Size size, float min_w) {
    corner = std::clamp(corner, 0, 3);
    const bool left = corner & 1, bottom = corner >= 2;
    const float x_lo = safe, x_hi = screen_w - safe, y_lo = safe, y_hi = screen_h - safe;
    // (the box of a w x h plate whose corner is at (x, y): the side's edge is x, the corner's vertical edge y)
    const auto make = [&](float x, float y, float w, float h) {
        Box b;
        b.x0 = left ? x : x - w, b.x1 = b.x0 + w;
        b.y0 = bottom ? y - h : y, b.y1 = b.y0 + h;
        return b;
    };
    const auto inside = [&](const Box& b) {
        return b.x0 >= x_lo - 0.5f && b.x1 <= x_hi + 0.5f && b.y0 >= y_lo - 0.5f && b.y1 <= y_hi + 0.5f;
    };
    const auto within_reach = [&](const Box& b) {
        return bottom ? b.y0 >= screen_h * (1 - kStackReach) - 0.5f : b.y1 <= screen_h * kStackReach + 0.5f;
    };
    for (const int pass : {0, 1})   // (pass 1: only when pass 0 found no place at any size)
    for (const float k : {1.0f, 0.9f, 0.8f, 0.7f}) {
        const float want_w = size.w * k, h = size.h * k, least = std::min(want_w, min_w * k);
        Placed p;
        p.shown = true, p.k = k;
        if (pass && !counter) break;
        if (!counter) {   // (the corner's own)
            p.box = make(left ? x_lo : x_hi, bottom ? y_hi : y_lo, std::min(want_w, x_hi - x_lo), h);
            if (inside(p.box) && p.box.x1 - p.box.x0 >= least - 0.5f) return p;
            continue;
        }
        {   // (in the counter's column, past it from the corner: the whole width of the window is there)
            p.box = make(left ? x_lo : x_hi, bottom ? counter->y0 - gap : counter->y1 + gap, std::min(want_w, x_hi - x_lo), h);
            if (inside(p.box) && (pass == 1 || within_reach(p.box))) return p;
        }
        if (pass == 0) {   // (beside it, toward the middle: the room across is what is left of the window on that side)
            const float edge = left ? counter->x1 + gap : counter->x0 - gap;
            const float room = left ? x_hi - edge : edge - x_lo;
            if (room >= least) {
                p.box = make(edge, bottom ? y_hi : y_lo, std::min(want_w, room), h), p.beside = true;
                if (inside(p.box)) return p;
            }
        }
    }
    return Placed{};
}

}  // namespace mkwvk::overlay_panel
