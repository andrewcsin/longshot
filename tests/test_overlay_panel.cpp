// tests/test_overlay_panel.py: gpu/vk/overlay_panel.h, the overlay panel's text store and its place beside the FPS counter
// (gpu/vk/fps_stats.h column_height / column_box: the box the counter fills), at every level, corner, menu size and counter size
#include "../gpu/vk/overlay_panel.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)
#define CHECKF(name, condition, ...) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d: ", name, __LINE__); std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); return 1; } } while (0)

namespace fs = mkwvk::fps_stats;
namespace op = mkwvk::overlay_panel;

// ui::unit (gpu/vk/vk_ui.h; tests/test_overlay_panel.py checks the text is still this): pixels per point, and the margin
static float unit(float h, int size, float* margin) {
    if (size < 1 || size > 3) size = 2;
    const float k = size == 1 ? 0.85f : size == 3 ? 1.3f : 1.0f;
    *margin = h * (size == 3 ? 0.05f : 0.025f);
    return h / 720.0f * k;
}
// vk_menu.cpp fps_scale: the counter's own size (the FPS counter size row: 0 follows the menu's)
static float fps_scale(float menu_s, float h, int fps_size) {
    if (fps_size < 1 || fps_size > 3) return menu_s;
    static const float fixed[] = {1.0f, 1.5f, 2.0f};
    return std::min(fixed[fps_size - 1], h / 720.0f * 1.3f);
}
// the column's height as draw_fps added it up before column_height was one function: the new one must agree to the pixel
static float old_height(int level, float s, bool sub, bool ms, bool rt_lane, int dev_shown, int dev_rows, int foot) {
    const float row = 17 * s, gh = 50 * s, lh = 16 * s;
    float h = 32 * s + (sub ? row : 0);
    if (level >= fs::kFrameTime && ms) h += row;
    if (level >= fs::kGraph) h += 8 * s + gh + 4 * s;
    if (level >= fs::kBreakdown) h += (rt_lane ? 36 * s + 6 * lh : 0) + 10 * s + 11 * lh + 12 * s;
    if (level >= fs::kDev && dev_shown) h += 6 * s + dev_rows * lh;
    if (foot) h += 6 * s + foot * lh;
    return h;
}

// the footer's lines as the counter shows them (the version as the banner says it, then the CPU, the GPU and its driver), fitted to
// the graph's width gw by fs::fit_line as draw_fps does. There is no font here: a character is 0.55 of the label's size (12 points)
// wide, a proportional face's usual average, so the lines come out about as wide as drawn, the long ones cut at gw. Lines past
// gw are the case: they are drawn at the column's edge and reach inward by their own width
struct Footer {
    std::string line[4];
    float w[4] = {};
    float widest = 0;
};
static Footer footer_of(int foot, float cs, float gw) {
    static const char* const text[4] = {"Longshot v3.0.0-rc.7-4-g9f88d7fb1", "13th Gen Intel(R) Core(TM) i9-13900K",
                                        "NVIDIA GeForce RTX 4090", "NVIDIA 615.78.08 (Vulkan 1.4.312)"};
    const auto width = [&](const std::string& t) { return 0.55f * 12 * cs * (float)t.size(); };
    Footer f;
    for (int i = 0; i < 4; i++) f.line[i] = fs::fit_line(text[i], gw, width);
    for (int i = 0; i < foot; i++) f.w[i] = width(f.line[i]);
    f.widest = fs::footer_width(f.line, foot, width);
    return f;
}
// the x range of footer line i of a column in this corner: at the column's edge, reaching inward by its width
static void footer_x(const Footer& f, int i, int corner, float win_w, float safe, float* x0, float* x1) {
    *x0 = (corner & 1) ? safe : win_w - safe - f.w[i];
    *x1 = *x0 + f.w[i];
}

int main() {
    // ---- the text: what the bridge hands over, cleaned again, held under its own lock ----
    {
        op::Store st;
        std::string got;
        uint64_t seen = 0;
        CHECK("fresh: nothing", !st.active() && !st.take(&seen, &got));
        st.set("GOAL chest\n> go-near  82%");
        CHECK("set: active, taken once", st.active() && st.take(&seen, &got) && got == "GOAL chest\n> go-near  82%");
        CHECK("not taken twice", !st.take(&seen, &got));
        st.set("GOAL chest\n> go-near  82%");
        CHECK("the same text again is a change too (a new frame's panel)", st.take(&seen, &got));
        st.set("a\x1b[31m b\r\nc\t");
        CHECK("controls dropped again", st.take(&seen, &got) && got == "a[31m b\nc");
        st.set("");
        CHECK("empty clears", !st.active() && st.take(&seen, &got) && got.empty());
        st.set("shown");
        st.set(nullptr);
        CHECK("null clears", !st.active() && st.take(&seen, &got) && got.empty());
        st.set("shown");
        st.set("bad \xff");
        CHECK("not UTF-8: cleared, never drawn", !st.active() && st.take(&seen, &got) && got.empty());
        std::string big(OVERLAY_TEXT_MAX, 'x');
        st.set(big.c_str());
        CHECK("2048 bytes", st.active() && st.take(&seen, &got) && got == big);
        big += "y";
        st.set(big.c_str());
        CHECK("2049 bytes: cleared", !st.active() && st.take(&seen, &got) && got.empty());
        std::string many;
        for (int i = 0; i < OVERLAY_TEXT_LINES + 1; i++) many += i ? "\nl" : "l";
        st.set(many.c_str());
        CHECK("17 lines: cleared", !st.active() && st.take(&seen, &got) && got.empty());
        st.set(" \n ");
        CHECK("nothing to see: cleared", !st.active());
        // (a writer and a reader: every text taken is one that was set, whole)
        const std::string a(1500, 'a'), b = std::string(700, 'b') + "\n" + std::string(700, 'c');
        std::atomic<bool> stop{false};
        std::thread writer([&] {
            for (int i = 0; !stop.load(); i++) st.set(i % 3 == 0 ? a.c_str() : i % 3 == 1 ? b.c_str() : "");
        });
        uint64_t s2 = 0;
        int takes = 0;
        bool whole = true;
        for (int i = 0; i < 200000 && takes < 20000; i++) {
            std::string t;
            if (st.take(&s2, &t)) takes++, whole &= t == a || t == b || t.empty();
        }
        stop = true;
        writer.join();
        CHECK("a taken text is whole, one that was set", whole && takes > 0);
    }

    // ---- the counter's column: its height as one function, its box at its corner ----
    {
        for (int level = fs::kOff; level < fs::kLevels; level++)
            for (float s : {0.6f, 1.0f, 1.5f, 2.6f})
                for (int bits = 0; bits < 8; bits++)
                    for (int dev : {0, 1, 7, 11})
                        for (int foot : {0, 1, 4}) {
                            const bool sub = bits & 1, ms = bits & 2, rt = bits & 4;
                            const fs::ColumnRows rows{sub, ms, rt, dev ? 10 : 0, dev, foot};
                            const float want = old_height(level, s, sub, ms, rt, dev ? 10 : 0, dev, foot);
                            CHECKF("column height is draw_fps's", std::fabs(fs::column_height(level, s, rows) - want) < 1e-3f,
                                   "level %d s %g bits %d dev %d foot %d: %g vs %g", level, s, bits, dev, foot,
                                   fs::column_height(level, s, rows), want);
                        }
        const fs::Box tr = fs::column_box(0, 1280, 720, 18, 200, 100), tl = fs::column_box(1, 1280, 720, 18, 200, 100),
                      br = fs::column_box(2, 1280, 720, 18, 200, 100), bl = fs::column_box(3, 1280, 720, 18, 200, 100),
                      under = fs::column_box(0, 1280, 720, 18, 200, 100, 70);
        CHECK("top right", tr.x0 == 1280 - 18 - 200 && tr.x1 == 1280 - 18 && tr.y0 == 18 && tr.y1 == 118);
        CHECK("top left", tl.x0 == 18 && tl.x1 == 218 && tl.y0 == 18 && tl.y1 == 118);
        CHECK("bottom right", br.x1 == 1262 && br.y1 == 720 - 18 && br.y0 == 720 - 18 - 100);
        CHECK("bottom left", bl.x0 == 18 && bl.y1 == 702);
        CHECK("under the banner: the top it was given (top corners)", under.y0 == 70 && under.y1 == 170);
        CHECK("a corner out of range: the row's clamp", fs::column_box(9, 1280, 720, 18, 200, 100).x0 == 18 &&
                                                          fs::column_box(-4, 1280, 720, 18, 200, 100).x1 == 1262);
        // (the width: the widest of the lines; from the graph on the graph's own, with its scale's labels outside it)
        CHECK("width at FPS: the number", std::fabs(fs::column_width(fs::kFps, 1, 80, 0, 0, 30, 0) - 80) < 1e-3f);
        CHECK("width: a longer line wins", std::fabs(fs::column_width(fs::kFrameTime, 1, 80, 120, 150, 30, 0) - 150) < 1e-3f);
        CHECK("width at the graph", std::fabs(fs::column_width(fs::kGraph, 2, 80, 0, 0, 60, 0) - (208 * 2 + 5 * 2 + 60)) < 1e-3f);
        CHECK("width at the Breakdown", std::fabs(fs::column_width(fs::kBreakdown, 1, 80, 0, 0, 30, 0) - (280 + 5 + 30)) < 1e-3f);
        // (the footer's lines count: the widest as drawn wins when it is the widest, and changes nothing when it is not)
        CHECK("width: the footer's widest line wins", std::fabs(fs::column_width(fs::kFps, 1, 80, 0, 0, 30, 250) - 250) < 1e-3f);
        CHECK("width: a narrower footer changes nothing", std::fabs(fs::column_width(fs::kFrameTime, 1, 80, 120, 150, 30, 140) - 150) < 1e-3f);
        CHECK("width at the graph: a footer inside the graph's width changes nothing",
              std::fabs(fs::column_width(fs::kGraph, 2, 80, 0, 0, 60, 208 * 2) - (208 * 2 + 5 * 2 + 60)) < 1e-3f);
        // (the footer's lines: fitted to the room with "...", the widest of the ones shown counted)
        {
            const auto seven = [](const std::string& t) { return 7.0f * (float)t.size(); };
            CHECK("a line that fits is kept", fs::fit_line("NVIDIA 615", 70, seven) == "NVIDIA 615");
            CHECK("a line past the room loses its end", fs::fit_line("NVIDIA GeForce RTX 4090", 105, seven) == "NVIDIA GeFor...");
            CHECK("no space before the dots", fs::fit_line("NVIDIA GeForce RTX 4090", 70, seven) == "NVIDIA...");
            const std::string lines[4] = {"abc", "abcdefgh", "ab", "abcdefghijkl"};
            CHECK("the widest of the lines shown", fs::footer_width(lines, 1, seven) == 21 && fs::footer_width(lines, 3, seven) == 56 &&
                                                   fs::footer_width(lines, 4, seven) == 84 && fs::footer_width(lines, 0, seven) == 0);
            const Footer f = footer_of(4, 1.0f, 208);
            CHECK("the version, CPU and driver lines are cut at the room, the GPU's is not",
                  f.w[0] <= 208 && f.w[1] <= 208 && f.w[3] <= 208 && f.line[0].size() < 34 && f.line[2] == "NVIDIA GeForce RTX 4090" &&
                  f.widest > 190);
        }
    }

    // ---- where the panel goes: beside or under the counter, never over it, inside the window ----
    {
        struct Win { int w, h; bool wide_enough; };   // (wide_enough: 4:3 or wider, where the panel must always be found a place)
        const Win wins[] = {{640, 360, true},   {1280, 720, true},  {1366, 768, true},  {1920, 1080, true}, {2560, 1440, true},
                            {3840, 2160, true}, {1280, 800, true},  {2560, 1080, true}, {3440, 1440, true}, {5120, 1440, true},
                            {1024, 768, true},  {960, 720, true},   {1280, 1024, true}, {800, 800, false},  {720, 1280, false}};
        int checked = 0, shown = 0, beside = 0, stacked = 0, shrunk = 0, clipped = 0, footers = 0;
        for (const Win& win : wins)
            for (int size = 1; size <= 3; size++) {
                float safe;
                const float s = unit((float)win.h, size, &safe);
                for (int fps_size = 0; fps_size <= 3; fps_size++) {
                    const float cs = fps_scale(s, (float)win.h, fps_size);
                    for (int level = fs::kOff; level < fs::kLevels; level++)
                        for (int corner = 0; corner < 4; corner++)
                            for (int lines : {1, 6, 14, 16}) {
                                for (int variant = 0; variant < 4; variant++) {
                                    // (variant 0 the usual rows, 1 every optional row on, 2 a Dev page of 11 rows and the four footer
                                    // lines, 3 the version line alone at the foot: Version and hardware always on, the CPU and GPU lines off)
                                    const fs::ColumnRows rows{variant >= 1 && variant <= 2, variant >= 1 && variant <= 2,
                                                              variant >= 1 && variant <= 2, variant == 2 ? 10 : 0,
                                                              variant == 2 ? 11 : 0, variant == 2 ? 4 : variant == 3 ? 1 : 0};
                                    const float gw = (level >= fs::kBreakdown ? 280 : 208) * cs;
                                    const Footer foot_lines = footer_of(rows.foot, cs, gw);
                                    fs::Box counter{};
                                    const bool has_counter = level > fs::kOff;
                                    if (has_counter) {
                                        const float h = fs::column_height(level, cs, rows);
                                        const float w = fs::column_width(level, cs, 100 * cs, variant ? 200 * cs : 0, variant ? 190 * cs : 0, 30 * cs,
                                                                         foot_lines.widest);
                                        counter = fs::column_box(corner, (float)win.w, (float)win.h, safe, w, h);
                                    }
                                    // (the widest panel the pilot sends: its lines at the width cap)
                                    const op::Size size_px{(op::kMaxTextPt + 2 * op::kPad) * s,
                                                           lines * op::kPx * op::kLineK * s + 2 * op::kPad * s};
                                    const op::Placed p = op::place((float)win.w, (float)win.h, safe, corner,
                                                                   has_counter ? &counter : nullptr, op::kGap * s, size_px,
                                                                   op::kMinWidthPt * s);
                                    checked++;
                                    if (has_counter && rows.foot) {
                                        // (the box the panel is kept clear of holds every footer line as drawn: at the column's edge,
                                        // reaching inward by its own width. Without the footer in the column's width it did not)
                                        for (int i = 0; i < rows.foot; i++) {
                                            float x0, x1;
                                            footer_x(foot_lines, i, corner, (float)win.w, safe, &x0, &x1);
                                            CHECKF("the counter's box holds every footer line", x0 >= counter.x0 - 0.5f && x1 <= counter.x1 + 0.5f,
                                                   "%dx%d menu %d counter size %d level %d corner %d line %d: %g to %g, box %g to %g", win.w, win.h,
                                                   size, fps_size, level, corner, i, x0, x1, counter.x0, counter.x1);
                                            footers++;
                                        }
                                    }
                                    if (!p.shown) {
                                        CHECKF("a panel is found a place at 4:3 and wider", !win.wide_enough,
                                               "%dx%d menu %d counter size %d level %d corner %d lines %d variant %d", win.w, win.h,
                                               size, fps_size, level, corner, lines, variant);
                                        continue;
                                    }
                                    shown++, beside += p.beside, stacked += !p.beside, shrunk += p.k < 1, clipped += p.box.x1 - p.box.x0 < size_px.w * p.k - 0.5f;
                                    const op::Box& b = p.box;
                                    CHECKF("inside the window", b.x0 >= safe - 0.5f && b.y0 >= safe - 0.5f && b.x1 <= win.w - safe + 0.5f &&
                                                                    b.y1 <= win.h - safe + 0.5f,
                                           "%dx%d menu %d level %d corner %d: %g %g %g %g (safe %g)", win.w, win.h, size, level,
                                           corner, b.x0, b.y0, b.x1, b.y1, safe);
                                    CHECKF("a size it can be read at", p.k >= op::kMinK - 1e-4f && p.k <= 1.0f, "k %g", p.k);
                                    CHECKF("not wider than it asked, not narrower than the least",
                                           b.x1 - b.x0 <= size_px.w * p.k + 0.5f && b.x1 - b.x0 >= std::min(size_px.w * p.k, op::kMinWidthPt * s * p.k) - 0.5f,
                                           "%g of %g", b.x1 - b.x0, size_px.w * p.k);
                                    CHECKF("its height is its size", std::fabs(b.y1 - b.y0 - size_px.h * p.k) < 0.5f, "%g", b.y1 - b.y0);
                                    if (has_counter) {
                                        const float gap = op::kGap * s;
                                        const bool apart = b.x0 >= counter.x1 + gap - 0.5f || b.x1 <= counter.x0 - gap + 0.5f ||
                                                           b.y0 >= counter.y1 + gap - 0.5f || b.y1 <= counter.y0 - gap + 0.5f;
                                        CHECKF("clear of the counter", apart,
                                               "%dx%d menu %d counter size %d level %d corner %d lines %d variant %d: panel %g %g %g %g, counter %g %g %g %g",
                                               win.w, win.h, size, fps_size, level, corner, lines, variant, b.x0, b.y0, b.x1, b.y1,
                                               counter.x0, counter.y0, counter.x1, counter.y1);
                                        // (a panel under a tall counter would sit on the HUD's map, low in the same corner: where it fits beside
                                        // the counter, at 16:9 and wider with the counter's own size, it goes there: it ends within the top
                                        // kStackReach of the window, or from a bottom corner starts within the bottom kStackReach)
                                        if (win.w >= win.h * 16 / 9 - 1 && fps_size == 0 && level <= fs::kBreakdown && lines <= 14 && !p.beside) {
                                            CHECKF("under the counter only within reach",
                                                   corner >= 2 ? b.y0 >= win.h * (1 - op::kStackReach) - 0.5f : b.y1 <= win.h * op::kStackReach + 0.5f,
                                                   "%dx%d menu %d level %d corner %d lines %d variant %d: %g %g", win.w, win.h, size, level, corner,
                                                   lines, variant, b.y0, b.y1);
                                        }
                                    } else {   // (no counter: the corner's own, at the safe edge)
                                        const bool left = corner & 1, bottom = corner >= 2;
                                        CHECK("no counter: in the corner", (left ? b.x0 == safe : std::fabs(b.x1 - (win.w - safe)) < 0.5f) &&
                                                                              (bottom ? std::fabs(b.y1 - (win.h - safe)) < 0.5f : b.y0 == safe));
                                    }
                                }
                            }
                }
            }
        std::printf("checked %d layouts, %d placed (%d under the counter, %d beside it, %d smaller than asked, %d narrower than asked)\n",
                    checked, shown, stacked, beside, shrunk, clipped);
        CHECK("both places are used, and the sweep is not empty", checked > 10000 && stacked > 100 && beside > 100);
        CHECK("the footers are swept", footers > 10000);
        // the usual case, on the usual window: the panel of 14 lines beside the Breakdown, in full size, the counter's corner kept
        float safe;
        const float s = unit(1080, 2, &safe);
        const fs::Box counter = fs::column_box(0, 1920, 1080, safe, fs::column_width(fs::kBreakdown, s, 100 * s, 0, 0, 30 * s, 0),
                                               fs::column_height(fs::kBreakdown, s, {false, true, true, 0, 0, 0}));
        const op::Size sz{(op::kMaxTextPt + 2 * op::kPad) * s, 14 * op::kPx * op::kLineK * s + 2 * op::kPad * s};
        const op::Placed p = op::place(1920, 1080, safe, 0, &counter, op::kGap * s, sz, op::kMinWidthPt * s);
        CHECK("1080p Medium, Breakdown, top right: the panel beside it at full size", p.shown && p.beside && p.k == 1.0f &&
                                                                                     p.box.x1 <= counter.x0 && p.box.y0 == safe);
        const fs::Box small = fs::column_box(0, 1920, 1080, safe, fs::column_width(fs::kFps, s, 100 * s, 0, 0, 30 * s, 0),
                                             fs::column_height(fs::kFps, s, {false, false, false, 0, 0, 0}));
        const op::Placed q = op::place(1920, 1080, safe, 0, &small, op::kGap * s, sz, op::kMinWidthPt * s);
        CHECK("1080p Medium, FPS: the panel under the number, at the right edge", q.shown && !q.beside && q.box.y0 >= small.y1 &&
                                                                                 std::fabs(q.box.x1 - (1920 - safe)) < 0.5f);
        // (a counter taller than the window: the panel beside it, never over it)
        const fs::Box tall = fs::column_box(1, 800, 600, 15, 300, 900);
        const op::Placed r = op::place(800, 600, 15, 1, &tall, 8, {300, 200}, 150);
        CHECK("a counter as tall as the window: beside it", r.shown && r.beside && r.box.x0 >= tall.x1 + 8 - 0.5f);
        const op::Placed none = op::place(400, 300, 15, 1, &tall, 8, {300, 200}, 250);
        CHECK("no room beside and none under: not shown", !none.shown);
        // ---- the review's case: 1280x720, the Large Menu size, the FPS level, the four footer rows, a 16-line panel. The stack
        // is past the reach, so the panel goes beside the counter, toward the middle; the footer's lines reach inward from the
        // counter's edge by their own width, and with a box that did not hold them the panel was put over them ----
        for (int corner = 0; corner < 4; corner++) {
            float safe;
            const float s = unit(720, 3, &safe), cs = fps_scale(s, 720, 0), gw = 208 * cs;
            const Footer f = footer_of(4, cs, gw);
            const fs::ColumnRows rows{false, false, false, 0, 0, 4};
            const float h = fs::column_height(fs::kFps, cs, rows);
            const fs::Box before = fs::column_box(corner, 1280, 720, safe, fs::column_width(fs::kFps, cs, 100 * cs, 0, 0, 30 * cs, 0), h);
            const fs::Box now = fs::column_box(corner, 1280, 720, safe, fs::column_width(fs::kFps, cs, 100 * cs, 0, 0, 30 * cs, f.widest), h);
            const op::Size sz{(op::kMaxTextPt + 2 * op::kPad) * s, 16 * op::kPx * op::kLineK * s + 2 * op::kPad * s};
            const op::Placed old_p = op::place(1280, 720, safe, corner, &before, op::kGap * s, sz, op::kMinWidthPt * s);
            const op::Placed new_p = op::place(1280, 720, safe, corner, &now, op::kGap * s, sz, op::kMinWidthPt * s);
            // (does the panel's box meet a footer line's text: the rows are the column's last four, one lh high each)
            const auto over_footer = [&](const op::Placed& p, const fs::Box& counter) {
                for (int i = 0; i < 4; i++) {
                    float x0, x1;
                    footer_x(f, i, corner, 1280, safe, &x0, &x1);
                    const float y0 = counter.y1 - (4 - i) * 16 * cs, y1 = y0 + 16 * cs;
                    if (p.box.x0 < x1 && p.box.x1 > x0 && p.box.y0 < y1 && p.box.y1 > y0) return true;
                }
                return false;
            };
            CHECKF("the review's case: the footer is wider than the number", f.widest > 100 * cs + 40, "corner %d: %g", corner, f.widest);
            CHECKF("the review's case: the stack is past the reach, so beside", old_p.shown && old_p.beside && new_p.shown && new_p.beside,
                   "corner %d", corner);
            CHECKF("the review's case: with the box of the width before the footer counted, the panel is put over the footer text",
                   over_footer(old_p, before), "corner %d: panel %g %g %g %g", corner, old_p.box.x0, old_p.box.y0, old_p.box.x1, old_p.box.y1);
            CHECKF("the review's case: with the footer in the width the panel ends clear of the box and of every footer row",
                   !over_footer(new_p, now) && (new_p.box.x1 <= now.x0 - op::kGap * s + 0.5f || new_p.box.x0 >= now.x1 + op::kGap * s - 0.5f),
                   "corner %d: panel %g %g %g %g, box %g %g %g %g", corner, new_p.box.x0, new_p.box.y0, new_p.box.x1, new_p.box.y1,
                   now.x0, now.y0, now.x1, now.y1);
        }
    }
    std::puts("PASS: overlay_panel");
    return 0;
}
