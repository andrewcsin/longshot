// Two rules about what a ray is offered (docs/ray-tracing.md, "Hulls and cascade cards"), as pure logic for tests/test_rt_cut_rules.cpp and vk_rt_scene.cpp. Both are OFF by default (hulls=0|1, cascut=0|1):
// the run that tells whether their facts match the game's draws is the candidate lines they print (one line for each geometry or program looked at, with the verdict and why).
#pragma once

#include <cstdint>

namespace mkwvk::rt::cut_rules {

/// A hull: a plain pre-pass draw (its fragment stage writes a constant: no texture, no discard, no attribute and no constant buffer read) of a geometry no lit draw ever drew, for 30 frames at least, whose object block a lit cut-out draw uses too: the game's
/// stand-in of a cut-out object (a canopy's cards drawn solid into the depth), not a surface any light falls on
struct HullFacts {
    bool plain = false;            // (the draw's fragment stage has no texture and no discard)
    bool opaque = false;           // (the note's class is opaque: not a cut-out, not skinned, not terrain)
    bool has_object = false;       // (an object block was read)
    bool object_has_cutout = false;   // (a lit cut-out draw used the same object block)
    bool has_lit_slot = false;     // (a textured lit draw gave this geometry a material slot: a surface of the picture)
    bool lit_drawn = false;        // (any lit draw of this geometry was seen, textured or not: a flat-coloured model is lit too)
    uint64_t frames_seen = 0;      // (how long the pre-pass has drawn it: a model's lit draw comes after its pre-pass, and its slot a frame later)
};
constexpr uint64_t kHullMinFrames = 30;
enum class Hull : uint8_t { kHull, kNotPlain, kNotOpaque, kNoObject, kObjectHasNoCutout, kHasLitSlot, kLitDrawn, kTooYoung, kReasons };
inline Hull hull_verdict(const HullFacts& f) {
    if (!f.plain) return Hull::kNotPlain;
    if (!f.opaque) return Hull::kNotOpaque;
    if (f.has_lit_slot) return Hull::kHasLitSlot;
    if (f.lit_drawn) return Hull::kLitDrawn;
    if (!f.has_object) return Hull::kNoObject;
    if (!f.object_has_cutout) return Hull::kObjectHasNoCutout;
    if (f.frames_seen < kHullMinFrames) return Hull::kTooYoung;   // (its lit draw may not have come yet: the first frames of every model look like a hull)
    return Hull::kHull;
}
inline const char* hull_name(Hull h) {
    static const char* const n[] = {"a hull: left out of the rays (hulls=1)", "not plain: its fragment stage has a texture or a discard", "not opaque (a cut-out, skinned or terrain note)", "no object block read",
                                    "its object block is used by no lit cut-out draw", "a textured lit draw gave its geometry a material slot: a surface of the picture",
                                    "a lit draw of its geometry was seen (a flat-coloured model): a surface of the picture", "seen by the pre-pass for under 30 frames: its lit draw may not have come yet"};
    return n[static_cast<int>(h)];
}

/// A cascade's mesh draw: a card (cut by baked bits or a shape) stays what it is; a solid mesh draw (trunks) stays a caster; a draw whose program cuts out and whose cut was not baked is solid to a ray
/// where the camera's own model of the object stands: a blocker, which the sun's rays from near the camera do not take (cascut=1)
enum class Cascade : uint8_t { kBlocker, kNotCascade, kCardsCut, kProgramDoesNotCut, kOff };
inline Cascade cascade_verdict(bool cascade, bool cards, bool program_cuts, bool rule_on) {
    if (!cascade) return Cascade::kNotCascade;
    if (cards) return Cascade::kCardsCut;
    if (!program_cuts) return Cascade::kProgramDoesNotCut;
    return rule_on ? Cascade::kBlocker : Cascade::kOff;
}
inline const char* cascade_name(Cascade c) {
    static const char* const n[] = {"made a blocker (cascut=1)", "not a cascade's draw", "cards: their cut is baked, left as they are", "its program does not cut out: solid geometry, a caster as before", "its program cuts out and the cut was not baked: left a caster (cascut=0)"};
    return n[static_cast<int>(c)];
}

}   // namespace mkwvk::rt::cut_rules
