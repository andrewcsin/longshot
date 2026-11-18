// (longshot) The developer console as draw calls: the plate, the output, the "^" row, the picker, the "]" line with its caret, the
// bottom row, the gold line, and, with the console closed, the notify lines. A template over a Sink so that the same code draws
// onto Dear ImGui's draw list in the game (gpu/vk/vk_console.cpp) and onto a recorder in tests/console_ui_test.cpp, which checks
// the sequence of calls: nothing here includes ImGui.
//
// A Sink has these members (all positions in the window's pixels, a text's y is the top of its row):
//     void fill(Rect r, Rgba c);
//     void pill(Rect r, float radius, Rgba fill, Rgba edge, float edge_width);
//     void text(float x, float y, float px, Rgba c, const char* begin, const char* end);
// The font is monospace: a text's width is its length times the advance the layout was made with.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "console_layout.h"

namespace mkwvk::console_draw {

using console_layout::Rect;
using console_ui::Style;

struct Rgba {
    uint8_t r, g, b, a;
};
constexpr Rgba rgba(int r, int g, int b, int a = 255) { return {(uint8_t)r, (uint8_t)g, (uint8_t)b, (uint8_t)a}; }
inline Rgba alpha(Rgba c, float k) { return {c.r, c.g, c.b, (uint8_t)(std::clamp(c.a * k, 0.0f, 255.0f) + 0.5f)}; }

// the palette: the Insert menu's (gpu/vk/vk_ui.h) and the console's own (the design's mockups)
constexpr Rgba kPlate = rgba(13, 9, 5), kGold = rgba(222, 152, 40), kGoldInk = rgba(36, 24, 8), kHair = rgba(0, 0, 0, 140);
constexpr Rgba kInk = rgba(240, 232, 214), kBright = rgba(255, 250, 240), kDim = rgba(168, 156, 136), kEcho = rgba(232, 198, 106);
constexpr Rgba kWarn = rgba(245, 154, 60), kErr = rgba(224, 128, 107), kVersion = rgba(184, 146, 95);
constexpr Rgba kBadge = rgba(122, 58, 20), kBadgeEdge = rgba(242, 178, 90), kBadgeInk = rgba(255, 230, 184);
constexpr Rgba kChip = rgba(70, 54, 31), kChipEdge = rgba(122, 98, 64), kBox = rgba(36, 28, 19, 248), kSelect = rgba(92, 70, 42, 248);
constexpr Rgba kBacking = rgba(11, 8, 5, 140);   // (the notify lines': 55 %)

inline Rgba style_colour(Style s) {
    switch (s) {
    case Style::kEcho: return kEcho;
    case Style::kDim: return kDim;
    case Style::kWarn: return kWarn;
    case Style::kErr: return kErr;
    case Style::kName: return kBright;
    default: return kInk;
    }
}

/// What the console is showing, besides the model: the clock, the build's version text, the room badge, and (a pad) the chips
struct Scene {
    int64_t now_ms = 0;
    std::string version;   // ("Longshot v3.0.0-rc.1")
    std::string badge;     // (the room badge's text; empty: none)
    bool chips = false;    // (a controller: the button chips take the left of the bottom row)
};

constexpr int kBlinkMs = 250;   // (the cursor changes this often: Quake's con_cursorspeed 4)

namespace detail {
template <class S>
void text_at(S& sink, float x, float y, float px, Rgba c, const std::string& t, int from = 0, int len = -1) {
    if (len < 0) len = (int)t.size() - from;
    if (len > 0) sink.text(x, y, px, c, t.data() + from, t.data() + from + len);
}
/// A row of the output: x its left (a continuation is indented), a Tab list's name bright and its text dim
template <class S>
void out_row(S& sink, const console_ui::Output::Row& r, float x, float y, float adv, float px) {
    const console_ui::OutLine& l = *r.line;
    const float x0 = x + (r.first ? 0 : console_ui::kWrapIndent * adv);
    if (l.style == Style::kName && l.split > 0) {
        const int a = std::clamp(l.split - r.start, 0, r.len);   // (the cells of this row that are the name)
        text_at(sink, x0, y, px, style_colour(Style::kName), l.text, r.start, a);
        text_at(sink, x0 + a * adv, y, px, kDim, l.text, r.start + a, r.len - a);
    } else {
        text_at(sink, x0, y, px, style_colour(l.style), l.text, r.start, r.len);
    }
}
/// The cells from a choice's label to its dim description, in the picker
constexpr int kLabelCells = 11;
/// One box of the picker. A choice is one line: a label cut to its column and a description cut with "..." at the box's edge. The
/// chosen one, when something of it was cut, has its whole text below the choices, on up to two lines
template <class S>
void picker_box(S& sink, const console_ui::Picker& pk, int which, Rect b, const console_layout::Metrics& m, float s) {
    sink.pill(b, 2 * s, kBox, kChipEdge, std::max(1.0f, s));
    const char* title = which == console_ui::Picker::kRecent ? "Recent  (LB)" : "Suggested  (RB)";
    const float adv = m.advance * 14.0f / 15.0f, px = m.font * 14.0f / 15.0f, pad = 8 * s;
    text_at(sink, b.x0 + pad, b.y0 + 4 * s, px, kGold, title);
    const auto& items = pk.items[which];
    const int rows = console_layout::kPickerItems, n = (int)items.size(), sel = pk.sel[which];
    const float x0 = b.x0 + pad + 4 * s;
    const int cells = std::max(0, (int)std::floor((b.x1 - pad - x0) / adv));   // (one line of the box)
    const int first = std::clamp(sel - (rows - 1), 0, std::max(0, n - rows));
    const std::string* whole = nullptr;   // (the chosen one's text, when its line cut it)
    for (int i = 0; i < rows && first + i < n; i++) {
        const float y = b.y0 + pad + m.row * (i + 1) - 1 * s;
        const bool on = pk.tab == which && first + i == sel;
        if (on) sink.pill({b.x0 + 3 * s, y, b.x1 - 3 * s, y + m.row}, 2 * s, kSelect, kGold, std::max(1.0f, 1.5f * s));
        const console_ui::Picker::Item& it = items[first + i];
        const bool desc = !it.desc.empty();
        const std::string label = console_layout::fit(it.label, desc ? kLabelCells - 1 : cells);
        text_at(sink, x0, y + 2 * s, px, on ? kBright : kInk, label);
        bool cut = label.size() != it.label.size();
        if (desc) {
            const std::string text = console_layout::fit(it.desc, std::max(0, cells - kLabelCells));
            if (cells > kLabelCells) text_at(sink, x0 + kLabelCells * adv, y + 2 * s, px, kDim, text);
            cut |= text.size() != it.desc.size();
        }
        if (on && cut) whole = desc ? &it.desc : &it.label;
    }
    if (whole && m.detail_rows >= console_layout::kPickerDetail) {
        std::string a, c;
        console_layout::two_lines(*whole, cells, a, c);
        const float y = b.y0 + pad + m.row * (rows + 1) - 1 * s;   // (the row after the last choice)
        sink.fill({b.x0 + pad, y, b.x1 - pad, y + std::max(1.0f, s)}, kChipEdge);
        text_at(sink, x0, y + 3 * s, px, kInk, a);
        text_at(sink, x0, y + 3 * s + m.row, px, kInk, c);
    }
}
} // namespace detail

/// The plate and what is on it, for a plate whose bottom edge is at pl.plate.y1 (the slide's place: nothing is drawn at 0). The
/// calls come in this order: the plate's fill, the output's rows from the oldest to the newest, the "^" row (scrolled back), the
/// picker (a pad), the "]" line (its caret block first, then the text), the bottom row (chips or room badge at the left, the
/// version at the right), the gold line with its hair.
template <class S>
void draw_plate(S& sink, const console_ui::Console& con, const console_layout::Metrics& m, const console_layout::Placed& pl,
                const Scene& sc, float s) {
    if (pl.plate.y1 <= 0) return;
    const float adv = m.advance, px = m.font, x = m.frame.x0 + m.margin;
    sink.fill(pl.plate, alpha(kPlate, console_ui::plate_alpha(m.effective_height)));
    // the output, bottom up: the newest row at out_bottom
    std::vector<console_ui::Output::Row> rows;
    con.out.view(m.cols, pl.out_rows, rows);
    for (size_t i = 0; i < rows.size(); i++) {
        const float bottom = pl.out_bottom - (float)(rows.size() - 1 - i) * m.row;
        detail::out_row(sink, rows[i], x, bottom - m.row + (m.row - px) * 0.5f, adv, px);
    }
    if (con.out.scrolled()) {   // (Quake II's marker: a ^ at every fourth cell)
        std::string up;
        for (int c = 0; c < m.cols; c += 4) up += std::string(1, '^') + "   ";
        detail::text_at(sink, x, pl.scroll_row.y0 + (m.row - px) * 0.5f, px, alpha(kGold, 0.85f), up, 0, m.cols);
    }
    if (con.pad_mode) {
        const float w = (pl.picker.w() - 8 * s) * 0.5f;
        const Rect a{pl.picker.x0, pl.picker.y0, pl.picker.x0 + w, pl.picker.y1};
        const Rect b{pl.picker.x1 - w, pl.picker.y0, pl.picker.x1, pl.picker.y1};
        detail::picker_box(sink, con.picker, console_ui::Picker::kRecent, a, m, s);
        detail::picker_box(sink, con.picker, console_ui::Picker::kSuggested, b, m, s);
    }
    {   // the "]" line: the prompt, the text from the first cell that shows, the caret
        const int cols = std::max(1, m.cols - 1);
        const int first = con.line.first_col(cols);
        const float y = pl.input_row.y0 + (m.row - px) * 0.5f;
        const std::string& t = con.line.text();
        detail::text_at(sink, x, y, px, kEcho, "]");
        const bool blink = (sc.now_ms / kBlinkMs) % 2 == 0;
        const float cx = x + (1 + con.line.caret() - first) * adv;
        if (blink) sink.fill({cx, pl.input_row.y0 + 1 * s, cx + adv, pl.input_row.y1 - 1 * s}, kGold);
        detail::text_at(sink, x + adv, y, px, kInk, t, first, std::min((int)t.size() - first, cols));
        if (blink && con.line.caret() < (int)t.size()) detail::text_at(sink, cx, y, px, kGoldInk, t, con.line.caret(), 1);
    }
    {   // the bottom row: chips or the room badge at the left, the version at the right
        const float spx = console_layout::kNotifyFont * s, sadv = spx * (adv / px);
        const float y = pl.bottom_row.y0 + (pl.bottom_row.h() - spx) * 0.5f;
        float lx = x;
        if (sc.chips) {
            static const char* const chips[][2] = {{"D-pad", "choose"}, {"A", "run"}, {"X", "edit"}, {"Y", "clear"}, {"LB RB", "list"}, {"B", "close"}};
            for (const auto& c : chips) {
                const float kw = ((float)strlen(c[0]) + 1.4f) * sadv;
                sink.pill({lx, y - 2 * s, lx + kw, y + spx + 2 * s}, 4 * s, kChip, kChipEdge, std::max(1.0f, s));
                detail::text_at(sink, lx + 0.7f * sadv, y, spx, kBright, c[0]);
                lx += kw + 5 * s;
                detail::text_at(sink, lx, y, spx, kInk, c[1]);
                lx += ((float)strlen(c[1]) + 2.5f) * sadv;
            }
        }
        if (!sc.badge.empty()) {
            const float bw = ((float)sc.badge.size() + 2.0f) * sadv;
            sink.pill({lx, y - 2 * s, lx + bw, y + spx + 2 * s}, (spx + 4 * s) * 0.5f, kBadge, kBadgeEdge, std::max(1.0f, 1.2f * s));
            detail::text_at(sink, lx + sadv, y, spx, kBadgeInk, sc.badge);
        }
        const float vw = (float)sc.version.size() * sadv;
        detail::text_at(sink, m.frame.x1 - m.margin - vw, y, spx, kVersion, sc.version);
    }
    sink.fill(pl.gold, kGold);   // (the line at the plate's bottom edge, and a dark hair under it so it reads over a pale sky)
    sink.fill(pl.hair, kHair);
}

/// The notify lines of the closed console, in the strip: a backing sized to the widest of them, each line cut with "..." at the
/// strip's width and faded over its last half second. Nothing when there are none
template <class S>
void draw_notify(S& sink, const console_layout::Strip& st, const std::vector<console_ui::NotifyLine>& lines, float s) {
    if (lines.empty() || st.rows <= 0 || st.cols <= 0) return;
    std::vector<std::string> shown;
    size_t widest = 0;
    float strongest = 0;
    for (const auto& l : lines) {
        shown.push_back(console_layout::fit(l.line->text, st.cols));
        widest = std::max(widest, shown.back().size());
        strongest = std::max(strongest, l.alpha);
    }
    const float pad = 4 * s;
    sink.fill({st.box.x0, st.box.y0 - 2 * s, st.box.x0 + (float)widest * st.advance + 2 * pad, st.box.y0 + (float)lines.size() * st.row + 2 * s},
              alpha(kBacking, strongest));
    for (size_t i = 0; i < lines.size(); i++) {
        const float y = st.box.y0 + (float)i * st.row + (st.row - st.font) * 0.5f;
        detail::text_at(sink, st.box.x0 + pad, y, st.font, alpha(style_colour(lines[i].line->style == Style::kName ? Style::kInk : lines[i].line->style), lines[i].alpha), shown[i]);
    }
}

} // namespace mkwvk::console_draw
