"""Script mods' UI, the renderer's layout (gpu/vk/modui_layout.cpp) on synthetic trees, without ImGui or a GPU.

The layout is built as it is with a stand-in for the fonts (every byte 0.5 em wide, wrapped at a whole number of bytes, lines
1.3 em apart) and checked on trees made here: a Column's padding, gap and stretch; a Row's grow (a Spacer), its justify
(between, center) and its shrink when too wide (inputs given half each); align center; wrap into lines; a Text wrapped to
its room; a Scroll's content height, its offset held to its ends, and its clip; a List's view (its box less its
padding) and the most it scrolls, to its end inside that padding; a Grid's cells; Tabs laying out only the tab
shown; fixed width and height; the HUD's 3x3 cells and its roots stacked in a region without overlap (from the top and from
the bottom, at their anchors); the virtual screen at 16:9, ultrawide (the HUD to the screen's edges, or the middle 16:9),
21:9 at 1440 lines and 4:3; the navigation between controls by direction, and the D-pad in a List (row by row past
its view, never to a row scrolled out of it from another control); a window's Back and its mod's own keys (the
innermost state first: a field typed into, a Keybind waiting, then the window closes; never by its own controls' keys);
and the windows' frames and the mouse's hits on
them (gpu/vk/vk_modui.cpp modui_tick): a window centred, its cascade place offsetting it, its close box the title bar's
height square at its right end (the box drawn inside it), a click found on the front window first, on its close box, its
title bar or its body, none outside every window or in the gap between two, the frames scaled to pixels as drawn, and a
fullscreen window's frame (the whole screen, an ultrawide's too, its title bar at the top, no grip), and a debug page's
root laid out in it as a window's body (its padding).
And an Image's size: its picture's own, one side given and the other in proportion, no wider than its room, 64 while it
loads; and every built-in icon (gpu/vk/modui_icons.cpp) drawn inside its 24 x 24 box, strokes included, with something
to show.

Then real trees: the mod inspector (assets/modding/system/mod-inspector), shown in the fake game at each body size a fullscreen window
has (16:9 at 720 to 1440 lines, the largest menu size's, 21:9, 3440x1440, 16:10) and on each of its tabs
(tests/modui_inspector_tree.mjs, with Node), applied by the game's own host (host/modapi/ui.c, through
tests/modui_layout_host.c) and laid out here as the renderer lays a fullscreen window out: its content fits its body (nothing
scrolls it or passes it), every node is inside its parent (across only, in a Scroll or a List), no two siblings overlap
(but in a Stack), no text is taller than its box (it would be drawn over what follows), and no button's label is cut. With
no Node (or no oxc-transform for its TypeScript) that part is skipped and says so.

And a List's rows as the renderer draws them (gpu/vk/vk_modui.cpp draw_node's List branch, cut out with tests/srccut.py
and built with stand-ins for Dear ImGui's draw list): a List with padding, scrolled part-way so that its first and last
rows shown are half out of its view, draws each row's fill, its gold mark and its glow inside its view (across, its box;
down, its content rect, inside its top and bottom padding), never over its padding or its outline.

python -I -B tests/test_modui_layout.py [--cxx g++] [--cc gcc]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--cc", "{cc}"]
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
    {   /* the D-pad in a List: Up and Down go row by row, past its view too (scrolled into it after); its ends and the
           controls around it by their places among what shows, never to a row scrolled out of the view (rows above the
           view lie over the choice above the List) */
        std::vector<NavItem> it;
        it.push_back(NavItem{Rect{0, 0, 300, 40}, true, 0, -1});                    /* 0: a choice above the List */
        for (int i = 0; i < 8; i++)   /* 1..8: rows 30 high, scrolled by 60: rows 0 and 1 above its view (y 50 to 170) */
            it.push_back(NavItem{Rect{0, 50 - 60 + 30.0f * (float)i, 300, 30}, i >= 2 && i <= 5, 77, i});
        it.push_back(NavItem{Rect{0, 240, 300, 40}, true, 0, -1});                  /* 9: a button below it */
        CHECK(nav_focus(it, 6, 1) == 7);    /* (row 5, the last shown: down to row 6, past the view) */
        CHECK(nav_focus(it, 7, 1) == 8 && nav_focus(it, 8, 1) == 9);   /* (on to the last row, then the button) */
        CHECK(nav_focus(it, 3, 0) == 2 && nav_focus(it, 2, 0) == 1);   /* (up from the first row shown: rows 1, then 0) */
        CHECK(nav_focus(it, 0, 1) == 3);    /* (from the choice down: the first row shown, not row 0 or 1 over it) */
        CHECK(nav_focus(it, 9, 0) == 6);    /* (from the button up: the last row shown) */
        CHECK(nav_focus(it, -1, 1) == 0 && nav_focus({}, 0, 1) == -1);
    }
    {   /* a window with the input closes in one place (vk_modui.cpp modui_tick): Back, or its mod's own key (the one that
           opened it); a text field typed into ends first, a Keybind waiting gives up first; nothing else closes it */
        CHECK(window_step(false, false, true, false) == kStepClose);
        CHECK(window_step(false, false, false, true) == kStepClose);    /* (F8 again: the inspector toggles) */
        CHECK(window_step(false, false, false, false) == kStepNone);
        CHECK(window_step(true, false, true, false) == kStepEndEdit);   /* (Back leaves the field, the window stays) */
        CHECK(window_step(true, false, false, true) == kStepNone);      /* (the mod's key in a field: its text) */
        CHECK(window_step(false, true, true, false) == kStepStopListening);
        CHECK(window_step(false, true, false, true) == kStepNone);      /* (the key a Keybind waits for: bound) */
        CHECK(mod_key_closes(0x77) && mod_key_closes('K'));            /* (F8; a letter) */
        for (int vk : {0x25, 0x26, 0x27, 0x28, 0x0D, 0x1B, 0x09, 0x21, 0x22, 0x70, 0x2D})
            CHECK(!mod_key_closes(vk));   /* (the window's own keys, and the menu's) */
    }
    {   /* a List's view: its box less its padding; the most it scrolls, what passes that view (not its box) */
        Tree t;
        const int li = t.add(MKWVK_UI_LIST, -1);
        t.gap(li, 0), t.height(li, 100);
        for (float& p : t.n[(size_t)li].padding) p = 10;
        t.n[(size_t)li].flags |= MKWVK_UI_FLAG_HAS_PADDING;
        for (int i = 0; i < 10; i++) t.text("ab", li);   /* (200 of rows in a view of 80) */
        std::vector<float> scroll(t.n.size(), 0.0f);
        scroll[(size_t)li] = 1e9f;
        Layout l(t.snap(), tm, Inputs{scroll.data(), nullptr});
        l.place(li, Rect{0, 0, 200, 100}, all);
        const Laid& L = l.out[(size_t)li];
        CHECK(near(L.view.x, 10) && near(L.view.y, 10) && near(L.view.w, 180) && near(L.view.h, 80));
        CHECK(near(L.content_h, 200) && near(scroll_most(L), 120) && near(L.offset, 120));
        CHECK(near(l.out[(size_t)t.n[(size_t)li].first].box.y, 10 - 120));
    }
    {   /* follow="end": a log's List kept at its end while lines are added, as the renderer lays it out a frame after the
           other (modui::follow_offset from where it was and its most then); scrolled back by the player, it stays there as
           lines come; scrolled to the end again, it follows again. Without follow, it stays where it was */
        Tree t;
        const int li = t.add(MKWVK_UI_LIST, -1);
        t.gap(li, 0), t.height(li, 100);
        std::vector<int> lines;
        float was = 0, most = -1;   /* (the renderer's: scroll_px and follow_most, none before the first frame) */
        auto frame = [&](int add, bool follow) {
            for (int i = 0; i < add; i++) lines.push_back(t.text("ab", li));   /* (20 a line) */
            std::vector<float> scroll(t.n.size(), 0.0f);
            scroll[(size_t)li] = follow_offset(follow, was, most);
            Layout l(t.snap(), tm, Inputs{scroll.data(), nullptr});
            l.place(li, Rect{0, 0, 200, 100}, all);
            was = l.out[(size_t)li].offset, most = scroll_most(l.out[(size_t)li]);
            return l.out[(size_t)lines.back()].box;   /* (the newest line) */
        };
        CHECK(near(frame(3, true).y, 40) && near(was, 0));         /* (it all shows: at its end, which is 0) */
        CHECK(near(frame(4, true).y, 80) && near(was, 40));        /* (7 lines: the newest at the bottom) */
        CHECK(near(frame(10, true).y, 80) && near(was, 240));      /* (17: still) */
        was -= 60;                                                 /* (the player scrolls back by three lines) */
        CHECK(near(frame(5, true).y, 80 + 100 + 60) && near(was, 180));   /* (it stays: the new lines below the view) */
        was = most;                                                /* (the player scrolls to the end again) */
        CHECK(near(frame(2, true).y, 80) && near(was, 380));       /* (it follows again) */
        CHECK(near(frame(2, false).y, 80 + 40) && near(was, 380)); /* (no follow: where it was) */
        CHECK(near(follow_offset(true, 0, -1), kFollowEnd) && near(follow_offset(false, 7, -1), 7));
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
        /* a fullscreen one: the whole screen (an ultrawide's too), its title bar at the top, its status bar (the help and
           the prompts) at the bottom, its body between them, no grip */
        const Rect wide = screen_for(3440, 1440, false).v;
        const WindowFrame fs = window_frame_full(wide);
        CHECK(near(fs.frame.x, 0) && near(fs.frame.y, 0) && near(fs.frame.w, wide.w) && near(fs.frame.h, 1080) && wide.w > 2500);
        CHECK(near(fs.body.y, kTitleBar) && near(fs.body.h, 1080 - kTitleBar - kStatusBar) && near(fs.close.x, wide.w - kTitleBar));
        CHECK(near(fs.status.y, fs.body.y + fs.body.h) && near(fs.status.h, kStatusBar) && near(fs.status.w, wide.w));
        CHECK(near(fs.body.h, 940) && near(fs.body.w, wide.w));   /* (the fake game's 1920 x 940: FULLSCREEN_BODY) */
        CHECK(fs.grip.w == 0 && window_at({fs}, fs.frame.w - 3, fs.frame.h - 3, &part) == 0 && part == kBody);
        CHECK(window_at({fs}, 5, 5, &part) == 0 && part == kTitle);
        {   /* a debug page (snapshot version 10): drawn as a fullscreen window, its root padded as a window's body */
            Tree t;
            const int page = t.add(MKWVK_UI_DEBUG_PAGE, -1);
            const int a = t.text("ab", page);
            Layout l(t.snap(), tm, Inputs{});
            l.place(page, fs.body, all);
            CHECK(box(l.out[(size_t)a], fs.body.x + kWindowPad, fs.body.y + kWindowPad, fs.body.w - 2 * kWindowPad, 20));
        }
        const WindowFrame big_menu = window_frame_full(v, 130);   /* (the largest menu size: a taller status bar) */
        CHECK(near(big_menu.body.h, 1080 - kTitleBar - 130) && near(big_menu.status.y + big_menu.status.h, 1080));
        CHECK(near(scaled(fs, 2, 0, 0).status.h, 2 * kStatusBar) && scaled(g, 1, 0, 0).status.h == 0);
        float rw = 100, rh = 50;   /* (a resize: kept between the smallest and the screen's room) */
        window_size_clamp(v, &rw, &rh);
        CHECK(near(rw, kWindowMinW) && near(rh, kWindowMinBody));
        rw = 5000, rh = 5000;
        window_size_clamp(v, &rw, &rh);
        CHECK(near(rw, 1920 - 80) && near(rh, 1080 - 80 - kTitleBar));
    }
    {   /* a Button's label on one line, wherever it is: no wider than its room, never two lines (cut with an ellipsis as
           drawn); a Text with wrap false the same; a Text by default wraps to its room */
        Tree t;
        const int row = t.add(MKWVK_UI_ROW, -1);
        const int b = t.add(MKWVK_UI_BUTTON, row), lb = t.text("Slowest of all", b);
        const int wrapped = t.text("a long line of text", row);
        const int one = t.text("a long line of text", row);
        t.n[(size_t)one].flags |= MKWVK_UI_FLAG_HAS_WRAP;   /* (wrap false) */
        t.width(b, 100), t.width(wrapped, 100), t.width(one, 100);
        t.snap();
        CHECK(!text_wraps(t.s, lb) && text_wraps(t.s, wrapped) && !text_wraps(t.s, one));
        Layout l(t.s, tm, Inputs{});
        l.place(row, Rect{0, 0, 400, 120}, all);
        CHECK(near(l.out[(size_t)lb].box.h, 20) && l.out[(size_t)lb].box.w <= 100 - 2 * kButtonPadX + 0.01f);
        CHECK(near(l.out[(size_t)one].box.h, 20) && near(l.out[(size_t)one].box.w, 100));
        float w = 0, h = 0;
        l.measure(wrapped, 100, -1, &w, &h);
        CHECK(h > 40);
        t.n[(size_t)lb].flags |= MKWVK_UI_FLAG_HAS_WRAP | MKWVK_UI_FLAG_WRAP;   /* (a label told to wrap: it does) */
        CHECK(text_wraps(t.s, lb));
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


ROWS = r'''#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "modui_layout.h"
namespace modui = mkwvk::modui;
using modui::Rect;

/* (Dear ImGui's draw list, as the List's branch uses it: its clips pushed and popped, and what it fills and outlines, each
   with the clip it is cut to) */
typedef unsigned ImU32;
struct ImVec2 {
    float x = 0, y = 0;
    ImVec2() = default;
    ImVec2(float a, float b) : x(a), y(b) {}
};
static ImVec2 operator+(ImVec2 a, ImVec2 b) { return ImVec2(a.x + b.x, a.y + b.y); }
static ImVec2 operator-(ImVec2 a, ImVec2 b) { return ImVec2(a.x - b.x, a.y - b.y); }
struct Shape {
    Rect r, clip;
    const char* what;
};
struct DrawList {
    std::vector<Rect> clips;
    std::vector<Shape> shapes;
    void PushClipRect(ImVec2 a, ImVec2 b, bool within) {
        Rect r{a.x, a.y, b.x - a.x, b.y - a.y};
        if (within && !clips.empty()) r = modui::intersect(r, clips.back());
        clips.push_back(r);
    }
    void PopClipRect() { clips.pop_back(); }
    void add(ImVec2 a, ImVec2 b, const char* what) {
        shapes.push_back(Shape{Rect{a.x, a.y, b.x - a.x, b.y - a.y}, clips.back(), what});
    }
    void AddRectFilled(ImVec2 a, ImVec2 b, ImU32, float = 0) { add(a, b, "a row's fill"); }
    void AddRect(ImVec2 a, ImVec2 b, ImU32, float = 0, float = 0) { add(a, b, "the focused row's glow"); }
};
namespace ui {
struct Ctx {
    DrawList* d;
    float s;
};
constexpr ImU32 kCellNameSel = 1, kBronze = 2, kCellName = 3, kGoldHi = 4, kInkBright = 5;
inline ImU32 alpha(ImU32 c, float) { return c; }
inline void glow(Ctx& c, ImVec2 a, ImVec2 b) { c.d->AddRect(a - ImVec2(9 * c.s, 9 * c.s), b + ImVec2(9 * c.s, 9 * c.s), 0); }
}  // namespace ui
struct Draw {
    ui::Ctx k;
    modui::Screen scr;
    const modui::Layout* lay;
    bool focused_window, collect;
};
static const MkwVkUiSnapshot* snap;
static int focused_item = -1;
static Rect px_rect(const Draw& d, const Rect& r) {
    return Rect{d.scr.ox + r.x * d.scr.scale, d.scr.oy + r.y * d.scr.scale, r.w * d.scr.scale, r.h * d.scr.scale};
}
static bool is_focused(const Draw&, uint64_t, int item) { return item == focused_item; }
template <class... A> static void focusable(A&&...) {}
static void draw_node(Draw& d, int node, ImU32, bool) {   /* (a row's own content: draw_node's, cut to the row's clip) */
    const Rect c = px_rect(d, d.lay->out[(size_t)node].clip);
    d.k.d->PushClipRect(ImVec2(c.x, c.y), ImVec2(c.x + c.w, c.y + c.h), true);
    d.k.d->PopClipRect();
}

/* draw_node, for a List: its branch as the renderer has it, inside the clip draw_node pushes (the List's own) */
static void list_rows(Draw& d, int node, ImU32 ink) {
    const MkwVkUiNode& n = snap->nodes[node];
    const modui::Laid& L = d.lay->out[(size_t)node];
    const uint64_t key = 1;
    const Rect r = px_rect(d, L.box), clip = px_rect(d, L.clip);
    DrawList* dl = d.k.d;
    const float s = d.k.s;
    const ImVec2 a(r.x, r.y), b(r.x + r.w, r.y + r.h);
    dl->PushClipRect(ImVec2(clip.x, clip.y), ImVec2(clip.x + clip.w, clip.y + clip.h), true);
    switch (n.type) {
    @CUT@
    default: break;
    }
    dl->PopClipRect();
}

/* (the fonts' stand-in, as the fixture's: 0.5 em a byte) */
static void measure(void*, const char* t, size_t n, float px, bool, float wrap, float* w, float* h) {
    const float cw = 0.5f * px;
    size_t per = wrap > 0 ? (size_t)std::floor(wrap / cw + 1e-4f) : n;
    if (per == 0) per = 1;
    const size_t lines = n ? (n + per - 1) / per : 1;
    *w = (float)(n < per ? n : per) * cw;
    *h = ((float)lines * modui::kLine - 0.3f) * px;
}

int main() {
    /* a List at (100, 200), 300 x 120, padding 10 above and below and 14 at its right (its scroll bar's room): twelve rows
       20 high, 6 apart, scrolled by 13, so the first row shown is 13 of its 20 above the view and the last one cut by its
       bottom */
    std::vector<MkwVkUiNode> nodes(13);
    MkwVkUiMod mod{1, "m"};
    for (size_t i = 0; i < nodes.size(); i++) {
        MkwVkUiNode& x = nodes[i];
        x.id = (uint32_t)i + 1, x.first = x.next = -1;
        if (!i) {
            x.type = MKWVK_UI_LIST, x.parent = -1, x.first = 1;
            x.height = 120, x.flags |= MKWVK_UI_FLAG_HAS_HEIGHT | MKWVK_UI_FLAG_HAS_PADDING;
            x.padding[0] = 10, x.padding[1] = 14, x.padding[2] = 10, x.padding[3] = 0;
        } else {
            x.type = MKWVK_UI_TEXT, x.parent = 0, x.next = i + 1 < nodes.size() ? (int)i + 1 : -1;
            x.text = "row", x.text_len = 3, x.size = 20 / (modui::kLine - 0.3f);
        }
    }
    MkwVkUiSnapshot s{};
    s.version = MKWVK_UI_SNAPSHOT_VERSION, s.nnodes = (uint32_t)nodes.size(), s.nmods = 1, s.nodes = nodes.data(), s.mods = &mod;
    snap = &s;
    std::vector<float> scroll(nodes.size(), 0.0f);
    scroll[0] = 13;
    const modui::TextMeasure tm{nullptr, measure};
    modui::Layout lay(s, tm, modui::Inputs{scroll.data(), nullptr});
    lay.place(0, Rect{100, 200, 300, 120}, Rect{-1e6f, -1e6f, 2e6f, 2e6f});
    int failures = 0;
    for (const float scale : {1.0f, 1.5f}) {
        for (const int item : {-1, 0, 4}) {   /* (none focused; the first row shown, half hidden, its glow; the last one) */
            DrawList dl;
            Draw d{ui::Ctx{&dl, scale * 1.5f}, modui::Screen{scale, 7, 3, Rect{0, 0, 1920, 1080}}, &lay, true, true};
            dl.PushClipRect(ImVec2(-1e6f, -1e6f), ImVec2(1e6f, 1e6f), false);   /* (the window's body) */
            focused_item = item;
            list_rows(d, 0, 0);
            /* (what the rows may cover: across, the List's box; down, its content rect, inside its top and bottom padding) */
            const Rect view = px_rect(d, Rect{100, 210, 300, 100});
            int shown = 0;
            for (const Shape& sh : dl.shapes) {
                const Rect v = modui::intersect(sh.r, sh.clip);
                if (v.w <= 0 || v.h <= 0) continue;
                shown++;
                if (v.x < view.x - 0.01f || v.y < view.y - 0.01f || v.x + v.w > view.x + view.w + 0.01f ||
                    v.y + v.h > view.y + view.h + 0.01f) {
                    if (failures < 6) fprintf(stderr, "  scale %.1f, row %d focused: %s shows at y %.1f to %.1f, x %.1f to %.1f: past the List's "
                            "view, y %.1f to %.1f, x %.1f to %.1f (over its padding and its outline)\n", scale, item, sh.what,
                            v.y, v.y + v.h, v.x, v.x + v.w, view.y, view.y + view.h, view.x, view.x + view.w);
                    failures++;
                }
            }
            if (shown < 5) {
                fprintf(stderr, "  scale %.1f: %d shapes shown, fewer than the rows in view\n", scale, shown);
                failures++;
            }
        }
    }
    if (failures) {
        fprintf(stderr, "  %d shapes drawn past the List's view in all\n", failures);
        return 1;
    }
    printf("PASS: a List's rows scrolled part-way are drawn inside its view (their fills, the gold mark, the glow)\n");
    return 0;
}
'''


def list_rows(a, tmp):
    """A List's rows as draw_node draws them, inside its view (the docstring)"""
    modui = (ROOT / "gpu/vk/vk_modui.cpp").read_text(encoding="utf-8")
    cut = block(modui, "case MKWVK_UI_LIST: {", where="gpu/vk/vk_modui.cpp")
    src = os.path.join(tmp, "modui_list_rows.cpp")
    exe = os.path.join(tmp, "modui_list_rows" + (".exe" if os.name == "nt" else ""))
    Path(src).write_text(ROWS.replace("@CUT@", cut + "\n    [[fallthrough]];"), encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wno-unused-variable", "-Wno-unused-function",
                    "-Wno-unused-but-set-variable", "-I", str(ROOT / "gpu/vk"), src, str(ROOT / "gpu/vk/modui_layout.cpp"),
                    "-o", exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    sys.stdout.write(out.stdout)
    if out.returncode:
        raise SystemExit("FAIL: a List's rows drawn past its view:\n%s" % out.stderr[-4000:])


INSPECTOR = r'''#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include "modui_layout.h"
using namespace mkwvk::modui;

extern "C" const MkwVkUiSnapshot* layout_host_apply(const char* batch, size_t len, char* why, size_t why_cap);

/* (the fonts' stand-in, as the fixture's: 0.5 em a byte, wrapped at whole bytes) */
static void measure(void*, const char* t, size_t n, float px, bool, float wrap, float* w, float* h) {
    const float cw = 0.5f * px;
    size_t per = wrap > 0 ? (size_t)std::floor(wrap / cw + 1e-4f) : n;
    if (per == 0) per = 1;
    const size_t lines = n ? (n + per - 1) / per : 1;
    *w = (float)(n < per ? n : per) * cw;
    *h = ((float)lines * kLine - 0.3f) * px;
}
static const TextMeasure tm{nullptr, measure};
static const char* const kNames[] = {"-", "Row", "Column", "Stack", "Grid", "Scroll", "Spacer", "Divider", "Tabs", "Tab",
    "Section", "Text", "Image", "Icon", "Badge", "Progress", "ButtonPrompt", "Canvas", "Button", "Toggle", "Choice", "Slider",
    "TextInput", "Keybind", "List", "Hud", "Window", "SettingsPage", "World", "DebugPage"};
static_assert(sizeof kNames / sizeof *kNames == MKWVK_UI_TYPE_COUNT, "a name for each element");

static const MkwVkUiSnapshot* S;
/* (a node as a failure names it: its path of elements from the window, and its text or its first text's) */
static std::string where(int i) {
    std::string path;
    for (int p = i; p >= 0; p = S->nodes[p].parent) path = std::string(kNames[S->nodes[p].type]) + (path.empty() ? "" : " > ") + path;
    int t = i;
    while (t >= 0 && S->nodes[t].type != MKWVK_UI_TEXT) t = S->nodes[t].first;
    if (t >= 0 && S->nodes[t].text) path += " \"" + std::string(S->nodes[t].text, std::min<size_t>(S->nodes[t].text_len, 48)) + "\"";
    return path;
}
static bool inside(const Rect& a, const Rect& b, bool across_only) {
    const float e = 0.5f;
    const bool x = a.x >= b.x - e && a.x + a.w <= b.x + b.w + e;
    return across_only ? x : x && a.y >= b.y - e && a.y + a.h <= b.y + b.h + e;
}
static bool overlap(const Rect& a, const Rect& b) {
    const Rect c = intersect(a, b);
    return c.w > 0.5f && c.h > 0.5f;
}

int main(int argc, char** argv) {
    std::ifstream in(argc > 1 ? argv[1] : "");
    std::string head, batch;
    int cases = 0, failures = 0, cut = 0;
    size_t nodes = 0;
    std::vector<std::string> cut_first;   /* (the texts cut in the first tree: said, so a reviewer sees which) */
    while (std::getline(in, head) && std::getline(in, batch)) {
        float W = 0, H = 0;
        int page = 0;
        if (sscanf(head.c_str(), "%f %f %d", &W, &H, &page) != 3) break;
        cases++;
        char why[512] = "";
        S = layout_host_apply(batch.data(), batch.size(), why, sizeof why);
        auto fail = [&](const std::string& what) {
            if (failures++ < 40) fprintf(stderr, "  %gx%g, tab %d: %s\n", W, H, page, what.c_str());
        };
        if (!S) { fail(std::string("the host refused the batch: ") + why); continue; }
        int root = -1;
        for (uint32_t i = 0; i < S->nsurfaces; i++)
            if (S->surfaces[i].kind == MKWVK_UI_SURFACE_WINDOW && S->surfaces[i].fullscreen) root = S->surfaces[i].root;
        if (root < 0) { fail("no fullscreen window"); continue; }
        /* (as the renderer lays a fullscreen window out: measured at the body's width, placed in the body or in what it
           measured when that is taller, the body scrolling then) */
        Layout l(*S, tm, Inputs{});
        float cw = 0, ch = 0;
        l.measure(root, W, -1, &cw, &ch);
        if (ch > H + 0.5f) fail("its content is " + std::to_string(ch) + " high, past the body's " + std::to_string(H));
        const Rect body{0, 0, W, H};
        l.place(root, Rect{0, 0, W, std::max(ch, H)}, body);
        for (uint32_t i = 0; i < S->nnodes; i++) {
            const Laid& L = l.out[i];
            if (L.hidden) continue;
            nodes++;
            const MkwVkUiNode& n = S->nodes[i];
            const int p = n.parent;
            const int pt = p >= 0 ? S->nodes[p].type : -1;
            if (!inside(L.box, p >= 0 ? l.out[(size_t)p].box : body, pt == MKWVK_UI_SCROLL || pt == MKWVK_UI_LIST))
                fail(where((int)i) + ": out of its parent (" + std::to_string(L.box.x) + ", " + std::to_string(L.box.y) + ", " +
                     std::to_string(L.box.w) + " x " + std::to_string(L.box.h) + ")");
            bool scrolls = false;   /* (inside a Scroll or a List: what scrolls in it may be below it, cut to it as drawn) */
            for (int q = p; q >= 0 && !scrolls; q = S->nodes[q].parent)
                scrolls = S->nodes[q].type == MKWVK_UI_SCROLL || S->nodes[q].type == MKWVK_UI_LIST;
            if (!inside(L.box, body, scrolls)) fail(where((int)i) + ": past the body");
            if (n.type != MKWVK_UI_STACK)
                for (int a = n.first; a >= 0; a = S->nodes[a].next)
                    for (int b = S->nodes[a].next; b >= 0; b = S->nodes[b].next)
                        if (!l.out[(size_t)a].hidden && !l.out[(size_t)b].hidden && overlap(l.out[(size_t)a].box, l.out[(size_t)b].box))
                            fail(where(a) + " and " + where(b) + ": over each other");
            if (n.type == MKWVK_UI_TEXT) {
                float tw = 0, th = 0;
                const bool wraps = text_wraps(*S, (int)i);
                measure(nullptr, n.text ? n.text : "", n.text_len, text_px(*S, (int)i), false, wraps ? L.box.w : 0, &tw, &th);
                if (th > L.box.h + 0.5f) fail(where((int)i) + ": its text " + std::to_string(th) + " high in a box " + std::to_string(L.box.h));
                if (!wraps && tw > L.box.w + 0.5f) {
                    cut++;
                    if (cases == 1) cut_first.push_back(std::string(n.text ? n.text : "", std::min<size_t>(n.text_len, 40)));
                    if (pt == MKWVK_UI_BUTTON) fail(where((int)i) + ": a button's label cut");
                }
            }
        }
    }
    printf("the inspector: %d trees, %zu nodes laid out, %d texts cut with an ellipsis; in the first:", cases, nodes, cut);
    for (const std::string& t : cut_first) printf(" \"%s\"", t.c_str());
    printf("\n");
    if (!cases) { fprintf(stderr, "  no trees\n"); return 1; }
    if (failures) { fprintf(stderr, "  %d problems\n", failures); return 1; }
    return 0;
}
'''


def inspector(a, tmp):
    """The mod inspector's trees, from the fake game, laid out with the game's host and layout (the docstring)"""
    node = os.environ.get("LONGSHOT_NODE") or shutil.which("node")
    if not node:
        print("SKIP: no node on the PATH (or LONGSHOT_NODE): the mod inspector's layout was not checked")
        return
    tree = subprocess.run([node, "--experimental-vm-modules", str(ROOT / "tests/modui_inspector_tree.mjs"), str(ROOT)],
                          capture_output=True, text=True, encoding="utf-8", timeout=600)
    if tree.returncode:
        if "oxc-transform" in tree.stderr:
            print("SKIP: no oxc-transform for the inspector's TypeScript (LONGSHOT_OXC_TRANSFORM): its layout was not checked")
            return
        raise SystemExit("FAIL: tests/modui_inspector_tree.mjs exited %d: %s" % (tree.returncode, tree.stderr[-2000:]))
    trees = os.path.join(tmp, "inspector-trees.txt")
    Path(trees).write_text(tree.stdout, encoding="utf-8")
    objs = []
    posix = [] if os.name == "nt" else ["-I", str(ROOT / "host/posix"), "-D_GNU_SOURCE"]
    miniz = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_DEFLATE_APIS", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO",
             "-DMINIZ_NO_TIME"]
    for c in ["tests/modui_layout_host.c", "host/modapi/ui.c", "host/modapi/ui_images.c", "host/png_decode.c",
              "third_party/miniz/miniz.c", "host/mod_json.c"] + ([] if os.name == "nt" else ["host/posix/win32_posix.c"]):
        o = os.path.join(tmp, Path(c).stem + ".o")
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-c", "-DMODUI_NO_JS", "-I", str(ROOT / "host"), "-I", str(ROOT / "host/modapi"),
                        "-I", str(ROOT / "third_party/quickjs-ng"), "-I", str(ROOT / "third_party/miniz")] + posix + miniz +
                       [str(ROOT / c), "-o", o], check=True)
        objs.append(o)
    src = os.path.join(tmp, "modui_inspector_layout.cpp")
    exe = os.path.join(tmp, "modui_inspector_layout" + (".exe" if os.name == "nt" else ""))
    Path(src).write_text(INSPECTOR, encoding="utf-8")
    subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-I", str(ROOT / "gpu/vk"), src, str(ROOT / "gpu/vk/modui_layout.cpp")]
                   + objs + ([] if os.name == "nt" else ["-lpthread", "-ldl"]) + ["-lm", "-o", exe], check=True)
    out = subprocess.run([exe, trees], capture_output=True, text=True, timeout=120)
    sys.stdout.write(out.stdout)
    if out.returncode:
        raise SystemExit("FAIL: the mod inspector's layout: %s" % out.stderr[-4000:])
    print("PASS: the mod inspector at every body size and tab: it fits its body, nothing outside its parent or over a "
          "sibling, no text taller than its box, no button's label cut")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--cc", default="gcc")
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
        list_rows(a, tmp)
        inspector(a, tmp)


if __name__ == "__main__":
    main()
