// The census of what a ray's hit shader would need to know about the draws the ray tracing scene takes (docs/ray-tracing.md, Census):
// the pure part, with no Vulkan and no game in it, so tests/test_rt_census.py runs it on invented data. What a vertex attribute's format
// is, which attribute looks like the texture coordinate under each rule, which draws and programs have been told of already (a program
// once, in a bounded number of lines), and the totals by geometry class. vk_rt_census.cpp reads the game's state and formats the lines.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mkwvk::rt_census {

/// The geometry classes of the scene: the models the depth pre-pass draws, the characters, the height-field ground, the mesh-shader cards
enum Class : int { kStatic = 0, kSkinned, kTerrain, kMesh, kClasses };
inline const char* class_name(int c) {
    static const char* const names[kClasses] = {"static", "skinned", "terrain", "mesh"};
    return c >= 0 && c < kClasses ? names[c] : "?";
}

/// A vertex attribute as the game gives it (nvn_va_st)
struct Attr {
    uint32_t fmt = 0, offset = 0, stream = 0;
};

// ---- vertex formats (NVN's ids, gpu/render/nvn_api.h) ---------------------------------------------------------------------
namespace fmt {
constexpr uint32_t RG8 = 0x0D, RG16F = 0x11, RG16 = 0x12, RG16SN = 0x13, RG32F = 0x16, RGBA16F = 0x29, RGB32F = 0x22;
}

namespace detail {
// (the ids 0x01 to 0x30 run in four groups of twelve, one to four components, each in this order)
constexpr const char* kSuffix[12] = {"8", "8SN", "8UI", "8I", "16F", "16", "16SN", "16UI", "16I", "32F", "32UI", "32I"};
constexpr const char* kPrefix[4] = {"R", "RG", "RGB", "RGBA"};
constexpr bool kIntegerSuffix[12] = {false, false, true, true, false, false, false, true, true, false, true, true};
}  // namespace detail

/// A vertex format's component count; 0 for an id that is no vertex format
inline int components(uint32_t f) {
    if (f >= 0x01 && f <= 0x30) return static_cast<int>((f - 1) / 12) + 1;
    if (f == 0x3D || f == 0x3E || f == 0x69 || f == 0x6A || f == 0x6B || f == 0x6C) return 4;   // (RGB10A2 and its kinds)
    if (f == 0x3F) return 3;                                                                        // (R11G11B10F)
    if (f >= 0x51 && f <= 0x68) return static_cast<int>((f - 0x51) / 6) + 1;                       // (integers read as floats)
    return 0;
}

/// A format that reads as an integer in the shader (a joint, an index), which a texture coordinate is not
inline bool is_integer(uint32_t f) { return f >= 0x01 && f <= 0x30 && detail::kIntegerSuffix[(f - 1) % 12]; }

inline std::string format_name(uint32_t f) {
    if (f >= 0x01 && f <= 0x30) return std::string(detail::kPrefix[(f - 1) / 12]) + detail::kSuffix[(f - 1) % 12];
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%x", static_cast<unsigned>(f));
    return buf;
}

/// The texture coordinates vk_rt_scene.cpp's cut_note takes at attribute 8
inline bool cut_family_format(uint32_t f) { return f == fmt::RG16F || f == fmt::RG16 || f == fmt::RG16SN || f == fmt::RG32F || f == fmt::RG8; }

// ---- which attribute is the texture coordinate ----------------------------------------------------------------------------
/// The texture coordinate under each rule: the attribute's location, -1 when the rule finds none.
///   attr8:  the rule of the cut-out family (vk_rt_scene.cpp cut_note): attribute 8 when its format is one of the family's
///   first2: the first attribute after the position with two components (the prototype's `pick_uv`, the design's fallback)
///   read2:  the first attribute after the position that the vertex stage reads, has two components and is not an integer
/// read2_count: how many attributes qualify as read2 does (more than one: the rule is ambiguous for the program)
struct Uv {
    int attr8 = -1, first2 = -1, read2 = -1;
    int read2_count = 0;
};
inline Uv classify(const Attr* a, int n, uint32_t read_mask) {
    Uv out;
    if (n > 8 && cut_family_format(a[8].fmt)) out.attr8 = 8;
    for (int i = 1; i < n && i < 16; i++) {
        if (components(a[i].fmt) != 2) continue;
        if (out.first2 < 0) out.first2 = i;
        if (!(read_mask & (1u << i)) || is_integer(a[i].fmt)) continue;
        if (out.read2 < 0) out.read2 = i;
        out.read2_count++;
    }
    return out;
}

/// Whether Vulkan's format (its id) is an sRGB one: the rule that makes a texture the colour in vk_rt_scene.cpp's is_srgb
inline bool srgb_vk_format(uint32_t vk) {
    switch (vk) {
    case 43: case 50: case 57:                            // R8G8B8A8, B8G8R8A8, A8B8G8R8 pack
    case 132: case 134: case 136: case 138: case 146:   // BC1 (RGB, RGBA), BC2, BC3, BC7
        return true;
    default:
        return vk >= 158 && vk <= 184 && (vk - 158) % 2 == 0;   // ASTC 4x4 to 12x12
    }
}

// ---- what a draw's program was found to be ------------------------------------------------------------------------------
/// One distinct program's facts, as vk_rt_census.cpp read them from the game's state
struct Facts {
    int cls = kStatic;
    uint32_t mask = 0;               // (vk_rt.h's instance mask)
    bool lit = false;                // (a draw into the scene's colour: its fragment stage is the lighting's, not the pre-pass's)
    bool cascade = false;
    uint64_t key = 0;                // (the program's)
    bool attrs = true;               // (a draw with vertex attributes: the mesh stages' have none)
    bool cards = false;              // (a mesh draw whose records are cards with a coordinate and a layer, vk_rt_scene.cpp's mesh_uv)
    int nattr = 0;
    Uv uv;
    int textures = 0;                // (the fragment stage's texture descriptors)
    int textures_found = 0;          // (those whose texture could be resolved)
    int views_array_ok = 0, views_array_tried = 0;   // (a 2D texture asked for a 2D_ARRAY view: how many were served)
    int srgb_2d = 0;                 // (the fragment stage's 2D textures that resolve to an sRGB view: more than one, the colour rule has a choice)
    bool colour = false, colour_srgb = false;        // (the scene's colour rule found a texture for the geometry; its view is sRGB)
    bool colour_rt = false;          // (and the picked texture is one the GPU rendered: a baked atlas, not a texture of the game's files)
    bool alpha = false, alpha_is_colour = false;     // (the cut rule's texture; the same one as the colour pick)
};

/// What observe() says of a draw's program
enum class Seen { Again, Pending, Analyse };

constexpr uint32_t kMaxLines = 700;     // (lines of one run: a program's head and the pieces of its attributes and textures; the summaries not counted)
constexpr uint32_t kMaxSummaries = 40;
constexpr uint32_t kWaitFrames = 3;     // (census frames a pre-pass program waits for its geometry's colour, which the lit draw gives)
constexpr size_t kMaxPrograms = 8192;

struct ClassTotals {
    uint64_t draws = 0, programs = 0, rows = 0;   // (rows: a program by mask, lit or pre-pass and cascade, each told once)
    uint64_t by_mask[8] = {};            // (programs by instance mask bit: opaque, cutout, skinned, cascade, foliage, late, blocker, caster)
    uint64_t attr8 = 0, first2 = 0, read2 = 0, read2_many = 0, none = 0;   // (programs; none: no rule finds a coordinate)
    uint64_t textured = 0, colour = 0, colour_srgb = 0, colour_rt = 0, alpha = 0, alpha_is_colour = 0, multi_srgb = 0;
    uint64_t textures = 0, textures_found = 0, views_array_ok = 0, views_array_tried = 0;
    uint64_t noattr = 0, cards = 0;      // (programs with no vertex attributes; mesh programs whose records are cards)
    uint64_t outside = 0;                // (draws with a vertex stream in no memory pool)
};

class Census {
public:
    /// A draw of a program: whether to analyse it (first time ready, or waited long enough), keep waiting, or nothing more to do.
    /// `ready`: what the draw has is final (a lit draw, or the geometry's colour is known)
    Seen observe(uint64_t key, uint64_t frame, bool ready) {
        const auto it = entries_.find(key);
        if (it == entries_.end() && entries_.size() >= kMaxPrograms) return Seen::Again;
        Entry& e = entries_[key];
        if (e.done) return Seen::Again;
        if (e.frame != frame) e.frame = frame, e.frames++;
        if (!ready && e.frames < kWaitFrames) return Seen::Pending;
        e.done = true;
        return Seen::Analyse;
    }

    void draw(int cls) {
        if (cls >= 0 && cls < kClasses) totals_[cls].draws++;
    }
    void outside(int cls) {
        if (cls >= 0 && cls < kClasses) totals_[cls].outside++;
    }
    /// A vertex stream's memory pool, by where it starts (0: none) and how big it is (0: not known)
    bool pool(uint64_t start, uint64_t bytes = 0) { return start && pools_.emplace(start, bytes).second; }
    size_t pools() const { return pools_.size(); }

    /// A program analysed: counted by class. Whether its `lines` lines may be told (at most kMaxLines of them a run)
    bool add(const Facts& f, uint32_t lines = 1) {
        ClassTotals& t = totals_[f.cls >= 0 && f.cls < kClasses ? f.cls : 0];
        t.rows++;
        if (programs_.insert(f.key ^ (static_cast<uint64_t>(f.cls) << 61)).second) t.programs++;
        if (f.srgb_2d > 1) t.multi_srgb++;
        if (f.colour && f.colour_rt) t.colour_rt++;
        for (int b = 0; b < 8; b++)
            if (f.mask & (1u << b)) t.by_mask[b]++;
        if (!f.attrs) t.noattr++;
        if (f.cards) t.cards++;
        if (f.uv.attr8 >= 0) t.attr8++;
        if (f.uv.first2 >= 0) t.first2++;
        if (f.uv.read2 >= 0) t.read2++;
        if (f.uv.read2_count > 1) t.read2_many++;
        if (f.attrs && f.uv.attr8 < 0 && f.uv.first2 < 0 && f.uv.read2 < 0) t.none++;
        if (f.textures > 0) t.textured++;
        t.textures += static_cast<uint64_t>(f.textures), t.textures_found += static_cast<uint64_t>(f.textures_found);
        t.views_array_ok += static_cast<uint64_t>(f.views_array_ok), t.views_array_tried += static_cast<uint64_t>(f.views_array_tried);
        if (f.colour) t.colour++;
        if (f.colour && f.colour_srgb) t.colour_srgb++;
        if (f.alpha) t.alpha++;
        if (f.alpha && f.alpha_is_colour) t.alpha_is_colour++;
        if (lines_ + lines <= kMaxLines) return lines_ += lines, true;
        dropped_++;
        return false;
    }
    uint32_t lines() const { return lines_; }
    uint64_t dropped() const { return dropped_; }
    /// Whether a summary may be told now (the first at the cap, then at the caller's cadence: at most kMaxSummaries a run)
    bool take_summary() { return summaries_ < kMaxSummaries && ++summaries_; }
    const ClassTotals& totals(int cls) const { return totals_[cls]; }

    /// One line a class, then the pools: what the run's totals say
    std::vector<std::string> summary(uint64_t frame) const {
        std::vector<std::string> out;
        char line[1024];
        for (int c = 0; c < kClasses; c++) {
            const ClassTotals& t = totals_[c];
            std::snprintf(line, sizeof line,
                          "vk: rt census: frame %llu %s: %llu draws, %llu programs in %llu rows (rows by mask: opaque %llu cutout %llu skinned %llu cascade %llu foliage %llu late %llu "
                          "blocker %llu caster %llu); a coordinate by attr8 %llu, first2 %llu, read2 %llu (ambiguous %llu), by none %llu (no attributes %llu, cards %llu); %llu with textures "
                          "(%llu of %llu resolved, 2D_ARRAY views %llu of %llu); colour picks %llu (sRGB view %llu, a rendered texture %llu; %llu rows have more than one sRGB 2D texture), alpha picks %llu (the colour's texture %llu); "
                          "draws with a vertex stream outside the pools %llu",
                          static_cast<unsigned long long>(frame), class_name(c), static_cast<unsigned long long>(t.draws),
                          static_cast<unsigned long long>(t.programs), static_cast<unsigned long long>(t.rows),
                          static_cast<unsigned long long>(t.by_mask[0]),
                          static_cast<unsigned long long>(t.by_mask[1]), static_cast<unsigned long long>(t.by_mask[2]),
                          static_cast<unsigned long long>(t.by_mask[3]), static_cast<unsigned long long>(t.by_mask[4]),
                          static_cast<unsigned long long>(t.by_mask[5]), static_cast<unsigned long long>(t.by_mask[6]),
                          static_cast<unsigned long long>(t.by_mask[7]), static_cast<unsigned long long>(t.attr8),
                          static_cast<unsigned long long>(t.first2), static_cast<unsigned long long>(t.read2),
                          static_cast<unsigned long long>(t.read2_many), static_cast<unsigned long long>(t.none), static_cast<unsigned long long>(t.noattr),
                          static_cast<unsigned long long>(t.cards), static_cast<unsigned long long>(t.textured), static_cast<unsigned long long>(t.textures_found),
                          static_cast<unsigned long long>(t.textures), static_cast<unsigned long long>(t.views_array_ok),
                          static_cast<unsigned long long>(t.views_array_tried), static_cast<unsigned long long>(t.colour),
                          static_cast<unsigned long long>(t.colour_srgb), static_cast<unsigned long long>(t.colour_rt),
                          static_cast<unsigned long long>(t.multi_srgb), static_cast<unsigned long long>(t.alpha),
                          static_cast<unsigned long long>(t.alpha_is_colour), static_cast<unsigned long long>(t.outside));
            out.emplace_back(line);
        }
        uint64_t smallest = ~0ull, largest = 0, total = 0;
        for (const auto& p : pools_) smallest = p.second < smallest ? p.second : smallest, largest = p.second > largest ? p.second : largest, total += p.second;
        std::snprintf(line, sizeof line,
                      "vk: rt census: frame %llu: %zu memory pools hold vertex streams (%llu MB in all, the smallest %llu MB, the largest %llu MB; 0: sizes not known); "
                      "%u lines told, %llu programs left out by the limit of %u",
                      static_cast<unsigned long long>(frame), pools_.size(), static_cast<unsigned long long>(total >> 20),
                      static_cast<unsigned long long>(pools_.empty() ? 0 : smallest >> 20), static_cast<unsigned long long>(largest >> 20), lines_,
                      static_cast<unsigned long long>(dropped_), kMaxLines);
        out.emplace_back(line);
        return out;
    }

private:
    struct Entry {
        uint64_t frame = ~0ull;
        uint32_t frames = 0;
        bool done = false;
    };
    std::unordered_map<uint64_t, Entry> entries_;
    std::unordered_set<uint64_t> programs_;
    std::unordered_map<uint64_t, uint64_t> pools_;   // (start -> bytes)
    ClassTotals totals_[kClasses];
    uint32_t lines_ = 0, summaries_ = 0;
    uint64_t dropped_ = 0;
};

/// RX_VK_RT_CENSUS=<n>: every n-th frame is read (1: every frame); 0, unset or not a number: none
inline uint32_t every_from(const char* text) {
    if (!text || !*text) return 0;
    char* end = nullptr;
    const long v = std::strtol(text, &end, 10);
    return end != text && v > 0 && v < 100000 ? static_cast<uint32_t>(v) : 0;
}

}  // namespace mkwvk::rt_census
