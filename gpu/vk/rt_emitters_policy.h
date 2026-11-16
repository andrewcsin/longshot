// Lantern lights: real light sources made from the glow the game's lantern materials already carry (vk_rt_emitters.cpp, docs/ray-tracing.md, Lantern
// lights). The rules, with no Vulkan in them, so that tests/test_rt_emitters.py builds and runs them without the game (tests/test_rt_emitters.cpp).
//
// What the game has. The lanterns' program family (told by its fragment stage, as vk_rt_scene.cpp's emission_note tells it: constant buffer 5
// indexed at run time, used size 65536, and the material's mask texture at c2+0x20+8k) adds a glow to its output that is "a light inside the
// object", in the model's units (the comment above half_to_float there):
//   E = c5[106] * M * G * C,   C = c5[4j+32..34], j = c5[78],   G = falloff * c5[75] / r^2,   r = clamp(c5[72], 0.01, 1),
//   falloff = min(1, (r / d)^2) at a surface point d from the light's point c5[56..58].
// So at the glass (falloff 1) the glow is I * P * C / r^2 (I = c5[106], P = c5[75]), the radiance the lantern's surface is shown with, and at a
// point d > r from the light it falls as r^2 / d^2: the game's own sphere light (type 2: colour * window / max(d / R, 1)^2, R the sphere's radius).
//
// The light made from it (a sphere record, rt_lights_policy.h, marked as ours):
//   radius  R = r * s, s the object's scale (the model's radius times the object's scale; the game scales its radius the same way)
//   colour  = kRadianceToLight * gain * min(I * P * C / r^2, kRadianceMax)
//   range   = clamp(R * sqrt(max(colour) / cutoff), 2 R, range_max)   (where the window cuts the light off)
// Why that colour. A lamp record's colour is the irradiance the lit programs scale by the surface's albedo and N.L / pi (lit-shader-lamps.md: "diffuse
// += colour * att * (N.L) * albedo / pi"), while the glow is a radiance added to the output as it is. A sphere of radius R that shows the radiance L
// (the lantern's glass) lights a surface straight on at distance d > R with E = pi * L * R^2 / d^2, and the sphere type gives colour * R^2 / d^2:
// colour = pi * L (kRadianceToLight). L is the glow at the glass, I * P * C / r^2 (the mask M is taken as 1: it is a texture, and the glass'
// mean of it is what #727's emission measures per material; gain scales the whole light). The object's scale cancels in the colour: the game's
// G is in the model's units, (r / d)^2 is the same in world units with R = r * s and the world distance. #727's emission caps its scale at 1000
// per channel; so does the radiance here (kRadianceMax).
// What the game does not give, chosen here and switchable: the range, where the light is cut off. The window clamp(1 - (d / range)^4)^2 must
// end the light somewhere (the game's lamps carry their range in their record; the glow has none): the distance where the sphere's unwindowed
// irradiance colour * R^2 / d^2 has fallen to `cutoff` (RX_VK_RT_EMITTER_CUTOFF, 0.02 of a unit lamp), but no further than range_max
// (RX_VK_RT_EMITTER_RANGE, 30 m) and not under two radii. The window is 0.88 at half the range. Neither number is the game's.
//
// The list. A frame's lit draws of the family each give one light, by world place (the same lantern drawn twice, or in two of its parts, is one:
// places within a 5 cm cell are one light and the stronger values stand); the list keeps them between frames so that a lantern drawn some
// frames and not others (the camera's culling) does not blink, each carrying the values of the last draw (the lanterns flicker), drops a light
// not drawn for `keep` frames (an area change), and holds kCap at most (a light beyond it is counted and refused).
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
constexpr float kRadianceToLight = 3.14159265f;   // (a radiance L of a sphere is the irradiance pi * L * R^2 / d^2 of a lamp's colour)
constexpr float kRadianceMax = 1000.0f;    // (per channel, as #727's emission caps its scale)
constexpr float kRadiusMin = 0.01f, kRadiusMax = 1.0f;   // (the game's clamp of c5[72])
constexpr float kCell = 0.05f;             // (metres: lights within a cell of each other are one)
constexpr float kScaleMin = 1e-3f, kScaleMax = 1e3f;     // (an object's scale outside this is not a lantern's)
/// The slots of the passes' list (rt_lights::kGpuMost) kept for emitters when the game's lamps would fill it
constexpr uint32_t kReserve = 16;

/// What the switches ask for
struct Tuning {
    bool on = false;
    float gain = 1.0f;          // RX_VK_RT_EMITTER_GAIN
    float cutoff = 0.02f;       // RX_VK_RT_EMITTER_CUTOFF
    float range_max = 30.0f;    // RX_VK_RT_EMITTER_RANGE (metres)
    uint32_t keep = 300;        // RX_VK_RT_EMITTER_KEEP (frames)
};
inline float positive(const char* text, float otherwise, float low, float high) {
    if (!text || !*text) return otherwise;
    const float v = static_cast<float>(std::atof(text));
    return std::isfinite(v) && v >= low && v <= high ? v : otherwise;
}
/// RX_VK_RT_EMITTERS: 0 or 1; unset (null or empty): on when the lamp list is read (RX_VK_RT_LIGHTS), else off. It never works without the list
inline Tuning tuning_from(bool lights_on, const char* on, const char* gain, const char* cutoff, const char* range, const char* keep) {
    Tuning t;
    t.on = lights_on && (on && *on ? std::atoi(on) != 0 : true);
    t.gain = positive(gain, t.gain, 0.0f, 1e4f);
    t.cutoff = positive(cutoff, t.cutoff, 1e-6f, 1e3f);
    t.range_max = positive(range, t.range_max, 0.1f, 1e4f);
    t.keep = static_cast<uint32_t>(positive(keep, static_cast<float>(t.keep), 1.0f, 1e6f));
    return t;
}

/// What a lit draw's fragment stage and constant buffer 5 say
struct Glow {
    float point[3]{}, colour[3]{};
    float radius = 0, intensity = 0, power = 0;   // (c5[72] clamped, c5[106], c5[75])
    uint32_t k = 0, j = 0;                        // (c5[79] the mask's texture, c5[78] the colour's row)
};
/// Why a draw gave no light (the status line counts them)
enum Verdict : uint32_t { kTaken = 0, kNotFamily, kParams, kNoColour, kNoMask, kTransform, kCapped, kVerdicts };
inline const char* verdict_name(uint32_t v) {
    static const char* names[kVerdicts] = {"taken", "not the family", "parameters", "no colour", "no mask", "transform", "list full"};
    return v < kVerdicts ? names[v] : "?";
}
/// The family, as vk_rt_scene.cpp's emission_note tells it and no looser: c5 used 65536 bytes or more; k in 0..6, j in 0..63, intensity and power
/// above 0; a colour with a positive channel; the mask's texture bound (mask_bound(k)). word(i) is c5[i] as a finite float (0 when it is not). The
/// glow is filled when the verdict is kTaken
template <class Word, class Mask>
inline Verdict classify(uint32_t c5_used, Word&& word, Mask&& mask_bound, Glow& out) {
    if (c5_used < 65536) return kNotFamily;
    const float kf = word(79), jf = word(78), intensity = word(106), power = word(75);
    if (!(kf >= 0 && kf < 7 && jf >= 0 && jf < 64 && intensity > 0 && power > 0)) return kParams;
    Glow g;
    g.k = static_cast<uint32_t>(kf), g.j = static_cast<uint32_t>(jf);
    for (uint32_t i = 0; i < 3; i++) g.colour[i] = word(4 * g.j + 32 + i), g.point[i] = word(56 + i);
    if (!(g.colour[0] > 0 || g.colour[1] > 0 || g.colour[2] > 0)) return kNoColour;
    if (!mask_bound(g.k)) return kNoMask;
    g.radius = std::clamp(word(72), kRadiusMin, kRadiusMax), g.intensity = intensity, g.power = power;
    out = g;
    return kTaken;
}
/// The mask texture's place in constant buffer 2 for the glow's k: 0x20 + 8k for k 0 to 5, 0x68 for 6
inline uint32_t mask_offset(uint32_t k) { return k < 6 ? 0x20 + 8 * k : 0x68; }

/// A light of the list
struct Emitter {
    float place[3]{};           // (world)
    float colour[3]{};          // (as a lamp record's: irradiance units)
    float radius = 0, range = 0;   // (world, metres)
    uint64_t key = 0;
    uint64_t seen = 0;          // (the frame of its last draw)
};
inline float peak(const Emitter& e) { return std::max({e.colour[0], e.colour[1], e.colour[2]}); }

/// The object's scale from its matrix (3 x 4, row major, as the scene's instances have it): the mean of the columns' lengths; 0 when it is not usable
inline float scale_of(const float m[12]) {
    float sum = 0;
    for (int c = 0; c < 3; c++) {
        const float x = m[c], y = m[4 + c], z = m[8 + c];
        sum += std::sqrt(x * x + y * y + z * z);
    }
    const float s = sum / 3.0f;
    return std::isfinite(s) && s >= kScaleMin && s <= kScaleMax ? s : 0.0f;
}
inline uint64_t key_of(const float place[3]) {
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < 3; i++) {
        const uint64_t q = static_cast<uint64_t>(static_cast<int64_t>(std::llround(static_cast<double>(place[i]) / kCell)));
        h = (h ^ q) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    return h;
}
/// The light for a glow on an object whose matrix is m (3 x 4 row major, the origin already added to its last column): false when the matrix is not usable
inline bool make(const Glow& g, const float m[12], const Tuning& t, Emitter& out) {
    const float s = scale_of(m);
    if (s == 0.0f) return false;
    Emitter e;
    for (int i = 0; i < 3; i++) {
        e.place[i] = m[4 * i] * g.point[0] + m[4 * i + 1] * g.point[1] + m[4 * i + 2] * g.point[2] + m[4 * i + 3];
        if (!std::isfinite(e.place[i])) return false;
        const float radiance = std::min(g.intensity * g.power * std::max(g.colour[i], 0.0f) / (g.radius * g.radius), kRadianceMax);
        e.colour[i] = kRadianceToLight * t.gain * radiance;
    }
    e.radius = g.radius * s;
    const float p = peak(e);
    e.range = std::clamp(e.radius * std::sqrt(std::max(p, 0.0f) / t.cutoff), 2.0f * e.radius, std::max(t.range_max, 2.0f * e.radius));
    e.key = key_of(e.place);
    out = e;
    return std::isfinite(e.range) && p > 0.0f;
}

/// The counts of the status line, since the last one
struct Stats {
    uint64_t lit_draws = 0, verdicts[kVerdicts]{}, created = 0, merged = 0, aged = 0;
};

/// The list: lights by key
class List {
public:
    /// A light from a draw of frame `frame`: kTaken (new, merged with another draw of the frame, or its values carried), or kCapped when the list is full.
    /// `stats` counts the new lights and the merges
    Verdict note(uint64_t frame, Emitter e, Stats& stats) {
        e.seen = frame;
        const auto it = by_key_.find(e.key);
        if (it == by_key_.end()) {
            if (by_key_.size() >= kCap) return kCapped;
            by_key_.emplace(e.key, e);
            stats.created++;
            return kTaken;
        }
        Emitter& have = it->second;
        const bool again = have.seen == frame;   // (a second draw of the frame: the stronger stands)
        if (again) stats.merged++;
        if (!again || peak(e) > peak(have)) have = e;
        have.seen = frame;
        return kTaken;
    }
    /// Lights not drawn for more than `keep` frames go; returns how many
    uint32_t age(uint64_t frame, uint32_t keep) {
        uint32_t gone = 0;
        for (auto it = by_key_.begin(); it != by_key_.end();) {
            if (frame > it->second.seen && frame - it->second.seen > keep) it = by_key_.erase(it), gone++;
            else ++it;
        }
        return gone;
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
    /// then the nearest. Ties by key, so that the pick does not change between equal frames
    void pick(const float eye[3], uint32_t slots, std::vector<Emitter>& out) const {
        struct Scored {
            float outside, distance;
            const Emitter* e;
        };
        std::vector<Scored> all;
        all.reserve(by_key_.size());
        for (const auto& kv : by_key_) {
            const Emitter& e = kv.second;
            const float dx = e.place[0] - eye[0], dy = e.place[1] - eye[1], dz = e.place[2] - eye[2];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
            all.push_back({std::max(d - e.range, 0.0f), d, &e});
        }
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

/// The record the passes read for a light: a sphere of the light's radius and range, marked as ours (GpuLight::origin)
inline rt_lights::GpuLight gpu_light(const Emitter& e) {
    rt_lights::GpuLight g{};
    for (int i = 0; i < 3; i++) g.position[i] = e.place[i], g.colour[i] = e.colour[i];
    g.type = rt_lights::kTypeSphere, g.inv_range = 1.0f / e.range, g.inv_radius = 1.0f / e.radius, g.origin = rt_lights::kOriginEmitter;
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
