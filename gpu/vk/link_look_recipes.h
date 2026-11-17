// The recipe table of Link's colours (link_look.h): the builder writes look/recipes.txt in the game folder from the player's own files (nx2/link_look_assets.py),
// one line for each texture of Link's that can be recoloured, and the renderer reads it (link_look.cpp). Format 1:
//
//   # longshot link look recipes 1
//   tunic <hash> <size> <width> <height> <format> <tones> <name>
//
// <hash> is 16 hex digits, the XXH64 (seed 0, astc_reuse.h) of the texture's image as the game keeps it in memory, <size> its bytes, <width> and <height> in
// texels, <format> bc1, bc3 or astc, <tones> the decimal bit mask of the end colours that change (CoopLookPaint::Tone), <name> the texture's name (for the log).
// A line that does not read is skipped and said; a part this build does not know (a later build's) is skipped too. No game data here: the table is made on
// the player's PC and never shared. tests/test_link_look_recipes.py
#pragma once
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "coop_look_paint.h"

namespace mkwvk::link_look {

constexpr int kTunicPart = 0;
/// All the tone bits the paint code has (CoopLookPaint::Tone: kBlack at bit 0 to kPink at bit 10)
constexpr uint32_t kKnownTones = (1u << 11) - 1;
/// What the Kokiri tunic changes: its green, yellow and cyan end colours (the builder writes this number)
constexpr uint32_t kTunicTones = CoopLookPaint::kGreen | CoopLookPaint::kYellow | CoopLookPaint::kCyan;
constexpr uint64_t kMaxImage = 64ull << 20;
constexpr uint32_t kMaxSide = 16384;
constexpr size_t kMaxRecipes = 256;
constexpr size_t kMaxLine = 4096;
constexpr size_t kMaxProblems = 64;
/// A texture's storage may be larger than its image (the layout rounds up): a recipe is looked for in a storage up to this much larger
constexpr uint64_t kSlack = 0x10000;

struct Recipe {
    int part = kTunicPart;
    uint64_t hash = 0, size = 0;
    uint32_t width = 0, height = 0;
    CoopLookPaint::Format format = CoopLookPaint::Format::bc1;
    uint32_t tones = 0;
    std::string name;
};

struct Table {
    std::vector<Recipe> recipes;
    std::vector<std::string> problems;   // (one for each line skipped, at most kMaxProblems, and what was wrong with the file)
};

namespace detail {

inline bool number(std::string_view s, uint64_t& out, int base) {
    if (s.empty()) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

inline bool name_ok(std::string_view s) {
    if (s.empty() || s.size() > 128) return false;
    for (const char c : s)
        if (c < 0x21 || c > 0x7e) return false;
    return true;
}

}  // namespace detail

/// Reads the table's text. A file that is not a recipe table, or of another version, gives no recipes and one problem
inline Table parse_recipes(std::string_view text) {
    Table t;
    const auto problem = [&](std::string s) {
        if (t.problems.size() < kMaxProblems) t.problems.push_back(std::move(s));
    };
    constexpr std::string_view head = "# longshot link look recipes 1";
    constexpr std::string_view head_name = "# longshot link look recipes";
    size_t pos = 0;
    bool first = true;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (first) {
            first = false;
            if (line != head) {
                problem(line.substr(0, head_name.size()) == head_name
                            ? "the table is of another version (this build reads version 1)"
                            : "not a recipe table (its first line is not the version line)");
                return t;
            }
            continue;
        }
        if (line.empty() || line[0] == '#') continue;
        if (line.size() > kMaxLine) {
            problem("a line longer than " + std::to_string(kMaxLine) + " characters skipped");
            continue;
        }
        std::vector<std::string_view> f;
        for (size_t i = 0; i < line.size();) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) i++;
            size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != '\t') j++;
            if (j > i) f.push_back(line.substr(i, j - i));
            i = j;
        }
        if (f.empty()) continue;
        if (f[0] != "tunic") {
            problem("skipped a part this build does not know: " + std::string(f[0].substr(0, 32)));
            continue;
        }
        if (t.recipes.size() >= kMaxRecipes) {
            problem("more than " + std::to_string(kMaxRecipes) + " recipes: the limit reached, the rest not read");
            break;
        }
        Recipe r;
        uint64_t size = 0, w = 0, h = 0, tones = 0;
        bool ok = f.size() == 8 && f[1].size() == 16 && detail::number(f[1], r.hash, 16) && detail::number(f[2], size, 10) && size >= 1 &&
                  size <= kMaxImage && detail::number(f[3], w, 10) && w >= 1 && w <= kMaxSide && detail::number(f[4], h, 10) && h >= 1 &&
                  h <= kMaxSide && detail::number(f[6], tones, 10) && tones != 0 && (tones & ~(uint64_t)kKnownTones) == 0 && detail::name_ok(f[7]);
        if (ok) {
            if (f[5] == "bc1") r.format = CoopLookPaint::Format::bc1;
            else if (f[5] == "bc3") r.format = CoopLookPaint::Format::bc3;
            else if (f[5] == "astc") r.format = CoopLookPaint::Format::astc;
            else ok = false;
        }
        if (!ok) {
            problem("a line that does not read skipped: " + std::string(line.substr(0, 48)));
            continue;
        }
        r.part = kTunicPart, r.size = size, r.width = (uint32_t)w, r.height = (uint32_t)h, r.tones = (uint32_t)tones, r.name = std::string(f[7]);
        bool twice = false;
        for (const Recipe& o : t.recipes) twice |= o.hash == r.hash;
        if (twice) {
            problem("a hash listed twice, the second line skipped: " + r.name);
            continue;
        }
        t.recipes.push_back(std::move(r));
    }
    if (first) problem("not a recipe table (empty)");
    return t;
}

/// A texture of w x h texels whose storage is `total` bytes could be this recipe's (the hash of its image says whether it is)
inline bool could_match(const Recipe& r, uint32_t w, uint32_t h, uint64_t total) {
    return r.width == w && r.height == h && total >= r.size && total <= r.size + kSlack;
}

}  // namespace mkwvk::link_look
