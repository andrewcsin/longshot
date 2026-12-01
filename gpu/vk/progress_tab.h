// (longshot) The Insert menu's Progress tab, apart from its drawing (vk_menu.cpp draw_progress) and from the game's read
// (MkwVkHost's track_read and track_map): the catalogue (progress_track.h), how fresh its values are, the list the tab
// shows and the selection in it. Plain C++, so tests/test_progress_tab.py runs it alone.
//
// The list is the one the launcher's Progress page and Lenses of Truth show, in the menu's rows: the story's next steps
// first, then area by area (the area Link is in first, then those with something feasible, then the story's order), each
// area's lines by kind, what is done or feasible first. What it shows is one choice of three (Show: what is feasible now,
// what is left, or all of the game with what is done); the first two stop at the current chapter. Each line's value cell
// says the one thing to know about it, by what it is (key()).
//
// The game is read only while the tab is drawn, at most every kEvery ns: the menu closed or on another tab, nothing runs.
// The lines are worked out again only when a value changed (Track::update), the list only when they, the area Link is in,
// the language or the choice did.
#pragma once

#include "progress_track.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace mkwvk::progress_tab {

using progress_track::Line;
using progress_track::Track;

/// The kinds of lines, in the order an area shows them (the catalogue's keys)
inline constexpr const char* kKinds[] = {"story", "quest", "minigame", "trade", "chest", "heart", "fairy", "bean", "poe", "skulltula"};
constexpr int kKindCount = sizeof kKinds / sizeof kKinds[0];
/// The game's areas in the order the story reaches them (the launcher's AREA_ORDER; one unknown goes last)
inline constexpr const char* kAreaOrder[] = {
    "KokiriForest", "InsideTheDekuTree", "LostWood", "SacredForestMeadow", "HyruleField", "LonLonRanch", "Market",
    "HyruleCastle", "KakarikoVillage", "Graveyard", "DeathMountainTrail", "GoronCity", "DodongoCavern",
    "DeathMountainCrater", "ZoraRiver", "ZoraDomain", "ZoraFountain", "InsideJabuJabuBelly", "LakeHylia", "TimeTemple",
    "ForestTemple", "BossRush", "FireTemple", "IceCavern", "WaterTemple", "BottomOfTheWell", "ShadowTemple",
    "GerudoValley", "GerudoFortress", "GerudoTrainingGround", "HountedWasteland", "DesertColossus", "SpiritTemple",
    "GanonCastle", "InsideGanonCastle",
};

/// What the list shows
enum Show { kFeasible = 0, kLeft = 1, kAll = 2, kShows = 3 };

/// A row of the list: a heading (the story's, or an area's: its key in area) or a line of the catalogue
struct Entry {
    enum Kind { kHeading, kLine } kind;
    int index = 0;      // (a line: Track's line)
    std::string area;   // (an area's heading: its key; "" the story's)
};

/// Lines done, feasible (and not done), all
struct Counts {
    int done = 0, feasible = 0, total = 0;
};

/// What a value cell says (key()): its text, and how it reads
struct Key {
    enum Tone { kPlain, kMissing, kDone } tone;
    std::string text;
};

inline int kind_rank(const std::string& k) {
    for (int i = 0; i < kKindCount; i++)
        if (k == kKinds[i]) return i;
    return kKindCount;
}
inline int area_rank(const std::string& key) {
    for (int i = 0; i < (int)(sizeof kAreaOrder / sizeof *kAreaOrder); i++)
        if (key == kAreaOrder[i]) return i;
    return 1 << 20;
}

class Tab {
public:
    static constexpr int64_t kEvery = 250000000;   // (ns between two reads of the game)

    /// The catalogue, once: false when it is not one (the tab then says so)
    bool load(const char* text, size_t n) {
        loaded_ = track_.load(text, n);
        built_ = false;
        return loaded_;
    }
    bool loaded() const { return loaded_; }
    const Track& track() const { return track_; }

    /// Whether the game is to be read now (the tab drawn at now, in ns); the first ask always is
    bool due(int64_t now) {
        if (read_once_ && now - last_ < kEvery && now >= last_) return false;
        read_once_ = true, last_ = now;
        return true;
    }
    /// A read's result: n (values in Track::flags()'s order), -1 no save loaded, -2 the flags did not read. A failed read
    /// keeps the lines as they were
    void take(int status, const int32_t* values) {
        status_ = status;
        if (status >= 0 && track_.update(values)) built_ = false;
    }
    int status() const { return status_; }
    /// The map Link is in ("HyruleField_Child"): its area is its name to the first '_' ("" not known)
    void set_map(std::string_view map) {
        const std::string area(map.substr(0, map.find('_')));
        if (area != here_) here_ = area, built_ = false;
    }
    const std::string& here() const { return here_; }
    /// The catalogue's texts: 0 French, 1 English
    void set_lang(int lang) {
        if (lang != lang_) lang_ = lang, built_ = false;
    }
    int lang() const { return lang_; }

    Show show() const { return show_; }
    /// The next choice of what is shown, after All the first again
    void next_show() {
        show_ = (Show)((show_ + 1) % kShows);
        built_ = false;
    }

    /// The current chapter: the first whose story is not done (the last when all is)
    int current() const {
        for (int c = 0; c < track_.chapters(); c++)
            for (int i = 0; i < track_.lines(); i++)
                if (track_.line(i).chapter == c && track_.line(i).place == "Story" && !track_.line(i).done) return c;
        return std::max(0, track_.chapters() - 1);
    }
    /// The lines of all the catalogue, or of an area ("" the story's lines), within what is shown's chapters
    Counts counts(const std::string* area = nullptr) const {
        Counts k;
        const int cur = current();
        for (int i = 0; i < track_.lines(); i++) {
            const Line& l = track_.line(i);
            if (area && (l.place == "Story" ? !area->empty() : *area != l.area)) continue;
            if (area && show_ != kAll && l.chapter > cur) continue;
            k.done += l.done, k.feasible += l.doable, k.total++;
        }
        return k;
    }

    /// The list as shown now
    const std::vector<Entry>& entries() {
        if (!built_) build();
        return entries_;
    }
    /// The selected row (an index of entries(): a line, never a heading; -1 when there is none)
    int selected() {
        entries();
        return sel_;
    }
    /// The selected line, -1 none
    int line() {
        const std::vector<Entry>& e = entries();
        return sel_ >= 0 ? e[sel_].index : -1;
    }
    /// The selection moved by n lines (negative: up), headings stepped over, kept within the list
    void move(int n) {
        const std::vector<Entry>& e = entries();
        if (sel_ < 0) return;
        int s = sel_;
        const int dir = n < 0 ? -1 : 1;
        for (int left = n < 0 ? -n : n; left > 0; left--) {
            int t = s + dir;
            while (t >= 0 && t < (int)e.size() && e[t].kind == Entry::kHeading) t += dir;
            if (t < 0 || t >= (int)e.size()) break;
            s = t;
        }
        select(s);
    }
    /// The first line of the previous (dir -1) or next (dir 1) heading's group; the first line of the list's own group
    /// for -1 from its first group
    void jump(int dir) {
        const std::vector<Entry>& e = entries();
        if (sel_ < 0) return;
        std::vector<int> heads;
        for (int r = 0; r < (int)e.size(); r++)
            if (e[r].kind == Entry::kHeading) heads.push_back(r);
        int at = 0;
        while (at + 1 < (int)heads.size() && heads[at + 1] < sel_) at++;
        const int to = std::clamp(at + dir, 0, (int)heads.size() - 1);
        if (heads[to] + 1 < (int)e.size()) select(heads[to] + 1);
    }
    /// A row chosen (by the mouse): a heading takes the line under it, or the one above at the list's end
    void select(int row) {
        const std::vector<Entry>& e = entries();
        if (e.empty()) return;
        row = std::clamp(row, 0, (int)e.size() - 1);
        if (e[row].kind == Entry::kHeading) row = row + 1 < (int)e.size() ? row + 1 : row - 1;
        if (row < 0 || e[row].kind != Entry::kLine) return;
        sel_ = row, sel_line_ = e[row].index;
    }

    /// The reward when the line's name does not say it already (a Piece of Heart, a Gold Skulltula, a Great Fairy's gift,
    /// a bean, a Big Poe say it; so does a name that holds the reward's words)
    std::string reward(const Line& l) const {
        const std::string r(l.part(lang_, 0));
        static const char* const self_named[] = {"heart", "skulltula", "fairy", "bean", "poe"};
        for (const char* k : self_named)
            if (l.kind == k) return {};
        return r.empty() || contains(lower(l.name[lang_]), lower(r)) ? std::string() : r;
    }
    /// The value cell's one thing to know, by what the line is: done; not feasible yet, what it needs (its first way) or
    /// that it comes later in the story; a chest's, a side quest's, a minigame's or the story's reward; for the rest, what
    /// it takes (what to bring, the time of day, the price), else the start of how to do it
    Key key(const Line& l, const char* done, const char* later) const {
        if (l.done) return {Key::kDone, done};
        const std::string needs(l.part(lang_, 1)), detail(l.part(lang_, 2));
        if (!l.doable) return {Key::kMissing, needs.empty() ? std::string(later) : capital(first_way(needs))};
        const std::string when = moment(detail), price = cost(detail), r = reward(l);
        const int k = kind_rank(l.kind);
        if (!r.empty() && (k <= kind_rank("minigame") || l.kind == "chest")) return {Key::kPlain, capital(join({r, when}))};
        const std::string how = join({needs, when, price});
        if (!how.empty()) return {Key::kPlain, capital(how)};
        return {Key::kPlain, capital(first_clause(detail))};
    }

private:
    static std::string lower(std::string s) {
        for (char& c : s)
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        return s;
    }
    static bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }
    static std::string capital(std::string s) {
        if (!s.empty() && s[0] >= 'a' && s[0] <= 'z') s[0] = (char)(s[0] - 'a' + 'A');
        return s;
    }
    static std::string join(std::initializer_list<std::string> parts) {
        std::string out;
        for (const std::string& p : parts)
            if (!p.empty()) out += (out.empty() ? "" : " \xC2\xB7 ") + p;
        return out;
    }
    /// The first of two ways ("A · ou B", "A or B"): the help has both
    static std::string first_way(const std::string& s) {
        size_t at = std::string::npos;
        for (const char* sep : {" \xC2\xB7 ou ", " ou ", " \xC2\xB7 or ", " or "}) at = std::min(at, s.find(sep));
        return s.substr(0, at);
    }
    /// Night, when the detail asks for it, in its own words ("" none): the one time of day that is a condition (what is
    /// there by day is there at night too, a detail's "by day" only says when it is easier to see)
    static std::string moment(const std::string& d) {
        const std::string l = lower(d);
        for (const char* night : {"la nuit", "de nuit", "at night"})
            if (contains(l, night)) return night;
        return {};
    }
    /// The first price in the detail ("10 rubis", "10 rupees"; "" none)
    static std::string cost(const std::string& d) {
        for (const char* unit : {" rubis", " rupees"})
            for (size_t at = d.find(unit); at != std::string::npos; at = d.find(unit, at + 1)) {
                size_t b = at;
                while (b > 0 && d[b - 1] >= '0' && d[b - 1] <= '9') b--;
                if (b < at) return d.substr(b, at - b) + unit;
            }
        return {};
    }
    /// The detail to its first ':', ';' or '('
    static std::string first_clause(const std::string& d) {
        std::string s = d.substr(0, d.find_first_of(":;("));
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }
    void build() {
        entries_.clear();
        if (loaded_) {
            const int cur = current();
            const auto in_scope = [&](const Line& l) { return show_ == kAll || l.chapter <= cur; };
            const auto shown = [&](const Line& l) {
                return in_scope(l) && (show_ == kAll || (show_ == kLeft ? !l.done : l.doable));
            };
            // (the story: its next two steps not done, what is feasible first)
            std::vector<int> story;
            for (int i = 0; i < track_.lines(); i++)
                if (track_.line(i).place == "Story" && in_scope(track_.line(i)) && !track_.line(i).done) story.push_back(i);
            std::stable_sort(story.begin(), story.end(), [&](int a, int b) {
                return std::make_tuple(!track_.line(a).doable, track_.line(a).chapter) < std::make_tuple(!track_.line(b).doable, track_.line(b).chapter);
            });
            if (story.size() > 2) story.resize(2);
            if (!story.empty()) {
                entries_.push_back({Entry::kHeading, 0, {}});
                for (int i : story) entries_.push_back({Entry::kLine, i, {}});
            }
            // (the areas, Link's first, then those with something feasible, then the story's order)
            struct Area {
                std::string key;
                int feasible = 0;
                std::vector<int> lines;
            };
            std::vector<Area> areas;
            for (int i = 0; i < track_.lines(); i++) {
                const Line& l = track_.line(i);
                if (l.place == "Story" || !in_scope(l)) continue;
                auto a = std::find_if(areas.begin(), areas.end(), [&](const Area& x) { return x.key == l.area; });
                if (a == areas.end()) a = areas.insert(areas.end(), Area{l.area, 0, {}});
                a->feasible += l.doable;
                if (shown(l)) a->lines.push_back(i);
            }
            std::stable_sort(areas.begin(), areas.end(), [&](const Area& x, const Area& y) {
                return std::make_tuple(x.key != here_, x.feasible == 0, area_rank(x.key)) <
                       std::make_tuple(y.key != here_, y.feasible == 0, area_rank(y.key));
            });
            for (Area& a : areas) {
                if (a.lines.empty()) continue;
                std::stable_sort(a.lines.begin(), a.lines.end(), [&](int i, int j) {
                    const Line &x = track_.line(i), &y = track_.line(j);
                    return std::make_tuple(kind_rank(x.kind), !(x.done || x.doable), x.chapter) <
                           std::make_tuple(kind_rank(y.kind), !(y.done || y.doable), y.chapter);
                });
                entries_.push_back({Entry::kHeading, 0, a.key});
                for (int i : a.lines) entries_.push_back({Entry::kLine, i, {}});
            }
        }
        built_ = true;
        // (the line selected stays selected; gone from the list, the first line, or none)
        sel_ = -1;
        for (int r = 0; r < (int)entries_.size() && sel_ < 0; r++)
            if (entries_[r].kind == Entry::kLine && entries_[r].index == sel_line_) sel_ = r;
        for (int r = 0; r < (int)entries_.size() && sel_ < 0; r++)
            if (entries_[r].kind == Entry::kLine) sel_ = r;
        sel_line_ = sel_ >= 0 ? entries_[sel_].index : -1;
    }

    Track track_;
    bool loaded_ = false, built_ = false, read_once_ = false;
    int64_t last_ = 0;
    int status_ = -1, lang_ = 1;
    std::string here_;
    Show show_ = kFeasible;
    std::vector<Entry> entries_;
    int sel_ = -1, sel_line_ = -1;
};

} // namespace mkwvk::progress_tab
