// SPDX-License-Identifier: GPL-3.0-or-later
// The opening evidence's table (vk_rt_emitters.cpp pane_draw, docs/ray-tracing.md "Openings by the picture"): which lit draws the rule looks at, in what order and how often. Nothing of Vulkan here, so that tests/test_rt_evidence.cpp
// can feed it the hall's draws. A lit draw that has no ordinary instance in the ray scene is a candidate for an opening; there are tens of thousands of them a second and one in a hundred is a window. The table answers
// each draw with one lookup:
//   kTooBig    the draw has more triangles than a window's model (kIndexMax / 3): not a candidate, no memory kept
//   kSkipped   the geometry has no flat window-sized island (kForever, until the area or the glass set changes) or its colour behind was not the sky's (kRefuse frames)
//   kDeferred  a geometry the table has not seen, past the frame's bound (kAsks new ones a frame): it waits for a later frame
//   kSearch    a new geometry within the bound: its islands are searched now
//   kKnown     a geometry that has a flat window-sized island: always looked at (it holds a lane when it may, kLanes at most, and is measured)
#pragma once

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace rt_evidence {

constexpr uint32_t kIndexMax = 3 * 1200;   // (a window's model is a few hundred triangles, the temple's 54 and 288; a hall's stone some thousands)
constexpr uint32_t kAsks = 48;             // (new geometries searched in a frame)
constexpr size_t kLanes = 32;              // (geometries that hold a lane for their measurement at a time)
constexpr uint64_t kLaneTtl = 120;         // (frames a lane may be held without a verdict)
constexpr uint64_t kLaneRetry = 240;       // (frames a geometry that lost its lane for that is left alone)
constexpr uint64_t kRefuse = 900;          // (frames a geometry whose colour behind was not the sky's is left alone)
constexpr uint64_t kForever = ~0ull;

// THE DECISION on an island of a draw that the opening evidence looks at. The size caps (a pane: 6 m2 and 16 triangles) were the guard against stone when size was the only test; the picture is the evidence now: a
// surface whose pixels had the sky behind them before it drew is an opening, whatever its size (the temple's upper windows are tall lancets of some tens of square metres with their tracery in one island),
// and stone never has the sky behind it. The caps stay for what has no evidence: a draw of the glass set (a pick, a window program) is taken as before while its island is a pane's size and nothing has been measured.
constexpr float kOpeningFlat = 0.9f;        // (|sum of its area-weighted normals| / area: an opening is a plane)
constexpr float kOpeningAreaMax = 150.0f;   // (square metres: no opening is larger; a hall's wall, the ground and the sky dome are)
constexpr float kPaneAreaNoSky = 6.0f;      // (without evidence: an island of a glass-set draw this small, with at most kPaneTrisNoSky triangles, is a pane)
constexpr uint32_t kPaneTrisNoSky = 16;
constexpr float kSkyTimesLevel = 4.0f;      // (the colour behind it was at least this many times the picture's mean luminance...)
constexpr float kSkyWarmMax = 1.2f;         // (...and not warm: red at most this many times blue; a torch's stone is red)

struct Island {
    float area = 0.0f;
    uint32_t tris = 0;
    float flat = 0.0f;
};
enum class Take : uint8_t {
    kTaken,         // (an opening)
    kWaiting,       // (nothing measured behind it yet and it is more than a pane: it waits for its measurement)
    kNotFlat,       // (not a plane)
    kTooLarge,      // (over kOpeningAreaMax: the world's)
    kNotSky         // (measured, and what was behind it was not the sky's)
};
inline const char* take_text(Take t) {
    static const char* const text[] = {"taken: an opening", "waiting for its measurement", "not a plane", "larger than any opening", "the colour behind it was not the sky's"};
    return text[static_cast<size_t>(t)];
}
/// Was the colour (the mean of what the picture held at the pixels the draw wrote, before it drew) the sky's? level: the picture's mean luminance
inline bool sky_like(const float rgb[3], float level) {
    const float l = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
    return l >= kSkyTimesLevel * level && rgb[0] <= kSkyWarmMax * rgb[2];
}
/// glass_set: the draw is of the glass set (a pick, a window program), not a candidate the evidence found; measured / sky: its colour behind was measured, and was the sky's
inline Take decide(const Island& i, bool glass_set, bool measured, bool sky) {
    if (!(i.flat >= kOpeningFlat)) return Take::kNotFlat;
    if (i.area > kOpeningAreaMax) return Take::kTooLarge;
    if (glass_set && i.area <= kPaneAreaNoSky && i.tris <= kPaneTrisNoSky) return Take::kTaken;   // (a pane of the glass set is taken as it always was: the evidence is for what the size caps would have refused, and for the candidates)
    if (measured) return sky ? Take::kTaken : Take::kNotSky;
    return Take::kWaiting;
}
/// An island worth a lane for its measurement: a plane no larger than an opening
inline bool opening_island(const Island& i) { return i.flat >= kOpeningFlat && i.area <= kOpeningAreaMax && i.area > 0.0f; }

// THE UNLIT CARD's refusals (vk_rt_emitters.cpp pane_draw): an opaque world draw whose program has no lighting loop and writes a colour of its own is a light (the Deku tree's mouth: a card of constant white that no lit program
// draws). These are the facts of a draw that rule it out; nullptr is "a candidate". The colour it wrote is measured from the picture; a faint one is refused after that (make_pane's floor).
struct CardFacts {
    bool blended = false;            // (a blended draw is the flame and bulb routes')
    bool scene_target = true;        // (the draw goes into the scene's colour and depth: the interface is a target of its own)
    bool depth_test = true;          // (the sky dome and the screen effects test no depth)
    bool writes_colour = true;       // (a depth pre-pass writes none)
    bool mesh = true;                // (an indexed or arrayed triangle draw)
    bool lit_program = false;        // (the program has a lighting loop, or its colour depends on the screen)
    bool lit_blocks_known = true;    // (the lit draws of a whole frame have been seen)
    bool object_has_lit_draw = false;   // (a lit draw of the same object block: this is its depth pre-pass, whose colour the lit pass overwrites)
    float screen_share = 0.0f;       // (the draw's projected area over the picture's)
};
constexpr float kCardScreenShare = 0.4f;
/// What emit::sprite_of said of the program: it has no texture (a constant, or the draw's words: `unlit_of` decides), it is unlit and solid, or it is lit or depends on the screen
enum class SpriteKind : uint8_t { kNoTexture, kUnlitSolid, kOther };
/// Is the program one with no lighting loop and a colour that does not depend on the screen? The Deku tree's mouth is program a849686ddf1ed202: no texture at all, constant 1.0 to the four channels: sprite_of says kNoTexture,
/// and it was taken for lit: a program with no texture is the bulb's `unlit_of`'s
inline bool card_unlit(SpriteKind kind, bool unlit_of_ok) { return kind == SpriteKind::kUnlitSolid || (kind == SpriteKind::kNoTexture && unlit_of_ok); }
inline const char* card_refusal(const CardFacts& f) {
    if (f.blended) return "blended: the flame and bulb routes'";
    if (!f.scene_target) return "target is not the scene's colour and depth: the interface";
    if (!f.depth_test) return "no depth test: the sky dome, a screen effect or the interface";
    if (!f.writes_colour) return "writes no colour: a depth pre-pass";
    if (!f.mesh) return "not a mesh draw";
    if (f.lit_program) return "the program is lit, or its colour depends on the screen: its own route, if it has one";
    if (!f.lit_blocks_known) return "the lit draws of a whole frame are not known yet (its pre-pass cannot be told from a card before)";
    if (f.object_has_lit_draw) return "its object has a lit draw: this is that draw's depth pre-pass, whose colour a lit pass overwrites";
    if (f.screen_share > kCardScreenShare) return "screen-sized: it covers over 40 % of the picture";
    return nullptr;
}

enum class Ask : uint8_t { kTooBig, kSkipped, kDeferred, kSearch, kKnown };

struct Counts {
    uint64_t too_big = 0, skipped = 0, deferred = 0, searched = 0, known = 0;
};

/// What a table bounds: the draws' size, the new geometries a frame, the lanes (the opening evidence's are the defaults; the emission guide's draws are larger and fewer)
struct Limits {
    uint32_t index_max = kIndexMax, asks = kAsks;
    size_t lanes = kLanes;
};

class Table {
public:
    Table() = default;
    explicit Table(const Limits& l) : limits_(l) {}
    Ask ask(uint64_t geometry, uint32_t index_count, uint64_t frame) {
        if (index_count > limits_.index_max) return counts_.too_big++, Ask::kTooBig;
        const auto s = skip_.find(geometry);
        if (s != skip_.end()) {
            if (frame < s->second) return counts_.skipped++, Ask::kSkipped;
            skip_.erase(s);
        }
        if (known_.count(geometry)) return counts_.known++, Ask::kKnown;
        if (frame != asks_frame_) asks_frame_ = frame, asks_ = 0;
        if (asks_ >= limits_.asks) return counts_.deferred++, Ask::kDeferred;
        asks_++;
        return counts_.searched++, Ask::kSearch;
    }
    /// After the search: the geometry has no flat window-sized island (left alone until clear()), or has one (known)
    void no_window(uint64_t geometry) { skip_[geometry] = kForever, known_.erase(geometry), lanes_.erase(geometry); }
    void window(uint64_t geometry) { known_.insert(geometry); }
    /// May the geometry hold a lane for its measurement (the cap; the ones that hold one keep it)
    bool lane(uint64_t geometry, uint64_t frame) {
        if (lanes_.count(geometry)) return true;
        if (lanes_.size() >= limits_.lanes) {   // (a lane held kLaneTtl frames with no verdict (the draw is not on the screen: no pixels to measure) is let go to another, and its geometry is asked again later)
            for (auto it = lanes_.begin(); it != lanes_.end(); ++it)
                if (frame >= it->second + kLaneTtl) {
                    skip_[it->first] = frame + kLaneRetry, known_.erase(it->first), lanes_.erase(it);
                    break;
                }
            if (lanes_.size() >= limits_.lanes) return false;
        }
        return lanes_.emplace(geometry, frame).second;
    }
    /// The colour behind was not the sky's: left alone for kRefuse frames, its lane let go
    void not_sky(uint64_t geometry, uint64_t frame) { skip_[geometry] = frame + kRefuse, known_.erase(geometry), lanes_.erase(geometry); }
    /// Left alone for `frames` frames (a measurement that found nothing to measure: asked again after), its lane let go
    void skip_for(uint64_t geometry, uint64_t frame, uint64_t frames) { skip_[geometry] = frame + frames, known_.erase(geometry), lanes_.erase(geometry); }
    void clear() { skip_.clear(), known_.clear(), lanes_.clear(); }
    size_t known() const { return known_.size(); }
    size_t lanes() const { return lanes_.size(); }
    size_t skipped() const { return skip_.size(); }
    const Counts& counts() const { return counts_; }

private:
    std::unordered_map<uint64_t, uint64_t> skip_;
    std::unordered_set<uint64_t> known_;
    std::unordered_map<uint64_t, uint64_t> lanes_;   // (the geometry -> the frame it got its lane)
    Limits limits_;
    uint64_t asks_frame_ = ~0ull;
    uint32_t asks_ = 0;
    Counts counts_;
};

}   // namespace rt_evidence
