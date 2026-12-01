// (longshot) The Progress tab's catalogue and what it says of the game being played: what there is to do, chapter by
// chapter, where, what it gives and takes, whether it is done and whether it can be done now. Plain C++ with no other
// include of the renderer, so tests/test_progress_track.py runs it alone; menu/progress_tab.cpp draws it.
//
// The catalogue is assets/progress/catalogue.tsv, the launcher's (LongshotLauncher's assets/progress/catalogue.tsv, the
// same bytes): words written by hand (French and English) and the MurmurHash3 of the game's flag names and the 64-bit
// keys of its placements, no game file. Lines: "#chapter N fr en", "#place key fr en", "#stat ..." (not used here), then
// one per thing to do: chapter, place, name, note, test, needs, English name, English note, area, kind, effects. A note
// is "reward║needs║detail". A test: "bool H D" (done when true), "enum H D END" (at its last step), "min H D N" (at
// least N), "oneof H D V…" (at one of these values), "gs K" (key K or K + 2), "key K", "not TEST", "TEST/TEST" (either);
// anything else is never done. D is the value the game starts with. Needs: paths "a|b" (one is enough), each
// requirements "a;b" (all needed), each a choice of tests "a/b".
//
// The game's flags are read in one batch, as flags() lists them (each distinct flag once), and update() takes their live
// values in that order: a Bool 0 or 1, an Int its value, a key 0 or 1, an Enum the hash of its value; kNone for a flag
// the game has none of (its D then). Nothing is worked out again while the values stay the same.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mkwvk::progress_track {

/// A flag's type, as the host reads it (host/oot_tracker.h: the same numbers)
enum FlagType : uint8_t { kBool = 0, kInt = 1, kKey64 = 2, kEnum = 3 };
constexpr int32_t kNone = INT32_MIN;   // (a flag the game has none of)

struct Flag {
    uint8_t type;
    uint64_t key;
};

/// A thing to do, as the tab shows it (texts: [0] French, [1] English)
struct Line {
    int chapter = 0;
    std::string place, area, kind;
    std::string name[2], note[2];
    bool done = false, doable = false;
    /// The note's part: 0 the reward, 1 what it needs, 2 the detail ("" none)
    std::string_view part(int lang, int i) const {
        std::string_view n = note[lang];
        for (; i > 0; i--) {
            size_t at = n.find(kBar);
            if (at == n.npos) return {};
            n.remove_prefix(at + kBar.size());
        }
        return n.substr(0, n.find(kBar));
    }
    static constexpr std::string_view kBar = "\xE2\x95\x91";   // (║)
};

/// How many lines of a chapter (or of all: -1) are done, and how many of the rest can be done now
struct Counts {
    int total = 0, done = 0, doable = 0;
};

class Track {
public:
    /// The catalogue's text: false (and error() says why) when it is not one
    bool load(const char* text, size_t n) {
        *this = Track();
        std::string_view all(text, n);
        int number = 0;
        while (!all.empty()) {
            size_t end = all.find('\n');
            std::string_view row = all.substr(0, end);
            all.remove_prefix(end == all.npos ? all.size() : end + 1);
            number++;
            if (!row.empty() && row.back() == '\r') row.remove_suffix(1);
            if (row.empty()) continue;
            std::vector<std::string_view> col = split(row, '\t');
            auto at = [&](size_t i) { return i < col.size() ? col[i] : std::string_view(); };
            if (col[0] == "#chapter") {
                chapters_.push_back({std::string(at(2)), std::string(at(3))});
            } else if (col[0] == "#place") {
                places_[std::string(at(1))] = {std::string(at(2)), std::string(at(3))};
            } else if (col[0][0] == '#') {
                continue;
            } else if (col.size() < 5) {
                return fail(number, "5 columns expected");
            } else {
                Line l;
                Item it;
                if (!number_of(col[0], &l.chapter) || l.chapter < 0) return fail(number, "a chapter number expected");
                l.place = std::string(col[1]);
                l.name[0] = std::string(col[2]);
                l.note[0] = std::string(col[3]);
                l.name[1] = at(6).empty() ? l.name[0] : std::string(at(6));
                l.note[1] = at(7).empty() ? l.note[0] : std::string(at(7));
                l.area = at(8).empty() ? l.place : std::string(at(8));
                l.kind = at(9).empty() ? "chest" : std::string(at(9));
                if ((it.test = test(col[4])) < 0) return fail(number, "a test that does not read");
                it.first_path = (uint32_t)paths_.size();
                for (std::string_view path : split(at(5), '|')) {
                    if (path.empty()) continue;
                    Range p{(uint32_t)needs_.size(), 0};
                    for (std::string_view need : split(path, ';')) {
                        Range r{(uint32_t)choices_.size(), 0};
                        for (std::string_view choice : split(need, '/')) {
                            int t = test(choice);
                            if (t < 0) return fail(number, "a need that does not read");
                            choices_.push_back((uint32_t)t);
                            r.count++;
                        }
                        needs_.push_back(r);
                        p.count++;
                    }
                    paths_.push_back(p);
                    it.paths++;
                }
                lines_.push_back(std::move(l));
                items_.push_back(it);
            }
        }
        if (lines_.empty() || chapters_.empty()) return fail(number, "an empty catalogue");
        for (const Line& l : lines_)
            if (l.chapter >= (int)chapters_.size()) return fail(0, "a line in a chapter the catalogue does not name");
        values_.assign(flags_.size(), kNone);
        work();
        return true;
    }

    const std::string& error() const { return error_; }
    const std::vector<Flag>& flags() const { return flags_; }
    int lines() const { return (int)lines_.size(); }
    const Line& line(int i) const { return lines_[i]; }
    int chapters() const { return (int)chapters_.size(); }
    const std::string& chapter(int i, int lang) const { return pick(chapters_[i], lang); }
    /// A place's name ("" when the catalogue names none)
    const std::string& place(const std::string& key, int lang) const {
        static const std::string none;
        auto f = places_.find(key);
        return f == places_.end() ? none : pick(f->second, lang);
    }
    Counts counts(int chapter) const { return chapter < 0 ? all_ : by_chapter_[chapter]; }

    /// The live values of flags(), in its order: true when they changed since the last call (the lines worked out again)
    bool update(const int32_t* values) {
        bool same = true;
        for (size_t i = 0; i < values_.size(); i++)
            if (values_[i] != values[i]) {
                values_[i] = values[i];
                same = false;
            }
        if (same) return false;
        work();
        return true;
    }

private:
    enum Kind : uint8_t { kIsTrue, kEquals, kAtLeast, kOneOf, kKey, kGold, kNot, kAny, kNever };
    struct Node {
        Kind kind;
        uint32_t flag = 0, flag2 = 0;   // (flags_; a Gold Skulltula: its key's and the key + 2's)
        uint32_t start = 0, value = 0;   // (the game's first value; the value the test asks for)
        uint32_t first = 0, count = 0;   // (kOneOf: values_of_; kNot, kAny: children_)
    };
    struct Range {
        uint32_t first, count;
    };
    struct Item {
        int test = -1;
        uint32_t first_path = 0, paths = 0;
    };

    static const std::string& pick(const std::pair<std::string, std::string>& t, int lang) {
        return lang == 1 && !t.second.empty() ? t.second : t.first;
    }
    static std::vector<std::string_view> split(std::string_view s, char c) {
        std::vector<std::string_view> out;
        for (;;) {
            size_t at = s.find(c);
            out.push_back(s.substr(0, at));
            if (at == s.npos) return out;
            s.remove_prefix(at + 1);
        }
    }
    template <class T>
    static bool number_of(std::string_view s, T* v) {
        if (s.empty() || s.size() > 20) return false;
        uint64_t n = 0;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            n = n * 10 + (uint64_t)(c - '0');
        }
        *v = (T)n;
        return (uint64_t)*v == n;
    }
    bool fail(int number, const char* why) {
        error_ = "catalogue line " + std::to_string(number) + ": " + why;
        return false;
    }
    uint32_t flag(uint8_t type, uint64_t key) {
        uint64_t id = key * 4 + type;   // (a 64-bit key's upper bits are lost: kept apart in the map's value, checked)
        auto [f, added] = flag_index_.try_emplace(id, (uint32_t)flags_.size());
        if (added) flags_.push_back({type, key});
        else if (flags_[f->second].key != key || flags_[f->second].type != type) {
            flags_.push_back({type, key});   // (two keys alike in their lower 62 bits: each its own flag)
            return (uint32_t)flags_.size() - 1;
        }
        return f->second;
    }
    /// A test's node, -1 when it does not read
    int test(std::string_view s) {
        Node n{kNever};
        if (s.substr(0, 4) == "not ") {
            int c = test(s.substr(4));
            if (c < 0) return -1;
            n = {kNot};
            n.first = (uint32_t)children_.size(), n.count = 1;
            children_.push_back((uint32_t)c);
        } else if (s.find('/') != s.npos) {
            std::vector<uint32_t> kids;
            for (std::string_view part : split(s, '/')) {
                int c = test(part);
                if (c < 0) return -1;
                kids.push_back((uint32_t)c);
            }
            n = {kAny};
            n.first = (uint32_t)children_.size(), n.count = (uint32_t)kids.size();
            children_.insert(children_.end(), kids.begin(), kids.end());
        } else {
            std::vector<std::string_view> w = split(s, ' ');
            auto u32 = [&](size_t i, uint32_t* v) { return i < w.size() && number_of(w[i], v); };
            uint32_t h = 0;
            uint64_t k = 0;
            if (w[0] == "bool" || w[0] == "enum" || w[0] == "min" || w[0] == "oneof") {
                if (!u32(1, &h) || !u32(2, &n.start)) return -1;
                if (w[0] == "bool") {
                    n.kind = kIsTrue, n.flag = flag(kBool, h);
                } else if (w[0] == "min") {
                    if (!u32(3, &n.value)) return -1;
                    n.kind = kAtLeast, n.flag = flag(kInt, h);
                } else if (w[0] == "enum") {
                    if (!u32(3, &n.value)) return -1;
                    n.kind = kEquals, n.flag = flag(kEnum, h);
                } else {
                    n.kind = kOneOf, n.flag = flag(kEnum, h);
                    n.first = (uint32_t)values_of_.size();
                    for (size_t i = 3; i < w.size(); i++) {
                        uint32_t v;
                        if (!u32(i, &v)) return -1;
                        values_of_.push_back(v);
                        n.count++;
                    }
                }
            } else if (w[0] == "gs" || w[0] == "key") {
                if (w.size() < 2 || !number_of(w[1], &k)) return -1;
                n.kind = w[0] == "gs" ? kGold : kKey;
                n.flag = flag(kKey64, k);
                if (n.kind == kGold) n.flag2 = flag(kKey64, k + 2);
            }
        }
        nodes_.push_back(n);
        return (int)nodes_.size() - 1;
    }
    uint32_t value(uint32_t f, uint32_t start) const { return values_[f] == kNone ? start : (uint32_t)values_[f]; }
    bool check(uint32_t i) const {
        const Node& n = nodes_[i];
        switch (n.kind) {
        case kIsTrue: return value(n.flag, n.start) != 0;
        case kEquals: return value(n.flag, n.start) == n.value;
        case kAtLeast: return value(n.flag, n.start) >= n.value;
        case kOneOf: {
            uint32_t v = value(n.flag, n.start);
            for (uint32_t j = 0; j < n.count; j++)
                if (values_of_[n.first + j] == v) return true;
            return false;
        }
        case kKey: return values_[n.flag] > 0;
        case kGold: return values_[n.flag] > 0 || values_[n.flag2] > 0;
        case kNot: return !check(children_[n.first]);
        case kAny:
            for (uint32_t j = 0; j < n.count; j++)
                if (check(children_[n.first + j])) return true;
            return false;
        case kNever: return false;
        }
        return false;
    }
    bool feasible(const Item& it) const {
        if (it.paths == 0) return true;
        for (uint32_t p = 0; p < it.paths; p++) {
            const Range& path = paths_[it.first_path + p];
            bool all = true;
            for (uint32_t r = 0; r < path.count && all; r++) {
                const Range& need = needs_[path.first + r];
                bool any = false;
                for (uint32_t c = 0; c < need.count && !any; c++) any = check(choices_[need.first + c]);
                all = any;
            }
            if (all) return true;
        }
        return false;
    }
    void work() {
        all_ = {};
        by_chapter_.assign(chapters_.size(), Counts{});
        for (size_t i = 0; i < lines_.size(); i++) {
            Line& l = lines_[i];
            l.done = check((uint32_t)items_[i].test);
            l.doable = !l.done && feasible(items_[i]);
            for (Counts* c : {&all_, &by_chapter_[l.chapter]}) {
                c->total++;
                c->done += l.done;
                c->doable += l.doable;
            }
        }
    }

    std::vector<std::pair<std::string, std::string>> chapters_;
    std::unordered_map<std::string, std::pair<std::string, std::string>> places_;
    std::vector<Line> lines_;
    std::vector<Item> items_;
    std::vector<Node> nodes_;
    std::vector<uint32_t> children_, values_of_, choices_;
    std::vector<Range> paths_, needs_;
    std::vector<Flag> flags_;
    std::unordered_map<uint64_t, uint32_t> flag_index_;
    std::vector<int32_t> values_;
    std::vector<Counts> by_chapter_;
    Counts all_;
    std::string error_;
};

} // namespace mkwvk::progress_track
