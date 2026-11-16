// What the emitter lights tell about themselves (vk_rt_emitters.cpp, docs/ray-tracing.md, Emitter lights): the lines of the full light list, the table of
// the programs the lights are made from, and the words of the list's switch. The pure part with no Vulkan in it, so that tests/test_rt_emitters.py builds and
// runs it (tests/test_rt_emitters.cpp). The rules are rt_emitters_policy.h's.
//
// The full list (RX_VK_RT_EMITTER_LIST=<n>, or `list=<n>` in the lamp shadows' control file RX_VK_RT_LAMPS_CTL; 0 none): every n-th frame the passes' list is made
// in, a head line and one line a held light (see format_light), the given ones first, most important first:
//   vk: rt emitters: list frame <f>: <n> lights held, <g> given to the passes (<slots> slots), <l> left out, <a> with a game lamp, <m> merged, camera <x y z>
//   vk: rt emitters: light <i> kind=<bulb|pane|glass> prog=<key> place=<x,y,z> radius=<m> range=<m> colour=<r,g,b> stop=<m> [area= normal=] src=<game|texture> gpu=<yes|no (...)> imp=<x>
// The table of programs (format_program, with the status line, every 600 frames): for each program looked at, how many draws it had, how many gave a light
// (new, merged with another draw of the frame, or carried), and how many were refused, by reason.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "rt_emitters_policy.h"

namespace mkwvk::rt_emitters {

/// RX_VK_RT_EMITTER_LIST: every n-th frame the full list is told; unset, empty or not a number: never
inline uint32_t list_every_from(const char* text) {
    if (!text || !*text) return 0;
    char* end = nullptr;
    const long v = std::strtol(text, &end, 10);
    return end != text && v > 0 && v < 10000000 ? static_cast<uint32_t>(v) : 0;
}
inline bool list_due(uint32_t every, uint64_t frame) { return every != 0 && frame % every == 0; }

inline std::string format_list_head(uint64_t frame, size_t held, uint32_t slots, const Rank& r, const float eye[3]) {
    char b[320];
    std::snprintf(b, sizeof b, "vk: rt emitters: list frame %llu: %zu lights held, %u given to the passes (%u slots), %u left out for want of a slot, %u with a game lamp, %u merged, camera %.2f %.2f %.2f",
                  static_cast<unsigned long long>(frame), held, r.given, slots, r.left_out, r.lamped, r.merged, static_cast<double>(eye[0]), static_cast<double>(eye[1]),
                  static_cast<double>(eye[2]));
    return b;
}

/// One held light, `index` its place in the ranked list
inline std::string format_light(uint32_t index, const Row& row) {
    const Emitter& e = row.e;
    char b[760];
    int n = std::snprintf(b, sizeof b, "vk: rt emitters: light %u kind=%s%s prog=%016llx place=%.3f,%.3f,%.3f radius=%.3f range=%.2f colour=%.4g,%.4g,%.4g stop=%.3f src=%s gpu=%s imp=%.4g", index,
                          kind_name(e.kind), e.kind == kPane && !e.flat ? "(closed)" : "", static_cast<unsigned long long>(e.program), static_cast<double>(e.place[0]),
                          static_cast<double>(e.place[1]), static_cast<double>(e.place[2]), static_cast<double>(e.radius), static_cast<double>(e.range), static_cast<double>(e.colour[0]),
                          static_cast<double>(e.colour[1]), static_cast<double>(e.colour[2]), static_cast<double>(std::max(e.stop, e.radius)), e.textured ? "texture-share" : "game",
                          fate_name(row.fate), static_cast<double>(row.importance));
    if (n > 0 && static_cast<size_t>(n) < sizeof b && e.kind != kBulb)
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " area=%.3f bound=%.3f shown=%.4g,%.4g,%.4g islands=%u/%u", static_cast<double>(e.area), static_cast<double>(e.bound), static_cast<double>(e.shown[0]),
                           static_cast<double>(e.shown[1]), static_cast<double>(e.shown[2]), e.pieces, e.groups);
    if (n > 0 && static_cast<size_t>(n) < sizeof b && e.kind == kPane && e.flat)
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " normal=%.2f,%.2f,%.2f", static_cast<double>(e.normal[0]), static_cast<double>(e.normal[1]), static_cast<double>(e.normal[2]));
    if (n > 0 && static_cast<size_t>(n) < sizeof b && e.absorbed)
        std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " merged-into=%016llx", static_cast<unsigned long long>(e.absorbed));
    return b;
}

/// The programs the hooks looked at since the last status line: what they were, and what came of their draws
struct ProgramRow {
    uint64_t key = 0;
    const char* what = "";   // ("bulb" an unlit blended draw, "glow" a lit glowing draw)
    uint64_t looked = 0, taken = 0, fresh = 0, merged = 0, refused[kVerdicts]{};
    uint32_t example_verdict = 0;   // (the first refusal that was told with an example: what the shape was)
    std::string example;
};
class ProgramTable {
public:
    static constexpr size_t kRows = 48;
    /// A draw of `key` was looked at and `verdict` came of it (kTaken: a light, `fresh`: a new one, `merged`: another draw of the frame had its place)
    void add(uint64_t key, const char* what, Verdict verdict, bool fresh = false, bool merged = false) {
        ProgramRow* r = row(key, what);
        if (!r) return void(dropped_++);
        r->looked++;
        if (verdict == kTaken) r->taken++, r->fresh += fresh ? 1u : 0u, r->merged += merged ? 1u : 0u;
        else if (verdict < kVerdicts) r->refused[verdict]++;
    }
    /// A refused draw's own numbers, kept once a program (the first refusal): the table's line tells it
    void example(uint64_t key, uint32_t verdict, const std::string& text) {
        for (ProgramRow& r : rows_)
            if (r.key == key && r.example.empty()) r.example_verdict = verdict, r.example = text;
    }
    const std::vector<ProgramRow>& rows() const { return rows_; }
    uint64_t dropped() const { return dropped_; }
    void clear() { rows_.clear(), dropped_ = 0; }

private:
    ProgramRow* row(uint64_t key, const char* what) {
        for (ProgramRow& r : rows_)
            if (r.key == key) return &r;
        if (rows_.size() >= kRows) return nullptr;
        rows_.push_back({});
        rows_.back().key = key, rows_.back().what = what;
        return &rows_.back();
    }
    std::vector<ProgramRow> rows_;
    uint64_t dropped_ = 0;
};
inline std::string format_program(const ProgramRow& r) {
    char b[900];
    int n = std::snprintf(b, sizeof b, "vk: rt emitters: program %016llx (%s): %llu draws, %llu gave a light (%llu new, %llu merged with another draw of the frame); refused:", static_cast<unsigned long long>(r.key),
                          r.what, static_cast<unsigned long long>(r.looked), static_cast<unsigned long long>(r.taken), static_cast<unsigned long long>(r.fresh),
                          static_cast<unsigned long long>(r.merged));
    bool any = false;
    for (uint32_t v = 1; v < kVerdicts && n > 0 && static_cast<size_t>(n) < sizeof b; v++)
        if (r.refused[v] && v != kNotBulb) {
            n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " %s %llu", verdict_name(v), static_cast<unsigned long long>(r.refused[v]));
            any = true;
        }
    if (!any && n > 0 && static_cast<size_t>(n) < sizeof b) n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " none");
    if (!r.example.empty() && n > 0 && static_cast<size_t>(n) < sizeof b) std::snprintf(b + n, sizeof b - static_cast<size_t>(n), "; e.g. %s: %s", verdict_name(r.example_verdict), r.example.c_str());
    return b;
}

}  // namespace mkwvk::rt_emitters
