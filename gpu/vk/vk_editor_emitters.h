// A cast-light MARK expanded into EMITTERS, the pure part. A mark is one entry of the map's file (map_editor_file.h `Emissive`), at one of four scopes: one piece, one shape,
// a material on one object, or a material on every object of an actor (the kind). What a mark MEANS is one emitting surface per connected piece it covers, on each object it
// covers: each with its own area-weighted centre, normal and area, never a union over several pieces, shapes or objects. This is also what the ray tracing step will consume
// (a mark expands to per-piece emitters); expand() is the one place that does it.
//
// The most specific mark wins for a piece: a piece's own mark over its shape's over the material's on the object over the kind's. A more specific mark with `enabled` false cuts
// the piece out of a wider one ("does not cast light"). Pieces below an area threshold are counted but flagged not to be drawn.
// tests/test_editor_emitters.cpp.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mkwvk::editor_emitters {

enum Scope { kKind = 0, kMaterial = 1, kShape = 2, kPiece = 3 };

/// A mark as the file keeps it (the fields that say what it covers, and whether it casts)
struct Mark {
    uint64_t object = 0;   // a placed object's hash; 0: an actor's (the kind)
    std::string actor, material, shape, piece;
    bool enabled = true;
    float strength = 1;
};

/// One connected piece of one shape of one object, as the mesh reader gives it, in the world
struct Surface {
    uint64_t object = 0;
    std::string actor, material, shape, piece;   // shape: the model's shape name; piece: its stable name ("x,y,z:n")
    int shape_slot = -1;
    int ref = -1;   // the caller's own index of this piece (its outline, its object)
    float centre[3] = {0, 0, 0}, normal[3] = {0, 1, 0}, area = 0;
};

inline int scope_of(const Mark& m) { return !m.piece.empty() ? kPiece : !m.shape.empty() ? kShape : m.object ? kMaterial : kKind; }

/// Whether a mark covers a piece (before the precedence: every mark that does, of any scope)
inline bool covers(const Mark& m, const Surface& s) {
    if (m.material != s.material) return false;
    if (m.object ? m.object != s.object : m.actor != s.actor) return false;
    if (!m.shape.empty() && m.shape != s.shape) return false;
    if (!m.piece.empty() && m.piece != s.piece) return false;
    return true;
}

/// The mark that decides for a piece: the most specific one that covers it (the later entry of two at one scope), or -1
inline int winning_mark(const std::vector<Mark>& marks, const Surface& s) {
    int best = -1, best_scope = -1;
    for (size_t i = 0; i < marks.size(); i++) {
        if (!covers(marks[i], s)) continue;
        const int sc = scope_of(marks[i]);
        if (sc >= best_scope) best = (int)i, best_scope = sc;
    }
    return best;
}

struct Emitter {
    Surface surface;
    int mark = -1;        // the index of the mark that decided
    int scope = kKind;    // its scope
    bool draw = true;     // false: below the area threshold (counted, not drawn)
};

struct Expansion {
    std::vector<Emitter> emitters;      // the pieces that cast light: their deciding mark is enabled
    std::vector<size_t> pieces_of;      // per mark: how many pieces it decides (cast or, when it is disabled, cut out)
    size_t excluded = 0;                // pieces a disabled, more specific mark cuts out of a wider one
    size_t tiny = 0;                    // emitters below the threshold
};

constexpr float kMinDrawArea = 0.0025f;   // square metres

inline Expansion expand(const std::vector<Mark>& marks, const std::vector<Surface>& surfaces, float min_draw_area = kMinDrawArea) {
    Expansion out;
    out.pieces_of.assign(marks.size(), 0);
    for (const Surface& s : surfaces) {
        const int w = winning_mark(marks, s);
        if (w < 0) continue;
        out.pieces_of[(size_t)w]++;
        if (!marks[(size_t)w].enabled) {
            // cut out: only counted as excluded when a wider mark would have covered it
            for (size_t i = 0; i < marks.size(); i++)
                if ((int)i != w && marks[i].enabled && covers(marks[i], s)) {
                    out.excluded++;
                    break;
                }
            continue;
        }
        Emitter e;
        e.surface = s, e.mark = w, e.scope = scope_of(marks[(size_t)w]), e.draw = s.area >= min_draw_area;
        out.tiny += e.draw ? 0 : 1;
        out.emitters.push_back(std::move(e));
    }
    return out;
}

/// The scope in words, for the cards and rows
inline std::string scope_words(const Mark& m) {
    switch (scope_of(m)) {
    case kPiece: return "this piece";
    case kShape: return "this shape";
    case kMaterial: return "this material on this object";
    default: return "every object of this kind";
    }
}

}  // namespace mkwvk::editor_emitters
