// The game's list of local lights (lamps, torches, the fairy) as the ray tracing passes read it: the rules that decode it, and the
// arithmetic that lights a point with one lamp, with no Vulkan in them, so that tests/test_rt_lights.py builds and runs them without the
// game (tests/test_rt_lights.cpp). The block and its first layout are JayDeGoodz's, pull request #815 (gpu/vk/rt_policy.h: kLampHeadBytes,
// kLampWords, kLampTailBytes, kLampsRead, kLampBlock, lamp_records); this file takes them over without #815's lamp-shadow policy (reach,
// housing, fading, the nearest lamps), which belongs to a pass that uses the list. The meaning of the record's words was read from the
// game's lit fragment programs (work/rt/research/lit-shader-lamps.md), not guessed: #815's "number" is the light's type, its "kind" the
// spot's exponent.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

namespace mkwvk::rt_lights {

/// The game's list: a storage block every lit draw is given (the vertex stage's first, ssbo[0][kBlock]; the lit fragment programs read it
/// as their ssbo 1), 16 bytes of header, then records of 96 bytes, 48 more bytes after the last. The header's first word counts the records
/// in use, its third their capacity (the cluster builder reads them; no lit program does, nor the 48 trailing bytes). A record, in 4-byte
/// words, as the lit fragment programs use it (a float unless said):
///   0 (u32)  the type: 5 a record to skip, 0 a point light, 1 a spot, 2 a sphere, 100 and up the fairy (100) and volume lights
///   4-6      colour, in the units of the sun's colour (no rescaling in the shader)
///   7        one over the range: window clamp(1 - (d * w7)^4)^2
///   8-10     where it is
///   11       a spot: the inner cone's cosine; a sphere: one over its radius
///   12-14    a point or a spot: the denominator w12 + w13 d + w14 d^2
///   15       a spot: the outer cone's cosine
///   16-18    a spot: the direction, light to scene, as the shader takes it (not normalised there)
///   19       a spot: the exponent of the penumbra, t^w19 (#815's "kind" 2 is an exponent of 2)
///   20       a flag word: read by a compute variant only, not by the fragment loop
///   21       the near fade distance (a spot; for 100 and up the radius of the 1 / (1 + (d - w21)^2) model); 0: none
/// Not determined (the report says so): the meaning of the volume types' table (100 and up: three models selected through a table of
/// constants the game fills at run time), what the 48 trailing bytes hold, and the runtime cap on the lamps a pixel loops over
constexpr uint32_t kHeadBytes = 16, kWords = 24, kTailBytes = 48, kRead = 256;
constexpr int kBlock = 0;             // (the vertex stage's storage binding)
constexpr float kSmall = 0.5f;        // (a range under this is an effect's glow, not a lamp: Lamp::glow)
constexpr uint64_t kBlockMost = 16u << 20;   // (a block larger than this is not the list)
/// The lamps the frame's list for the GPU holds at most (rt_lights.glsl: the buffer is made for this many)
constexpr uint32_t kGpuMost = 64;

/// A record's type, word 0
constexpr uint32_t kTypePoint = 0, kTypeSpot = 1, kTypeSphere = 2, kTypeSkip = 5, kTypeFairy = 100, kTypeVolume = 100;   // (100 and up)
/// A type of ours, never in the game's list (decode_record does not take it): a one-sided area emitter, rt_emitters_policy.h. direction: its outward
/// normal (unit), quad.x its area, colour its radiance, inv_radius one over the radius of the disc of that area
constexpr uint32_t kTypeArea = 200;
inline bool is_volume(uint32_t type) { return type >= kTypeVolume; }
/// The type by name, for the log
inline const char* type_name(uint32_t type) {
    return type == kTypePoint ? "point" : type == kTypeSpot ? "spot" : type == kTypeSphere ? "sphere" : type == kTypeFairy ? "fairy" : is_volume(type) ? "volume" : "unknown";
}

struct Lamp {
    uint32_t type = 0;
    float place[3]{};
    float inv_range = 0.0f, range = 0.0f;   // (word 7, and 1 / word 7, the range in the game's units)
    float colour[3]{};
    float way[3]{};                         // (a spot's direction as the record has it; zero for the other types)
    float quad[3]{};                        // (a point or a spot: the denominator's words 12 to 14; zero otherwise)
    float cone[2]{};                        // (a spot: the inner and outer cone's cosines, words 11 and 15; zero otherwise)
    float exponent = 0.0f;                  // (a spot: word 19)
    float near_fade = 0.0f;                 // (word 21 for a spot or a volume type; 0: none)
    float inv_radius = 0.0f;                // (a sphere: word 11)
    bool glow = false;                      // (a range under kSmall)
};
inline bool operator==(const Lamp& a, const Lamp& b) {
    return a.type == b.type && std::memcmp(a.place, b.place, sizeof a.place) == 0 && a.inv_range == b.inv_range && a.range == b.range &&
           std::memcmp(a.colour, b.colour, sizeof a.colour) == 0 && std::memcmp(a.way, b.way, sizeof a.way) == 0 &&
           std::memcmp(a.quad, b.quad, sizeof a.quad) == 0 && std::memcmp(a.cone, b.cone, sizeof a.cone) == 0 && a.exponent == b.exponent &&
           a.near_fade == b.near_fade && a.inv_radius == b.inv_radius && a.glow == b.glow;   // (by bytes: no NaN gets in, but a zero's sign is a change)
}

/// What the switches ask for
struct Settings {
    bool on = false;
    uint32_t log_every = 0;   // (every this many frames with a list one line; 0: none)
};
/// RX_VK_RT_LIGHTS (1: the capture), RX_VK_RT_LIGHTS_LOG (every n-th frame logged); both unset (null or empty): off
inline Settings settings_from(const char* on, const char* log) {
    Settings s;
    if (on && *on) s.on = std::atoi(on) > 0;
    if (log && *log) {
        const int n = std::atoi(log);
        s.log_every = n > 0 ? (uint32_t)(n < 1000000 ? n : 1000000) : 0u;
    }
    return s;
}

/// The records to read of a block that is the list (its header's four words, its size): 0 when it is not
inline uint32_t records_of(const uint32_t head[4], uint64_t bytes) {
    const uint64_t record = (uint64_t)kWords * 4, fixed = (uint64_t)kHeadBytes + kTailBytes;
    if (bytes > kBlockMost || bytes < fixed + record || (bytes - fixed) % record != 0) return 0;
    const uint64_t capacity = (bytes - fixed) / record;
    if (head[2] != capacity || head[0] > capacity) return 0;
    return head[0] < kRead ? head[0] : kRead;
}

/// A record (kWords words) that is a light: a record of type 5 is skipped, as the game does, and so is one of a type the lit programs
/// were not seen to handle (3, 4, 6 to 99). The words the type reads must be finite; the colour not negative nor absurd, the range
/// positive, the place not a million units off, and for a point or a spot the denominator's words not negative with a sum above 0
inline bool decode_record(const uint32_t* w, Lamp& out) {
    float f[kWords];
    std::memcpy(f, w, sizeof f);
    const uint32_t type = w[0];
    const bool point = type == kTypePoint, spot = type == kTypeSpot, sphere = type == kTypeSphere, volume = is_volume(type);
    if (!point && !spot && !sphere && !volume) return false;
    auto finite = [&](std::initializer_list<int> words) {
        for (int i : words)
            if (!std::isfinite(f[i])) return false;
        return true;
    };
    if (!finite({4, 5, 6, 7, 8, 9, 10})) return false;
    if (f[4] < 0.0f || f[5] < 0.0f || f[6] < 0.0f || !(f[4] + f[5] + f[6] > 1e-3f) || f[4] + f[5] + f[6] > 3e4f) return false;
    if (!(f[7] > 1e-3f) || f[7] > 1e3f) return false;
    if (std::fabs(f[8]) > 1e6f || std::fabs(f[9]) > 1e6f || std::fabs(f[10]) > 1e6f) return false;
    if ((point || spot) && (!finite({12, 13, 14}) || f[12] < 0.0f || f[13] < 0.0f || f[14] < 0.0f || !(f[12] + f[13] + f[14] > 0.0f))) return false;
    if (spot && !finite({11, 15, 16, 17, 18, 19})) return false;
    if (sphere && !(std::isfinite(f[11]) && f[11] > 0.0f)) return false;
    if ((spot || volume) && !(std::isfinite(f[21]) && f[21] >= 0.0f)) return false;
    Lamp l;
    l.type = type;
    l.inv_range = f[7], l.range = 1.0f / f[7];
    for (int i = 0; i < 3; i++) {
        l.place[i] = f[8 + i], l.colour[i] = f[4 + i];
        if (point || spot) l.quad[i] = f[12 + i];
        if (spot) l.way[i] = f[16 + i];
    }
    if (spot) l.cone[0] = f[11], l.cone[1] = f[15], l.exponent = f[19];
    if (sphere) l.inv_radius = f[11];
    if (spot || volume) l.near_fade = f[21];
    l.glow = l.range < kSmall;
    out = l;
    return true;
}

/// The records' words decoded, the ones that are lamps kept in the list's order
inline void decode_records(const uint32_t* words, uint32_t records, std::vector<Lamp>& out) {
    out.clear();
    for (uint32_t r = 0; r < records; r++) {
        Lamp l;
        if (decode_record(words + (size_t)r * kWords, l)) out.push_back(l);
    }
}

/// The frame's capture, as vk_rt_lights.cpp does it: the block at `address` of `size` bytes, read through `read(address, dst, n)`
/// (false: unreadable). Nothing is read with the switch off, or with no block bound. True: `out` holds the lamps (maybe none);
/// false: the block is not the list
template <class Read>
inline bool capture(const Settings& set, uint64_t address, uint64_t size, Read&& read, std::vector<Lamp>& out) {
    if (!set.on || !address) return false;
    uint32_t head[4];
    if (size < sizeof head || !read(address, head, sizeof head)) return false;
    const uint64_t record = (uint64_t)kWords * 4, fixed = (uint64_t)kHeadBytes + kTailBytes;
    const uint32_t records = records_of(head, size);
    if (!records) {
        // (a list in which nothing is in use has the list's shape and no lamps; any other block with no records is not the list)
        const bool shape = size <= kBlockMost && size >= fixed + record && (size - fixed) % record == 0 && head[2] == (size - fixed) / record;
        out.clear();
        return shape && head[0] == 0;
    }
    std::vector<uint32_t> words((size_t)records * kWords);
    if (!read(address + kHeadBytes, words.data(), words.size() * 4)) return false;
    decode_records(words.data(), records, out);
    return true;
}

/// A whole block's bytes in memory (the block's size is bytes): the lamps in it, false when it is not the list. Always on
inline bool decode_block(const uint8_t* bytes, uint64_t size, std::vector<Lamp>& out) {
    Settings on;
    on.on = true;
    return capture(on, bytes ? 1 : 0, size, [&](uint64_t at, void* to, uint64_t n) {
        if (at - 1 + n > size) return false;
        std::memcpy(to, bytes + (at - 1), n);
        return true;
    }, out);
}

/// GpuLight::origin: the game's own lamp, or a light of ours (a sphere record: vk_rt_emitters.cpp)
constexpr uint32_t kOriginGame = 0, kOriginEmitter = 1;

/// One lamp as the shaders have it (shaders/rt_lights.glsl RtLight, std430: 80 bytes, five groups of 16)
struct GpuLight {
    float position[3], inv_range;
    float colour[3];
    uint32_t type;
    float direction[3], exponent;
    float quad[3], near_fade;
    float cone[2], inv_radius;
    uint32_t origin;   // (kOriginGame: a record of the game's list; kOriginEmitter: a lantern light of ours, rt_emitters_policy.h)
};
static_assert(sizeof(GpuLight) == 80, "RtLight in rt_lights.glsl is 80 bytes");
/// The buffer's header (shaders/rt_lights.glsl: uvec4 {count, 0, 0, 0}), then the records
constexpr uint32_t kGpuHeadBytes = 16;
constexpr uint64_t kGpuBytes = kGpuHeadBytes + (uint64_t)kGpuMost * sizeof(GpuLight);

inline GpuLight gpu_light(const Lamp& l) {
    GpuLight g{};
    for (int i = 0; i < 3; i++) g.position[i] = l.place[i], g.colour[i] = l.colour[i], g.direction[i] = l.way[i], g.quad[i] = l.quad[i];
    g.inv_range = l.inv_range, g.type = l.type, g.exponent = l.exponent, g.near_fade = l.near_fade, g.inv_radius = l.inv_radius;
    g.cone[0] = l.cone[0], g.cone[1] = l.cone[1];
    return g;
}

// ---- lighting a point with one lamp, as the game's lit fragment programs do (rt_lights.glsl: rt_light_attenuation and the functions
// after it do the same arithmetic) ---------------------------------------------------------------------------------------------
// The attenuation, which a lamp's colour is multiplied with, read from the programs (lit-shader-lamps.md, Q1, Q2, checked on the world
// program's lamp loop). Confidence: high for a point and a spot (the formulas are what the program computes). A sphere: the attenuation
// only; its horizon term and the light moved to the sphere's closest point use the view vector and are not carried here. 100 and up:
// the formula is one of three models the game picks through a table of run-time constants (which type picks which is not determined),
// the one with a point-like falloff 1 / (1 + max(d - w21, 0.001)^2) under the same window; the other two are volumes, not carried, and
// get this formula too, which is a guess for them. The game's light mask M (screen-space shadows on lamps) is not applied: it does not
// belong at a ray's hit (use traced visibility)

/// The window clamp(1 - (d / range)^4)^2: 1 at the lamp, 0 from the range on
inline float window(float inv_range, float d) {
    const float x = d * inv_range, x2 = x * x;
    const float w = std::min(std::max(1.0f - x2 * x2, 0.0f), 1.0f);
    return w * w;
}
/// A spot's cone factor: `cone_cos` is the cosine between the direction and the way from the lamp to the point. 1 inside the inner cone,
/// ((cos - outer) / (inner - outer))^exponent between the cones, 0 outside the outer one
inline float spot_factor(const float cone[2], float exponent, float cone_cos) {
    if (!(cone_cos >= cone[1])) return 0.0f;
    if (cone_cos > cone[0]) return 1.0f;
    const float span = cone[0] - cone[1];
    if (!(span > 0.0f)) return 1.0f;
    const float t = std::min((cone_cos - cone[1]) / span, 1.0f);
    return t > 0.0f ? std::pow(t, exponent) : 0.0f;
}
/// The near fade x^6 (7 - 6x), x = d / near_fade clamped to 1; 1 for a near_fade of 0
inline float near_factor(float near_fade, float d) {
    if (near_fade == 0.0f) return 1.0f;
    const float x = std::min(std::max(d / near_fade, 0.0f), 1.0f), x2 = x * x;
    return x2 * x2 * x2 * (7.0f - 6.0f * x);
}
/// The attenuation of a lamp at distance d, `cone_cos` as spot_factor takes it (only a spot reads it). The game divides by the denominator
/// as it is; here a denominator under 1e-6 is 1e-6, so that a lamp with a zero word 12 does not give infinity at its own place
inline float attenuation(const GpuLight& g, float d, float cone_cos) {
    const float win = window(g.inv_range, d);
    if (g.type == kTypePoint || g.type == kTypeSpot) {
        const float denominator = std::max(g.quad[0] + g.quad[1] * d + g.quad[2] * d * d, 1e-6f);
        const float a = win / denominator;
        return g.type == kTypeSpot ? a * near_factor(g.near_fade, d) * spot_factor(g.cone, g.exponent, cone_cos) : a;
    }
    if (g.type == kTypeSphere) {
        const float m = std::max(d * g.inv_radius, 1.0f);
        return win / (m * m);
    }
    if (g.type == kTypeArea) {   // (ours: E = L A cos(theta_e) / (d^2 + A), nothing behind the pane; the window as the others)
        const float area = g.quad[0];
        return cone_cos > 0.0f && area > 0.0f ? win * cone_cos * area / (d * d + area) : 0.0f;
    }
    if (is_volume(g.type)) {
        const float e = std::max(d - g.near_fade, 0.001f);
        return win / (1.0f + e * e);
    }
    return 0.0f;
}
/// The lamp's incident light at `p`: the attenuation (multiply with the colour), and the unit vector from the point to the lamp in
/// `to_light` (zero at the lamp's own place)
inline float incident(const GpuLight& g, const float p[3], float to_light[3]) {
    const float v[3] = {g.position[0] - p[0], g.position[1] - p[1], g.position[2] - p[2]};
    const float d = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int i = 0; i < 3; i++) to_light[i] = d > 0.0f ? v[i] / d : 0.0f;
    const float cone_cos = -(g.direction[0] * to_light[0] + g.direction[1] * to_light[1] + g.direction[2] * to_light[2]);
    return attenuation(g, d, cone_cos);
}
/// The diffuse scale at a point with the normal `n` (unit): attenuation * max(n . to_light, 0) / pi. The lamp's colour times this times the
/// surface's albedo is the game's diffuse term for the lamp (without its light mask and without a sphere's horizon term)
inline float diffuse_scale(const GpuLight& g, const float p[3], const float n[3]) {
    float to_light[3];
    const float a = incident(g, p, to_light);
    const float n_dot_l = std::max(n[0] * to_light[0] + n[1] * to_light[1] + n[2] * to_light[2], 0.0f);
    return a * n_dot_l * 0.31830988618f;
}

/// The buffer's bytes for records already made (the game's lamps and ours): the header and kGpuMost of them at most. Returns the records in it
inline uint32_t gpu_bytes_of(const std::vector<GpuLight>& lights, std::vector<uint8_t>& out) {
    const uint32_t n = (uint32_t)(lights.size() < kGpuMost ? lights.size() : kGpuMost);
    out.assign(kGpuHeadBytes + (size_t)n * sizeof(GpuLight), 0);
    std::memcpy(out.data(), &n, sizeof n);
    if (n) std::memcpy(out.data() + kGpuHeadBytes, lights.data(), (size_t)n * sizeof(GpuLight));
    return n;
}

/// The buffer's bytes for a list: its header and records, kGpuMost lamps at most (the first ones). Returns the lamps in it
inline uint32_t gpu_bytes(const std::vector<Lamp>& lamps, std::vector<uint8_t>& out) {
    const uint32_t n = (uint32_t)(lamps.size() < kGpuMost ? lamps.size() : kGpuMost);
    out.assign(kGpuHeadBytes + (size_t)n * sizeof(GpuLight), 0);
    std::memcpy(out.data(), &n, sizeof n);
    for (uint32_t i = 0; i < n; i++) {
        const GpuLight g = gpu_light(lamps[i]);
        std::memcpy(out.data() + kGpuHeadBytes + (size_t)i * sizeof g, &g, sizeof g);
    }
    return n;
}

}  // namespace mkwvk::rt_lights
