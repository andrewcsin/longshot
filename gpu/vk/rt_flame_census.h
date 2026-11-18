// SPDX-License-Identifier: GPL-3.0-or-later
// The flame census (docs/ray-tracing.md, Flames, the particle route): a torch's fire in the Deku Tree is a particle system, drawn as textured, additive, depth-testing sprites whose programs read
// storage blocks, so the recogniser of `make_flame` refuses them ("with storage blocks"). What the next step needs is what those programs are: this keeps, for each program a blended depth-testing draw
// with storage blocks used, its counts, its state, its folded colour, the blocks' sizes, the layout the vertex stage's reads give and the first particle records, and tells them once a status interval.
// Nothing of Vulkan here: the numbers come through `Row`, so the lines are tested without a game (tests/test_rt_flame_census.cpp).
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace mkwvk::rt_flame_census {

constexpr uint32_t kProgramsMax = 64;   // (programs told an interval: 12 held the depth-tested particle systems; `flamecensus=2` takes every blended draw, the stick's flame drew into a particle layer the first census never saw)
constexpr uint32_t kRecordsMax = 4;     // (records decoded a program an interval)

/// One program's draws since the last time the census was told
struct Row {
    uint64_t program = 0;
    uint32_t draws = 0, draws_indexed = 0, draws_indirect = 0, instances_max = 0, count_max = 0;   // (count: the draw's vertex or index count)
    uint64_t instances = 0;
    int src = 0, dst = 0, src_a = 0, dst_a = 0;
    bool depth_test = false, depth_write = false;
    std::string fragment;                  // (what the fragment program is: unlit, lit, screen-dependent, not read yet, no texture)
    bool folded = false;
    float rgb[3]{}, alpha = 0;             // (the folded colour, the texture taken as 1: an upper bound)
    bool placed = false;
    float centre[3]{}, radius = 0;         // (the first draw's bounds, in the world: where and how big, as the hook reads them for a bulb)
    uint32_t vs_blocks = 0, fs_blocks = 0, record_stride = 0, table_stride = 0;
    uint64_t vs_bytes[4]{}, fs_bytes[4]{};
    std::string map;                       // (the layout the vertex stage's reads give, or why none)
    std::vector<std::string> records;      // (the first records, decoded: the raw words beside the fields' reading)
    uint64_t frag_hash = 0;                // (the fragment stage's words' FNV-1a: the flip-book flame family's is rt_emitters::kFlipbookHash)
    std::vector<std::string> sprites;      // (a flip-book program's first sprites as the vertex stage puts them in the world this frame: rt_spv_vm.h)
    bool looked = false;
    bool offscreen = false;                // (drawn into a target that is not the scene's colour: a particle layer the game composites after, the stick's flame)
    uint32_t target_w = 0, target_h = 0, target_format = 0;
};

/// The rows of an interval, by program
class Census {
public:
    /// The row of a program (made when there is room: null when kProgramsMax programs are held)
    Row* row(uint64_t program) {
        for (Row& r : rows_)
            if (r.program == program) return &r;
        if (rows_.size() >= kProgramsMax) return nullptr;
        rows_.emplace_back();
        rows_.back().program = program;
        return &rows_.back();
    }
    /// A draw: its counts added to the program's row
    static void add(Row& r, uint32_t count, uint32_t instances, bool indexed, bool indirect) {
        r.draws++, r.draws_indexed += indexed ? 1u : 0u, r.draws_indirect += indirect ? 1u : 0u, r.instances += instances;
        r.instances_max = instances > r.instances_max ? instances : r.instances_max, r.count_max = count > r.count_max ? count : r.count_max;
    }
    const std::vector<Row>& rows() const { return rows_; }
    void clear() { rows_.clear(); }
    bool empty() const { return rows_.empty(); }

private:
    std::vector<Row> rows_;
};

inline std::string bytes_text(uint32_t n, const uint64_t* bytes) {
    std::string s;
    for (uint32_t i = 0; i < n && i < 4; i++) {
        char b[40];
        std::snprintf(b, sizeof b, "%s%llu", i ? "," : "", static_cast<unsigned long long>(bytes[i]));
        s += b;
    }
    return n > 4 ? s + ",..." : s;
}

/// The program's line: what a status interval of `frames` frames saw
inline std::string format_row(const Row& r, uint32_t frames) {
    char b[1800], code[48] = "";
    if (r.frag_hash) std::snprintf(code, sizeof code, " (code %016llx)", static_cast<unsigned long long>(r.frag_hash));
    std::snprintf(b, sizeof b,
                  "vk: rt emitters: flame census: program %016llx: %u draws in %u frames (%.2f a frame; %u indexed, %u indirect), instances %llu in all and %u at most, %u vertices or indices at most; blend src %d dst %d "
                  "(alpha %d %d), depth test %d write %d; fragment %s%s; storage blocks: vertex stage %u (%s bytes), fragment stage %u (%s bytes); the vertex stage's layout: %s; record stride %u, instance table stride %u",
                  static_cast<unsigned long long>(r.program), r.draws, frames, frames ? static_cast<double>(r.draws) / static_cast<double>(frames) : 0.0, r.draws_indexed, r.draws_indirect,
                  static_cast<unsigned long long>(r.instances), r.instances_max, r.count_max, r.src, r.dst, r.src_a, r.dst_a, r.depth_test ? 1 : 0, r.depth_write ? 1 : 0, r.fragment.c_str(), code, r.vs_blocks,
                  bytes_text(r.vs_blocks, r.vs_bytes).c_str(), r.fs_blocks, bytes_text(r.fs_blocks, r.fs_bytes).c_str(), r.map.empty() ? "not looked at" : r.map.c_str(), r.record_stride, r.table_stride);
    std::string s = b;
    if (r.offscreen) {
        std::snprintf(b, sizeof b, "; DRAWN INTO A TARGET OF %ux%u (format %u), not the scene's colour", r.target_w, r.target_h, r.target_format);
        s += b;
    }
    if (r.folded) {
        std::snprintf(b, sizeof b, "; the folded colour (textures as 1) %.4g %.4g %.4g alpha %.3g", static_cast<double>(r.rgb[0]), static_cast<double>(r.rgb[1]), static_cast<double>(r.rgb[2]),
                      static_cast<double>(r.alpha));
        s += b;
    }
    if (r.placed) {
        std::snprintf(b, sizeof b, "; the first draw's bounds at %.2f %.2f %.2f radius %.3f m", static_cast<double>(r.centre[0]), static_cast<double>(r.centre[1]), static_cast<double>(r.centre[2]),
                      static_cast<double>(r.radius));
        s += b;
    }
    return s;
}

inline const char* hex16(uint64_t v) {
    static thread_local char b[24];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(v));
    return b;
}

/// A sprite as the vertex stage puts it this frame (emit::FlipSprite's numbers)
struct SpriteLine {
    uint32_t instance = 0, corners = 0;
    float corner[4][3]{}, uv[4][2]{};
    float layer = 0, in4[4]{}, in5[4]{}, in12[4]{}, opacity = 0, size = 0;
};
/// A sprite's line: where the vertex stage puts its quad this frame and what its fragment stage will read
inline std::string format_sprite(uint64_t program, uint32_t k, const SpriteLine& sp) {
    char b[900];
    int at = std::snprintf(b, sizeof b, "vk: rt emitters: flame census: program %016llx: sprite %u (instance %u): quad", static_cast<unsigned long long>(program), k, sp.instance);
    for (uint32_t c = 0; c < sp.corners && c < 4 && at > 0 && static_cast<size_t>(at) < sizeof b; c++)
        at += std::snprintf(b + at, sizeof b - static_cast<size_t>(at), " (%.3f %.3f %.3f uv %.3f %.3f)", static_cast<double>(sp.corner[c][0]), static_cast<double>(sp.corner[c][1]), static_cast<double>(sp.corner[c][2]),
                            static_cast<double>(sp.uv[c][0]), static_cast<double>(sp.uv[c][1]));
    if (at > 0 && static_cast<size_t>(at) < sizeof b)
        std::snprintf(b + at, sizeof b - static_cast<size_t>(at), "; size %.3f m, flip-book layer %.2f, colour pair in4 %.3g %.3g %.3g %.3g in5 %.3g %.3g %.3g, weights in12 %.3g %.3g %.3g %.3g, opacity %.3g", static_cast<double>(sp.size),
                      static_cast<double>(sp.layer), static_cast<double>(sp.in4[0]), static_cast<double>(sp.in4[1]), static_cast<double>(sp.in4[2]), static_cast<double>(sp.in4[3]), static_cast<double>(sp.in5[0]),
                      static_cast<double>(sp.in5[1]), static_cast<double>(sp.in5[2]), static_cast<double>(sp.in12[0]), static_cast<double>(sp.in12[1]), static_cast<double>(sp.in12[2]), static_cast<double>(sp.in12[3]),
                      static_cast<double>(sp.opacity));
    return b;
}

/// A decoded record's line
inline std::string format_record(uint64_t program, uint32_t k, const std::string& text) {
    char b[96];
    std::snprintf(b, sizeof b, "vk: rt emitters: flame census: program %016llx: record %u: ", static_cast<unsigned long long>(program), k);
    return b + text;
}

}  // namespace mkwvk::rt_flame_census
