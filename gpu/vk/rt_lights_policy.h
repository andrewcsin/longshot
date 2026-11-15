// The game's list of local lights (lamps, torches, the fairy) as the ray tracing passes read it: the rules that decode it, with no
// Vulkan in them, so that tests/test_rt_lights.py builds and runs them without the game (tests/test_rt_lights.cpp).
// The layout and the checks are JayDeGoodz's, pull request #815 (gpu/vk/rt_policy.h: kLampHeadBytes, kLampWords, kLampTailBytes,
// kLampsRead, kFairyNumber, kLampSmall, kLampBlock, lamp_records, and the checks of lamp_of); this file takes them over without
// #815's lamp-shadow policy (reach, housing, fading, the nearest lamps), which belongs to a pass that uses the list.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace mkwvk::rt_lights {

/// The game's list: a storage block every lit draw is given (the vertex stage's first, ssbo[0][kBlock]), 16 bytes of header, then
/// records of 96 bytes, 48 more bytes after the last. The header's first word counts the records in use (lamps first, then
/// records of other kinds), its third their capacity. A lamp's record, in 4-byte words: 0 a number (100: the fairy's), 4 to 6 its
/// colour, 7 one over its range, 8 to 10 where it is, 16 to 18 where it points, 19 its kind (0 all round, 2 one that points).
/// Words 11 and 15 may be a pointed lamp's cone (#815 saw 10 and 25 for a lantern): kept as they are, never interpreted here
constexpr uint32_t kHeadBytes = 16, kWords = 24, kTailBytes = 48, kRead = 256, kFairyNumber = 100;
constexpr int kBlock = 0;             // (the vertex stage's storage binding)
constexpr float kSmall = 0.5f;        // (a range under this is an effect's glow, not a lamp: Lamp::glow)
constexpr uint64_t kBlockMost = 16u << 20;   // (a block larger than this is not the list)
constexpr uint32_t kKindAllRound = 0, kKindPointed = 2;
/// The lamps the frame's list for the GPU holds at most (rt_lights.glsl: the buffer is made for this many)
constexpr uint32_t kGpuMost = 64;

struct Lamp {
    float place[3]{}, range = 0.0f;   // (where it is; the range its record gives it, in the game's units)
    float colour[3]{};
    float way[3]{};                   // (where it points: unit length for a pointed lamp, zero for one that shines all round)
    float cone[2]{};                  // (words 11 and 15 as they are: unverified)
    uint32_t kind = 0, number = 0;
    bool fairy = false, glow = false; // (number kFairyNumber; a range under kSmall)
};
inline bool operator==(const Lamp& a, const Lamp& b) {
    return std::memcmp(a.place, b.place, sizeof a.place) == 0 && a.range == b.range && std::memcmp(a.colour, b.colour, sizeof a.colour) == 0 &&
           std::memcmp(a.way, b.way, sizeof a.way) == 0 && std::memcmp(a.cone, b.cone, sizeof a.cone) == 0 && a.kind == b.kind &&
           a.number == b.number && a.fairy == b.fairy && a.glow == b.glow;   // (by bytes, not by value: a NaN in a cone word is the same lamp)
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

/// A record (kWords words) that is a lamp's: the records after the lamps hold other things (no colour, no kind of light) and are
/// refused, as are values that cannot be a light's (not finite, negative or absurd colour, a range of nothing, a place a million
/// units off, a pointed lamp whose direction is not a unit vector, a kind other than 0 and 2)
inline bool decode_record(const uint32_t* w, Lamp& out) {
    float f[kWords];
    std::memcpy(f, w, sizeof f);
    for (int i : {4, 5, 6, 7, 8, 9, 10, 11, 15, 16, 17, 18, 19})
        if (!std::isfinite(f[i])) return false;
    if (f[4] < 0.0f || f[5] < 0.0f || f[6] < 0.0f || !(f[4] + f[5] + f[6] > 1e-3f) || f[4] + f[5] + f[6] > 3e4f) return false;
    if (!(f[7] > 1e-3f) || f[7] > 1e3f) return false;
    if (std::fabs(f[8]) > 1e6f || std::fabs(f[9]) > 1e6f || std::fabs(f[10]) > 1e6f) return false;
    const float turn = std::sqrt(f[16] * f[16] + f[17] * f[17] + f[18] * f[18]);
    const bool pointed = f[19] == 2.0f, all_round = f[19] == 0.0f;
    if (pointed ? !(turn > 0.9f && turn < 1.1f) : !(all_round && turn == 0.0f)) return false;
    Lamp l;
    l.range = 1.0f / f[7];
    for (int i = 0; i < 3; i++) l.place[i] = f[8 + i], l.colour[i] = f[4 + i], l.way[i] = pointed ? f[16 + i] / turn : 0.0f;
    l.cone[0] = f[11], l.cone[1] = f[15];
    l.kind = pointed ? kKindPointed : kKindAllRound, l.number = w[0];
    l.fairy = w[0] == kFairyNumber, l.glow = l.range < kSmall;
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

/// One lamp as the shaders have it (shaders/rt_lights.glsl RtLight, std430: 64 bytes)
struct GpuLight {
    float position[3], range;
    float colour[3];
    uint32_t kind;
    float direction[3];
    uint32_t number;
    float cone[2], pad[2];
};
/// The buffer's header (shaders/rt_lights.glsl: uvec4 {count, 0, 0, 0}), then the records
constexpr uint32_t kGpuHeadBytes = 16;
constexpr uint64_t kGpuBytes = kGpuHeadBytes + (uint64_t)kGpuMost * 64;

inline GpuLight gpu_light(const Lamp& l) {
    GpuLight g{};
    for (int i = 0; i < 3; i++) g.position[i] = l.place[i], g.colour[i] = l.colour[i], g.direction[i] = l.way[i];
    g.range = l.range, g.kind = l.kind, g.number = l.number, g.cone[0] = l.cone[0], g.cone[1] = l.cone[1];
    return g;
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
