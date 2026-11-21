"""Script mods' UI, the renderer's layout (gpu/vk/modui_layout.cpp) on synthetic trees, without ImGui or a GPU.

The layout is built as it is with a stand-in for the fonts (every byte 0.5 em wide, wrapped at a whole number of bytes, lines
1.3 em apart) and checked on trees made here: a Column's padding, gap and stretch; a Row's grow (a Spacer), its justify
(between, center) and its shrink when too wide (inputs given half each); align center; wrap into lines; a Text wrapped to
its room; a Scroll's content height, its offset held to its ends, and its clip; a Grid's cells; Tabs laying out only the tab
shown; fixed width and height; the HUD's 3x3 cells and its roots stacked in a region without overlap (from the top and from
the bottom, at their anchors); the virtual screen at 16:9, ultrawide (the HUD to the screen's edges, or the middle 16:9),
21:9 at 1440 lines and 4:3; the navigation between controls by direction; and the windows' frames and the mouse's hits on
them (gpu/vk/vk_modui.cpp modui_tick): a window centred, its cascade place offsetting it, its close box the title bar's
height square at its right end (the box drawn inside it), a click found on the front window first, on its close box, its
title bar or its body, none outside every window or in the gap between two, the frames scaled to pixels as drawn, and a
fullscreen window's frame (the whole screen, an ultrawide's too, its title bar at the top, no grip).
And an Image's size: its picture's own, one side given and the other in proportion, no wider than its room, 64 while it
loads; and every built-in icon (gpu/vk/modui_icons.cpp) drawn inside its 24 x 24 box, strokes included, with something
to show.

python -I -B tests/test_modui_layout.py [--cxx g++]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "modui_layout.h"
#include "modui_icons.h"
using namespace mkwvk::modui;

/* (the icons' stand-in sink: every point and circle's reach, and how many shapes) */
struct Bounds final : IconSink {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    int shapes = 0;
    void at(float x, float y, float r) {
        x0 = std::fmin(x0, x - r), y0 = std::fmin(y0, y - r), x1 = std::fmax(x1, x + r), y1 = std::fmax(y1, y + r);
    }
    void fill(const float* xy, int n) override {
        shapes++;
        for (int i = 0; i < n; i++) at(xy[2 * i], xy[2 * i + 1], 0);
    }
    void stroke(const float* xy, int n, bool, float w) override {
        shapes++;
        for (int i = 0; i < n; i++) at(xy[2 * i], xy[2 * i + 1], w / 2);
    }
    void disc(float cx, float cy, float r) override { shapes++, at(cx, cy, r); }
    void ring(float cx, float cy, float r, float w) override { shapes++, at(cx, cy, r + w / 2); }
};

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
static bool near(float a, float b) { return std::fabs(a - b) < 0.01f; }
static bool box(const Laid& l, float x, float y, float w, float h) {
    if (!(near(l.box.x, x) && near(l.box.y, y) && near(l.box.w, w) && near(l.box.h, h)))
        fprintf(stderr, "  box %.2f %.2f %.2f %.2f, want %.2f %.2f %.2f %.2f\n", l.box.x, l.box.y, l.box.w, l.box.h, x, y, w, h);
    return near(l.box.x, x) && near(l.box.y, y) && near(l.box.w, w) && near(l.box.h, h);
}

/* (the fonts' stand-in: 0.5 em a byte, wrapped at whole bytes) */
static void measure(void*, const char* t, size_t n, float px, bool, float wrap, float* w, float* h) {
    const float cw = 0.5f * px;
    size_t per = wrap > 0 ? (size_t)std::floor(wrap / cw + 1e-4f) : n;
    if (per == 0) per = 1;
    const size_t lines = n ? (n + per - 1) / per : 1;
    *w = (float)(n < per ? n : per) * cw;
    *h = ((float)lines * kLine - 0.3f) * px;
}

struct Tree {
    std::vector<MkwVkUiNode> n;
    std::vector<int> last;
    MkwVkUiMod mod{1, "m"};
    MkwVkUiSnapshot s{};
    int add(int type, int parent) {
        MkwVkUiNode x{};
        x.id = (uint32_t)n.size() + 1, x.type = (uint16_t)type, x.parent = parent, x.first = x.next = -1;
        n.push_back(x), last.push_back(-1);
        const int i = (int)n.size() - 1;
        if (parent >= 0) {
            if (last[(size_t)parent] < 0) n[(size_t)parent].first = i;
            else n[(size_t)last[(size_t)parent]].next = i;
            last[(size_t)parent] = i;
        }
        return i;
    }
    int text(const char* t, int parent, float size = 20) {
        const int i = add(MKWVK_UI_TEXT, parent);
        n[(size_t)i].text = t, n[(size_t)i].text_len = (uint32_t)strlen(t), n[(size_t)i].size = size;
        return i;
    }
    void gap(int i, float g) { n[(size_t)i].gap = g, n[(size_t)i].flags |= MKWVK_UI_FLAG_HAS_GAP; }
    void width(int i, float w) { n[(size_t)i].width = w, n[(size_t)i].flags |= MKWVK_UI_FLAG_HAS_WIDTH; }
    void height(int i, float h) { n[(size_t)i].height = h, n[(size_t)i].flags |= MKWVK_UI_FLAG_HAS_HEIGHT; }
    const MkwVkUiSnapshot& snap() {
        s.version = MKWVK_UI_SNAPSHOT_VERSION, s.nnodes = (uint32_t)n.size(), s.nmods = 1, s.nodes = n.data(), s.mods = &mod;
        return s;
    }
};
static const TextMeasure tm{nullptr, measure};
static const Rect all{-1e6f, -1e6f, 2e6f, 2e6f};

int main() {
    {   /* a Column: padding 10, gap 5, its children stretched across */
        Tree t;
        const int col = t.add(MKWVK_UI_COLUMN, -1);
        t.gap(col, 5);
        for (float& p : t.n[(size_t)col].padding) p = 10;
        t.n[(size_t)col].flags |= MKWVK_UI_FLAG_HAS_PADDING;
        const int a = t.text("abcd", col), b = t.text("ab", col);
        Layout l(t.snap(), tm, Inputs{});
        float w = 0, h = 0;
        l.measure(col, -1, -1, &w, &h);
        CHECK(near(w, 60) && near(h, 65));
        l.place(col, Rect{0, 0, w, h}, all);
        CHECK(box(l.out[(size_t)a], 10, 10, 40, 20) && box(l.out[(size_t)b], 10, 35, 40, 20));
        CHECK(!l.out[(size_t)a].hidden);
    }
    {   /* a Row: a Spacer takes the free room; the texts centred across */
        Tree t;
        const int row = t.add(MKWVK_UI_ROW, -1);
        t.gap(row, 0);
        const int a = t.text("ab", row), sp = t.add(MKWVK_UI_SPACER, row), b = t.text("abc", row);
        Layout l(t.snap(), tm, Inputs{});
        l.place(row, Rect{0, 0, 300, 40}, all);
        CHECK(box(l.out[(size_t)a], 0, 10, 20, 20) && box(l.out[(size_t)sp], 20, 0, 250, 40) && box(l.out[(size_t)b], 270, 10, 30, 20));
    }
    {   /* justify: between, then center */
        Tree t;
        const int row = t.add(MKWVK_UI_ROW, -1);
        t.gap(row, 0);
        const int a = t.text("ab", row), b = t.text("ab", row), c = t.text("ab", row);
        t.n[(size_t)row].justify = MKWVK_UI_JUSTIFY_BETWEEN;
        Layout l(t.snap(), tm, Inputs{});
        l.place(row, Rect{0, 0, 100, 20}, all);
        CHECK(near(l.out[(size_t)a].box.x, 0) && near(l.out[(size_t)b].box.x, 40) && near(l.out[(size_t)c].box.x, 80));
        t.n[(size_t)row].justify = MKWVK_UI_JUSTIFY_CENTER;
        Layout l2(t.snap(), tm, Inputs{});
        l2.place(row, Rect{0, 0, 100, 20}, all);
        CHECK(near(l2.out[(size_t)a].box.x, 20) && near(l2.out[(size_t)b].box.x, 40) && near(l2.out[(size_t)c].box.x, 60));
    }
    {   /* a Row too wide: its inputs give up their room, half each */
        Tree t;
        const int row = t.add(MKWVK_UI_ROW, -1);
        t.gap(row, 0);
        const int a = t.add(MKWVK_UI_TOGGLE, row), b = t.add(MKWVK_UI_CHOICE, row);
        Layout l(t.snap(), tm, Inputs{});
        l.place(row, Rect{0, 0, 100, 60}, all);
        CHECK(box(l.out[(size_t)a], 0, 0, 50, 60) && box(l.out[(size_t)b], 50, 0, 50, 60));
    }
    {   /* align center in a Column */
        Tree t;
        const int col = t.add(MKWVK_UI_COLUMN, -1);
        t.n[(size_t)col].align = MKWVK_UI_ALIGN_CENTER;
        const int a = t.text("ab", col);
        Layout l(t.snap(), tm, Inputs{});
        l.place(col, Rect{0, 0, 100, 100}, all);
        CHECK(box(l.out[(size_t)a], 40, 0, 20, 20));
    }
    {   /* wrap: four 40-wide children in 100, two lines */
        Tree t;
        const int row = t.add(MKWVK_UI_ROW, -1);
        t.gap(row, 10);
        t.n[(size_t)row].flags |= MKWVK_UI_FLAG_WRAP | MKWVK_UI_FLAG_HAS_WRAP;
        int k[4];
        for (int& i : k) i = t.add(MKWVK_UI_CANVAS, row), t.width(i, 40), t.height(i, 10);
        Layout l(t.snap(), tm, Inputs{});
        float w = 0, h = 0;
        l.measure(row, 100, -1, &w, &h);
        CHECK(near(w, 90) && near(h, 30));
        l.place(row, Rect{0, 0, 100, 30}, all);
        CHECK(box(l.out[(size_t)k[0]], 0, 0, 40, 10) && box(l.out[(size_t)k[1]], 50, 0, 40, 10));
        CHECK(box(l.out[(size_t)k[2]], 0, 20, 40, 10) && box(l.out[(size_t)k[3]], 50, 20, 40, 10));
    }
    {   /* a Text wrapped to its room: 10 bytes at 4 a line, three lines */
        Tree t;
        const int a = t.text("abcdefghij", -1);
        Layout l(t.snap(), tm, Inputs{});
        float w = 0, h = 0;
        l.measure(a, 45, -1, &w, &h);
        CHECK(near(w, 40) && near(h, (3 * kLine - 0.3f) * 20));
        t.n[(size_t)a].flags |= MKWVK_UI_FLAG_HAS_WRAP;   /* (wrap: false) */
        Layout l2(t.snap(), tm, Inputs{});
        l2.measure(a, 45, -1, &w, &h);
        CHECK(near(w, 45) && near(h, 20));   /* (one line, held to its room) */
    }
    {   /* a Scroll: 80 of content in 50, scrolled by 20, then by too much (held to 30); its children clipped to it */
        Tree t;
        const int sc = t.add(MKWVK_UI_SCROLL, -1);
        t.gap(sc, 0), t.height(sc, 50);
        int k[4];
        for (int& i : k) i = t.text("ab", sc);
        float off = 20;
        std::vector<float> scroll(t.n.size(), 0.0f);
        scroll[(size_t)sc] = off;
        Layout l(t.snap(), tm, Inputs{scroll.data(), nullptr});
        float w = 0, h = 0;
        l.measure(sc, 100, 500, &w, &h);
        CHECK(near(h, 50));
        l.place(sc, Rect{0, 0, 100, 50}, all);
        CHECK(near(l.out[(size_t)sc].content_h, 80) && near(l.out[(size_t)k[0]].box.y, -20) && near(l.out[(size_t)k[1]].box.y, 0));
        CHECK(near(l.out[(size_t)k[0]].clip.y, 0) && near(l.out[(size_t)k[0]].clip.h, 50));
        scroll[(size_t)sc] = 100;
        Layout l2(t.snap(), tm, Inputs{scroll.data(), nullptr});
        l2.place(sc, Rect{0, 0, 100, 50}, all);
        CHECK(near(l2.out[(size_t)k[0]].box.y, -30) && near(l2.out[(size_t)k[3]].box.y, 30));
    }
    {   /* a Column too tall: its Scroll gives up room, the rest keeps its own */
        Tree t;
        const int col = t.add(MKWVK_UI_COLUMN, -1);
        t.gap(col, 0);
        const int head = t.text("ab", col), sc = t.add(MKWVK_UI_SCROLL, col);
        t.gap(sc, 0);
        for (int i = 0; i < 10; i++) t.text("ab", sc);
        Layout l(t.snap(), tm, Inputs{});
        l.place(col, Rect{0, 0, 100, 120}, all);
        CHECK(box(l.out[(size_t)head], 0, 0, 100, 20) && box(l.out[(size_t)sc], 0, 20, 100, 100));
        CHECK(near(l.out[(size_t)sc].content_h, 200));
    }
    {   /* a Grid: 2 columns of 100 in 210, the third child on the second row */
        Tree t;
        const int g = t.add(MKWVK_UI_GRID, -1);
        t.gap(g, 10), t.n[(size_t)g].columns = 2;
        const int a = t.text("ab", g), b = t.text("ab", g), c = t.text("ab", g);
        Layout l(t.snap(), tm, Inputs{});
        l.place(g, Rect{0, 0, 210, 50}, all);
        CHECK(box(l.out[(size_t)a], 0, 0, 100, 20) && box(l.out[(size_t)b], 110, 0, 100, 20) && box(l.out[(size_t)c], 0, 30, 100, 20));
    }
    {   /* Tabs: only the tab shown is laid out, under the strip */
        Tree t;
        const int tabs = t.add(MKWVK_UI_TABS, -1);
        const int t0 = t.add(MKWVK_UI_TAB, tabs), t1 = t.add(MKWVK_UI_TAB, tabs);
        const int x0 = t.text("ab", t0), x1 = t.text("ab", t1);
        t.n[(size_t)tabs].selected = 1, t.n[(size_t)tabs].flags |= MKWVK_UI_FLAG_HAS_SELECTED;
        Layout l(t.snap(), tm, Inputs{});
        l.place(tabs, Rect{0, 0, 400, 300}, all);
        CHECK(l.out[(size_t)t0].hidden && l.out[(size_t)x0].hidden && !l.out[(size_t)t1].hidden && !l.out[(size_t)x1].hidden);
        CHECK(near(l.out[(size_t)t1].box.y, kTabStrip + kGap) && l.out[(size_t)tabs].tab == 1);
    }
    {   /* fixed sizes win over content; a Button is at least its minimum */
        Tree t;
        const int col = t.add(MKWVK_UI_COLUMN, -1);
        t.width(col, 333), t.height(col, 44);
        Layout l(t.snap(), tm, Inputs{});
        float w = 0, h = 0;
        l.measure(col, 1000, 1000, &w, &h);
        CHECK(near(w, 333) && near(h, 44));
        Tree u;
        const int btn = u.add(MKWVK_UI_BUTTON, -1);
        u.text("ok", btn);
        Layout l2(u.snap(), tm, Inputs{});
        l2.measure(btn, -1, -1, &w, &h);
        CHECK(near(w, kButtonMinW) && near(h, kButtonMinH));
    }
    {   /* the HUD: the 3x3 cells; roots stacked in a region, never over each other */
        const Rect v{0, 0, 1920, 1080};
        const Rect tr = hud_cell(MKWVK_UI_REGION_TOP_RIGHT, v, 30);
        CHECK(near(tr.x, 1270) && near(tr.y, 30) && near(tr.w, 620) && near(tr.h, 340));
        const std::vector<Rect> sizes{{0, 0, 200, 50}, {0, 0, 300, 40}};
        std::vector<Rect> at = hud_stack(MKWVK_UI_REGION_TOP_RIGHT, tr, sizes, {0, 0}, 12);
        CHECK(near(at[0].x, 1690) && near(at[0].y, 30) && near(at[1].x, 1590) && near(at[1].y, 92));
        CHECK(at[0].y + at[0].h <= at[1].y);
        const Rect bl = hud_cell(MKWVK_UI_REGION_BOTTOM_LEFT, v, 30);
        at = hud_stack(MKWVK_UI_REGION_BOTTOM_LEFT, bl, sizes, {MKWVK_UI_ALIGN_DEFAULT, MKWVK_UI_ALIGN_END}, 12);
        CHECK(near(at[0].x, 30) && near(at[0].y, 948) && near(at[1].y, 1010) && near(at[1].y + at[1].h, bl.y + bl.h));
        CHECK(near(at[1].x, 30 + 620 - 300));
        const Rect mid = hud_cell(MKWVK_UI_REGION_CENTER, v, 0);
        at = hud_stack(MKWVK_UI_REGION_CENTER, mid, {{0, 0, 100, 100}}, {0}, 12);
        CHECK(near(at[0].x, 640 + 270) && near(at[0].y, 360 + 130));
    }
    {   /* the virtual screen: 16:9, ultrawide (its HUD to the edges, or the middle 16:9), 21:9 at 1440, 4:3 */
        Screen s = screen_for(3840, 2160, false);
        CHECK(near(s.scale, 2) && near(s.v.w, 1920) && near(s.v.h, 1080) && near(s.ox, 0));
        s = screen_for(2560, 1080, false);
        CHECK(near(s.scale, 1) && near(s.v.w, 2560) && near(s.v.h, 1080));
        s = screen_for(2560, 1080, true);
        CHECK(near(s.scale, 1) && near(s.v.w, 1920) && near(s.ox, 320) && near(s.oy, 0));
        s = screen_for(3440, 1440, false);
        CHECK(near(s.scale, 1440.0f / 1080) && near(s.v.w, 3440 * 1080.0f / 1440) && near(s.v.h, 1080));
        s = screen_for(1600, 1200, false);
        CHECK(near(s.scale, 1600.0f / 1920) && near(s.v.w, 1920) && near(s.v.h, 1440));
    }
    {   /* World roots: the picture as the present fits it (bars beside a 16:9 picture in a wider window, above and below
           in a taller one, none when the shapes agree); a root centred above its point, a World's children centred */
        Rect p = picture_rect(2560, 1080, 16.0f / 9.0f);
        CHECK(near(p.w, 1920) && near(p.x, 320) && near(p.y, 0) && near(p.h, 1080));
        p = picture_rect(1920, 1200, 0);   /* (0: the game's 16:9) */
        CHECK(near(p.w, 1920) && near(p.h, 1080) && near(p.y, 60));
        p = picture_rect(2560, 1080, 2560.0f / 1080);
        CHECK(near(p.x, 0) && near(p.w, 2560));
        const Screen s = screen_for(2560, 1080, true);   /* (the HUD in the middle 16:9: a World root still on the picture) */
        const Rect r = world_place(s, picture_rect(2560, 1080, 2560.0f / 1080), 0.0f, 0.5f, 100, 40);
        CHECK(near(r.x, -320 - 50) && near(r.y, 540 - 40) && near(r.w, 100) && near(r.h, 40));
        Tree t;
        const int w = t.add(MKWVK_UI_WORLD, -1);
        const int a = t.text("abcd", w), b = t.text("ab", w);
        Layout l(t.snap(), tm, Inputs{});
        float ww = 0, wh = 0;
        l.measure(w, -1, -1, &ww, &wh);
        CHECK(near(ww, 40) && wh > 0);
        l.place(w, Rect{0, 0, ww, wh}, all);
        CHECK(near(l.out[(size_t)a].box.x, 0) && near(l.out[(size_t)b].box.x, 10));   /* (centred, not stretched) */
    }
    {   /* navigation: down, right, none up; from the far corner left and up */
        const std::vector<Rect> r{{0, 0, 10, 10}, {20, 0, 10, 10}, {0, 20, 10, 10}, {20, 20, 10, 10}};
        CHECK(nav(r, 0, 1) == 2 && nav(r, 0, 3) == 1 && nav(r, 0, 0) == -1 && nav(r, 0, 2) == -1);
        CHECK(nav(r, 3, 2) == 2 && nav(r, 3, 0) == 1);
        CHECK(nav(r, -1, 1) == 0 && nav({}, 0, 1) == -1);
    }
    {   /* cost: 24 nested Rows, each too wide for its room (a long text beside the next Row), are measured once a (node,
           room), nodes times depth at most: without the memo each level measured its children again narrower, some 2^24 calls; and a second layout
           with the same memo (the next present) measures nothing again */
        Tree t;
        int parent = -1;
        std::vector<int> rows;
        for (int i = 0; i < 24; i++) {
            const int row = t.add(MKWVK_UI_ROW, parent);
            t.text("a text far too long for the room it is given here", row);
            rows.push_back(row), parent = row;
        }
        t.snap();
        MeasureMemo memo;
        memo.reset(t.n.size(), 1);
        Layout l(t.s, tm, Inputs{}, &memo);
        l.place(rows[0], Rect{0, 0, 300, 2000}, all);
        CHECK(memo.calls <= t.n.size() * t.n.size());   /* (nodes times depth at most: 2^24 without the memo) */
        const size_t first = memo.calls;
        Layout again(t.s, tm, Inputs{}, &memo);
        again.place(rows[0], Rect{0, 0, 300, 2000}, all);
        CHECK(memo.calls == first);
        CHECK(!again.out[(size_t)rows[23]].hidden);
    }
    {   /* Tabs: a selection past the last tab measures the tab place() shows (the last), not nothing */
        Tree t;
        const int tabs = t.add(MKWVK_UI_TABS, -1);
        const int t0 = t.add(MKWVK_UI_TAB, tabs), t1 = t.add(MKWVK_UI_TAB, tabs);
        t.text("ab", t0);
        t.text("abcdefghij", t1);
        const int sel[3] = {9, 0, 0};
        Layout l(t.snap(), tm, Inputs{nullptr, sel});
        float w = 0, h = 0;
        l.measure(tabs, -1, -1, &w, &h);
        l.place(tabs, Rect{0, 0, w, h}, all);
        CHECK(l.out[(size_t)tabs].tab == 1 && h > kTabStrip);
    }
    {   /* the windows: where they are drawn, and what a click there is on (the close box, the title bar, the body, none) */
        const Rect v{0, 0, 1920, 1080};
        const WindowFrame a = window_frame(v, 720, 300, 0);
        CHECK(near(a.frame.x, 600) && near(a.frame.y, (1080 - 300 - kTitleBar) / 2) && near(a.frame.w, 720) &&
              near(a.frame.h, kTitleBar + 300));
        CHECK(near(a.title.h, kTitleBar) && near(a.body.y, a.frame.y + kTitleBar) && near(a.body.h, 300));
        CHECK(near(a.close.x + a.close.w, a.frame.x + a.frame.w) && near(a.close.y, a.frame.y) && near(a.close.w, kTitleBar) &&
              near(a.close.h, kTitleBar));
        /* (the box drawn: 0.62 of the bar, centred in its last bar-height square: inside the hit area) */
        const float cb = kTitleBar * 0.62f, cx = a.frame.x + a.frame.w - kTitleBar * 0.5f - cb * 0.5f;
        CHECK(cx >= a.close.x && cx + cb <= a.close.x + a.close.w);
        const WindowFrame b = window_frame(v, 420, 200, 2);   /* (its cascade place: 80 px right and down of the middle) */
        CHECK(near(b.frame.x, (1920 - 420) / 2 + 80) && near(b.frame.y, (1080 - 200 - kTitleBar) / 2 + 80));
        CHECK(near(window_frame(v, 420, 200, 99).frame.x, (1920 - 420) / 2 + 200));   /* (held to the last place) */
        const std::vector<WindowFrame> frames{a, b};   /* (back to front: b over a) */
        int part = -1;
        CHECK(window_at(frames, a.close.x + 5, a.close.y + 5, &part) == 0 && part == kClose);
        CHECK(window_at(frames, a.frame.x + 5, a.frame.y + 5, &part) == 0 && part == kTitle);
        CHECK(window_at(frames, a.body.x + 5, a.body.y + a.body.h - 5, &part) == 0 && part == kBody);
        CHECK(window_at(frames, b.body.x + 5, b.body.y + 5, &part) == 1 && part == kBody);   /* (where both are: the front) */
        CHECK(window_at(frames, b.close.x + 1, b.close.y + 1, &part) == 1 && part == kClose);
        CHECK(window_at(frames, 10, 10, &part) == -1 && part == kOutside);
        CHECK(window_at(frames, a.frame.x + a.frame.w, a.body.y + 5, &part) == -1);   /* (its right edge: outside) */
        CHECK(window_at({}, 10, 10, nullptr) == -1);
        /* in pixels, as drawn on a 1280x720 window (scale 2/3) */
        const Screen scr = screen_for(1280, 720, false);
        const WindowFrame p = scaled(a, scr.scale, scr.ox, scr.oy);
        CHECK(near(p.frame.x, 400) && near(p.frame.w, 480) && near(p.close.w, kTitleBar * 2 / 3));
        CHECK(window_at({p}, p.close.x + 2, p.close.y + 2, &part) == 0 && part == kClose);
        CHECK(a.grip.w == 0 && window_at({a}, a.frame.x + a.frame.w - 3, a.frame.y + a.frame.h - 3, &part) == 0 && part == kBody);
        /* (6) its place given (x, y props, or dropped there), kept on the screen; a resizable one's grip in its corner */
        const WindowFrame g = window_frame_at(v, 100, 50, 600, 400, true);
        CHECK(near(g.frame.x, 100) && near(g.frame.y, 50) && near(g.body.y, 50 + kTitleBar) && near(g.close.x, 100 + 600 - kTitleBar));
        CHECK(near(g.grip.x, 100 + 600 - kGrip) && near(g.grip.y, 50 + kTitleBar + 400 - kGrip) && near(g.grip.w, kGrip));
        CHECK(window_at({g}, g.grip.x + 2, g.grip.y + 2, &part) == 0 && part == kResize);
        CHECK(window_at({g}, g.body.x + 2, g.body.y + 2, &part) == 0 && part == kBody);
        const WindowFrame off = window_frame_at(v, 5000, 5000, 600, 400, false);   /* (past the screen: brought in) */
        CHECK(near(off.frame.x, 1920 - 600) && near(off.frame.y, 1080 - kTitleBar - 400) && off.grip.w == 0);
        const WindowFrame big = window_frame_at(v, 300, 300, 2400, 1200, false);   /* (larger than it: at its top-left) */
        CHECK(near(big.frame.x, 0) && near(big.frame.y, 0));
        CHECK(near(scaled(g, scr.scale, scr.ox, scr.oy).grip.w, kGrip * 2 / 3) && scaled(a, 1, 0, 0).grip.w == 0);
        /* a fullscreen one: the whole screen (an ultrawide's too), its title bar at the top, no grip */
        const Rect wide = screen_for(3440, 1440, false).v;
        const WindowFrame fs = window_frame_full(wide);
        CHECK(near(fs.frame.x, 0) && near(fs.frame.y, 0) && near(fs.frame.w, wide.w) && near(fs.frame.h, 1080) && wide.w > 2500);
        CHECK(near(fs.body.y, kTitleBar) && near(fs.body.h, 1080 - kTitleBar) && near(fs.close.x, wide.w - kTitleBar));
        CHECK(fs.grip.w == 0 && window_at({fs}, fs.frame.w - 3, fs.frame.h - 3, &part) == 0 && part == kBody);
        CHECK(window_at({fs}, 5, 5, &part) == 0 && part == kTitle);
        float rw = 100, rh = 50;   /* (a resize: kept between the smallest and the screen's room) */
        window_size_clamp(v, &rw, &rh);
        CHECK(near(rw, kWindowMinW) && near(rh, kWindowMinBody));
        rw = 5000, rh = 5000;
        window_size_clamp(v, &rw, &rh);
        CHECK(near(rw, 1920 - 80) && near(rh, 1080 - 80 - kTitleBar));
    }
    {   /* an Image: its picture's own size; a side given, the other in proportion; no wider than its room; 64 loading */
        static const unsigned char px[4] = {0, 0, 0, 255};
        MkwVkUiImage ims[2] = {{7, MKWVK_UI_IMAGE_READY, 48, 24, px}, {8, MKWVK_UI_IMAGE_LOADING, 0, 0, nullptr}};
        Tree t;
        const int col = t.add(MKWVK_UI_COLUMN, -1);
        const int a = t.add(MKWVK_UI_IMAGE, col), b = t.add(MKWVK_UI_IMAGE, col), c = t.add(MKWVK_UI_IMAGE, col);
        const int d = t.add(MKWVK_UI_IMAGE, col), e = t.add(MKWVK_UI_IMAGE, col);
        t.n[(size_t)a].image = t.n[(size_t)b].image = t.n[(size_t)c].image = t.n[(size_t)d].image = 0;
        t.n[(size_t)e].image = 1;
        t.width(b, 96);
        t.height(c, 12);
        t.snap();
        t.s.nimages = 2, t.s.images = ims;
        Layout l(t.s, tm, Inputs{});
        float w = 0, h = 0;
        l.measure(a, -1, -1, &w, &h);
        CHECK(near(w, 48) && near(h, 24));
        l.measure(b, -1, -1, &w, &h);
        CHECK(near(w, 96) && near(h, 48));
        l.measure(c, -1, -1, &w, &h);
        CHECK(near(w, 24) && near(h, 12));
        l.measure(d, 30, -1, &w, &h);
        CHECK(near(w, 30) && near(h, 15));
        l.measure(e, -1, -1, &w, &h);
        CHECK(near(w, kImagePlace) && near(h, kImagePlace));
    }
    {   /* the icons: each draws something, inside its 24 x 24 box; past the last, nothing */
        for (int i = 0; i < MKWVK_UI_ICON_COUNT; i++) {
            Bounds b;
            CHECK(icon_shapes(i, b) && b.shapes > 0);
            if (!(b.x0 >= -0.01f && b.y0 >= -0.01f && b.x1 <= kIconBox + 0.01f && b.y1 <= kIconBox + 0.01f))
                fprintf(stderr, "  icon %d reaches %.2f %.2f %.2f %.2f\n", i, b.x0, b.y0, b.x1, b.y1);
            CHECK(b.x0 >= -0.01f && b.y0 >= -0.01f && b.x1 <= kIconBox + 0.01f && b.y1 <= kIconBox + 0.01f);
        }
        Bounds none;
        CHECK(!icon_shapes(MKWVK_UI_ICON_COUNT, none) && none.shapes == 0);
    }
    printf("PASS: the mods' UI layout: columns, rows, grow, justify, shrink, align, wrap, text, scroll, grid, tabs, sizes, "
           "the HUD's regions, the virtual screen, navigation, its cost on deep trees, the windows' frames and hits, images; "
           "the icons\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "modui_layout_test.cpp")
        exe = os.path.join(tmp, "modui_layout_test" + (".exe" if os.name == "nt" else ""))
        Path(src).write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-I", str(ROOT / "gpu/vk"), src,
                        str(ROOT / "gpu/vk/modui_layout.cpp"), str(ROOT / "gpu/vk/modui_icons.cpp"), "-o", exe], check=True)
        out = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        sys.stdout.write(out.stdout)
        if out.returncode:
            raise SystemExit("FAIL: modui_layout_test exited %d: %s" % (out.returncode, out.stderr[-2000:]))


if __name__ == "__main__":
    main()
