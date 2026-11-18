// (longshot) The states of what the game's programs need loaded (vk_programs.cpp), and nothing of Vulkan: tests/test_program_life.py.
//
// The game makes a program (gives it its shaders), draws with it some time later, and frees it. What the renderer keeps for a
// program is a unit: the kept program variants of those stages and the pipelines the lists name for them. Several of the game's
// programs can have the same stages, and so share one unit.
//
//   create  ->  Created  (the game made a program of these stages; nothing loaded)
//   queue   ->  Loading  (a background job loads the unit from what the prepare kept)
//   loaded  ->  Ready    (variants and pipelines in memory; a draw finds them)
//   release ->  Released (the game freed every program of the unit and it was let go; made again as Created by the next create)
//
// A first draw or dispatch asks use(): Ready draws at once, Loading makes the job urgent and waits for it, anything else (nothing
// was prepared for these stages, or the create call was never seen) takes the first-use path there was before. Nothing here
// translates or compiles: a unit is only ever loaded from prepared data.
//
// Release (phase C) is by count, not by time: only units every program of which the game has freed, only the excess above a
// threshold, the longest freed first, and never one that was loaded and not drawn yet (the game made it for something it has not
// shown: letting it go early is a reload for nothing).
//
// stock() counts what the table holds, as a log line (stock_lines, the census of vk_programs.cpp) and nothing else: it changes
// no state and nothing reads what it counts. It says how much of what the loads made the game has freed, and how much of that the
// rule above would pick.
#pragma once

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace program_life {
enum class State : uint8_t { Created, Loading, Ready, Released };
enum class Use : uint8_t { Ready, Wait, Miss };

/// What the load of a unit made and read: the programs it kept, the pipelines it made ahead of their first draw (graphics kept
/// ready, and compute pipelines), and the bytes it read from the program cache and the pipeline notes (not the memory they take:
/// the driver's share of a module or a pipeline cannot be read from here)
struct Held {
    uint64_t programs = 0, pipelines = 0, bytes = 0;
    Held& operator+=(const Held& o) {
        programs += o.programs, pipelines += o.pipelines, bytes += o.bytes;
        return *this;
    }
};

/// The game's presents that a unit freed so long ago is counted by (stock): one second, ten seconds and a minute at 60 a second
inline constexpr size_t kAges = 3;
inline constexpr uint64_t kAgePresents[kAges] = {60, 600, 3600};

struct Unit {
    State state = State::Created;
    bool prepared = false;    // (the prepare kept something for these stages: there is a job to run)
    bool drawn = false;       // (a draw or dispatch used it since it was loaded)
    uint32_t live = 0;        // (the game's programs of these stages not freed yet)
    uint64_t freed_at = 0;    // (the order of the free call that left it with none: lower is longer ago)
    uint64_t freed_present = 0;   // (the game's presents at that free call; 0 where the caller gave none)
    uint64_t loads = 0;       // (times loaded: more than one is a reload after a release)
    Held held;                // (what its last load made and read)
};

/// What a census of the table counts (Table::stock)
struct Stock {
    size_t units = 0, created = 0, loading = 0, ready = 0, released = 0;   // (units by state)
    size_t programs_alive = 0;      // (the game's programs not freed)
    uint64_t freed_programs = 0;    // (the game's free calls that reached a program of a unit, since the start)
    size_t ready_in_use = 0;        // (ready units the game still has a program of)
    size_t ready_freed = 0;         // (ready units the game freed every program of: what a release at the free call would give back)
    size_t freed_drawn = 0, freed_undrawn = 0;   // (of those: used by a draw or dispatch since loaded, or never)
    size_t rule = 0;                // (the units release_candidates(keep) names)
    size_t freed_for[kAges]{};      // (of ready_freed: freed at least kAgePresents[i] presents ago)
    uint64_t remade = 0;            // (create calls that found a ready unit with every program freed: a release at the free call
                                    // would have loaded it again) ...
    uint64_t remade_within[kAges + 1]{};   // ... by the presents between the free and the create: under kAgePresents[i], or longer
    Held ready_held, freed_held, rule_held, freed_for_held[kAges];
};

class Table {
public:
    /// The game made program serial with the stages unit names; prepared: the prepare kept something for them. at: the game's
    /// presents now (0: not given; only the census's ages read it).
    /// True: a load is to be queued (the caller calls loading(), then loaded() when the job is done)
    bool create(uint64_t serial, uint64_t unit, bool prepared, uint64_t at = 0) {
        // (a serial given other shaders without a free call between: the old stages' unit loses it)
        bool same = false;   // (the same stages again: not a unit the game had freed)
        if (const auto old = serials_.find(serial); old != serials_.end()) same = old->second == unit, drop(old->second, at);
        serials_[serial] = unit;
        Unit& u = units_[unit];
        if (!same && !u.live && u.freed_at && u.state == State::Ready) {   // (made again after the game freed every program of it)
            const uint64_t gap = at > u.freed_present ? at - u.freed_present : 0;
            size_t bucket = 0;
            while (bucket < kAges && gap >= kAgePresents[bucket]) bucket++;
            remade_within_[bucket]++;
        }
        u.live++;
        u.prepared = u.prepared || prepared;
        if (u.state == State::Released) u.state = State::Created;
        return u.state == State::Created && u.prepared;
    }
    /// A job for the unit is queued or running
    void loading(uint64_t unit) {
        if (const auto it = units_.find(unit); it != units_.end() && it->second.state == State::Created) it->second.state = State::Loading;
    }
    /// The unit's job ended. ok: what it loaded is in memory (not ok: nothing is, and a draw takes the first-use path); held: what
    /// the job made and read
    void loaded(uint64_t unit, bool ok, const Held& held = {}) {
        const auto it = units_.find(unit);
        if (it == units_.end() || it->second.state != State::Loading) return;
        Unit& u = it->second;
        u.state = ok ? State::Ready : State::Created;
        u.prepared = u.prepared && ok;   // (a job that failed is not queued again by the next create)
        u.drawn = false;
        u.loads += ok;
        u.held = ok ? held : Held{};
    }
    /// A draw or dispatch uses the unit for the first time since it was loaded
    Use use(uint64_t unit) {
        const auto it = units_.find(unit);
        if (it == units_.end()) return Use::Miss;
        Unit& u = it->second;
        if (u.state == State::Loading) return Use::Wait;
        if (u.state != State::Ready) return Use::Miss;
        u.drawn = true;
        return Use::Ready;
    }
    /// The unit of a program the game made (0: no create call was seen for that serial)
    uint64_t unit_of(uint64_t serial) const {
        const auto it = serials_.find(serial);
        return it == serials_.end() ? 0 : it->second;
    }
    /// The game freed program serial (or gave it other shaders). at: the game's presents now (0: not given)
    void free(uint64_t serial, uint64_t at = 0) {
        const auto it = serials_.find(serial);
        if (it == serials_.end()) return;
        freed_programs_++;
        drop(it->second, at);
        serials_.erase(it);
    }
    /// The units to let go now: Ready, every program of theirs freed, drawn since they were loaded; only as many as there are
    /// such units above keep, the longest freed first. The caller releases each and calls released()
    std::vector<uint64_t> release_candidates(size_t keep) const {
        std::vector<std::pair<uint64_t, uint64_t>> freed;   // (freed_at, unit)
        for (const auto& [id, u] : units_)
            if (releasable(u)) freed.push_back({u.freed_at, id});
        std::vector<uint64_t> out;
        if (freed.size() <= keep) return out;
        // (the oldest first: a partial sort of the excess)
        const size_t excess = freed.size() - keep;
        std::partial_sort(freed.begin(), freed.begin() + (std::ptrdiff_t)excess, freed.end());
        for (size_t i = 0; i < excess; i++) out.push_back(freed[i].second);
        return out;
    }
    /// The unit was let go: a later create loads it again, from prepared data
    void released(uint64_t unit) {
        const auto it = units_.find(unit);
        if (it == units_.end() || it->second.state != State::Ready || it->second.live) return;
        it->second.state = State::Released;
        it->second.drawn = false;
    }
    const Unit* find(uint64_t unit) const {
        const auto it = units_.find(unit);
        return it == units_.end() ? nullptr : &it->second;
    }
    size_t units() const { return units_.size(); }
    size_t programs() const { return serials_.size(); }
    size_t count(State s) const {
        size_t n = 0;
        for (const auto& kv : units_) n += kv.second.state == s;
        return n;
    }
    /// What the table holds now, for the census; changes nothing. keep: the release rule's threshold (rule and rule_held count what
    /// release_candidates(keep) names); at: the game's presents now (the ages of the freed units are counted from it)
    Stock stock(size_t keep, uint64_t at) const {
        Stock s;
        s.units = units_.size(), s.programs_alive = serials_.size(), s.freed_programs = freed_programs_;
        for (size_t i = 0; i <= kAges; i++) s.remade_within[i] = remade_within_[i], s.remade += remade_within_[i];
        for (const auto& kv : units_) {
            const Unit& u = kv.second;
            (u.state == State::Created ? s.created : u.state == State::Loading ? s.loading : u.state == State::Ready ? s.ready : s.released)++;
            if (u.state != State::Ready) continue;
            s.ready_held += u.held;
            if (u.live) {
                s.ready_in_use++;
                continue;
            }
            s.ready_freed++, s.freed_held += u.held;
            (releasable(u) ? s.freed_drawn : s.freed_undrawn)++;
            for (size_t i = 0; i < kAges; i++)
                if (at >= u.freed_present && at - u.freed_present >= kAgePresents[i]) s.freed_for[i]++, s.freed_for_held[i] += u.held;
        }
        for (const uint64_t id : release_candidates(keep)) s.rule++, s.rule_held += units_.at(id).held;
        return s;
    }

private:
    /// What release_candidates takes (and stock counts as drawn): ready, every program freed, drawn since it was loaded
    static bool releasable(const Unit& u) { return u.state == State::Ready && !u.live && u.drawn; }
    void drop(uint64_t unit, uint64_t at) {
        const auto it = units_.find(unit);
        if (it == units_.end() || !it->second.live) return;
        if (!--it->second.live) it->second.freed_at = ++clock_, it->second.freed_present = at;
    }
    std::unordered_map<uint64_t, uint64_t> serials_;   // program serial -> unit
    std::unordered_map<uint64_t, Unit> units_;
    uint64_t clock_ = 0;
    uint64_t freed_programs_ = 0;
    uint64_t remade_within_[kAges + 1]{};
};

/// What the loader keeps beside the table that the census prints with it (vk_programs.cpp reads them)
struct Lists {
    long long variants = -1, keys = -1;   // (the program variants and keys in the programs' lists; -1: not read, the lock was busy)
    long long pipelines_built = 0;        // (pipelines built or made from a cache since the start, of every kind)
};

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
inline std::string text(const char* fmt, ...) {
    char b[768];
    std::va_list a;
    va_start(a, fmt);
    const int n = std::vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    return std::string(b, n > 0 ? std::min<size_t>((size_t)n, sizeof b - 1) : 0);
}
inline double mb(uint64_t bytes) { return bytes / 1048576.0; }

/// The census as three log lines, each short of the log's 1,000 characters. tracked: first draws are noted (RX_VK_LOG_PROGRAM_LIFE=1),
/// so that "drawn", and what the release rule would pick, mean something; without it no unit is ever drawn
inline std::vector<std::string> stock_lines(const char* when, const Stock& s, bool tracked, const Lists& l) {
    std::vector<std::string> out;
    const std::string drawn = tracked ? text(" (%zu drawn since loaded, %zu never drawn)", s.freed_drawn, s.freed_undrawn)
                                      : std::string(" (first draws are not noted: RX_VK_LOG_PROGRAM_LIFE=1 notes them)");
    const std::string lists = l.variants < 0 ? std::string("not read (the lock was busy)")
                                             : text("%lld program variants of %lld keys", l.variants, l.keys);
    out.push_back(text("vk: shader stock (%s) units: %zu (%zu ready, %zu loading, %zu with nothing loaded, %zu released); the game holds "
                       "%zu programs and has freed %llu; of the ready units the game holds a program of %zu and has freed every program of "
                       "%zu%s; the lists hold %s, and %lld pipelines were built or made from a cache since the start",
                       when, s.units, s.ready, s.loading, s.created, s.released, s.programs_alive, (unsigned long long)s.freed_programs,
                       s.ready_in_use, s.ready_freed, drawn.c_str(), lists.c_str(), l.pipelines_built));
    const std::string rule = tracked ? text("%zu units (%llu programs, %llu pipelines, %.1f MB)", s.rule, (unsigned long long)s.rule_held.programs,
                                            (unsigned long long)s.rule_held.pipelines, mb(s.rule_held.bytes))
                                     : std::string("not known");
    out.push_back(text("vk: shader stock (%s) held: ready units hold %llu programs, %llu pipelines, %.1f MB read from the caches; of them "
                       "the units the game freed every program of: %llu programs, %llu pipelines, %.1f MB; the release rule with nothing kept "
                       "back would pick %s; freed at least %llu presents ago: %zu units (%.1f MB), %llu: %zu (%.1f MB), %llu: %zu (%.1f MB)",
                       when, (unsigned long long)s.ready_held.programs, (unsigned long long)s.ready_held.pipelines, mb(s.ready_held.bytes),
                       (unsigned long long)s.freed_held.programs, (unsigned long long)s.freed_held.pipelines, mb(s.freed_held.bytes),
                       rule.c_str(), (unsigned long long)kAgePresents[0], s.freed_for[0], mb(s.freed_for_held[0].bytes),
                       (unsigned long long)kAgePresents[1], s.freed_for[1], mb(s.freed_for_held[1].bytes), (unsigned long long)kAgePresents[2],
                       s.freed_for[2], mb(s.freed_for_held[2].bytes)));
    out.push_back(text("vk: shader stock (%s) remade: create calls that found a ready unit the game had freed every program of (a "
                       "release at the free call would have loaded it again): %llu in all; within %llu presents of the free %llu, within %llu "
                       "%llu, within %llu %llu, later %llu",
                       when, (unsigned long long)s.remade, (unsigned long long)kAgePresents[0], (unsigned long long)s.remade_within[0],
                       (unsigned long long)kAgePresents[1], (unsigned long long)s.remade_within[1], (unsigned long long)kAgePresents[2],
                       (unsigned long long)s.remade_within[2], (unsigned long long)s.remade_within[3]));
    return out;
}

} // namespace program_life
