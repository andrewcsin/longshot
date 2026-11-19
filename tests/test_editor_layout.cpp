// The Edit tab's layout rules (gpu/vk/vk_editor_layout.h): a table of selection states against what is HIDDEN (cannot apply), ENABLED, or shown BLOCKED with its few words; no sentence in any
// label; the scope list's entries that add nothing are not there; a light's groups.
#include "../gpu/vk/vk_editor_layout.h"

#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_layout;

static bool short_text(const std::string& s, size_t words) {   // a label: at most `words` words, no full stop
    size_t n = s.empty() ? 0 : 1;
    for (char c : s) n += c == ' ';
    return n <= words && s.find('.') == std::string::npos;
}

int main() {
    // A: nothing selected: the tab is empty
    Layout a = layout_for(Input{});
    CHECK("A: empty", a.empty && !a.show_selected && !a.show_actions && !a.show_tree && !a.show_footer && !a.add_light.shown && !a.cast.shown && !a.show_scope);

    // B: a surface selected, a point clicked, a file there
    Input b;
    b.has_object = b.has_surface = b.pick_has = b.can_edit = true;
    b.object_name = "Land_Hall_Inside_A_01", b.material = "Mt_Land_Hall_FakeGlass_A", b.piece_picked = true, b.piece = 13, b.piece_count = 24, b.piece_area = 26.12f, b.shape_area = 519.0f, b.tree_count = 26, b.hidden_surfaces = 31;
    b.material_class = "translucent";
    Layout lb = layout_for(b);
    CHECK("B: selected block", lb.show_selected && lb.object == "Land_Hall_Inside_A_01" && lb.surface == "Land_Hall_FakeGlass_A" && lb.piece_line == "piece 14 of 24 - 26 m2" && lb.material_class == "translucent");
    CHECK("B: the two actions, enabled; the attach link", lb.show_actions && lb.add_light.shown && lb.add_light.enabled && lb.cast.shown && lb.cast.label == "Cast light" && lb.cast.enabled && lb.attach.shown);
    CHECK("B: no state word, no scope, no values, no remove/exclude/apply before a choice", lb.state_word.empty() && !lb.show_scope && !lb.show_light && !lb.apply.shown && !lb.remove.shown && !lb.exclude.shown && !lb.back.shown);
    CHECK("B: tree block with its count, the hidden count", lb.show_tree && lb.tree_header == "Surfaces (26)" && lb.show_footer && lb.hidden_text == "31 hidden");

    // B1: an object chosen from a list (no clicked point): Add light is possible but blocked, the user can click: shown greyed with its words; the attach link cannot apply: hidden
    Input b1 = b;
    b1.pick_has = false;
    Layout l1 = layout_for(b1);
    CHECK("B1: Add light blocked, with the reason; attach hidden; Cast light fine", l1.add_light.shown && !l1.add_light.enabled && l1.add_light.why == "click a surface" && !l1.attach.shown && l1.cast.enabled);
    // B2: an object with no surface picked: no action can apply: none is drawn
    Input b2 = b;
    b2.has_surface = false, b2.pick_has = false;
    Layout l2 = layout_for(b2);
    CHECK("B2: no actions, no piece line, no tree", !l2.show_actions && !l2.add_light.shown && !l2.cast.shown && l2.piece_line.empty() && !l2.show_tree && l2.show_selected);
    // B3: no file: nothing can be made: no actions
    Input b3 = b;
    b3.can_edit = false;
    Layout l3 = layout_for(b3);
    CHECK("B3: no file: no actions", !l3.show_actions && !l3.add_light.shown && !l3.cast.shown);
    // B4: one surface only: no tree to pick from
    Input b4 = b;
    b4.tree_count = 1;
    CHECK("B4: a one-surface object has no tree block", !layout_for(b4).show_tree);
    // B5: nothing hidden by the filters: no count
    Input b5 = b;
    b5.hidden_surfaces = 0;
    CHECK("B5: no hidden count", layout_for(b5).hidden_text.empty());

    // C: Cast light pressed: the steps open, Apply there (a new mark), nothing to remove or exclude
    Input c = b;
    c.casting_open = true;
    Layout lc = layout_for(c);
    CHECK("C: scope, light values, Apply, Back", lc.show_scope && lc.show_light && !lc.scope_locked && lc.apply.shown && lc.apply.enabled && lc.back.shown && !lc.remove.shown && !lc.exclude.shown);

    // D: a mark covers the surface (24 surfaces): the button reads Edit, the state word says so, the steps are still closed
    Input d = b;
    d.covering = 2, d.covering_count = 24;
    Layout ld = layout_for(d);
    CHECK("D: Edit and the state word", ld.cast.label == "Edit" && ld.state_word == "Casts light" && !ld.show_scope);
    // D1: editing it: the scope is locked, Remove and Exclude piece are there, no Apply (it applies as you go)
    Input d1 = d;
    d1.casting_open = true;
    Layout l4 = layout_for(d1);
    CHECK("D1: locked scope, remove, exclude piece, no apply", l4.show_scope && l4.scope_locked && l4.remove.shown && l4.exclude.shown && !l4.apply.shown && l4.back.shown);
    // D2: a piece-level mark: nothing wider to exclude from: no Exclude piece
    Input d2 = d1;
    d2.covering_is_piece = true;
    CHECK("D2: no exclusion from a piece mark", !layout_for(d2).exclude.shown && layout_for(d2).remove.shown);
    // D3: the whole shape selected (no piece picked): no Exclude piece, and the piece line says whole surface
    Input d3 = d1;
    d3.piece_picked = false;
    Layout l5 = layout_for(d3);
    CHECK("D3: whole surface line, no exclude", l5.piece_line == "whole surface - 519 m2" && !l5.exclude.shown);
    // E: a disabled (excluding) mark: cut out; no second exclusion
    Input e = d1;
    e.covering_enabled = false;
    Layout le = layout_for(e);
    CHECK("E: cut out, no exclude piece", le.state_word == "Cut out" && !le.exclude.shown && le.remove.shown);

    // no sentence anywhere in a label, a state word or a reason
    const Layout all[] = {lb, l1, l2, l3, lc, ld, l4, l5, le};
    for (const Layout& x : all) {
        CHECK("labels are short", short_text(x.add_light.label, 3) && short_text(x.attach.label, 3) && short_text(x.cast.label, 3) && short_text(x.apply.label, 3) && short_text(x.remove.label, 3) &&
                                      short_text(x.exclude.label, 3) && short_text(x.back.label, 3) && short_text(x.state_word, 3) && short_text(x.tree_header, 3) && short_text(x.hidden_text, 3));
        CHECK("the reasons are a few words", short_text(x.add_light.why, 5) && short_text(x.cast.why, 5) && short_text(x.apply.why, 5) && short_text(x.exclude.why, 5));
    }

    // the "How much" list: it always starts with the selection itself, then only the wider entries that cover more than the one before
    ScopeCounts sc;
    sc.piece_area = 26.12f, sc.shape_pieces = 24, sc.shape_area = 519.0f, sc.material_pieces = 41, sc.material_shapes = 3, sc.kind_objects = 12;
    ScopeList sl = scope_list(sc, true);
    CHECK("several pieces, a piece picked: four entries, the piece first", sl.entries.size() == 4 && !sl.plain && sl.entries[0].label == "This piece - 26 m2" && sl.entries[0].scope == 0 && sl.entries[1].label == "All 24 pieces - 519 m2" &&
                                                                          sl.entries[1].scope == 3 && sl.entries[2].label == "Whole material - 41 pieces" && sl.entries[2].scope == 1 && sl.entries[3].label == "All objects of this kind (12)" && sl.entries[3].scope == 2);
    sl = scope_list(sc, false);
    CHECK("no piece picked (the whole shape selected): it starts with the shape", sl.entries.size() == 3 && sl.entries[0].scope == 3 && sl.entries[0].label == "All 24 pieces - 519 m2" && sl.entries[1].scope == 1 && sl.entries[2].scope == 2);
    ScopeCounts same = sc;
    same.material_pieces = same.shape_pieces;   // several shapes' worth is not more than this shape
    sl = scope_list(same, true);
    CHECK("the material equal to the shape adds nothing", sl.entries.size() == 3 && sl.entries[1].scope == 3 && sl.entries[2].scope == 2);
    ScopeCounts shapes = sc;
    shapes.material_pieces = 60, shapes.material_shapes = 3, shapes.kind_objects = 1;
    sl = scope_list(shapes, true);
    CHECK("several shapes of the material: the material is there, no kind of one", sl.entries.size() == 3 && sl.entries[2].scope == 1 && sl.entries[2].label == "Whole material - 60 pieces");
    // a surface that is one piece (a banner): it starts with itself and the kind of two is the only wider entry
    ScopeCounts banner;
    banner.piece_area = 5.0f, banner.shape_pieces = 1, banner.shape_area = 5.0f, banner.material_pieces = 1, banner.material_shapes = 1, banner.kind_objects = 2;
    sl = scope_list(banner, false);
    CHECK("one piece, two objects: This surface first (chosen by default), then the kind", sl.entries.size() == 2 && !sl.plain && sl.entries[0].label == "This surface - 5 m2" && sl.entries[0].scope == 3 && sl.entries[1].label == "All objects of this kind (2)" && sl.entries[1].scope == 2);
    ScopeCounts lone = banner;
    lone.kind_objects = 1;
    sl = scope_list(lone, false);
    CHECK("one piece, one object: a single entry, plain text", sl.entries.size() == 1 && sl.plain && sl.entries[0].label == "This surface - 5 m2");
    ScopeCounts material_more = banner;
    material_more.material_pieces = 4, material_more.material_shapes = 2, material_more.kind_objects = 1;
    sl = scope_list(material_more, false);
    CHECK("one piece, the material has more: the surface, then the material", sl.entries.size() == 2 && sl.entries[0].scope == 3 && sl.entries[1].scope == 1);
    CHECK("the first entry is always the narrowest: never a wider scope before it", scope_list(sc, true).entries[0].scope == 0 && scope_list(banner, false).entries[0].scope == 3);
    CHECK("the material name without Mt_", short_material("Mt_Wall") == "Wall" && short_material("MT_Ground") == "Ground" && short_material("Plain") == "Plain");

    // a light selected
    LightInput li;
    li.user = true;
    LightLayout ll = light_layout(li);
    CHECK("light of yours (point): live, handle, move-to-click, brightness, reach, size, colour, ray tracing, buttons", ll.state == "live" && !ll.warn && ll.show_handle && ll.show_move_to_click && ll.show_brightness && ll.show_reach && ll.show_size &&
                                                                                                          ll.show_colour && ll.show_ray_tracing && ll.duplicate.shown && ll.del.shown && ll.toggle.label == "Disable");
    CHECK("a point has no direction or cone", !ll.show_direction && !ll.show_cone);
    li.is_point = false, li.is_spot = true;
    ll = light_layout(li);
    CHECK("a spot has direction and cone", ll.show_direction && ll.show_cone);
    li = LightInput{}, li.user = true, li.is_point = false, li.is_rect = true;
    ll = light_layout(li);
    CHECK("a rectangle: direction, no cone, no brightness, reach or size, not shown in the game", ll.show_direction && !ll.show_cone && !ll.show_brightness && !ll.show_reach && !ll.show_size && ll.state == "not shown in the game");
    li = LightInput{};   // a light the game ships
    ll = light_layout(li);
    CHECK("a light of the game: no handle, no move-to-click, no reach, no ray tracing, no duplicate, no delete; Disable stays", !ll.show_handle && !ll.show_move_to_click && !ll.show_reach && !ll.show_ray_tracing && !ll.duplicate.shown && !ll.del.shown && ll.toggle.shown && ll.show_brightness);
    li = LightInput{}, li.user = true, li.live_available = false;
    CHECK("live editing off", light_layout(li).state == "live editing off" && light_layout(li).warn);
    li = LightInput{}, li.user = true, li.no_spare = true, li.state = 2;
    CHECK("no free slot", light_layout(li).state == "no free slot: reload the map");
    li = LightInput{}, li.user = true, li.state = 2;
    CHECK("after a reload", light_layout(li).state == "after a map reload");
    li = LightInput{}, li.user = true, li.state = 3;
    CHECK("after a restart", light_layout(li).state == "after a restart");
    li = LightInput{}, li.user = true, li.too_dim = true, li.reach = 0.5f;
    CHECK("too dim", light_layout(li).state == "too dim: reaches 0.5 m");
    li = LightInput{}, li.user = true, li.enabled = false;
    CHECK("disabled: the toggle reads Enable", light_layout(li).state == "disabled" && light_layout(li).toggle.label == "Enable");
    std::printf("PASS: the Edit tab's layout rules\n");
    return 0;
}
