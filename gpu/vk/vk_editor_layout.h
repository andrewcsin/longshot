// The Edit tab's layout rules, the pure part: for each state of the selection (nothing, a surface, a surface a mark covers, the cast-light steps open) which blocks show, which buttons are
// enabled, and the few words each says. THREE ANSWERS per control: HIDDEN (it cannot apply to this selection or state at all: not drawn), ENABLED, or SHOWN BUT BLOCKED (possible, blocked right
// now, something the user can do about it: greyed with its few words). NO SENTENCES IN THE LAYOUT: a label is one to three words, a value a number with its unit; text appears only for a state or a fault, in a few words;
// everything explanatory is a tooltip (the `tip` strings). The same table drives the drawing (vk_editor_lights.cpp) and the tests (tests/test_editor_layout.cpp).
#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace mkwvk::editor_layout {

struct Button {
    std::string label;
    bool shown = false, enabled = false;
    std::string why;   // a few words, shown greyed beside a disabled button
    std::string tip;   // the explanation: on hover only
};

struct Input {
    bool has_object = false;     // an object is selected
    bool has_surface = false;    // and a surface of it (a material)
    bool pick_has = false;       // a point was clicked (a light can be put there)
    bool can_edit = false;       // there is a map file to edit
    std::string object_name, material;
    bool piece_picked = false;   // one piece is selected (else the whole shape)
    int piece = 0, piece_count = 0;
    float piece_area = 0, shape_area = 0;
    std::string material_class;  // "" when not known
    int covering = -1;           // the mark that decides for the surface, or -1
    bool covering_enabled = true;
    size_t covering_count = 0;   // the surfaces it covers
    bool covering_is_piece = false;   // its scope is this one piece (no wider mark to exclude from)
    bool casting_open = false;   // the cast-light steps are open (cast was pressed, or a mark is being edited)
    int tree_count = 0;
    int hidden_surfaces = 0;     // by the filters
};

struct Layout {
    bool empty = false;   // nothing selected: nothing is shown
    // Selected
    bool show_selected = false;
    std::string object, surface, piece_line, material_class;
    // actions
    bool show_actions = false;
    Button add_light, attach, cast;
    std::string state_word;   // "" | "Casts light" | "Cut out"
    // the cast-light steps
    bool show_scope = false, scope_locked = false;
    bool show_light = false;
    Button apply, remove, exclude, back;
    // the rest
    bool show_tree = false;
    std::string tree_header;
    bool show_footer = false;
    std::string hidden_text;
};

/// The material's name as shown: the leading "Mt_" dropped (the full name is the tooltip)
inline std::string short_material(const std::string& m) { return m.compare(0, 3, "Mt_") == 0 || m.compare(0, 3, "MT_") == 0 ? m.substr(3) : m; }

inline std::string piece_line(const Input& in) {
    char t[96];
    if (in.piece_picked && in.piece_count > 1) std::snprintf(t, sizeof t, "piece %d of %d - %.0f m2", in.piece + 1, in.piece_count, (double)in.piece_area);
    else std::snprintf(t, sizeof t, "whole surface - %.0f m2", (double)(in.shape_area > 0 ? in.shape_area : in.piece_area));
    return t;
}

inline Layout layout_for(const Input& in) {
    Layout l;
    if (!in.has_object) return l.empty = true, l;
    l.show_selected = true, l.show_footer = true;
    l.object = in.object_name;
    l.surface = in.has_surface ? short_material(in.material) : std::string();
    l.piece_line = in.has_surface ? piece_line(in) : std::string();
    l.material_class = in.has_surface ? in.material_class : std::string();
    l.show_actions = in.has_surface && in.can_edit;   // (an object with no surface chosen, or no file: no action applies, none is drawn)
    // Add light: possible with a clicked point; without one it is blocked, and the user can click
    l.add_light = {"Add light", l.show_actions, in.pick_has, in.pick_has ? "" : "click a surface", "Puts a new light at the point you clicked. It lights the game right away."};
    l.attach = {"Attach to object", l.show_actions && in.pick_has, true, "", "The new light follows this object when it moves."};
    // Cast light / Edit
    const bool can_cast = in.has_surface && !in.material.empty() && in.can_edit;
    const bool covered = in.covering >= 0;
    l.cast = {covered ? "Edit" : "Cast light", can_cast, true, "", "The surface becomes a light source for ray tracing later. It does not change how the game looks now."};
    l.state_word = !covered ? "" : in.covering_enabled ? "Casts light" : "Cut out";
    // the steps, after Cast (or while a mark is edited)
    const bool open = in.casting_open && can_cast;
    l.show_scope = open, l.show_light = open, l.scope_locked = open && covered;
    if (open) {
        l.apply = {"Apply", !covered, true, "", "Makes the mark with the chosen reach and values."};   // (an existing mark applies as you go: no button)
        l.remove = {"Remove", covered, true, "", "Removes the mark; the surfaces it covers stop casting light."};
        l.exclude = {"Exclude piece", covered && in.covering_enabled && !in.covering_is_piece && in.piece_picked, true, "", "This piece stops casting light; the rest of the mark stays."};   // (only where a wider mark covers it)
        l.back = {"Back", true, true, "", ""};
    }
    l.show_tree = in.has_surface && in.tree_count > 1;   // (one surface: nothing to pick from)
    l.tree_header = "Surfaces (" + std::to_string(in.tree_count) + ")";
    l.hidden_text = in.hidden_surfaces > 0 ? std::to_string(in.hidden_surfaces) + " hidden" : std::string();
    return l;
}

/// The scope list's labels (numbers inside, no sentences)
struct ScopeCounts {
    float piece_area = 0, shape_area = 0;
    int shape_pieces = 0, material_pieces = 0, material_shapes = 0, kind_objects = 0;
};
/// The "How much" list: it ALWAYS starts with the selection itself (this piece, or this surface when the surface is one piece), then only the wider entries that cover more than the one before.
/// One entry only: shown as plain text (`plain`), not as a list. `scope`: 0 the piece, 3 the shape (the whole surface), 1 the material on the object, 2 every object of the kind
struct ScopeEntry {
    std::string label;
    int scope = 0;
};
struct ScopeList {
    std::vector<ScopeEntry> entries;
    bool plain = false;
};
inline ScopeList scope_list(const ScopeCounts& c, bool piece_picked) {
    ScopeList l;
    char t[96];
    int covered = 0;   // the pieces the entry before covers
    if (piece_picked && c.shape_pieces > 1) std::snprintf(t, sizeof t, "This piece - %.0f m2", (double)c.piece_area), l.entries.push_back({t, 0}), covered = 1;
    else if (c.shape_pieces <= 1) std::snprintf(t, sizeof t, "This surface - %.0f m2", (double)(c.shape_area > 0 ? c.shape_area : c.piece_area)), l.entries.push_back({t, 3}), covered = 1;
    else std::snprintf(t, sizeof t, "All %d pieces - %.0f m2", c.shape_pieces, (double)c.shape_area), l.entries.push_back({t, 3}), covered = c.shape_pieces;
    if (piece_picked && c.shape_pieces > 1) {   // (the whole shape covers more than the one piece)
        std::snprintf(t, sizeof t, "All %d pieces - %.0f m2", c.shape_pieces, (double)c.shape_area), l.entries.push_back({t, 3}), covered = c.shape_pieces;
    }
    if (c.material_pieces > covered) {
        std::snprintf(t, sizeof t, "Whole material - %d %s", c.material_pieces, c.material_pieces == 1 ? "piece" : "pieces"), l.entries.push_back({t, 1}), covered = c.material_pieces;
    }
    if (c.kind_objects > 1) std::snprintf(t, sizeof t, "All objects of this kind (%d)", c.kind_objects), l.entries.push_back({t, 2});
    l.plain = l.entries.size() == 1;
    return l;
}

// ---- a light selected: the groups; what cannot apply is not there ----

struct LightInput {
    bool user = false;           // made by the user (else the game's: it changes only after a map reload, and cannot be duplicated or deleted)
    bool is_point = true, is_spot = false, is_rect = false;
    bool live_available = true;
    int state = 0;               // 0 live, 1 off, 2 after a map reload, 3 after a restart, 4 not shown
    bool no_spare = false;
    bool enabled = true;
    bool changed = false;        // a light of the game that has an override
    bool too_dim = false;
    float reach = 0;
};
struct LightLayout {
    std::string state;           // the one state word
    bool warn = false;           // in the warning colour
    bool show_state = true;
    // groups and controls
    bool show_where = true, show_handle = false, show_move_to_click = false;
    bool show_look = true, show_brightness = false, show_reach = false, show_size = false, show_colour = true;
    bool show_direction = false, show_cone = false;
    bool show_ray_tracing = false;
    Button duplicate, del, toggle;
};

inline LightLayout light_layout(const LightInput& in) {
    LightLayout l;
    if (!in.live_available) l.state = "live editing off", l.warn = true;
    else if (in.no_spare) l.state = "no free slot: reload the map", l.warn = true;
    else if (in.state == 2) l.state = "after a map reload", l.warn = true;
    else if (in.state == 3) l.state = "after a restart", l.warn = true;
    else if (in.state == 4 || in.is_rect) l.state = "not shown in the game", l.warn = true;
    else if (in.state == 1 || !in.enabled) l.state = "disabled", l.warn = true;
    else if (in.too_dim) {
        char t[64];
        std::snprintf(t, sizeof t, "too dim: reaches %.1f m", (double)in.reach);
        l.state = t, l.warn = true;
    } else l.state = !in.user && !in.changed ? "from the game" : "live";
    l.show_handle = in.user, l.show_move_to_click = in.user;                   // (a light of the game has no handle to drag: it is changed by its numbers, after a reload)
    l.show_brightness = !in.is_rect, l.show_reach = in.user && !in.is_rect;    // (the Reach field sets a light of yours; the game's keep their numbers)
    l.show_size = !in.is_rect;
    l.show_direction = in.is_spot || in.is_rect, l.show_cone = in.is_spot;     // (no direction or cone for a point)
    l.show_ray_tracing = in.user;                                             // (the game's lights have no ray tracing values)
    l.duplicate = {"Duplicate", in.user, true, "", ""};
    l.del = {"Delete", in.user, true, "", ""};
    l.toggle = {in.enabled ? "Disable" : "Enable", true, true, "", ""};
    return l;
}

}  // namespace mkwvk::editor_layout
