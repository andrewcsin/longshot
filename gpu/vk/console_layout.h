// (longshot) Where the developer console's parts go: the 16:9 frame, the plate and what sits on it from the bottom up, the output's
// rows and columns, the notify strip. Pure arithmetic over the window's size and the menu's unit, with no ImGui, so
// tests/console_ui_test.cpp sweeps it from 640x360 to 5120x1440 and gpu/vk/console_draw.h draws what it says.
//
// Sizes are the design's 720-line points (the 15-point font, 19-point rows) times s, the pixels per point that the menu's unit
// gives (the window's height and the Menu size). The plate hangs from the top edge of the frame; everything on it is placed from
// its bottom edge, so the text travels with the edge as the plate slides, and the number of output rows is that of the plate open
// (nothing reflows while it moves).
#pragma once

#include <algorithm>
#include <cmath>
#include <string>

#include "console_ui.h"

namespace mkwvk::console_layout {

struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float w() const { return x1 - x0; }
    float h() const { return y1 - y0; }
};

constexpr float kFont = 15, kRow = 19, kNotifyFont = 12.75f, kNotifyRow = 18;   // (points)
constexpr float kGold = 2, kHair = 1, kBottomRow = 22, kInputGap = 3, kTopPad = 4, kPickerGap = 6, kPickerPad = 8;
constexpr int kPickerItems = 6, kPickerDetail = 2;   // (a box's rows of choices, and the lines for the chosen one's whole text)
constexpr int kPickerRows = 1 + kPickerItems + kPickerDetail;   // (the picker's title, its choices, the chosen one's whole text)
constexpr int kPickerMinOut = 3;   // (the output rows the picker leaves, or it gives up the lines for the whole text)
constexpr float kStripLeft = 0.27f, kStripRight = 0.78f, kStripTop = 0.035f, kStripBottomMax = 0.15f;   // (fractions of the frame)

struct Params {
    float w = 1280, h = 720;   // the window's image
    float s = 1;               // pixels per point (ui::unit)
    float safe = 18;           // the margin the menu keeps clear at each edge (ui::unit; 5 % of the height at Menu size Large)
    int height = console_ui::kHalf;
    bool pad = false;          // a controller: the picker, and Half high at least
    float advance_em = 0.64f;  // the monospace font's advance in em (Libertinus Mono: 640 of 1000)
    float strip_right_max = 1e9f;   // the left edge, in the window, of anything at the top right that the strip must stay clear of
                                    // (the FPS counter's column, #1358's panel under it)
    float strip_left_min = 0;       // the right edge of anything at the top left (the FPS counter's column when it is put there,
                                    // which at the Large size or with the lanes reaches past the 27 % the hearts leave)
};

struct Metrics {
    Rect frame;                // the 16:9 frame in the window (the whole window when it is not wider)
    float font = 0, row = 0, advance = 0, margin = 0;
    float gold = 0, hair = 0, bottom_row = 0, input_gap = 0, picker_h = 0;
    int picker_rows = 0, detail_rows = 0;   // (with a pad: the picker's rows, and the lines of them for the chosen one's whole text)
    float plate_h = 0;         // the plate's height when open
    int cols = 0;              // cells between the margins
    int out_rows = 0;          // output rows when open and not scrolled back (the picker and the input line taken out)
    int effective_height = 0;
};

inline Metrics metrics(const Params& p) {
    Metrics m;
    const float fw = std::min(p.w, p.h * 16.0f / 9.0f);
    m.frame = {std::floor((p.w - fw) * 0.5f), 0, std::floor((p.w - fw) * 0.5f) + fw, p.h};
    m.effective_height = p.pad ? std::max(p.height, (int)console_ui::kHalf) : console_ui::clamp_height(p.height);
    m.font = kFont * p.s, m.row = kRow * p.s, m.advance = m.font * p.advance_em;
    m.gold = std::max(1.0f, kGold * p.s), m.hair = std::max(1.0f, kHair * p.s);
    m.bottom_row = kBottomRow * p.s, m.input_gap = kInputGap * p.s;
    // (the text's margin from the frame's edge: a little over half a cell at the design's size; the menu's safe margin when that is
    // the larger, as at Menu size Large, the TV size)
    m.margin = p.safe > p.h * 0.03f ? p.safe : 9.0f * p.s;
    m.plate_h = std::floor(console_ui::height_fraction(m.effective_height) * p.h);
    m.cols = std::max(8, (int)std::floor((m.frame.w() - 2 * m.margin) / m.advance));
    // (the picker: with the two lines for the chosen one's whole text when the output keeps at least kPickerMinOut rows, else
    // without them: at the Large size a Half plate has no room for both)
    const float base = m.gold + m.bottom_row + m.input_gap + m.row + kPickerGap * p.s + kTopPad * p.s + 2 * kPickerPad * p.s;
    const int left = (int)std::floor((m.plate_h - base - kPickerRows * m.row) / m.row);
    m.detail_rows = p.pad && left >= kPickerMinOut ? kPickerDetail : 0;
    m.picker_rows = 1 + kPickerItems + m.detail_rows;
    m.picker_h = p.pad ? m.picker_rows * m.row + 2 * kPickerPad * p.s : 0;
    const float used = m.gold + m.bottom_row + m.input_gap + m.row + (p.pad ? m.picker_h + kPickerGap * p.s : 0) + kTopPad * p.s;
    m.out_rows = std::max(1, (int)std::floor((m.plate_h - used) / m.row));
    return m;
}

/// Where each part is for a plate whose bottom edge is at y (the slide moves y from 0 to metrics.plate_h)
struct Placed {
    Rect plate, gold, hair, bottom_row, input_row, picker, scroll_row;
    float out_bottom = 0;   // (the output's rows go up from here: row k from the bottom is [out_bottom - (k + 1) row, out_bottom - k row])
    int out_rows = 0;       // (the rows there are: one fewer while scrolled back, the ^ row is one)
};

inline Placed place(const Metrics& m, float y, bool pad, bool scrolled) {
    Placed r;
    r.plate = {m.frame.x0, 0, m.frame.x1, y};
    r.gold = {m.frame.x0, y - m.gold, m.frame.x1, y};
    r.hair = {m.frame.x0, y, m.frame.x1, y + m.hair};
    r.bottom_row = {m.frame.x0, r.gold.y0 - m.bottom_row, m.frame.x1, r.gold.y0};
    r.input_row = {m.frame.x0, r.bottom_row.y0 - m.input_gap - m.row, m.frame.x1, r.bottom_row.y0 - m.input_gap};
    float above = r.input_row.y0;
    if (pad) {
        const float gap = kPickerGap * (m.row / kRow);
        r.picker = {m.frame.x0 + m.margin, above - gap - m.picker_h, m.frame.x1 - m.margin, above - gap};
        above = r.picker.y0;
    }
    r.out_rows = m.out_rows;
    if (scrolled) {
        r.scroll_row = {m.frame.x0, above - m.row, m.frame.x1, above};
        above = r.scroll_row.y0;
        r.out_rows = std::max(1, m.out_rows - 1);
    }
    r.out_bottom = above;
    return r;
}

/// The notify strip: the lines of the closed console, in the free strip of the top edge (right of the hearts, left of the FPS
/// counter and the panel under it, above the co-op feed)
struct Strip {
    Rect box;            // the strip's area
    float font = 0, row = 0, advance = 0;
    int rows = 0;        // as many of kNotifyLines as end above 15 % of the height (Menu size Large shows 3)
    int cols = 0;        // cells a line may take
    static constexpr int kMinCols = 16;   // (a strip narrower than this shows nothing: it has no room)
};

inline Strip strip(const Params& p, const Metrics& m) {
    Strip t;
    const float fw = m.frame.w();
    t.box.x0 = std::max(m.frame.x0 + kStripLeft * fw, p.strip_left_min > 0 ? p.strip_left_min + 8 * p.s : 0.0f);
    t.box.x1 = std::min(m.frame.x0 + kStripRight * fw, p.strip_right_max);
    t.box.y0 = kStripTop * p.h;
    t.font = kNotifyFont * p.s, t.row = kNotifyRow * p.s, t.advance = t.font * p.advance_em;
    t.rows = std::clamp((int)std::floor((kStripBottomMax * p.h - t.box.y0) / t.row), 0, console_ui::kNotifyLines);
    t.cols = std::max(0, (int)std::floor((t.box.w() - 2 * 4 * p.s) / t.advance));   // (4 points of backing at each side)
    if (t.cols < Strip::kMinCols) t.rows = 0;
    t.box.y1 = t.box.y0 + t.rows * t.row;
    return t;
}

/// A text cut to cols cells, with "..." at its end when it was longer
inline std::string fit(const std::string& s, int cols) {
    if ((int)s.size() <= cols) return s;
    if (cols <= 3) return std::string((size_t)std::max(cols, 0), '.');
    return s.substr(0, (size_t)cols - 3) + "...";
}

/// A text on up to two lines of cells cells: the first cut at the last space that fits (at the cells when a word is longer), the
/// second the rest, cut with "..." when it is still too long. Both empty when there is no room
inline void two_lines(const std::string& s, int cells, std::string& a, std::string& b) {
    a.clear(), b.clear();
    if (cells <= 0) return;
    if ((int)s.size() <= cells) {
        a = s;
        return;
    }
    size_t cut = s.rfind(' ', (size_t)cells);
    if (cut == std::string::npos || cut == 0) cut = (size_t)cells;
    a = s.substr(0, cut);
    while (!a.empty() && a.back() == ' ') a.pop_back();
    const size_t rest = s.find_first_not_of(' ', cut);
    if (rest != std::string::npos) b = fit(s.substr(rest), cells);
}

} // namespace mkwvk::console_layout
