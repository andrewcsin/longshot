// What the emission census says of the draws near the camera that it cannot use (vk_rt_emit.cpp, docs/ray-tracing.md, Emission census): the draws of programs the
// analysis REFUSED (`refused`: why, and the opcode) or judged not to emit (`none`, `literal`, or a program that is not read: `unread`). A run at a lantern then names
// the program that draws its glass, the glass's place and size, the blend and the textures bound, and why it is no light. The pure part with no Vulkan in it, so that
// tests/test_rt_emit.py builds and runs it on invented data: the budget (a bounded number of lines a read frame and a program, one for a place), and the line.
//
//   vk: rt emit: near frame=<f> prog=<key> verdict=<refused|none|literal|unread> why=<reason> detail=<opcode> dist=<m|-> pos=<x,y,z|-> radius=<m|-> tris=<n> inst=<n>
//                 blend=<0|1> src=<n> dst=<n> eq=<n> dw=<0|1> tex=<[c<buffer>+<offset> #<texture> <w>x<h>/<levels> n<NVN format>] ...> [sb=...]
// and, for an instanced draw whose vertex stage reads records from storage blocks (a particle system's: a 256, 272 or 288 byte record an instance, found from the stage's own reads,
// rt_emit_records.h), a head line for the program's layout and one line a few instances:
//   vk: rt emit: records frame=<f> prog=<key> instances=<n> first=<i> particle=<0|1> map: <the layout>
//   vk: rt emit: record frame=<f> prog=<key> instance=<i> index=<n> [<decoded fields>] words=<hex, little-endian 32-bit words of the record>
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mkwvk::rt_emit {

constexpr float kNearMetres = 15.0f;          // (a draw within this of the camera is near)
constexpr uint32_t kNearFrameLines = 160;     // (lines a read frame)
constexpr uint32_t kNearProgramPlaced = 4;    // (lines a program and read frame for draws with a place)
constexpr uint32_t kNearProgramUnplaced = 2;  // (and for draws with none: instanced, or not an indexed triangle list)
constexpr uint32_t kRecordBytesMax = 1024;    // (the largest record told, bytes: the particle programs seen have 256 to 288)
constexpr uint32_t kRecordInstances = 8;      // (instances whose record is told a draw: spread over the draw's instances)
constexpr uint32_t kRecordPrograms = 8;       // (programs whose records are told a read frame)

/// Which near draws are told in a read frame: a bounded number in all and for each program, and one for a place and geometry
class NearBudget {
public:
    void begin(uint64_t frame) {
        if (frame == frame_) return;
        frame_ = frame, lines_ = 0, records_ = 0, per_program_.clear(), seen_.clear(), recorded_.clear();
    }
    /// Whether the draw is told: `key` names it (program, geometry, place), `placed` says whether it has a place
    bool take(uint64_t program, uint64_t key, bool placed) {
        if (lines_ >= kNearFrameLines) return false;
        auto& n = per_program_[{program, placed}];
        if (n >= (placed ? kNearProgramPlaced : kNearProgramUnplaced)) return false;
        if (!seen_.insert(key).second) return false;
        n++, lines_++;
        return true;
    }
    /// Whether the records of a program's instanced draw are told (once a program and read frame, kRecordPrograms programs a frame)
    bool take_record(uint64_t program) { return records_ < kRecordPrograms && recorded_.insert(program).second && ++records_; }
    uint32_t lines() const { return lines_; }

private:
    struct Hash {
        size_t operator()(const std::pair<uint64_t, bool>& p) const { return static_cast<size_t>(p.first * 1099511628211ull + (p.second ? 1u : 0u)); }
    };
    uint64_t frame_ = ~0ull;
    uint32_t lines_ = 0, records_ = 0;
    std::unordered_map<std::pair<uint64_t, bool>, uint32_t, Hash> per_program_;
    std::unordered_set<uint64_t> seen_, recorded_;
};

/// Whether a draw at `pos` is near a camera at `eye` (null: the camera is not known, so everything is near)
inline bool is_near(const float* pos, const float* eye, float metres = kNearMetres) {
    if (!pos || !eye) return true;
    const float dx = pos[0] - eye[0], dy = pos[1] - eye[1], dz = pos[2] - eye[2];
    return dx * dx + dy * dy + dz * dz <= metres * metres;
}

/// RX_VK_RT_EMIT_NEAR=<metres>: how far from the camera a draw the analysis cannot use is told (default kNearMetres; a number from 1 to 1000, else the default)
inline float near_from(const char* text) {
    if (!text || !*text) return kNearMetres;
    char* end = nullptr;
    const float v = std::strtof(text, &end);
    return end != text && v >= 1.0f && v <= 1000.0f ? v : kNearMetres;
}

/// RX_VK_RT_EMIT_PROBE="x,y;x,y;...": picture points (pixels of the scene's colour, x right, y down) whose draws the census names. At most 8 points
/// A point is a pixel (`960,540`) or, when either number has a decimal point (`0.16,0.165`, as RX_VK_RT_HIT_PROBES gives them), a fraction of the scene's width and height
struct Probe {
    float x = 0, y = 0;
    bool fraction = false;
    float px(uint32_t width) const { return fraction ? x * static_cast<float>(width) : x; }
    float py(uint32_t height) const { return fraction ? y * static_cast<float>(height) : y; }
};
inline std::vector<Probe> probes_from(const char* text) {
    std::vector<Probe> out;
    while (text && *text && out.size() < 8) {
        char* end = nullptr;
        const double x = std::strtod(text, &end);
        if (end == text || *end != ',') break;
        const bool dot_x = std::memchr(text, '.', static_cast<size_t>(end - text)) != nullptr;
        const char* second = end + 1;
        const double y = std::strtod(second, &end);
        if (end == second) break;
        const bool fraction = dot_x || std::memchr(second, '.', static_cast<size_t>(end - second)) != nullptr;
        if (fraction ? (x >= 0 && y >= 0 && x <= 1 && y <= 1) : (x >= 0 && y >= 0 && x < 16384 && y < 16384)) out.push_back({static_cast<float>(x), static_cast<float>(y), fraction});
        if (*end != ';') break;
        text = end + 1;
    }
    return out;
}
/// Whether the point (px, py) of the picture (width w, height h) lies in the triangle whose clip-space corners are c0, c1, c2 (x, y, z, w each; every w positive): the depth there
/// (clip z / w by the barycentric weights of the screen position) in `z`. Perspective-correct depth is z/w interpolated by 1/w, which this does
inline bool probe_hits(const float c0[4], const float c1[4], const float c2[4], float px, float py, uint32_t w, uint32_t h, float* z) {
    if (!(c0[3] > 1e-4f && c1[3] > 1e-4f && c2[3] > 1e-4f)) return false;
    const float nx = (px + 0.5f) / static_cast<float>(w) * 2.0f - 1.0f, ny = 1.0f - (py + 0.5f) / static_cast<float>(h) * 2.0f;
    const float x0 = c0[0] / c0[3], y0 = c0[1] / c0[3], x1 = c1[0] / c1[3], y1 = c1[1] / c1[3], x2 = c2[0] / c2[3], y2 = c2[1] / c2[3];
    const float det = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
    if (!(std::fabs(det) > 1e-12f)) return false;
    const float l0 = ((y1 - y2) * (nx - x2) + (x2 - x1) * (ny - y2)) / det, l1 = ((y2 - y0) * (nx - x2) + (x0 - x2) * (ny - y2)) / det, l2 = 1.0f - l0 - l1;
    if (l0 < 0.0f || l1 < 0.0f || l2 < 0.0f) return false;
    *z = l0 * c0[2] / c0[3] + l1 * c1[2] / c1[3] + l2 * c2[2] / c2[3];
    return true;
}

struct NearLine {
    uint64_t frame = 0, prog = 0;
    const char* verdict = "";
    std::string why = "-";
    uint32_t detail = 0;
    bool has_pos = false;
    float dist = 0, pos[3]{}, radius = 0;
    uint32_t tris = 0, instances = 1;
    int blend = 0, src = 0, dst = 0, eq = 0, depth_write = 0;
    std::string textures = "-", storage;
    bool particle = false;   // (the vertex stage reads per-instance records and a clock: rt_emit_records.h Map::particle)
};

inline std::string format_near(const NearLine& l) {
    char head[640];
    int n = std::snprintf(head, sizeof head, "vk: rt emit: near frame=%llu prog=%016llx verdict=%s why=%s detail=%u", static_cast<unsigned long long>(l.frame),
                          static_cast<unsigned long long>(l.prog), l.verdict, l.why.c_str(), l.detail);
    if (l.has_pos)
        n += std::snprintf(head + n, sizeof head - static_cast<size_t>(n), " dist=%.3g pos=%.4g,%.4g,%.4g radius=%.4g", static_cast<double>(l.dist), static_cast<double>(l.pos[0]),
                           static_cast<double>(l.pos[1]), static_cast<double>(l.pos[2]), static_cast<double>(l.radius));
    else
        n += std::snprintf(head + n, sizeof head - static_cast<size_t>(n), " dist=- pos=- radius=-");
    std::snprintf(head + n, sizeof head - static_cast<size_t>(n), " tris=%u inst=%u blend=%d src=%d dst=%d eq=%d dw=%d", l.tris, l.instances, l.blend, l.src, l.dst, l.eq, l.depth_write);
    std::string s = head;
    s += " tex=" + l.textures;
    if (!l.storage.empty()) s += " sb=" + l.storage;
    if (l.particle) s += " particle=1";
    return s;
}

/// A record's line: `decoded` (what the layout says of it, may be empty) comes before the words
inline std::string format_record(uint64_t frame, uint64_t prog, uint32_t instance, uint32_t index, const uint32_t* words, size_t count, const std::string& decoded = std::string()) {
    char head[160];
    std::snprintf(head, sizeof head, "vk: rt emit: record frame=%llu prog=%016llx instance=%u index=%u ", static_cast<unsigned long long>(frame), static_cast<unsigned long long>(prog),
                  instance, index);
    std::string s = head;
    if (!decoded.empty()) s += decoded + " ";
    s += "words=";
    char w[12];
    for (size_t i = 0; i < count; i++) {
        std::snprintf(w, sizeof w, i ? ",%x" : "%x", words[i]);
        s += w;
    }
    return s;
}

inline std::string format_records_head(uint64_t frame, uint64_t prog, uint32_t instances, uint32_t base, bool particle, const std::string& map) {
    char head[200];
    std::snprintf(head, sizeof head, "vk: rt emit: records frame=%llu prog=%016llx instances=%u first=%u particle=%d map: ", static_cast<unsigned long long>(frame),
                  static_cast<unsigned long long>(prog), instances, base, particle ? 1 : 0);
    return head + map;
}

/// The k-th of `count` instances told of a draw of `instances`: spread from the first to the last (count 1: the first)
inline uint32_t record_instance(uint32_t k, uint32_t count, uint32_t instances) {
    return count <= 1 || instances <= 1 ? 0u : static_cast<uint32_t>(static_cast<uint64_t>(k) * (instances - 1) / (count - 1));
}

}  // namespace mkwvk::rt_emit
