// The scene's biggest instances (vk_rt_scene_big.cpp, docs/ray-tracing.md, Big geometry): the pure rules, with no Vulkan in them so that tests/test_rt_scene_big.py can build and run
// them without the game. Which pass drew a geometry (what its draws were), a box in the world and how large it is, the n largest of a list, the leave list's words (the switch
// RX_VK_RT_SCENE_LEAVE and the control file RX_VK_RT_SCENE_CTL) and the lines the status tells.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace mkwvk::rt_big {

constexpr uint32_t kSamples = 192;       // (indices read of a geometry to bound it)
constexpr size_t kKeysMax = 40000;       // (geometries whose draws are kept)
constexpr int kSigs = 6;                 // (distinct draws kept for a geometry)

/// Which pass a draw was: the scene's pre-pass (a draw into the scene's colour and depth, solid, before the frame's top level was built), a late one (writes depth after it was
/// built), a lit one (a draw into the scene's colour that is not one of those: blended, or with no depth write, or the second target), a cascade of the sun, the static shadow map
enum Pass : uint8_t { kPre = 1, kLate = 2, kLit = 4, kCascade = 8, kStatic = 16 };

inline uint8_t pass_of(bool static_map, bool cascade, bool material_only, bool late) {
    if (static_map) return kStatic;
    if (cascade) return kCascade;
    if (material_only) return kLit;
    return late ? kLate : kPre;
}

inline std::string pass_names(uint8_t bits) {
    static const char* const names[5] = {"pre-pass", "late", "lit", "cascade", "static map"};
    std::string out;
    for (int i = 0; i < 5; i++)
        if (bits & (1u << i)) out += (out.empty() ? "" : "+") + std::string(names[i]);
    return out.empty() ? "none" : out;
}

/// A draw as it was seen: its program, its pass, and the state that decides what it does to the picture
struct Sig {
    uint64_t program = 0;
    uint8_t pass = 0;
    bool blend = false, depth_write = false, depth_test = false;
    bool operator==(const Sig& o) const { return program == o.program && pass == o.pass && blend == o.blend && depth_write == o.depth_write && depth_test == o.depth_test; }
};

/// What is known of a geometry from its draws
struct Rec {
    std::array<Sig, kSigs> sigs{};
    uint8_t n = 0, passes = 0;
    bool more = false;      // (more distinct draws than kSigs)
    uint32_t draws = 0;     // (draws seen, all frames)
    uint32_t indices = 0;   // (a draw's count of indices or corners)
    bool mesh = false;
};

inline void add_draw(Rec& r, const Sig& s, uint32_t indices, bool mesh) {
    r.draws++, r.passes |= s.pass, r.indices = std::max(r.indices, indices), r.mesh = mesh;
    for (uint8_t i = 0; i < r.n; i++)
        if (r.sigs[i] == s) return;
    if (r.n < kSigs) r.sigs[r.n++] = s;
    else r.more = true;
}

/// An axis-aligned box
struct Box {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    bool ok() const { return lo[0] <= hi[0] && lo[1] <= hi[1] && lo[2] <= hi[2]; }
    void add(const float p[3]) {
        for (int k = 0; k < 3; k++) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    }
};

/// The box of a local box under a 3 x 4 matrix (row major, the place in words 3, 7 and 11)
inline Box world_box(const Box& local, const float m[12]) {
    Box w;
    if (!local.ok()) return w;
    for (int c = 0; c < 8; c++) {
        const float p[3] = {(c & 1) ? local.hi[0] : local.lo[0], (c & 2) ? local.hi[1] : local.lo[1], (c & 4) ? local.hi[2] : local.lo[2]};
        float q[3];
        for (int r = 0; r < 3; r++) q[r] = m[4 * r] * p[0] + m[4 * r + 1] * p[1] + m[4 * r + 2] * p[2] + m[4 * r + 3];
        w.add(q);
    }
    return w;
}

/// How large: the box's diagonal (metres). -1 for no box
inline float extent(const Box& b) {
    if (!b.ok()) return -1.0f;
    return std::sqrt((b.hi[0] - b.lo[0]) * (b.hi[0] - b.lo[0]) + (b.hi[1] - b.lo[1]) * (b.hi[1] - b.lo[1]) + (b.hi[2] - b.lo[2]) * (b.hi[2] - b.lo[2]));
}

/// Above the camera: the box's lowest point (y is up) is higher than the eye
inline bool above(const Box& b, float eye_y) { return b.ok() && b.lo[1] > eye_y; }

inline float half_to_float(uint16_t h) {
    const uint32_t sign = static_cast<uint32_t>(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023;
    uint32_t u;
    if (e == 0) {
        const float f = static_cast<float>(m) / 16777216.0f;
        std::memcpy(&u, &f, 4);
        u |= sign;
    } else if (e == 31) {
        u = sign | 0x7f800000u | (m << 13);
    } else {
        u = sign | ((e + 112) << 23) | (m << 13);
    }
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

/// One instance of the frame's top level, as the report holds it
struct Entry {
    uint64_t key = 0, program = 0;
    uint32_t tris = 0, copies = 1;
    uint8_t mask = 0;
    bool mesh = false, terrain = false, skinned = false, cascade = false, late = false, shown = false, kept = false;
    uint32_t cut_tex = 0;       // (a cut-out's alpha texture's id; 0: none)
    float thr_raw = 0, thr_used = 0;
    int64_t age = -1;
    float fade_share = -1.0f, fade_near = -1.0f, fade_far = -1.0f;
    const char* fade_words = nullptr;
    bool fade_hidden = false;
    float m[12]{};
    Box box;   // (in the world; not ok: not read)
};

/// The n entries with the largest extent, the largest first (an entry with no box is not ranked); `only_above` keeps those above the eye
inline std::vector<size_t> top_n(const std::vector<Entry>& all, size_t n, bool only_above, float eye_y) {
    std::vector<size_t> ix;
    for (size_t i = 0; i < all.size(); i++)
        if (all[i].box.ok() && (!only_above || above(all[i].box, eye_y))) ix.push_back(i);
    const auto larger = [&](size_t a, size_t b) {
        const float ea = extent(all[a].box), eb = extent(all[b].box);
        return ea != eb ? ea > eb : a < b;
    };
    if (ix.size() > n) std::partial_sort(ix.begin(), ix.begin() + static_cast<std::ptrdiff_t>(n), ix.end(), larger), ix.resize(n);
    else std::sort(ix.begin(), ix.end(), larger);
    return ix;
}

/// The n entries with no box (terrain, skinned and mesh-shader draws: their vertices are made on the GPU) with the most triangles, the most first
inline std::vector<size_t> top_unboxed(const std::vector<Entry>& all, size_t n) {
    std::vector<size_t> ix;
    for (size_t i = 0; i < all.size(); i++)
        if (!all[i].box.ok()) ix.push_back(i);
    const auto more = [&](size_t a, size_t b) { return all[a].tris != all[b].tris ? all[a].tris > all[b].tris : a < b; };
    if (ix.size() > n) std::partial_sort(ix.begin(), ix.begin() + static_cast<std::ptrdiff_t>(n), ix.end(), more), ix.resize(n);
    else std::sort(ix.begin(), ix.end(), more);
    return ix;
}

/// What the leave list names: geometry keys, `prog:<key>` for every geometry a draw of that program drew, `mesh` for every mesh-shader instance, `nobox` for every instance whose
/// box is not read (terrain, skinned, mesh-shader draws, and any that do not read), `class:<mask>` for every instance whose class has any bit of the mask (0x40: the blockers)
struct Leave {
    std::unordered_set<uint64_t> geo, prog;
    bool mesh = false, nobox = false;
    uint32_t classes = 0;
    bool empty() const { return geo.empty() && prog.empty() && !mesh && !nobox && !classes; }
    bool operator==(const Leave& o) const { return geo == o.geo && prog == o.prog && mesh == o.mesh && nobox == o.nobox && classes == o.classes; }
    size_t size() const { return geo.size() + prog.size() + (mesh ? 1 : 0) + (nobox ? 1 : 0) + (classes ? 1 : 0); }
};

/// Whether the list leaves an instance out, by what it says of kinds and keys (the programs are asked apart: they need what its geometry's draws were)
inline bool leaves(const Leave& l, uint64_t key, bool mesh, bool boxed, uint8_t mask) {
    return l.geo.count(key) || (l.mesh && mesh) || (l.nobox && !boxed) || (l.classes & mask) != 0;
}

/// The words of a leave list: keys in hex (0x allowed) split by commas, each `prog:` for a program; `mesh`, `nobox`, `class:<mask>` (the mask with 0x for hex, else decimal). An empty
/// text is an empty list. `bad` counts what is not one of these
inline Leave parse_leave(const std::string& text, int* bad = nullptr) {
    Leave out;
    int wrong = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find(',', at);
        if (end == std::string::npos) end = text.size();
        std::string word = text.substr(at, end - at);
        at = end + 1;
        while (!word.empty() && (word.back() == ' ' || word.back() == '\r' || word.back() == '\n' || word.back() == '\t')) word.pop_back();
        while (!word.empty() && word.front() == ' ') word.erase(word.begin());
        if (word.empty()) continue;
        if (word == "mesh") {
            out.mesh = true;
            continue;
        }
        if (word == "nobox") {
            out.nobox = true;
            continue;
        }
        const bool klass = word.compare(0, 6, "class:") == 0, program = word.compare(0, 5, "prog:") == 0;
        const char* s = word.c_str() + (klass ? 6 : program ? 5 : 0);
        char* stop = nullptr;
        const unsigned long long v = std::strtoull(s, &stop, klass ? 0 : 16);
        if (stop == s || *stop || !v || (klass && v > 0xff)) {
            wrong++;
            continue;
        }
        if (klass) out.classes |= static_cast<uint32_t>(v);
        else (program ? out.prog : out.geo).insert(v);
    }
    if (bad) *bad = wrong;
    return out;
}

/// The points of the picture to ask the sun's ray from: `x,y;x,y;...` (0 to 1, eight at most); what is not a pair in range is skipped. Empty: none
struct Points {
    float p[8][2]{};
    int n = 0;
    bool operator==(const Points& o) const {
        if (n != o.n) return false;
        for (int i = 0; i < n; i++)
            if (p[i][0] != o.p[i][0] || p[i][1] != o.p[i][1]) return false;
        return true;
    }
};
inline Points parse_points(const std::string& text) {
    Points out;
    for (size_t at = 0; at < text.size() && out.n < 8;) {
        size_t end = text.find(';', at);
        if (end == std::string::npos) end = text.size();
        const std::string word = text.substr(at, end - at);
        at = end + 1;
        float x = 0, y = 0;
        char tail = 0;
        if (std::sscanf(word.c_str(), " %f , %f %c", &x, &y, &tail) == 2 && x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f) out.p[out.n][0] = x, out.p[out.n][1] = y, out.n++;
    }
    return out;
}

/// What the switches and the control file say
struct Live {
    Leave leave;
    Points who;
};

/// The control file's text (words split by blanks): `leave=<list>` replaces the list, `leave=` clears it; `who=<points>` replaces the probes' points, `who=` clears them. Others are not
/// ours. Whether anything changed
inline bool apply_text(const std::string& text, Live& live) {
    const Live before = live;
    static const char* const gaps = " \r\n\t";
    for (size_t at = text.find_first_not_of(gaps); at != std::string::npos;) {
        const size_t end = text.find_first_of(gaps, at);
        const std::string word = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        if (word.compare(0, 6, "leave=") == 0) live.leave = parse_leave(word.substr(6));
        else if (word.compare(0, 4, "who=") == 0) live.who = parse_points(word.substr(4));
        at = end == std::string::npos ? end : text.find_first_not_of(gaps, end);
    }
    return !(live.leave == before.leave) || !(live.who == before.who);
}

/// The class a mask names, for a line of the report
inline std::string mask_names(uint8_t mask) {
    static const char* const names[8] = {"opaque", "cutout", "skinned", "cascade", "foliage", "late", "blocker", "caster"};
    std::string out;
    for (int i = 0; i < 8; i++)
        if (mask & (1u << i)) out += (out.empty() ? "" : "|") + std::string(names[i]);
    return out.empty() ? "none" : out;
}

inline std::string hex(uint64_t v) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}

/// One instance's line (rank 0: without the rank): `#<rank> geo <key> prog <program> mask 0x<m> (<names>) tris <n> [mesh|terrain|skinned] x<copies> extent <e> box x a..b y c..d z e..f; flags; draws: <pass> prog <p> blend <b> dw <d> dt <t>, ...`
inline std::string describe(size_t rank, const Entry& e, const Rec* r) {
    std::string s;
    char buf[400];
    const std::string head = rank ? "#" + std::to_string(rank) + " " : "";
    std::snprintf(buf, sizeof buf, "%sgeo %s prog %s mask %#x (%s) tris %u%s%s%s x%u", head.c_str(), hex(e.key).c_str(), hex(e.program).c_str(), e.mask, mask_names(e.mask).c_str(), e.tris,
                  e.mesh ? " mesh-shader" : "", e.terrain ? " terrain" : "", e.skinned ? " skinned" : "", e.copies);
    s = buf;
    if (e.box.ok())
        std::snprintf(buf, sizeof buf, ", extent %.1f, box x %.1f..%.1f y %.1f..%.1f z %.1f..%.1f", static_cast<double>(extent(e.box)), static_cast<double>(e.box.lo[0]), static_cast<double>(e.box.hi[0]),
                      static_cast<double>(e.box.lo[1]), static_cast<double>(e.box.hi[1]), static_cast<double>(e.box.lo[2]), static_cast<double>(e.box.hi[2]));
    else
        std::snprintf(buf, sizeof buf, ", box not read");
    s += buf;
    s += std::string(e.cascade ? ", from a cascade note" : "") + (e.late ? ", carried late" : "") + (e.shown ? ", shown by the camera" : "") + (e.kept ? ", kept (not drawn this frame)" : "");
    if (e.age >= 0) s += ", the camera drew it " + std::to_string(e.age) + " frames ago";
    if (e.cut_tex) {   // (a cut-out: its alpha texture, the game's reference and the one the bits are made with: a reference past 1 is a fade the game draws nothing through)
        std::snprintf(buf, sizeof buf, ", cut by texture #%u, alpha reference word %g (bits made with %g%s)", e.cut_tex, static_cast<double>(e.thr_raw), static_cast<double>(e.thr_used),
                      e.thr_used >= 2.0f ? ": none: left out" : "");
        s += buf;
    }
    if (e.fade_share >= 0.0f) {   // (the game's program discards beyond the texture's alpha: the share at the nearest and the farthest point to the camera, and the words it reads)
        std::snprintf(buf, sizeof buf, ", fade share %.2f (nearest %.2f, farthest %.2f)%s, from: ", static_cast<double>(e.fade_share), static_cast<double>(e.fade_near), static_cast<double>(e.fade_far),
                      e.fade_hidden ? ": left out of every ray" : "");
        s += buf;
        s += e.fade_words ? e.fade_words : "?";
    }
    if (!r) return s + "; no draw seen";
    s += "; passes " + pass_names(r->passes) + ", " + std::to_string(r->draws) + " draws; ";
    for (uint8_t i = 0; i < r->n; i++) {
        const Sig& g = r->sigs[i];
        std::snprintf(buf, sizeof buf, "%s[%s prog %s blend %d dw %d dt %d]", i ? " " : "", pass_names(g.pass).c_str(), hex(g.program).c_str(), g.blend, g.depth_write, g.depth_test);
        s += buf;
    }
    return s + (r->more ? " ..." : "");
}

}  // namespace mkwvk::rt_big
