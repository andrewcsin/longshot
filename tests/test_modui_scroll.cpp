// The mods' UI's scrolling, game-free (tests/test_modui_scroll.py): gpu/vk/modui_layout.cpp lays out a Scroll of 30 rows
// whose view shows a few, and modui::reveal_delta, which the renderer keeps a Scroll's selected child and the focused
// control in view with (vk_modui.cpp), brings a row below the view's end into it; and a settings page's Down reaches a row
// past its view (modui::drawn: the page's controls there are drawn and so reachable).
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
    // a settings page (the Mods tab): a Column of 20 rows 40 high on a page 300 high, laid out as vk_modui.cpp's
    // modui_draw_settings lays it (its place the page's height, its clip the view), unscrolled. Down from the last row that
    // shows reaches the row after it, which lies wholly past the view: drawn (and so a control of the input) because the
    // page reaches its controls past its view, then scrolled into view. Before, Down stopped there for good (lead4-win:
    // the Mods tab's list stuck on its "Mods tab" row)
    {
        const int kPage = 20;
        std::vector<MkwVkUiNode> pn(1 + kPage);
        for (auto& n : pn) n = MkwVkUiNode{}, n.parent = n.first = n.next = -1, n.image = -1;
        pn[0].type = MKWVK_UI_COLUMN, pn[0].first = 1;
        for (int i = 1; i <= kPage; i++) {
            pn[i].type = MKWVK_UI_ROW, pn[i].flags = MKWVK_UI_FLAG_HAS_HEIGHT, pn[i].height = 40;
            pn[i].parent = 0, pn[i].next = i < kPage ? i + 1 : -1;
        }
        MkwVkUiSnapshot ps{};
        ps.version = MKWVK_UI_SNAPSHOT_VERSION, ps.nnodes = (uint32_t)pn.size(), ps.nodes = pn.data();
        std::vector<float> none(pn.size(), 0.0f);
        modui::Layout lay(ps, tm, modui::Inputs{none.data(), nullptr, -1});
        float w = 0, ch = 0;
        lay.measure(0, 800, 1080, &w, &ch);
        const float h = 300;
        CHECK(ch > h);
        lay.place(0, modui::Rect{0, 0, 800, std::max(ch, h)}, modui::Rect{0, 0, 800, h});
        int last_shown = -1;
        for (int i = 1; i <= kPage; i++)
            if (modui::drawn(lay.out[(size_t)i], false, false)) last_shown = i;
        CHECK(last_shown > 1 && last_shown < kPage);
        const int next = last_shown + 1;
        CHECK(lay.out[(size_t)next].box.y >= h);   // (wholly past the view)
        CHECK(!modui::drawn(lay.out[(size_t)next], false, false));   // (a window's: not drawn)
        CHECK(modui::drawn(lay.out[(size_t)next], false, true));     // (the page's: drawn, clipped out)
        const auto down_from = [&](bool reach) {
            std::vector<modui::NavItem> items;
            std::vector<int> node;
            int cur = -1;
            for (int i = 1; i <= kPage; i++)
                if (modui::drawn(lay.out[(size_t)i], false, reach)) {
                    if (i == last_shown) cur = (int)items.size();
                    items.push_back(modui::NavItem{lay.out[(size_t)i].box, true, 0, -1}), node.push_back(i);
                }
            const int to = modui::nav_focus(items, cur, 1);
            return to < 0 ? -1 : node[(size_t)to];
        };
        CHECK(down_from(true) == next);
        const modui::Rect r = lay.out[(size_t)next].box;
        CHECK(modui::reveal_delta(r.y, r.h, 0, h) > 0);   // (and the page scrolls it into view)
    }
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
