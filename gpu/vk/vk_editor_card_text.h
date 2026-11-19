// The words on the editor's card and the tag in the picture, the pure part: what each scope covers (in numbers, in its label), when a scope covers far more than a pane (a warning),
// where the tag sits (inside the free part of the picture, flipped to the cursor's other side when it would run off), and how a long name is shortened (in the middle).
// tests/test_editor_card_text.cpp.
#pragma once

#include <algorithm>
#include <cstdio>
#include <string>

namespace mkwvk::editor_card_text {

/// What the four scopes cover for the clicked piece
struct ScopeCounts {
    float piece_area = 0;                       // square metres
    int shape_pieces = 0;
    float shape_area = 0;                       // the shape's pieces' areas added (the first 48 pieces)
    int material_pieces = 0, material_shapes = 0;   // this material on this object
    int kind_objects = 0, kind_pieces = 0;      // every object of the actor that has it: the pieces are the object's own number times the objects: "about"
};

struct ScopeLabels {
    ScopeCounts counts;
    std::string piece, shape, material, kind;
    bool warn_material = false, warn_kind = false;   // far more than a pane
    std::string warning;                             // one plain line for the chosen scope when it warns
};

constexpr int kWarnMaterialPieces = 10, kWarnMaterialShapes = 4, kWarnKindObjects = 5, kWarnKindPieces = 60;

inline ScopeLabels scope_labels(const ScopeCounts& c) {
    ScopeLabels l;
    char t[160];
    const auto n = [](int k, const char* one, const char* many) { return std::to_string(k) + " " + (k == 1 ? one : many); };
    l.counts = c;
    if (c.piece_area < 0) l.piece = "This piece (none picked: click one in the picture)";
    else std::snprintf(t, sizeof t, "This piece (%.2f m2)", (double)c.piece_area), l.piece = t;
    std::snprintf(t, sizeof t, "This shape (%s, %.1f m2)", n(c.shape_pieces, "piece", "pieces").c_str(), (double)c.shape_area), l.shape = t;
    l.material = "This material on this object (" + n(c.material_pieces, "piece", "pieces") + " in " + n(c.material_shapes, "shape", "shapes") + ")";
    l.kind = "Every object of this kind (" + n(c.kind_objects, "object", "objects") + " here, about " + n(c.kind_pieces, "piece", "pieces") + ")";
    l.warn_material = c.material_pieces >= kWarnMaterialPieces || c.material_shapes >= kWarnMaterialShapes;
    l.warn_kind = c.kind_objects >= kWarnKindObjects || c.kind_pieces >= kWarnKindPieces;
    return l;
}

/// The warning for the chosen scope (0 piece, 1 material on the object, 2 kind, 3 shape): "" when it is fine
inline std::string warning_for(const ScopeLabels& l, int scope) {
    if (scope == 1 && l.warn_material) return "This covers far more than one piece: every piece of this material on the object would cast light (a roof's material, for one piece of the roof).";
    if (scope == 2 && l.warn_kind) return "This covers far more than one piece: every piece of this material on every object of this kind would cast light.";
    return std::string();
}

/// A long text cut in the middle to at most max_chars characters, "..." in the cut
inline std::string shorten_middle(const std::string& s, size_t max_chars) {
    if (s.size() <= max_chars) return s;
    if (max_chars <= 3) return std::string(max_chars, '.');
    const size_t keep = max_chars - 3, head = (keep + 1) / 2, tail = keep / 2;
    return s.substr(0, head) + "..." + s.substr(s.size() - tail);
}

struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
struct Vec {
    float x = 0, y = 0;
};

/// Where the tag goes: right of and below the cursor by (16, 12); flipped to the cursor's other side where it would run off the free rectangle; then clamped inside it (the plate's own margin
/// included). The free rectangle is the picture without the editor's panel
inline Vec place_tag(const Rect& free, Vec cursor, Vec size, float margin = 4.0f) {
    Vec at{cursor.x + 16.0f, cursor.y + 12.0f};
    if (at.x + size.x + margin > free.x1) at.x = cursor.x - 16.0f - size.x;
    if (at.y + size.y + margin > free.y1) at.y = cursor.y - 12.0f - size.y;
    at.x = std::min(at.x, free.x1 - margin - size.x);
    at.y = std::min(at.y, free.y1 - margin - size.y);
    at.x = std::max(at.x, free.x0 + margin);
    at.y = std::max(at.y, free.y0 + margin);
    return at;
}

/// The free part of the picture: the picture's rectangle without a panel docked at its left edge (or, if the panel sits at the right, without that)
inline Rect free_rect(Rect picture, Rect panel, bool panel_active) {
    if (!panel_active || panel.x1 <= picture.x0 || panel.x0 >= picture.x1) return picture;
    const float centre = (panel.x0 + panel.x1) * 0.5f, middle = (picture.x0 + picture.x1) * 0.5f;
    if (centre < middle) picture.x0 = std::max(picture.x0, panel.x1);
    else picture.x1 = std::min(picture.x1, panel.x0);
    return picture;
}

}  // namespace mkwvk::editor_card_text
