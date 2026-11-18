// The world light grid of the lights we make (lantern bulbs, glass, panes; vk_rt_emitters.cpp, vk_rt_lights.cpp, shaders/rt_lights.glsl, docs/ray-tracing.md, Light grid).
// The pure part, with no Vulkan in it, so that tests/test_rt_light_grid.py builds and runs it (tests/test_rt_light_grid.cpp).
//
// WHICH LIGHTS REACH A SURFACE DEPENDS ON WHERE THE SURFACE IS, NEVER ON WHERE THE CAMERA IS. The lights are entered into a grid of cubic cells of a fixed size (kCell, 8 m): a
// light is in every cell its range sphere touches. A pixel finds the cell of its world position and walks the lights of that cell and nothing else (the game's own lamps are a short
// global list the pixel loops over besides). A cell holds at most `per_cell` lights (24): when more reach it, the ones with the most irradiance at the cell's centre stay, a choice of
// the cell and the lights alone (ties by the light's key), so the same from every camera position and whatever the order the lights came in. The cells that overflowed and the
// entries dropped are counted.
//
// THE BUFFER (one GPU storage buffer, 32-bit words; shaders/rt_lights.glsl rt_grid_* reads it, the same arithmetic as find() below):
//   words 0..7        the header: [0] table size (buckets, a power of 2; 0: no grid), [1] light count, [2] index count, [3] the cell size (a float's bits), [4] the table's first
//                     word, [5] the index list's first word, [6] the most probes a look-up takes (the table's longest run), [7] the pane region's first word (below)
//   from word 8       the lights, kLightWords (20) words each, rt_lights_policy.h's GpuLight, the lights' colours with the live gain and the fade in them: capacity lights (the region
//                     is the same size whatever the count: it is written alone when only colours change)
//   at [4]            the table: 4 words a bucket: [0] cx & 0xffff | (cy & 0xffff) << 16, [1] cz & 0xffff | 0x10000 (used), [2] the first index (of the index list), [3] the count
//   at [5]            the index list: a light's number (its place among the lights) a word
//   at [7]            the PANE region (after the largest index list, so it does not move): for light number i, kPatchesMax patches of kPatchWords (12) words from patch i * kPatchesMax: a pane's
//                     centre and area (vec4), half-axis u (vec4), half-axis v (vec4: the last words 0). An area light's record says how many it has (its `cone` words, as bits: the first patch
//                     and the count; shaders/rt_lights_panes.glsl). 48 bytes a patch, 384 a light at most (kPatchesMax 8), written only when the set of lights or their panes changed
// The hash is hash_cell() (32-bit wrapping arithmetic, the same in the shader); a bucket is probed linearly from hash & (size - 1). A cell's coordinates are floor(p / size) in 16 bits
// each (a world of 524 km at 8 m: the world is not that large; further out cells alias).
//
// THE BOOK. The lights are kept with a fade: a light that is new fades in over `fade_seconds` (0.5), one that goes (the time of day switched it off, its area was unloaded, a glass a
// bulb now stands for) fades out the same way and is let go when it is 0. The grid is rebuilt only when the SET of lights changed: a light added, one let go, one moved by more than
// 1 cm or one whose range grew past the range it was entered with (the grid's range is 1.25 times the light's when it is built: the time of day moves the strength and the range slowly).
// The live gain and the fade change colours only: they rewrite the lights' region and never the grid.
#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rt_emissive.h"
#include "rt_emitters_policy.h"

namespace mkwvk::rt_grid {
namespace rt_look = ::mkwvk::rt::look;

constexpr float kCell = 8.0f;                 // (metres: RX_VK_RT_GRID_CELL)
constexpr uint32_t kPerCell = 24;             // (lights a cell holds at most: RX_VK_RT_GRID_PER_CELL)
constexpr uint32_t kCapacity = 1024;          // (lights the grid holds: RX_VK_RT_GRID_LIGHTS)
constexpr float kFadeSeconds = 0.5f;          // (RX_VK_RT_LIGHT_FADE)
constexpr float kRangeHeadroom = 1.25f;       // (the grid's range of a light is this times its range when it was entered)
constexpr float kMoved = 0.01f;               // (metres: a light that moves more than this is entered again)
constexpr float kTouchSlack = 0.001f;         // (metres: the touch test's margin, against the float rounding at a cell's wall)
constexpr uint32_t kHeadWords = 8, kLightWords = 20, kBucketWords = 4;
constexpr uint32_t kTableMax = 1u << 16;      // (buckets)
constexpr uint32_t kIndexMax = 1u << 19;      // (indices)
constexpr uint32_t kPaneLightWords = rt_emitters::kPatchesMax * rt_emitters::kPatchWords;   // (a light's patches in the pane region)
static_assert(kLightWords * 4 == sizeof(rt_lights::GpuLight), "the grid's light records are rt_lights::GpuLight's");

struct Params {
    float cell = kCell;
    uint32_t per_cell = kPerCell, capacity = kCapacity;
    float fade_seconds = kFadeSeconds;
};

/// The hash of a cell (the shader's rt_grid_hash: the same wrapping 32-bit arithmetic)
inline uint32_t hash_cell(int32_t x, int32_t y, int32_t z) {
    uint32_t h = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^ static_cast<uint32_t>(z) * 83492791u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    return h;
}
/// The cell of a point (the shader's: floor(p * inv_cell))
inline int32_t cell_coord(float v, float inv_cell) { return static_cast<int32_t>(std::floor(v * inv_cell)); }
inline uint32_t key_low(int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xffffu) | (static_cast<uint32_t>(y) & 0xffffu) << 16; }
inline uint32_t key_high(int32_t z) { return (static_cast<uint32_t>(z) & 0xffffu) | 0x10000u; }

/// What the grid is built from: a light's place, the range it is entered with, and what ranks it in a cell (its peak colour times its weight, and the weight: the sphere's radius
/// squared or a pane's area, rt_emitters_policy.h importance)
struct Input {
    float place[3]{}, range = 0, peak = 0, weight = 0, window_range = 0;   // (window_range: the light's own range, which the irradiance's window uses)
    uint64_t key = 0;
};

/// The switches (RX_VK_RT_GRID_CELL metres, RX_VK_RT_GRID_PER_CELL, RX_VK_RT_GRID_LIGHTS, RX_VK_RT_LIGHT_FADE seconds): a bad or missing one is the default
inline Params params_from(const char* cell, const char* per_cell, const char* capacity, const char* fade) {
    Params p;
    p.cell = rt_emitters::positive(cell, p.cell, 0.5f, 1000.0f);
    p.per_cell = static_cast<uint32_t>(rt_emitters::positive(per_cell, static_cast<float>(p.per_cell), 1.0f, 256.0f));
    p.capacity = static_cast<uint32_t>(rt_emitters::positive(capacity, static_cast<float>(p.capacity), 16.0f, static_cast<float>(rt_emitters::kCap)));
    p.fade_seconds = rt_emitters::positive(fade, p.fade_seconds, 0.0f, 60.0f);
    return p;
}
/// The buffer's size in bytes: the header, the lights' region, and the largest table and index list
inline uint64_t buffer_bytes(const Params& p) {
    return (static_cast<uint64_t>(kHeadWords) + static_cast<uint64_t>(p.capacity) * kLightWords + static_cast<uint64_t>(kTableMax) * kBucketWords + kIndexMax + static_cast<uint64_t>(p.capacity) * kPaneLightWords) * 4 +
           rt_emissive::region_bytes(p.capacity);   // (the emissive region after the pane region: rt_emissive.h)
}
/// The pane region's first word: after the lights, the largest table and the largest index list (so that it stays where it is whatever the grid's size)
inline uint32_t pane_region_word(const Params& p) { return kHeadWords + p.capacity * kLightWords + kTableMax * kBucketWords + kIndexMax; }
/// The emissive region's first word: after the pane region (the shader finds it as the header's word 7 + the capacity * kPaneLightWords, the capacity being (word 4 - 8) / 20)
inline uint32_t emissive_region_word(const Params& p) { return pane_region_word(p) + p.capacity * kPaneLightWords; }

struct Stats {
    uint32_t lights = 0, cells = 0, most = 0, overflowed = 0, dropped = 0, table = 0, indices = 0, probes = 0;
    uint64_t bytes = 0;
    double ms = 0;
};

/// A built grid: the header's words and the table and the index list
struct Built {
    uint32_t head[kHeadWords]{};
    std::vector<uint32_t> table, indices;
    Stats stats;
};

/// The irradiance of an input at a point, as the cell's choice weighs it: peak * w / (d^2 + w) times the window (1 - (d / range)^4)^2 (0 beyond the range)
inline float irradiance(const Input& in, const float p[3]) {
    const float dx = in.place[0] - p[0], dy = in.place[1] - p[1], dz = in.place[2] - p[2];
    const float d2 = dx * dx + dy * dy + dz * dz, w = std::max(in.weight, 1e-6f);
    const float x = in.window_range > 0.0f ? std::sqrt(d2) / in.window_range : 2.0f, x2 = x * x;
    const float win = std::min(std::max(1.0f - x2 * x2, 0.0f), 1.0f);
    const float v = in.peak * w / (d2 + w) * win * win;
    return std::isfinite(v) ? v : 0.0f;
}

/// Whether the sphere of centre c and radius r touches the cell (cx, cy, cz) of size `cell` (the box's nearest point to c within r, kTouchSlack more)
inline bool touches(const float c[3], float r, int32_t cx, int32_t cy, int32_t cz, float cell) {
    const int32_t id[3] = {cx, cy, cz};
    float d2 = 0;
    for (int k = 0; k < 3; k++) {
        const float lo = static_cast<float>(id[k]) * cell, hi = lo + cell;
        const float g = c[k] < lo ? lo - c[k] : c[k] > hi ? c[k] - hi : 0.0f;
        d2 += g * g;
    }
    const float rr = r + kTouchSlack;
    return d2 <= rr * rr;
}

/// The grid of the lights `in` (their order is their numbers). Cells of more than `p.per_cell` lights keep the ones with the most irradiance at the cell's centre
inline Built build(const std::vector<Input>& in, const Params& p) {
    const auto t0 = std::chrono::steady_clock::now();
    Built out;
    const float inv = 1.0f / p.cell;
    // (every cell a sphere touches: the pairs (cell, light), sorted by cell)
    struct Pair {
        int32_t c[3];
        uint32_t light;
    };
    std::vector<Pair> pairs;
    for (uint32_t i = 0; i < in.size(); i++) {
        const Input& l = in[i];
        if (!(l.range > 0.0f) || !std::isfinite(l.range)) continue;
        int32_t lo[3], hi[3];
        for (int k = 0; k < 3; k++) lo[k] = cell_coord(l.place[k] - l.range - kTouchSlack, inv), hi[k] = cell_coord(l.place[k] + l.range + kTouchSlack, inv);
        for (int32_t z = lo[2]; z <= hi[2]; z++)
            for (int32_t y = lo[1]; y <= hi[1]; y++)
                for (int32_t x = lo[0]; x <= hi[0]; x++)
                    if (touches(l.place, l.range, x, y, z, p.cell)) pairs.push_back({{x, y, z}, i});
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) {
        for (int k = 2; k >= 0; k--)
            if (a.c[k] != b.c[k]) return a.c[k] < b.c[k];
        return a.light < b.light;
    });
    struct Cell {
        int32_t c[3];
        uint32_t first, count;
    };
    std::vector<Cell> cells;
    for (size_t at = 0; at < pairs.size();) {
        size_t end = at;
        while (end < pairs.size() && pairs[end].c[0] == pairs[at].c[0] && pairs[end].c[1] == pairs[at].c[1] && pairs[end].c[2] == pairs[at].c[2]) end++;
        const uint32_t n = static_cast<uint32_t>(end - at);
        Cell cell{{pairs[at].c[0], pairs[at].c[1], pairs[at].c[2]}, static_cast<uint32_t>(out.indices.size()), std::min(n, p.per_cell)};
        const size_t room = std::max<size_t>(cell.count, rt_emissive::kCellMax);   // (a cell's segment is at least a cell list's long: the emissive cell lists (rt_emissive.h) sit in the same places of a copy of the index list)
        if (out.indices.size() + room > kIndexMax) {
            out.stats.dropped += n;
            at = end;
            continue;
        }
        if (n > p.per_cell) {
            // (the choice of the cell: the most irradiance at its centre, ties by the light's key, so that it does not depend on the order the lights came in)
            const float centre[3] = {(static_cast<float>(cell.c[0]) + 0.5f) * p.cell, (static_cast<float>(cell.c[1]) + 0.5f) * p.cell, (static_cast<float>(cell.c[2]) + 0.5f) * p.cell};
            std::vector<std::pair<float, uint32_t>> ranked;
            for (size_t k = at; k < end; k++) ranked.emplace_back(irradiance(in[pairs[k].light], centre), pairs[k].light);
            std::sort(ranked.begin(), ranked.end(), [&](const std::pair<float, uint32_t>& a, const std::pair<float, uint32_t>& b) {
                if (a.first != b.first) return a.first > b.first;
                return in[a.second].key < in[b.second].key;
            });
            for (uint32_t k = 0; k < cell.count; k++) out.indices.push_back(ranked[k].second);
            out.stats.overflowed++, out.stats.dropped += n - cell.count;
        } else {
            // (the strongest first: the shader walks them all, but the log reads the first)
            std::vector<std::pair<float, uint32_t>> ranked;
            const float centre[3] = {(static_cast<float>(cell.c[0]) + 0.5f) * p.cell, (static_cast<float>(cell.c[1]) + 0.5f) * p.cell, (static_cast<float>(cell.c[2]) + 0.5f) * p.cell};
            for (size_t k = at; k < end; k++) ranked.emplace_back(irradiance(in[pairs[k].light], centre), pairs[k].light);
            std::sort(ranked.begin(), ranked.end(), [&](const std::pair<float, uint32_t>& a, const std::pair<float, uint32_t>& b) {
                if (a.first != b.first) return a.first > b.first;
                return in[a.second].key < in[b.second].key;
            });
            for (const auto& r : ranked) out.indices.push_back(r.second);
        }
        out.indices.resize(cell.first + room, 0u);   // (the padding: the shader walks `count` indices and no more)
        out.stats.most = std::max(out.stats.most, cell.count);
        cells.push_back(cell);
        at = end;
    }
    // (the table: a power of 2 of at least twice the cells, linear probing)
    uint32_t size = 256;
    while (size < cells.size() * 2 && size < kTableMax) size <<= 1;
    if (cells.size() > size) {   // (more cells than a table of kTableMax holds at all: the last ones are dropped)
        for (size_t k = size; k < cells.size(); k++) out.stats.dropped += cells[k].count;
        cells.resize(size);
    }
    out.table.assign(static_cast<size_t>(size) * kBucketWords, 0u);
    uint32_t longest = 1;
    for (const Cell& c : cells) {
        uint32_t at = hash_cell(c.c[0], c.c[1], c.c[2]) & (size - 1), probes = 1;
        while (out.table[static_cast<size_t>(at) * kBucketWords + 1] != 0u) at = (at + 1) & (size - 1), probes++;
        uint32_t* b = &out.table[static_cast<size_t>(at) * kBucketWords];
        b[0] = key_low(c.c[0], c.c[1]), b[1] = key_high(c.c[2]), b[2] = c.first, b[3] = c.count;
        longest = std::max(longest, probes);
    }
    out.head[0] = size, out.head[1] = static_cast<uint32_t>(in.size()), out.head[2] = static_cast<uint32_t>(out.indices.size());
    std::memcpy(&out.head[3], &p.cell, 4);
    out.head[4] = kHeadWords + p.capacity * kLightWords, out.head[5] = out.head[4] + size * kBucketWords, out.head[6] = longest, out.head[7] = pane_region_word(p);
    out.stats.lights = static_cast<uint32_t>(in.size()), out.stats.cells = static_cast<uint32_t>(cells.size()), out.stats.table = size, out.stats.indices = static_cast<uint32_t>(out.indices.size());
    out.stats.probes = longest;
    out.stats.bytes = (static_cast<uint64_t>(kHeadWords) + static_cast<uint64_t>(p.capacity) * kLightWords + out.table.size() + out.indices.size()) * 4;
    out.stats.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

/// The lights of the cell holding the point (the shader's rt_grid_cell: the same arithmetic): a pointer to the first index and the count; count 0 when the cell has none
inline uint32_t find(const Built& g, const float p[3], const uint32_t** first) {
    *first = nullptr;
    const uint32_t size = g.head[0];
    if (!size) return 0;
    float cell;
    std::memcpy(&cell, &g.head[3], 4);
    const float inv = 1.0f / cell;
    const int32_t x = cell_coord(p[0], inv), y = cell_coord(p[1], inv), z = cell_coord(p[2], inv);
    const uint32_t lo = key_low(x, y), hi = key_high(z);
    uint32_t at = hash_cell(x, y, z) & (size - 1);
    for (uint32_t probe = 0; probe < g.head[6]; probe++, at = (at + 1) & (size - 1)) {
        const uint32_t* b = &g.table[static_cast<size_t>(at) * kBucketWords];
        if (b[1] == 0u) return 0;
        if (b[0] == lo && b[1] == hi) return *first = &g.indices[b[2]], b[3];
    }
    return 0;
}

// ---- the book: lights with their fades, and when the grid is rebuilt ----------------------------------------------------------------

/// A light's input to the grid, from the light as the policy has it: its range is the one it was entered with (the grid's)
inline Input input_of(const rt_emitters::Emitter& e, float entered_range) {
    Input in;
    for (int i = 0; i < 3; i++) in.place[i] = e.place[i];
    in.range = entered_range, in.window_range = e.range, in.peak = rt_emitters::peak(e), in.weight = rt_emitters::weight(e), in.key = e.key;
    return in;
}

struct Entry {
    rt_emitters::Emitter e;
    float fade = 0;                 // (0 to 1)
    bool leaving = false;           // (it is no longer made: it fades out and is let go)
    float entered_range = 0;        // (the range it has in the grid; 0: not entered yet)
    float entered_place[3]{};
    float ball_place[3]{}, ball_size = 0, gain = 1.0f;   // (gain: a flame proxy's radiance over its colour)
                // (where and how big the ball or a flame's proxy was made: a flame that moves has it made again)
    std::shared_ptr<const std::vector<float>> ball;   // (a bulb's ball for the emissive list: its 80 triangles at its place and drawn radius, made once)
    float emitted[3]{};                               // (the colour its emissive record has: the record is patched when the light's colour moves by a twentieth: the hour moves a bulb's)
};

struct BookStats {
    uint32_t rebuilds = 0;          // (since the last take)
    double rebuild_ms = 0, last_ms = 0;
    uint32_t fading = 0;
};

class Book {
public:
    explicit Book(const Params& p = {}) : p_(p) {}
    const Params& params() const { return p_; }
    /// The lights now made (one a light, any order), the live gain, and the seconds since the last call: fades move, the set is compared with the grid's, the grid is rebuilt when it
    /// changed, the lights' words are made again when a colour changed. A light beyond the capacity (the first ones by key stay) is not entered
    void update(const std::vector<rt_emitters::Emitter>& now, float gain, double dt) {
        rt_look::EmitterValues v;
        v.lantern = gain;
        update(now, v, dt);
    }
    /// The same with the look settings (rt_look.h): the window light and the light reach move the lights' RANGES (the grid is rebuilt when they change, so that the cells follow),
    /// the lantern light, the window light and the warmth their colours
    /// `relative_cutoff` (`relcut=` of the control file times the scene's light, rt_emitters::relative_cutoff; 0: the fixed numbers): a light whose colour as the passes get it has a peak under it is not
    /// entered (it fades out), and the others' ranges are where they give that much
    void update(const std::vector<rt_emitters::Emitter>& lights, const rt_look::EmitterValues& look, double dt, const rt_emitters::Tuning& tuning = {}, float relative_cutoff = 0.0f) {
        std::vector<rt_emitters::Emitter> now;
        now.reserve(lights.size());
        for (const rt_emitters::Emitter& light : lights) {
            if (relative_cutoff > 0.0f && !light.sprite) {
                rt_emitters::Emitter lit = light;
                rt_emitters::apply_gain(lit, light.kind == rt_emitters::kWindow ? look.lantern * look.window : look.lantern);
                if (!rt_emitters::on_relative(lit, relative_cutoff)) continue;
            }
            now.push_back(light);
            rt_emitters::apply_range(now.back(), look, tuning, relative_cutoff);
            if (path_reach_) now.back().range = std::max(now.back().range, emissive_reach(now.back(), tuning.range_max, list_cut(), is_window(now.back()) ? window_power_ : 0.0f));   // (the path mode: a light is listed where its record's power reaches, not only where its stand-in does)
        }
        std::unordered_map<uint64_t, size_t> at;
        for (size_t i = 0; i < entries_.size(); i++) at[entries_[i].e.key] = i;
        for (Entry& e : entries_) e.leaving = true;
        bool dirty = false;
        for (const rt_emitters::Emitter& e : now) {
            const auto it = at.find(e.key);
            if (it != at.end()) {
                Entry& have = entries_[it->second];
                if (e.sprite && have.e.sprite) {   // (a flame's quad that moved every frame: the triangles are written again, no light's number, range or cell changes)
                    if (have.e.slot != e.slot || have.e.slot_has_record != e.slot_has_record) emissive_dirty_ = true;
                    else if (have.e.tris != e.tris) sprite_dirty_ = true;
                } else if (have.e.slot != e.slot || have.e.slot_has_record != e.slot_has_record || have.e.withheld != e.withheld || have.e.tris != e.tris ||
                    have.e.glass_tris != e.glass_tris || have.e.glass_slot != e.glass_slot || have.e.glass_has_record != e.glass_has_record || have.e.slot_estimate != e.slot_estimate || (e.flame && have.e.slot != e.slot) ||
                    have.e.glass_estimate != e.glass_estimate || have.e.glass_sky != e.glass_sky || have.e.sun_passes != e.sun_passes) emissive_dirty_ = true;   // (the emissive list is made again)
                float base[3];
                base_of(e, base);
                for (int c = 0; c < 3; c++)
                    if (std::fabs(base[c] - have.emitted[c]) > 0.05f * std::max(have.emitted[c], 1e-3f)) colour_dirty_ = true;   // (the records' values are patched)
                have.e = e, have.leaving = false;
            } else {
                Entry n;
                n.e = e;
                entries_.push_back(n);
                emissive_dirty_ = true;
                at[e.key] = entries_.size() - 1;
                dirty = true;
            }
        }
        const float step = p_.fade_seconds > 0.0f ? static_cast<float>(dt) / p_.fade_seconds : 1.0f;
        stats_.fading = 0;
        for (Entry& e : entries_) {
            e.fade = std::min(std::max(e.fade + (e.leaving ? -step : step), 0.0f), 1.0f);
            if (e.fade > 0.0f && e.fade < 1.0f) stats_.fading++;
        }
        const size_t before = entries_.size();
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [](const Entry& e) { return e.leaving && e.fade <= 0.0f; }), entries_.end());
        dirty = dirty || entries_.size() != before;
        if (entries_.size() > p_.capacity) {   // (the capacity: the strongest stay; the others are not entered, and the log says so)
            // (ours: the strongest stay, by the luminance they radiate times their area, the key breaking a tie: the first by key followed nothing, and a light entering the list moved the cut)
            const auto strength = [](const Entry& x) {
                float base[3];
                base_of(x.e, base);
                const float area = x.e.area > 0.0f ? x.e.area : 4.0f * 3.14159265f * x.e.drawn_radius * x.e.drawn_radius;
                return (0.2126f * base[0] + 0.7152f * base[1] + 0.0722f * base[2]) * area;
            };
            std::sort(entries_.begin(), entries_.end(), [&](const Entry& a, const Entry& b) {
                const float sa = strength(a), sb = strength(b);
                return sa != sb ? sa > sb : a.e.key < b.e.key;
            });
            over_capacity_ += static_cast<uint32_t>(entries_.size() - p_.capacity);
            entries_.resize(p_.capacity);
            dirty = true;
        }
        if (!rt_look::same_ranges(look, look_)) dirty = true, look_ = look;   // (a window light or reach moved: the cells are made again for the new ranges)
        for (const Entry& e : entries_) {
            if (e.entered_range <= 0.0f || e.e.range > e.entered_range) dirty = true;
            const float dx = e.e.place[0] - e.entered_place[0], dy = e.e.place[1] - e.entered_place[1], dz = e.e.place[2] - e.entered_place[2];
            if (dx * dx + dy * dy + dz * dz > kMoved * kMoved) dirty = true;
        }
        if (dirty || !built_) rebuild();
        words(look);
        if (dirty || emissive_dirty_ || emissive_version_ == 0) make_emissive(false);
        else if (sprite_dirty_) make_emissive(true);   // (only quads moved: the triangles and the alias tables are made again, the cell lists are kept)
        else if (colour_dirty_) patch_emissive_colours();
    }
    /// The lights' words (capacity * 20 reserved, the first count * 20 used), and a number that changes when they do
    const std::vector<uint32_t>& lights() const { return lights_; }
    uint64_t lights_version() const { return lights_version_; }
    /// The triangles the emissive list holds for the light of this key (0: it has none there), or ~0u when the grid holds no light of that key (over its capacity, or not entered yet)
    uint32_t emissive_triangles_of(uint64_t key) const {
        for (size_t i = 0; i < entries_.size(); i++) {
            if (entries_[i].e.key != key) continue;
            const size_t rec = static_cast<size_t>(rt_emissive::kHeadWords + rt_emissive::kSlotWords) + i * rt_emissive::kLightWords;
            return rec + 1 < emissive_.words.size() ? emissive_.words[rec + 1] : 0u;
        }
        return ~0u;
    }
    /// The emissive triangles of the lights (rt_emissive.h), in the grid's light numbers, and a number that changes when the list does (the set of lights, a slot or a withheld draw: not a colour)
    const rt_emissive::Built& emissive() const { return emissive_; }
    uint64_t emissive_version() const { return emissive_version_; }
    /// The panes' words (kPaneLightWords a light, the first count lights' used), and a number that changes when they do (the set of lights or a light's panes: not the colours)
    const std::vector<uint32_t>& panes() const { return panes_; }
    uint64_t panes_version() const { return panes_version_; }
    /// The grid: the header, the table and the index list, and a number that changes when it is rebuilt
    const Built& grid() const { return grid_; }
    uint64_t grid_version() const { return grid_version_; }
    uint32_t count() const { return static_cast<uint32_t>(entries_.size()); }
    const std::vector<Entry>& entries() const { return entries_; }
    uint32_t over_capacity() const { return over_capacity_; }
    /// The rebuilds since the last call and their time
    BookStats take_stats() {
        BookStats s = stats_;
        stats_.rebuilds = 0, stats_.rebuild_ms = 0;
        return s;
    }

    /// The path-traced mode is on: a light's grid range is at least the distance at which its record's power gives the list's cut (rt_emissive::kListCut), at most `range_max`: the stand-in's range (0.3 to
    /// 0.8 m for most glass and bulbs: its irradiance falls under the cutoff at a few radii) is not where a lantern or a window matters to a surface. Off for the lantern light mode, which reads the
    /// same grid for its stand-ins
    void set_path_reach(bool on) { path_reach_ = on; }
    /// The flames' own strength beside the glow strength (`flamegain=`; 0 the shader's 1): the region's header word 11
    void set_flame_gain(float gain) {
        if (gain == flame_gain_) return;
        flame_gain_ = gain, emissive_dirty_ = true;
    }
    /// The share of what arrives on a window's other face that the pane lets through (`windowshare=`; 0 the shader's 0.5): the region's header word 10
    void set_window_share(float share) {
        if (share == window_share_) return;
        window_share_ = share, emissive_dirty_ = true;
    }
    /// The picture's level and what a window passes: the cell lists' cut follows the game's mean luminance (a hall at a tenth of the day's level lists what weighs a tenth as much), and a window pane is weighed by the sun and
    /// the sky it passes (`window_power`, luminance) as well as by its record: the record is the room's glow, a thousandth of the daylight. A change of a quarter or more remakes the lists
    void set_picture(float level, float window_power) {
        level = level > 0.0f ? level : 0.2f;
        const auto moved = [](float a, float b) { return a <= 0.0f ? b > 0.0f : std::fabs(a - b) > 0.25f * a; };
        if (!moved(picture_level_, level) && !moved(window_power_, window_power)) return;
        picture_level_ = level, window_power_ = window_power > 0.0f ? window_power : 0.0f, emissive_dirty_ = true;
    }
    /// The cut of the cell lists: the list's cut scaled by the picture's level against 0.2 (a middling grey), held to a tenth and five times
    float list_cut() const { return rt_emissive::kListCut * std::min(std::max(picture_level_ / 0.2f, 0.1f), 5.0f); }
    static bool is_window(const rt_emitters::Emitter& e) { return e.glass || (e.kind == rt_emitters::kWindow && e.flat); }
    /// The distance (metres) at which a light of this entry weighs the list's cut: sqrt(power * area / cut - area), power the luminance of the value the list radiates, area its triangles' or its ball's
    static float emissive_reach(const rt_emitters::Emitter& e, float range_max, float cut = rt_emissive::kListCut, float window_power = 0.0f) {
        float base[3];
        base_of(e, base);
        const float power = std::max(0.2126f * base[0] + 0.7152f * base[1] + 0.0722f * base[2], window_power);
        const float area = e.area > 0.0f ? e.area : 4.0f * 3.14159265f * e.drawn_radius * e.drawn_radius;
        if (!(power > 0.0f) || !(area > 0.0f)) return 0.0f;
        return std::min(std::sqrt(std::max(power * area / cut - area, 0.0f)), range_max);
    }
private:
    void rebuild() {
        std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.e.key < b.e.key; });
        std::vector<Input> in;
        in.reserve(entries_.size());
        for (Entry& e : entries_) {
            e.entered_range = e.e.range * kRangeHeadroom;
            for (int i = 0; i < 3; i++) e.entered_place[i] = e.e.place[i];
            in.push_back(input_of(e.e, e.entered_range));
            in.back().window_range = e.e.range;
        }
        grid_ = build(in, p_);
        built_ = true;
        grid_version_++;
        stats_.rebuilds++, stats_.rebuild_ms += grid_.stats.ms, stats_.last_ms = grid_.stats.ms;
        lights_.clear();   // (the numbers changed: the words are made again)
    }
    /// The emission value of an entry as the list writes it, before the proxy's gain: one value a surface. A surface radiates what its record says (the host's copy of it: `record`, a window's, a glass's or
    /// a pane's estimate, the folded colour times the pane share; a lantern's glass with its bulb inside: the bulb's power spread over it); a bulb its drawn colour whole (`radiance`, not capped: the stand-in
    /// light's cap of 100 with its grown radius is the stand-in's)
    static void base_of(const rt_emitters::Emitter& e, float out[3]) {
        const auto sum = [](const float* v) { return v[0] + v[1] + v[2]; };
        const float* from = e.colour;
        if (e.kind == rt_emitters::kBulb) from = e.glass_tris ? e.glass_record : sum(e.radiance) > 0.0f ? e.radiance : e.colour;
        else if (sum(e.record) > 0.0f) from = e.record;
        for (int c = 0; c < 3; c++) out[c] = from[c];
    }
    /// The emissive list: for each light in the grid's numbers its triangles (a pane's or glass's real ones, a bulb's ball), the slot it radiates by, or the value of a bulb or a flame. **A surface with no
    /// record is not in the list** (it has no triangle here: nothing to aim at): the list has no value of its own to fall back to. A draw withheld from the emission records (cloth) has none either. The
    /// values are the game's (gain 1: the lantern light row scales our stand-in lights, not a surface's emission)
    void make_emissive(bool reuse_cells) {
        emissive_dirty_ = false, sprite_dirty_ = false;
        std::vector<rt_emissive::Source> sources(entries_.size());
        for (size_t i = 0; i < entries_.size(); i++) {
            Entry& en = entries_[i];
            const rt_emitters::Emitter& e = en.e;
            rt_emissive::Source& s = sources[i];
            s.kind = e.kind;
            en.gain = 1.0f;
            base_of(e, s.emission);
            if (e.withheld) continue;   // (no triangles: nothing to aim at)
            if (e.sprite) {   // (a flip-book flame's quad: both sides radiate, no cosine at the emitter; its record is evaluated on the GPU this frame; an empty lane has no triangle)
                if (e.slot == rt_emissive::kNoSlot || !e.slot_has_record || !e.tris) continue;
                s.tris = e.tris.get(), s.flags = rt_emissive::kHasSlot | rt_emissive::kTwoSided, s.slot = e.slot;
                continue;
            }
            if (e.kind == rt_emitters::kBulb && e.glass_tris) {
                // (a lantern's bulb with its glass merged into it: the bulb is inside the glass, which is in the top level and blocks a ray to the ball, so the lantern is ONE emitter, the glass's triangles, and
                // the value is the glass's record, with the bulb's power in it (emitters pane_draw). No record on the glass: the lantern is not in the list)
                if (e.glass_slot == rt_emissive::kNoSlot || !e.glass_has_record) continue;
                s.kind = rt_emitters::kGlass, s.tris = e.glass_tris.get(), s.flags = rt_emissive::kClosed | rt_emissive::kHasSlot, s.slot = e.glass_slot;
                if (e.glass_estimate) s.flags |= rt_emissive::kEstimate;
                continue;
            }
            if (e.kind == rt_emitters::kBulb) {
                const float dx = e.place[0] - en.ball_place[0], dy = e.place[1] - en.ball_place[1], dz = e.place[2] - en.ball_place[2];
                const bool stale = e.flame && (dx * dx + dy * dy + dz * dz > kMoved * kMoved || en.ball_size != e.drawn_radius);   // (a flame that moves: its proxy follows)
                if ((!en.ball || stale) && e.drawn_radius > 0.0f) {
                    auto ball = std::make_shared<std::vector<float>>();
                    if (e.flame) rt_emissive::ellipsoid(e.place, e.width, e.height, *ball);
                    else rt_emissive::icosphere(e.place, e.drawn_radius, *ball);
                    en.ball = std::move(ball), en.ball_size = e.drawn_radius;
                    std::memcpy(en.ball_place, e.place, sizeof en.ball_place);
                }
                s.tris = en.ball.get(), s.flags = rt_emissive::kBulb | rt_emissive::kClosed;
                if (e.flame && en.ball) {
                    // (a flame: the radiance that keeps the sprite's intensity from any side, 8 R^2 over the proxy's area; an estimate: the texture's coverage is a constant)
                    const float area = rt_emissive::triangles_area(*en.ball);
                    en.gain = area > 0.0f ? 8.0f * e.drawn_radius * e.drawn_radius / area : 1.0f;
                    for (int c = 0; c < 3; c++) s.emission[c] *= en.gain;
                    s.flags |= rt_emissive::kEstimate;
                    // (a flame whose sprite's texture has a job: the record is the texture's mean colour times the program's tint and the proxy's gain; the reader takes it, so the flame has its hue)
                    if (e.slot != rt_emissive::kNoSlot && e.slot_has_record) s.slot = e.slot, s.flags |= rt_emissive::kHasSlot;
                }
                continue;
            }
            if (e.slot == rt_emissive::kNoSlot || !e.slot_has_record) continue;   // (a surface with no record is not in the list)
            s.tris = e.tris.get();
            s.flags = (e.glass ? rt_emissive::kBothFaces : e.flat ? rt_emissive::kOneSided : rt_emissive::kClosed) | rt_emissive::kHasSlot, s.slot = e.slot;
            if (e.glass && e.glass_sky) s.flags |= rt_emissive::kHasSky;
            if (e.sun_passes) s.flags |= rt_emissive::kSunPasses;
            if (e.slot_estimate) s.flags |= rt_emissive::kEstimate;
            if (is_window(e)) s.power = window_power_;
        }
        for (Entry& en : entries_) base_of(en.e, en.emitted);
        colour_dirty_ = false;
        rt_emissive::Built built = rt_emissive::build(sources);
        if (window_share_ > 0.0f && built.words.size() > 10) std::memcpy(&built.words[10], &window_share_, sizeof(float));
        if (flame_gain_ > 0.0f && built.words.size() > 11) std::memcpy(&built.words[11], &flame_gain_, sizeof(float));
        if (reuse_cells && !cell_list_.empty() && built.words.size() >= 10) {
            built.words[8] = static_cast<uint32_t>(built.words.size()), built.words[9] = static_cast<uint32_t>(cell_list_.size());
            built.words.insert(built.words.end(), cell_list_.begin(), cell_list_.end());
            built.cells = cell_stats_.cells, built.cells_capped = cell_stats_.cells_capped, built.cells_cut = cell_stats_.cells_cut, built.cells_mean = cell_stats_.cells_mean;
            std::memcpy(built.cells_hist, cell_stats_.cells_hist, sizeof built.cells_hist);
        } else {
            append_emissive_cells(built);
            cell_list_.assign(built.words.begin() + static_cast<std::ptrdiff_t>(built.words[8]), built.words.end());
            cell_stats_.cells = built.cells, cell_stats_.cells_capped = built.cells_capped, cell_stats_.cells_cut = built.cells_cut, cell_stats_.cells_mean = built.cells_mean;
            std::memcpy(cell_stats_.cells_hist, built.cells_hist, sizeof built.cells_hist);
        }
        if (built.words != emissive_.words) emissive_version_++;
        emissive_ = std::move(built);
        if (emissive_version_ == 0) emissive_version_ = 1;
    }
    /// The cell lists for the path mode (rt_emissive.h): for each cell of the grid the lights that are on, have triangles and face it, by what they weigh there, at most kCellMax: from the grid's table
    /// (the cell's coordinates are in its bucket) and index list
    void append_emissive_cells(rt_emissive::Built& built) {
        std::vector<rt_emissive::CellBox> cells;
        float cell = 8.0f;
        std::memcpy(&cell, &grid_.head[3], 4);
        for (size_t b = 0; b + kBucketWords <= grid_.table.size(); b += kBucketWords) {
            const uint32_t* w = &grid_.table[b];
            if (w[1] == 0u) continue;
            const int32_t c[3] = {static_cast<int16_t>(w[0] & 0xffffu), static_cast<int16_t>(w[0] >> 16), static_cast<int16_t>(w[1] & 0xffffu)};
            rt_emissive::CellBox box;
            for (int k = 0; k < 3; k++) box.lo[k] = static_cast<float>(c[k]) * cell, box.hi[k] = box.lo[k] + cell;
            box.first = w[2], box.count = w[3];
            cells.push_back(box);
        }
        rt_emissive::append_cells(built, cells, grid_.indices, list_cut());
    }
    /// A light's colour moved (the hour moves a bulb's, a guess's): the records' emission words are written again, the triangles are not made again
    void patch_emissive_colours() {
        colour_dirty_ = false;
        const size_t rec = rt_emissive::kHeadWords + rt_emissive::kSlotWords;
        for (size_t i = 0; i < entries_.size() && rec + (i + 1) * rt_emissive::kLightWords <= emissive_.words.size(); i++) {
            float base[3];
            base_of(entries_[i].e, base);
            for (int c = 0; c < 3; c++) {
                rt_emissive::put_float(emissive_.words, rec + i * rt_emissive::kLightWords + 4 + static_cast<size_t>(c), base[c] * entries_[i].gain);
                entries_[i].emitted[c] = base[c];
            }
        }
        emissive_version_++;
    }
    /// The records: GpuLight's words, the colour times the gain and the fade; the region has the capacity's size
    void words(const rt_look::EmitterValues& look) {
        std::vector<uint32_t> w(static_cast<size_t>(p_.capacity) * kLightWords, 0u);
        std::vector<uint32_t> pw(entries_.size() * kPaneLightWords, 0u);
        for (size_t i = 0; i < entries_.size(); i++) {
            if (path_reach_) continue;   // (the path-traced mode: NO stand-in light exists: the entry's words stay zero, and every light the mode uses is an entry of the emissive list, with its own triangles and a record that is what the surface puts out; the lights' words are for the modes without bit 64: the lantern lights' pass, the lamp shadows)
            rt_emitters::Emitter e = entries_[i].e;
            rt_emitters::apply_colour(e, look, entries_[i].fade);
            rt_lights::GpuLight g = rt_emitters::gpu_light(e);
            if (g.type == rt_lights::kTypeArea && e.n_patches > 0) {   // (a flat pane's patches: the record's cone words, as bits, say where they are and how many)
                const uint32_t first = static_cast<uint32_t>(i) * rt_emitters::kPatchesMax, count = e.n_patches;
                std::memcpy(&g.cone[0], &first, 4), std::memcpy(&g.cone[1], &count, 4);
                for (uint32_t k = 0; k < count; k++) {
                    const rt_emitters::Patch& pt = e.patches[k];
                    float* o = reinterpret_cast<float*>(&pw[i * kPaneLightWords + k * rt_emitters::kPatchWords]);
                    for (int c = 0; c < 3; c++) o[c] = pt.c[c], o[4 + c] = pt.u[c], o[8 + c] = pt.v[c];
                    o[3] = pt.area;
                }
            }
            std::memcpy(&w[i * kLightWords], &g, sizeof g);
        }
        if (w != lights_) lights_ = std::move(w), lights_version_++;
        if (pw != panes_) panes_ = std::move(pw), panes_version_++;
    }
    Params p_;
    rt_look::EmitterValues look_;
    std::vector<Entry> entries_;
    Built grid_;
    bool built_ = false;
    rt_emissive::Built emissive_;
    uint64_t emissive_version_ = 0;
    float window_share_ = 0.0f, flame_gain_ = 0.0f, picture_level_ = 0.2f, window_power_ = 0.0f;
    bool emissive_dirty_ = true, colour_dirty_ = false, path_reach_ = false, sprite_dirty_ = false;
    std::vector<uint32_t> cell_list_;   // (the cell lists of the last full make: kept while only flame quads move)
    rt_emissive::Built cell_stats_;
    std::vector<uint32_t> lights_, panes_;
    uint64_t grid_version_ = 0, lights_version_ = 0, panes_version_ = 0;
    uint32_t over_capacity_ = 0;
    BookStats stats_;
};

}  // namespace mkwvk::rt_grid
