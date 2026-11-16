// Lights of our own for things the game draws as glowing but gives no lamp (vk_rt_emitters.cpp, docs/ray-tracing.md, Emitter lights): the rules, with no
// Vulkan in them, so that tests/test_rt_emitters.py builds and runs them without the game (tests/test_rt_emitters.cpp).
//
// The lantern bulbs. The game's lanterns are drawn as a small blended ball (80 triangles, radius 5 cm) by an unlit program (program 38cdd9d8563b16eb of
// the census; read from its SPIR-V: the fragment stage stores the four words c3[12..15] of the draw's constant block 3 as the colour and the alpha, the
// vertex stage places the ball with the object block's matrix c4[0..11] alone and does NOT add the block's words 16 to 18, the origin the lit programs'
// vertex stages add). The blend is source alpha / one minus source alpha: what the player sees is rgb * alpha over the scene, in a target that holds more
// than 1. rgb is the game's own strength of that lantern at this time of day (the same ball is 6.7 at the Market's gate by night and 0.16 by day), its hue is
// that of the game's lantern lamps (1 : 0.477 : 0.153), and its magnitude of the same order as theirs (16.5 for the Market's wall lanterns' spots, bulbs
// 13.8 to 27 nearby). Only some lanterns have a lamp in the game's list ("most lanterns have no real light attached"): a bulb with no game lamp within
// kLampMatch is given one. The rule is not tied to the program: any unlit program whose colour is its draw's words alone (nothing from a texture, a
// vertex or a pixel), drawn blended into the scene's colour, as a small indexed mesh, is a bulb.
//
// The light made of it: a sphere record (type 2) in the game's units, marked as ours.
//   weight   w = 1 for a blend with source factor one, alpha for source alpha (a blend we do not know has none: the draw is no bulb)
//   colour   C = gain * rgb * w   (a lamp's colour is an irradiance at the sphere's radius, the game's own lanterns' records are of the size the bulbs show
//                                  with no factor: kRadianceToLight, pi, would make them 3 times the game's)
//   radius   R = kBulbRadius (15 cm: the game's gate lamps are 10 cm), larger where C would pass colour_max: R = kBulbRadius * sqrt(Cmax / colour_max) and
//            C = colour_max * C / Cmax, which keeps the far field C * R^2
//   range    = clamp(R * sqrt(Cmax / cutoff), 2 R, range_max)   (where the window cuts the light off: the sphere's irradiance C R^2 / d^2 has fallen to cutoff)
// What the game does not give, chosen here and switchable: the gain (RX_VK_RT_EMITTER_GAIN, 1), the radius (RX_VK_RT_BULB_RADIUS, 0.15 m), cutoff
// (RX_VK_RT_EMITTER_CUTOFF, 0.02 of a unit lamp), range_max (RX_VK_RT_EMITTER_RANGE, 30 m), colour_max (RX_VK_RT_EMITTER_MAX, 100: the game's brightest lamp
// seen is 60), kLampMatch (0.6 m), kMinColour (0.05: a bulb dimmer than that is a lantern that is out).
//
// Where it is. The bulb's own vertices through the object block's matrix, the words 16 to 18 left out (see above). A place more than kFarMax from the
// camera is no place (some draws read a block that holds other data: a z of 2539 was seen).
//
// The list. Lights are by world place (a place within a kCell cell is one light; the latest values stand, the stronger of two draws of one frame); a light
// is held for the area, until the camera jumps more than kJump metres between two frames of the scene or kGap frames pass with no scene (a loading screen: the
// models of the next area stand at the same coordinates), or, when RX_VK_RT_EMITTER_KEEP is set, until it has not been drawn for that many frames. kCap lights at
// most (a light beyond it is counted and refused).
//
// The panes (windows). A lit glowing material the game switches by a draw word: its fragment program's emission with the lights off is a product of draw words
// and textures with no per-pixel factor (rt_emit_spirv.h: class `solid`, dependence `solid`: a tint, an intensity c5[106] that is 0 when the glow is off, a
// texture), so it is the same from every camera position. The draw's own words fold it (the Market's windows: programs 6632b6fd1c32da37, fdc8e3a0c08d599d,
// 73a306738ebf18ba, colour 1 with the texture taken as 1); the texture's mean is not known, so the radiance is `rgb * pane_share` (RX_VK_RT_PANE_SHARE, 0.5:
// chosen, not the game's). The draw's triangles, through the object block's matrix with its origin (the lit programs' vertex stages add it), give the
// surface: its area A, its centroid, and the sum of its triangles' area-weighted normals by the winding (the front face the game draws: toward the street).
// A surface whose normals mostly agree (|sum| / A >= kFlat) is a pane, an area emitter facing the normal, one-sided; else a closed object, a sphere of the same
// area. The pane's light at a point at distance d on the side it faces: E = L * A * cos(theta_e) / (d^2 + A) (inverse-square beyond a few times its size, the
// near field bounded by L; nothing behind it), L the radiance in the game's lamp units; as a record: type 200, colour L, direction the normal, quad.x the area,
// inv_radius 1 / sqrt(A / pi) (the shadow ray's stop). A closed object is a sphere of radius sqrt(A / 4 pi) and colour pi * L (radiance to a lamp's irradiance).
// The light is the surface's, not the camera's: the same every frame the draw's words give the same, and held for the area like the bulbs (the draw words
// follow the time of day: a pane whose words give 0 is dropped). The view-dependent windows (an interior seen through the pane: program edd50455bcaa915d,
// drawn only at night, instanced from storage blocks) are not made lights of: their draws give no place (docs/ray-tracing.md, Emitter lights).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "rt_lights_policy.h"

namespace mkwvk::rt_emitters {

constexpr uint32_t kCap = 256;             // (the lights the list holds)
constexpr uint32_t kLogEvery = 600;        // (frames between status lines)
constexpr uint32_t kLogNew = 20;           // (new lights told in full)
constexpr float kCell = 0.05f;             // (metres: lights within a cell of each other are one)
constexpr float kPaneCell = 0.5f;          // (metres: panes within a cell are one window: its glass and its inner layer are two draws)
constexpr float kPaneAreaMin = 0.1f;       // (square metres: a smaller surface is no window; the fairy's parts are 0.004)
constexpr float kPaneAreaMax = 400.0f;     // (square metres: a larger one is the world's)
constexpr uint32_t kPaneTrisMax = 1024;    // (triangles a pane's draw may have)
constexpr float kFlat = 0.6f;              // (|sum of area-weighted normals| / area at or above this: one-sided, a pane)
constexpr float kPaneMin = 0.02f;          // (a pane whose radiance is under this is off)
constexpr float kLampMatch = 0.6f;         // (metres: a game lamp this near a bulb is the bulb's own light)
constexpr float kMinColour = 0.05f;        // (a bulb whose weighted colour is under this is out)
constexpr float kFarMax = 500.0f;          // (metres from the camera: a place beyond is no place)
constexpr float kBulbRadiusMax = 0.5f;     // (metres: a drawn ball larger than this is no lantern's bulb)
constexpr uint32_t kBulbTrisMax = 512;     // (triangles: a mesh larger than this is no bulb)
constexpr float kJump = 30.0f;             // (metres the camera moves between two scene frames: another place)
constexpr uint64_t kGap = 120;             // (frames with no scene: a loading screen)
/// The slots of the passes' list (rt_lights::kGpuMost) kept for emitters when the game's lamps would fill it
constexpr uint32_t kReserve = 16;
/// NVN blend factors the weight reads (gpu/render/nvn_api.h NVN_BLEND_FUNC_*)
constexpr int kBlendOne = 0x2, kBlendSrcAlpha = 0x5, kBlendOneMinusSrcAlpha = 0x6;

/// What the switches ask for
struct Tuning {
    bool on = false;
    float gain = 1.0f;          // RX_VK_RT_EMITTER_GAIN
    float cutoff = 0.02f;       // RX_VK_RT_EMITTER_CUTOFF
    float range_max = 30.0f;    // RX_VK_RT_EMITTER_RANGE (metres)
    uint32_t keep = 0;          // RX_VK_RT_EMITTER_KEEP (frames; 0: for the area)
    float colour_max = 100.0f;  // RX_VK_RT_EMITTER_MAX (a light's colour at its surface)
    float bulb_radius = 0.15f;  // RX_VK_RT_BULB_RADIUS (metres)
    float pane_share = 0.5f;    // RX_VK_RT_PANE_SHARE (the part of a pane's folded colour that is light: the texture's mean, unknown)
    bool panes = true;          // RX_VK_RT_PANES
};
inline float positive(const char* text, float otherwise, float low, float high) {
    if (!text || !*text) return otherwise;
    const float v = static_cast<float>(std::atof(text));
    return std::isfinite(v) && v >= low && v <= high ? v : otherwise;
}
/// RX_VK_RT_EMITTERS: 0 or 1; unset (null or empty): on when the lamp list is read (RX_VK_RT_LIGHTS), else off. It never works without the list
inline Tuning tuning_from(bool lights_on, const char* on, const char* gain, const char* cutoff, const char* range, const char* keep, const char* colour_max,
                          const char* bulb_radius, const char* pane_share = nullptr, const char* panes = nullptr) {
    Tuning t;
    t.on = lights_on && (on && *on ? std::atoi(on) != 0 : true);
    t.gain = positive(gain, t.gain, 0.0f, 1e4f);
    t.cutoff = positive(cutoff, t.cutoff, 1e-6f, 1e3f);
    t.range_max = positive(range, t.range_max, 0.1f, 1e4f);
    t.keep = static_cast<uint32_t>(positive(keep, 0.0f, 0.0f, 1e7f));
    t.colour_max = positive(colour_max, t.colour_max, 1e-3f, 1e6f);
    t.bulb_radius = positive(bulb_radius, t.bulb_radius, 0.01f, 5.0f);
    t.pane_share = positive(pane_share, t.pane_share, 0.0f, 100.0f);
    t.panes = panes && *panes ? std::atoi(panes) != 0 : true;
    return t;
}

/// What an unlit draw gives (vk_rt_emit.h Unlit and Bounds, as the hook reads them)
struct BulbDraw {
    float rgb[3]{}, alpha = 1.0f;
    bool exact = false, alpha_exact = true, blended = false;
    int src = 0, dst = 0;
    bool placed = false;            // (an indexed triangle list with a position: the bounds below are there)
    float centre[3]{};              // (the mesh's centre in the world, the object block's matrix applied, no origin)
    float radius = 0;               // (the mesh's radius in the world)
    uint32_t tris = 0;
};
/// Why a draw gave no light (the status line counts them)
enum Verdict : uint32_t { kTaken = 0, kNotBulb, kNoBlend, kBlendUnknown, kNotExact, kDim, kShape, kNoPlace, kFar, kHasLamp, kCapped, kPending, kVerdicts };
inline const char* verdict_name(uint32_t v) {
    static const char* names[kVerdicts] = {"taken", "not a bulb", "not blended", "blend unknown", "colour not exact", "dim", "shape", "no place", "far", "has a game lamp", "list full", "program not read yet"};
    return v < kVerdicts ? names[v] : "?";
}
/// The weight of a blend: what fraction of the colour reaches the picture; negative when the blend is not one we know
inline float blend_weight(int src, int dst, float alpha) {
    if (src == kBlendOne) return 1.0f;
    if (src == kBlendSrcAlpha && (dst == kBlendOneMinusSrcAlpha || dst == kBlendOne)) return alpha;
    return -1.0f;
}

/// A light of the list
enum Kind : uint32_t { kBulb = 0, kPane = 1 };
struct Emitter {
    uint32_t kind = kBulb;
    float place[3]{};
    float colour[3]{};          // (as a lamp record's, the game's units)
    float radius = 0, range = 0;   // (world, metres)
    float normal[3]{}, area = 0;   // (a flat pane: its outward normal (unit) and its area, square metres)
    bool flat = false;             // (a pane: an area emitter; else a sphere)
    uint64_t program = 0;
    uint64_t key = 0;
    uint64_t seen = 0;          // (the frame of its last draw)
    float shown[3]{};           // (the colour it was drawn with, before the weights: for the log)
};
inline float peak(const Emitter& e) { return std::max({e.colour[0], e.colour[1], e.colour[2]}); }
inline float strength(const Emitter& e) { return peak(e) * (e.kind == kPane && e.flat ? e.area : 1.0f); }

inline uint64_t key_of(const float place[3], uint32_t kind = kBulb) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ kind;
    const float cell = kind == kPane ? kPaneCell : kCell;
    for (int i = 0; i < 3; i++) {
        const uint64_t q = static_cast<uint64_t>(static_cast<int64_t>(std::llround(static_cast<double>(place[i]) / cell)));
        h = (h ^ q) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h;
}

/// The light for a bulb draw, or why not. `eye`: the camera (null: no distance test)
inline Verdict make_bulb(const BulbDraw& d, const Tuning& t, const float* eye, uint64_t program, Emitter& out) {
    if (!d.blended) return kNoBlend;
    const float w = blend_weight(d.src, d.dst, d.alpha);
    if (w < 0.0f) return kBlendUnknown;
    if (!d.exact || !d.alpha_exact) return kNotExact;
    float c[3], cmax = 0.0f;
    for (int i = 0; i < 3; i++) {
        c[i] = std::isfinite(d.rgb[i]) ? std::max(d.rgb[i], 0.0f) * w * t.gain : 0.0f;
        cmax = std::max(cmax, c[i]);
    }
    if (!d.placed) return kNoPlace;
    Emitter e;
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(d.centre[i])) return kNoPlace;
        e.place[i] = d.centre[i];
    }
    e.kind = kBulb, e.program = program, e.key = key_of(e.place);
    out = e;   // (its place and key, for a caller that drops the light a dim draw leaves)
    if (!(cmax >= kMinColour * t.gain) || !std::isfinite(cmax)) return kDim;
    if (d.tris == 0 || d.tris > kBulbTrisMax || !(d.radius <= kBulbRadiusMax)) return kShape;
    if (eye) {
        const float dx = e.place[0] - eye[0], dy = e.place[1] - eye[1], dz = e.place[2] - eye[2];
        if (!(dx * dx + dy * dy + dz * dz <= kFarMax * kFarMax)) return kFar;
    }
    e.radius = t.bulb_radius;
    float scale = 1.0f;
    if (cmax > t.colour_max) e.radius = t.bulb_radius * std::sqrt(cmax / t.colour_max), scale = t.colour_max / cmax;
    for (int i = 0; i < 3; i++) e.colour[i] = c[i] * scale, e.shown[i] = d.rgb[i];
    const float p = peak(e);
    e.range = std::clamp(e.radius * std::sqrt(p / t.cutoff), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    e.kind = kBulb, e.program = program, e.key = key_of(e.place);
    out = e;
    return std::isfinite(e.range) ? kTaken : kNoPlace;
}

/// The triangles of a draw, in the world: their area, area-weighted normal sum and centroid, as `add` takes them
struct Surface {
    float area = 0, sum[3]{}, centre[3]{};   // (centre: sum of area * the triangle's centroid, divided by the area by `finish`)
    uint32_t tris = 0;
    bool ccw = true;
    void add(const float* a, const float* b, const float* c) {
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        float n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};   // (twice the area, by the counter-clockwise winding)
        if (!ccw) n[0] = -n[0], n[1] = -n[1], n[2] = -n[2];
        const float twice = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!std::isfinite(twice)) return;
        tris++;
        area += 0.5f * twice;
        for (int i = 0; i < 3; i++) sum[i] += 0.5f * n[i], centre[i] += 0.5f * twice * (a[i] + b[i] + c[i]) / 3.0f;
    }
    void finish() {
        if (area > 0.0f)
            for (float& x : centre) x /= area;
    }
};

/// A lit glowing draw: its folded colour and surface (rt_emit_spirv.h class solid / dependence solid)
struct PaneDraw {
    float rgb[3]{};
    Surface surface;
};
/// The light for a lit glowing draw: a pane (area emitter) or a closed object's sphere, or why not. `eye`: the camera (null: no distance test)
inline Verdict make_pane(const PaneDraw& d, const Tuning& t, const float* eye, uint64_t program, Emitter& out) {
    const Surface& sf = d.surface;
    if (!(sf.area >= kPaneAreaMin) || sf.area > kPaneAreaMax || sf.tris == 0 || sf.tris > kPaneTrisMax) return kShape;
    Emitter e;
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(sf.centre[i])) return kNoPlace;
        e.place[i] = sf.centre[i];
    }
    e.kind = kPane, e.program = program, e.key = key_of(e.place, kPane);
    out = e;   // (its place and key, for a caller that drops the light a dim draw leaves)
    if (eye) {
        const float dx = e.place[0] - eye[0], dy = e.place[1] - eye[1], dz = e.place[2] - eye[2];
        if (!(dx * dx + dy * dy + dz * dz <= kFarMax * kFarMax)) return kFar;
    }
    float l[3], lmax = 0.0f;
    for (int i = 0; i < 3; i++) {
        l[i] = std::isfinite(d.rgb[i]) ? std::max(d.rgb[i], 0.0f) * t.pane_share * t.gain : 0.0f;
        lmax = std::max(lmax, l[i]);
    }
    if (!(lmax >= kPaneMin) || !std::isfinite(lmax)) return kDim;
    const float nlen = std::sqrt(sf.sum[0] * sf.sum[0] + sf.sum[1] * sf.sum[1] + sf.sum[2] * sf.sum[2]);
    e.area = sf.area, e.flat = nlen / sf.area >= kFlat;
    for (int i = 0; i < 3; i++) e.shown[i] = d.rgb[i];
    if (e.flat) {
        for (int i = 0; i < 3; i++) e.normal[i] = sf.sum[i] / nlen, e.colour[i] = l[i];
        e.radius = std::sqrt(sf.area / 3.14159265f);   // (the disc of the same area: the ray's stop)
        // (where the unwindowed E = L A / (d^2 + A) has fallen to cutoff)
        e.range = std::clamp(std::sqrt(std::max(lmax * sf.area / t.cutoff - sf.area, 0.0f)), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    } else {
        // (a closed object: a sphere of the same area, colour pi * L: its far field C R^2 = L A / 4)
        e.radius = std::sqrt(sf.area / (4.0f * 3.14159265f));
        float cmax = 0.0f;
        for (int i = 0; i < 3; i++) e.colour[i] = 3.14159265f * l[i], cmax = std::max(cmax, e.colour[i]);
        if (cmax > t.colour_max) {
            const float grow = std::sqrt(cmax / t.colour_max);
            e.radius *= grow;
            for (float& c : e.colour) c *= t.colour_max / cmax;
            cmax = t.colour_max;
        }
        e.range = std::clamp(e.radius * std::sqrt(cmax / t.cutoff), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    }
    out = e;
    return std::isfinite(e.range) && e.range > 0.0f ? kTaken : kNoPlace;
}

/// A game lamp near a place: the bulb's own light, so ours is left out
inline bool has_lamp(const float place[3], const std::vector<rt_lights::Lamp>& lamps, float* distance = nullptr, const rt_lights::Lamp** which = nullptr) {
    float best = kLampMatch;
    bool found = false;
    for (const rt_lights::Lamp& l : lamps) {
        if (l.type == rt_lights::kTypeFairy || rt_lights::is_volume(l.type)) continue;   // (the fairy goes about; the volume types are not lanterns')
        const float dx = l.place[0] - place[0], dy = l.place[1] - place[1], dz = l.place[2] - place[2];
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > best) continue;
        best = d, found = true;
        if (which) *which = &l;
    }
    if (found && distance) *distance = best;
    return found;
}

/// The counts of the status line, since the last one
struct Stats {
    uint64_t draws = 0, pane_draws = 0, verdicts[kVerdicts]{}, created = 0, merged = 0, aged = 0, cleared = 0, dropped = 0;
};

/// The list: lights by key
class List {
public:
    /// A light from a draw of frame `frame`: kTaken (new, merged with another draw of the frame, or its values carried), or kCapped when the list is full.
    /// `stats` counts the new lights and the merges. `is_new`: set when the light is new
    Verdict note(uint64_t frame, Emitter e, Stats& stats, bool* is_new = nullptr) {
        e.seen = frame;
        const auto it = by_key_.find(e.key);
        if (it == by_key_.end()) {
            if (by_key_.size() >= kCap) return kCapped;
            by_key_.emplace(e.key, e);
            stats.created++;
            if (is_new) *is_new = true;
            return kTaken;
        }
        Emitter& have = it->second;
        const bool again = have.seen == frame;   // (a second draw of the frame: the stronger stands)
        if (again) stats.merged++;
        if (!again || strength(e) > strength(have)) have = e;
        have.seen = frame;
        return kTaken;
    }
    /// With `keep` > 0: lights not drawn for more than `keep` frames go; returns how many
    uint32_t age(uint64_t frame, uint32_t keep) {
        if (!keep) return 0;
        uint32_t gone = 0;
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            if (frame > it->second.seen && frame - it->second.seen > keep) it = by_key_.erase(it), gone++;
            else ++it;
        }
        return gone;
    }
    /// A light a draw now gives no colour (the time of day turned it off): gone; whether there was one
    bool drop(uint64_t key) { return by_key_.erase(key) != 0; }
    /// Another area: every light goes; returns how many
    uint32_t clear() {
        const uint32_t n = static_cast<uint32_t>(by_key_.size());
        by_key_.clear();
        return n;
    }
    size_t size() const { return by_key_.size(); }
    /// The brightest light (by its peak colour), null for an empty list
    const Emitter* brightest() const {
        const Emitter* best = nullptr;
        for (const auto& kv : by_key_)
            if (!best || peak(kv.second) > peak(*best)) best = &kv.second;
        return best;
    }
    /// The `slots` lights that matter most to a camera at `eye`: the nearest to its reach, how far the eye is outside a light's range (0 inside it),
    /// then the nearest. Lights with a game lamp of their own (`lamps`) are left out (counted in `lamped`). Ties by key, so that the pick does not change
    /// between equal frames
    void pick(const float eye[3], uint32_t slots, const std::vector<rt_lights::Lamp>& lamps, std::vector<Emitter>& out, uint32_t* lamped = nullptr) const {
        struct Scored {
            float outside, distance;
            const Emitter* e;
        };
        std::vector<Scored> all;
        all.reserve(by_key_.size());
        uint32_t skipped = 0;
        for (const auto& kv : by_key_) {
            const Emitter& e = kv.second;
            if (e.kind == kBulb && has_lamp(e.place, lamps)) {
                skipped++;
                continue;
            }
            const float dx = e.place[0] - eye[0], dy = e.place[1] - eye[1], dz = e.place[2] - eye[2];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            all.push_back({std::max(d - e.range, 0.0f), d, &e});
        }
        if (lamped) *lamped = skipped;
        const auto before = [](const Scored& a, const Scored& b) {
            if (a.outside != b.outside) return a.outside < b.outside;
            if (a.distance != b.distance) return a.distance < b.distance;
            return a.e->key < b.e->key;
        };
        const size_t n = std::min<size_t>(slots, all.size());
        std::partial_sort(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(n), all.end(), before);
        out.clear();
        for (size_t i = 0; i < n; i++) out.push_back(*all[i].e);
    }

private:
    std::unordered_map<uint64_t, Emitter> by_key_;
};

/// Whether the camera's step is another place (a warp, a loading into another area) or the scene was away for a loading screen's length
inline bool area_changed(const float eye[3], const float last_eye[3], uint64_t frame, uint64_t last_frame) {
    if (last_frame != 0 && frame > last_frame + kGap) return true;
    const float dx = eye[0] - last_eye[0], dy = eye[1] - last_eye[1], dz = eye[2] - last_eye[2];
    return !(dx * dx + dy * dy + dz * dz <= kJump * kJump);
}

/// The record the passes read for a light: a sphere of the light's radius and range, marked as ours (GpuLight::origin)
inline rt_lights::GpuLight gpu_light(const Emitter& e) {
    rt_lights::GpuLight g{};
    for (int i = 0; i < 3; i++) g.position[i] = e.place[i], g.colour[i] = e.colour[i];
    g.type = e.kind == kPane && e.flat ? rt_lights::kTypeArea : rt_lights::kTypeSphere;
    g.inv_range = 1.0f / e.range, g.inv_radius = 1.0f / e.radius, g.origin = rt_lights::kOriginEmitter;
    if (g.type == rt_lights::kTypeArea) {
        for (int i = 0; i < 3; i++) g.direction[i] = e.normal[i];
        g.quad[0] = e.area;
    }
    return g;
}

/// How the passes' list (rt_lights::kGpuMost records) is shared: the game's lamps first, but emitters keep at least kReserve slots (or all of
/// theirs when they are fewer) and the game's lamps give way to them
struct Plan {
    uint32_t game = 0, emitters = 0;
};
inline Plan plan(uint32_t game, uint32_t emitters, uint32_t most = rt_lights::kGpuMost) {
    Plan p;
    p.emitters = std::min(emitters, std::max(most > game ? most - game : 0u, std::min(kReserve, most)));
    p.game = std::min(game, most - p.emitters);
    return p;
}

}  // namespace mkwvk::rt_emitters
