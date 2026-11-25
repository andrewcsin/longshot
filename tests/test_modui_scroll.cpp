// The mods' UI's scrolling, game-free (tests/test_modui_scroll.py): gpu/vk/modui_layout.cpp lays out a Scroll of 30 rows
// whose view shows a few, and modui::reveal_delta, which the renderer keeps a Scroll's selected child and the focused
// control in view with (vk_modui.cpp), brings a row below the view's end into it.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "modui_layout.h"

using namespace mkwvk;

static int failures = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++; \
    } while (0)

static void no_text(void*, const char*, size_t, float px, bool, float, float* w, float* h) { *w = 0, *h = px; }

int main() {
    // reveal_delta: a span shown needs nothing; below, its bottom brought to the view's end; above, its top to its start;
    // taller than the view, its top
    CHECK(modui::reveal_delta(10, 20, 0, 100) == 0);
    CHECK(modui::reveal_delta(150, 20, 0, 100) == 70);
    CHECK(modui::reveal_delta(-30, 20, 0, 100) == -30);
    CHECK(modui::reveal_delta(150, 400, 0, 100) == 150);
    CHECK(modui::reveal_delta(50, 100, 100, 40) == -50);

    // a Scroll 300 virtual px high, no padding, of 30 rows 40 high (the default gap between them: modui::kGap)
    const int kRows = 30, kSelected = 20;
    std::vector<MkwVkUiNode> nodes(1 + kRows);
    for (auto& n : nodes) n = MkwVkUiNode{}, n.parent = n.first = n.next = -1, n.image = -1;
    nodes[0].type = MKWVK_UI_SCROLL;
    nodes[0].flags = MKWVK_UI_FLAG_HAS_HEIGHT | MKWVK_UI_FLAG_HAS_PADDING | MKWVK_UI_FLAG_HAS_SELECTED;
    nodes[0].height = 300, nodes[0].selected = kSelected;
    nodes[0].first = 1;
    for (int i = 1; i <= kRows; i++) {
        nodes[i].type = MKWVK_UI_COLUMN, nodes[i].flags = MKWVK_UI_FLAG_HAS_HEIGHT, nodes[i].height = 40;
        nodes[i].parent = 0, nodes[i].next = i < kRows ? i + 1 : -1;
    }
    MkwVkUiSnapshot snap{};
    snap.version = MKWVK_UI_SNAPSHOT_VERSION, snap.nnodes = (uint32_t)nodes.size(), snap.nodes = nodes.data();
    const modui::TextMeasure tm{nullptr, no_text};
    std::vector<float> scroll(nodes.size(), 0.0f);
    const auto lay_out = [&](modui::Layout& lay) {
        float w = 0, h = 0;
        lay.measure(0, 800, 1080, &w, &h);
        lay.place(0, modui::Rect{0, 0, 800, h}, modui::Rect{0, 0, 1920, 1080});
    };
    {
        modui::Layout lay(snap, tm, modui::Inputs{scroll.data(), nullptr, -1});
        lay_out(lay);
        const modui::Laid& s = lay.out[0];
        CHECK(std::fabs(s.view.h - 300) < 0.01f);
        CHECK(s.content_h > s.view.h);
        const modui::Rect row = lay.out[1 + kSelected].box;
        CHECK(row.y >= s.view.y + s.view.h);   // (unscrolled, the selected row is past the view's end: off the screen)
        scroll[0] = std::clamp(s.offset + modui::reveal_delta(row.y, row.h, s.view.y, s.view.h), 0.0f, modui::scroll_most(s));
    }
    {
        modui::Layout lay(snap, tm, modui::Inputs{scroll.data(), nullptr, -1});
        lay_out(lay);
        const modui::Laid& s = lay.out[0];
        const modui::Rect row = lay.out[1 + kSelected].box;
        CHECK(row.y >= s.view.y - 0.01f && row.y + row.h <= s.view.y + s.view.h + 0.01f);   // (scrolled: shown whole)
        CHECK(std::fabs(row.y + row.h - (s.view.y + s.view.h)) < 0.01f);   // (at the view's end: the least scroll)
        const modui::Rect first = lay.out[1].box;
        CHECK(first.y + first.h <= s.view.y);   // (the first rows scrolled out above)
    }
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
