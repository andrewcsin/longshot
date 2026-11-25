// A row too wide, game-free (tests/test_modui_row.py): gpu/vk/modui_layout.cpp lays out the TS menu's slider line (a
// Row of a Slider and its Tune Button, game/mods/menu) at the widths the menu's column has, with a stand-in for the fonts.
// The Slider, which takes whatever room it is given, gives it up first: the Button keeps room for its whole word (the
// game showed "T..." when both gave up their share). A row of plain Texts still shares out what it has.
#include <cstdio>
#include <cstring>
#include <vector>

#include "modui_layout.h"

using namespace mkwvk;

static int failures = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++; \
    } while (0)

// (a stand-in for the fonts: each byte 0.6 em wide, one line)
static void text_size(void*, const char*, size_t n, float px, bool, float, float* w, float* h) { *w = 0.6f * px * (float)n, *h = px; }

static std::vector<MkwVkUiNode> blank(int n) {
    std::vector<MkwVkUiNode> nodes((size_t)n);
    for (auto& x : nodes) x = MkwVkUiNode{}, x.parent = x.first = x.next = -1, x.image = -1;
    return nodes;
}

int main() {
    const modui::TextMeasure tm{nullptr, text_size};
    const char* tune = "Tune";
    float word = 0, line = 0;
    text_size(nullptr, tune, strlen(tune), modui::kTextBody, false, 0, &word, &line);
    for (const float width : {500.0f, 700.0f, 900.0f, 1200.0f}) {
        // Row { Slider, Button { Text "Tune" } }
        std::vector<MkwVkUiNode> nodes = blank(4);
        nodes[0].type = MKWVK_UI_ROW, nodes[0].first = 1;
        nodes[1].type = MKWVK_UI_SLIDER, nodes[1].parent = 0, nodes[1].next = 2, nodes[1].max = 1;
        nodes[2].type = MKWVK_UI_BUTTON, nodes[2].parent = 0, nodes[2].first = 3;
        nodes[3].type = MKWVK_UI_TEXT, nodes[3].parent = 2, nodes[3].text = tune, nodes[3].text_len = (uint32_t)strlen(tune);
        MkwVkUiSnapshot snap{};
        snap.version = MKWVK_UI_SNAPSHOT_VERSION, snap.nnodes = (uint32_t)nodes.size(), snap.nodes = nodes.data();
        modui::Layout lay(snap, tm, modui::Inputs{});
        float w = 0, h = 0;
        lay.measure(0, width, -1, &w, &h);
        lay.place(0, modui::Rect{0, 0, width, h}, modui::Rect{0, 0, 1920, 1080});
        const modui::Rect s = lay.out[1].box, b = lay.out[2].box, t = lay.out[3].box;
        CHECK(b.w >= word + 2 * modui::kButtonPadX - 0.01f);   // (the Button: its word and its padding)
        CHECK(t.w >= word - 0.01f);                            // (its Text: the whole word, never cut)
        CHECK(s.w >= modui::kInputMinW - 0.01f);               // (the Slider keeps its least)
        CHECK(b.x + b.w <= width + 0.01f);                     // (the row in its room)
        CHECK(s.x + s.w <= b.x);
    }
    {
        // Row { Text, Text } too wide: both give up their share (none is an input)
        const char* a = "A label long enough to wrap in the room it has";
        std::vector<MkwVkUiNode> nodes = blank(3);
        nodes[0].type = MKWVK_UI_ROW, nodes[0].first = 1;
        for (int i = 1; i <= 2; i++)
            nodes[i].type = MKWVK_UI_TEXT, nodes[i].parent = 0, nodes[i].next = i < 2 ? i + 1 : -1, nodes[i].text = a,
            nodes[i].text_len = (uint32_t)strlen(a);
        MkwVkUiSnapshot snap{};
        snap.version = MKWVK_UI_SNAPSHOT_VERSION, snap.nnodes = (uint32_t)nodes.size(), snap.nodes = nodes.data();
        modui::Layout lay(snap, tm, modui::Inputs{});
        float w = 0, h = 0;
        lay.measure(0, 600, -1, &w, &h);
        lay.place(0, modui::Rect{0, 0, 600, h}, modui::Rect{0, 0, 1920, 1080});
        CHECK(lay.out[1].box.w > 200 && lay.out[2].box.w > 200);
        CHECK(lay.out[2].box.x + lay.out[2].box.w <= 600.01f);
    }
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
