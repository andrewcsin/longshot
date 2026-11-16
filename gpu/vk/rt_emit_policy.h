// The emission census (docs/ray-tracing.md, Emission census): the pure part, with no Vulkan and no game in it, so that tests/test_rt_emit.py
// runs it on invented data. How often a frame is read, how a line is written (key=value words, one line a distinct emitter), which
// emitters a report has told already (a bounded number of lines) and the summary line's counts. vk_rt_emit.cpp reads the game's state.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <unordered_set>

namespace mkwvk::rt_emit {

/// RX_VK_RT_EMIT_CENSUS=<n>: every n-th frame is read (1: every frame); 0, unset or not a number: none
inline uint32_t every_from(const char* text) {
    if (!text || !*text) return 0;
    char* end = nullptr;
    const long v = std::strtol(text, &end, 10);
    return end != text && v > 0 && v < 100000 ? static_cast<uint32_t>(v) : 0;
}

/// A key for "the same emitter again": the program, the geometry, the place (mixed, in any number of parts)
inline uint64_t mix_key(uint64_t a, uint64_t b = 0, uint64_t c = 0) {
    uint64_t h = 1469598103934665603ull;
    for (const uint64_t x : {a, b, c}) h = (h ^ (x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2))) * 1099511628211ull;
    return h;
}

constexpr size_t kLinesPerReport = 400;   // (emitters told in one read frame: the rest are counted)

/// The rule that lets a lit program whose emission the analysis calls dependence `screen` count as `view` (a window's pane): its ONLY screen leaf is the front-facing flag (a program that
/// turns its normal round for a back face and takes the absolute value of N.V in the rim: the flag changes no head-on value), and it has no point of its own (that is the lantern
/// family's glow, which has its own path), and the program is gated by the draw's intensity AND the frame's emission scale (`c5[106] * c6[225]`: the product the glass and windows' programs
/// have, which the time of day moves): of the cache's 77 gated `pixel` stages with only the flag, that is 2 (one program). Any other screen leaf (the fragment position, a derivative, a wave
/// operation, a texture at a screen coordinate) keeps it `screen`
inline bool front_only_screen(bool is_screen, bool front, bool frag_coord, bool derivatives, bool wave, bool screen_texture, bool has_point, bool scaled_gate) {
    return is_screen && front && !frag_coord && !derivatives && !wave && !screen_texture && !has_point && scaled_gate;
}

/// One emitter: a draw whose fragment program emits (kind "lit": E of rt_emit_spirv.h folded with the draw's words) or an unlit draw into the
/// scene's colour that blends or exceeds 1 (kind "unlit")
struct Line {
    uint64_t frame = 0, prog = 0, shape = 0;
    const char* kind = "lit";
    std::string family = "-", dep = "-", gate = "-";
    float col[3] = {0, 0, 0};
    bool exact = false;
    uint32_t assumed[3] = {0, 0, 0};   // (texture channels, vertex values and pixel values E's tree reads that the draw does not decide: taken as 1, 1, 0)
    bool has_pos = false, has_point = false;
    float pos[3] = {0, 0, 0}, radius = 0, point[3] = {0, 0, 0};
    uint32_t tris = 0, instances = 1;
    // (unlit draws)
    int blend = -1, src = 0, dst = 0, eq = 0, target = 0;
    bool hdr = false;
    bool particle = false;   // (the draw's vertex stage reads per-instance records and a clock: a particle system's draw, no surface of the world)
};

inline std::string format_line(const Line& l) {
    char b[768];
    int n = std::snprintf(b, sizeof b, "vk: rt emit: frame=%llu kind=%s prog=%016llx fam=%s shape=%016llx dep=%s col=%.4g,%.4g,%.4g exact=%d assumed=%u,%u,%u gate=%s",
                          static_cast<unsigned long long>(l.frame), l.kind, static_cast<unsigned long long>(l.prog), l.family.c_str(), static_cast<unsigned long long>(l.shape),
                          l.dep.c_str(), static_cast<double>(l.col[0]), static_cast<double>(l.col[1]), static_cast<double>(l.col[2]), l.exact ? 1 : 0, l.assumed[0], l.assumed[1],
                          l.assumed[2], l.gate.c_str());
    if (l.has_pos)
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " pos=%.4g,%.4g,%.4g radius=%.4g", static_cast<double>(l.pos[0]), static_cast<double>(l.pos[1]),
                           static_cast<double>(l.pos[2]), static_cast<double>(l.radius));
    else
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " pos=- radius=-");
    n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " tris=%u", l.tris);
    if (l.has_point)
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " point=%.4g,%.4g,%.4g", static_cast<double>(l.point[0]), static_cast<double>(l.point[1]),
                           static_cast<double>(l.point[2]));
    else
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " point=-");
    if (l.blend >= 0)
        n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " blend=%d src=%d dst=%d eq=%d hdr=%d target=%d", l.blend, l.src, l.dst, l.eq, l.hdr ? 1 : 0, l.target);
    if (l.particle) std::snprintf(b + n, sizeof b - static_cast<size_t>(n), " particle=1");
    return b;
}

/// What one read frame has told: the emitters by their key (program, geometry, place), the counts by family
struct Report {
    uint64_t frame = 0;
    bool open = false;
    std::unordered_set<uint64_t> seen;
    std::map<std::string, uint32_t> by_family;
    uint32_t programs = 0, verdicts[6] = {0, 0, 0, 0, 0, 0}, draws = 0, emitters = 0, solid = 0, told = 0, particles = 0, far_dark = 0;
    bool capped = false;

    void start(uint64_t f) {
        *this = Report();
        frame = f, open = true;
    }
    /// An emitting draw: false when it was told already this frame; true when it is a new emitter. `tell` is set when its line is to be written
    /// (the cap is on lines, not on counting)
    bool add(uint64_t key, const std::string& family, bool is_solid, bool* tell) {
        draws++;
        *tell = false;
        if (!seen.insert(key).second) return false;
        emitters++, solid += is_solid ? 1u : 0u;
        by_family[family]++;
        if (told < kLinesPerReport) told++, *tell = true;
        else capped = true;
        return true;
    }
};

inline std::string format_summary(const Report& r, const char* const verdict_names[6]) {
    std::string s = "vk: rt emit: summary frame=" + std::to_string(static_cast<unsigned long long>(r.frame)) + " programs=" + std::to_string(r.programs);
    for (int i = 0; i < 6; i++) s += std::string(" ") + verdict_names[i] + "=" + std::to_string(r.verdicts[i]);
    s += " draws=" + std::to_string(r.draws) + " emitters=" + std::to_string(r.emitters) + " solid=" + std::to_string(r.solid) + " told=" + std::to_string(r.told) +
         " particles=" + std::to_string(r.particles) + " far_unusable=" + std::to_string(r.far_dark) + " capped=" + (r.capped ? "1" : "0") + " fams=";
    if (r.by_family.empty()) s += "-";
    bool first = true;
    for (const auto& f : r.by_family) {
        s += (first ? "" : ",") + f.first + ":" + std::to_string(f.second);
        first = false;
    }
    return s;
}

}  // namespace mkwvk::rt_emit
