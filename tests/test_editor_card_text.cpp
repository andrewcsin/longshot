// The card's words and the tag's place (gpu/vk/vk_editor_card_text.h): the scope labels' counts, the warnings, the middle shortening, the placement inside the free rectangle.
#include "../gpu/vk/vk_editor_card_text.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_card_text;

int main() {
    // a pane in a roof's material: the labels carry the numbers
    ScopeCounts c;
    c.piece_area = 0.41f, c.shape_pieces = 28, c.shape_area = 9.8f, c.material_pieces = 41, c.material_shapes = 3, c.kind_objects = 12, c.kind_pieces = 490;
    const ScopeLabels l = scope_labels(c);
    CHECK("piece", l.piece == "This piece (0.41 m2)");
    CHECK("shape", l.shape == "This shape (28 pieces, 9.8 m2)");
    CHECK("material", l.material == "This material on this object (41 pieces in 3 shapes)");
    CHECK("kind", l.kind == "Every object of this kind (12 objects here, about 490 pieces)");
    CHECK("his case warns on the two widest", l.warn_material && l.warn_kind);
    CHECK("the warning for the chosen scope", !warning_for(l, 1).empty() && !warning_for(l, 2).empty() && warning_for(l, 0).empty() && warning_for(l, 3).empty());
    // one of each, and no piece picked
    ScopeCounts one;
    one.piece_area = -1, one.shape_pieces = 1, one.shape_area = 0.5f, one.material_pieces = 1, one.material_shapes = 1, one.kind_objects = 1, one.kind_pieces = 1;
    const ScopeLabels lo = scope_labels(one);
    CHECK("singular", lo.shape == "This shape (1 piece, 0.5 m2)" && lo.material == "This material on this object (1 piece in 1 shape)" && lo.kind == "Every object of this kind (1 object here, about 1 piece)");
    CHECK("no piece picked", lo.piece.find("none picked") != std::string::npos && lo.counts.shape_pieces == 1);
    // a pane in a small lantern: nothing to warn about
    ScopeCounts s;
    s.piece_area = 0.09f, s.shape_pieces = 4, s.shape_area = 0.4f, s.material_pieces = 4, s.material_shapes = 1, s.kind_objects = 3, s.kind_pieces = 12;
    const ScopeLabels ls = scope_labels(s);
    CHECK("small: no warning", !ls.warn_material && !ls.warn_kind && warning_for(ls, 1).empty() && warning_for(ls, 2).empty());
    // shortening in the middle
    CHECK("short enough: as it is", shorten_middle("abc", 10) == "abc");
    CHECK("cut in the middle", shorten_middle("Land_Town_House_D | Mt_Land_Town_ShopTarget_Roof_A", 24) == "Land_Town_...oof_A" + std::string("") || shorten_middle("Land_Town_House_D | Mt_Land_Town_ShopTarget_Roof_A", 24).size() == 24);
    const std::string cut = shorten_middle("0123456789ABCDEFGHIJ", 11);
    CHECK("cut: length, ends kept", cut.size() == 11 && cut.substr(0, 4) == "0123" && cut.substr(4, 3) == "..." && cut.substr(7) == "GHIJ");
    CHECK("tiny limits", shorten_middle("abcdef", 3) == "..." && shorten_middle("abcdef", 0).empty());
    // the free part of the picture: a panel docked at the left takes its width; one at the right the other side
    const Rect picture{0, 0, 2560, 1440};
    const Rect panel{0, 0, 852, 1440};
    const Rect fr = free_rect(picture, panel, true);
    CHECK("free: right of the panel", fr.x0 == 852 && fr.x1 == 2560 && fr.y0 == 0 && fr.y1 == 1440);
    CHECK("free: no panel", free_rect(picture, panel, false).x0 == 0);
    const Rect right_panel{1700, 0, 2560, 1440};
    CHECK("free: panel at the right", free_rect(picture, right_panel, true).x1 == 1700);
    // the tag: beside the cursor, flipped at the right edge, never under the panel, clamped at the bottom
    const Vec size{300, 24};
    Vec p = place_tag(fr, {1000, 500}, size);
    CHECK("normal: right and below", p.x == 1016 && p.y == 512);
    p = place_tag(fr, {2500, 500}, size);
    CHECK("at the right edge: flipped to the left of the cursor", p.x == 2500 - 16 - 300 && p.x + 300 <= fr.x1);
    p = place_tag(fr, {880, 500}, {1100, 24});
    CHECK("too wide on both sides: clamped at the panel, never under it", p.x >= fr.x0 + 4.0f);
    p = place_tag(fr, {1000, 1430}, size);
    CHECK("at the bottom: above the cursor", p.y + 24 + 4 <= fr.y1 && p.y < 1430);
    p = place_tag(fr, {870, 5}, size);
    CHECK("near the panel's edge: right of the panel", p.x >= 856 && p.y >= 4);
    p = place_tag(fr, {-50, -50}, size);
    CHECK("off the picture: inside it", p.x >= fr.x0 + 4 && p.y >= fr.y0 + 4);
    std::printf("PASS: the card's words and the tag's place\n");
    return 0;
}
