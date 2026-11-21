/* The Insert menu's rows that take a restart (vk_menu.cpp: GPU device, Output resolution, Profile, Aspect ratio,
   Robust buffers), as plain code: which of them differ from what the game started with, whether closing the menu asks to
   restart, and the rows' names as the menu lists them; and for the Mods tab, which mods a restart would switch (and which
   of them have code that waits for a build), and the forms the "Restart needed" line can take. No Vulkan, no menu: tests/test_menu_restart.cpp checks it. */
#pragma once

#include <string>
#include <vector>

namespace mkwvk::menu_restart {

constexpr int kMax = 16;   // (rows that take a restart: the menu has ten; a row past kMax would have no slot)

struct State {
    int n = 0;
    int start[kMax] = {};      // each row's value at the start: what runs
    int declined[kMax] = {};   // the values when the player last chose Later
    bool later = false;        // Later was chosen, and nothing has changed since

    /// A row that takes a restart, with the value the game started with: its slot
    int add(int start_value) {
        if (n >= kMax) return -1;
        start[n] = start_value;
        return n++;
    }
    /// The slot's start value again (the GPU row's, once the cards are counted)
    void restart_value(int slot, int start_value) {
        if (slot >= 0 && slot < n) start[slot] = start_value;
    }
    /// The rows (a bit a slot) whose value now differs from the start's: a restart is pending while it is not 0. A row
    /// changed back to its start value is no longer pending
    unsigned pending(const int* now) const {
        unsigned m = 0;
        for (int i = 0; i < n; i++)
            if (now[i] != start[i]) m |= 1u << i;
        return m;
    }
    /// After any change of a row: a value other than the ones Later was chosen for asks again at the next close (even if
    /// it is changed back to them later)
    void note(const int* now) {
        if (!later) return;
        for (int i = 0; i < n; i++)
            if (now[i] != declined[i]) later = false;
    }
    /// Closing the menu: ask to restart when something is pending, unless Later was chosen for the same values
    bool ask(const int* now) {
        note(now);
        return pending(now) && !later;
    }
    /// Later: the settings stay saved for the next start, and the same choice is not asked about again
    void choose_later(const int* now) {
        later = true;
        for (int i = 0; i < n; i++) declined[i] = now[i];
    }
};

/// The names of the rows in mask (a bit a slot, names[slot]), in slot order: "A, B" with sep ", ", the last one after
/// last ("A, B and C" with last " and ")
inline std::string names(const char* const* names, int n, unsigned mask, const char* sep = ", ", const char* last = ", ") {
    std::string s;
    int left = 0;
    for (int i = 0; i < n; i++) left += (mask >> i) & 1;
    for (int i = 0; i < n; i++) {
        if (!((mask >> i) & 1)) continue;
        if (!s.empty()) s += left == 1 ? last : sep;
        s += names[i];
        left--;
    }
    return s;
}

/// (the Mods tab) A mod as the restart texts need it: what the host calls it (a manifest mod's id, an emulator mod's folder
/// name: what it is matched by), whether it is on, and whether, switched so, it has code a restart does not switch (the
/// host's mod_build: code not built in yet, or built in for good; a restart applies the rest). live: its switch takes effect
/// at once (the host's mod_live: a script mod, started and stopped while the game runs), so a restart has nothing of it to
/// apply. label: what the texts say for it, its manifest's name as the Mods tab shows it ("" its name)
struct Mod {
    std::string name;
    bool on;
    bool build = false;
    bool live = false;
    std::string label = {};
};

/// What a restart would change in the mods
struct ModChanges {
    std::vector<std::string> switched;   // a text a mod whose switch is not the start's, in the list's order now
    bool moved = false;                  // the mods' order is not the start's
    int build = 0;                       // of switched, those whose code waits for a build (Mod::build)
};
/// The mods as they are now against the mods as the game started: a mod whose switch differs as "<label> (<on>)" or
/// "<label> (<off>)", "<label> (<on>, <build>)" when its code waits for a build (now's Mod::build, a build given; now's
/// Mod::label, its name when it has none), and whether the order differs (by their names). A live mod (Mod::live) is never switched here: its switch applied when it was made
inline ModChanges mod_changes(const std::vector<Mod>& start, const std::vector<Mod>& now, const char* on, const char* off,
                              const char* build = nullptr) {
    ModChanges out;
    out.moved = start.size() != now.size();
    for (size_t i = 0; i < now.size(); i++) {
        if (i < start.size() && start[i].name != now[i].name) out.moved = true;
        for (const Mod& s : start) {
            if (s.name != now[i].name || s.on == now[i].on || now[i].live) continue;
            const bool waits = now[i].build && build;
            const std::string& said = now[i].label.empty() ? now[i].name : now[i].label;
            out.switched.push_back(said + " (" + (now[i].on ? on : off) + (waits ? std::string(", ") + build : "") + ")");
            out.build += waits;
        }
    }
    return out;
}

/// The first n of items as names() joins the rows': "A, B" with sep ", ", the last one after last ("A, B and C" with last
/// " and ")
inline std::string list(const std::vector<std::string>& items, size_t n, const char* sep = ", ", const char* last = ", ") {
    std::string s;
    if (n > items.size()) n = items.size();
    for (size_t i = 0; i < n; i++) {
        if (i) s += i + 1 == n ? last : sep;
        s += items[i];
    }
    return s;
}

/// The mods' part of the "Restart needed" line, as line_forms takes it: named, the fuller form (one mod's switch by name, or
/// the order alone), and counted (counted: "2 mods", made by the menu in its language). The order, when it changed with
/// switches, comes after them in both ("Music (Off), the mods' order", "2 mods, the mods' order"): one mod and a new order
/// is not just "1 mod". Empty texts when the mods did not change
struct ModsPart {
    std::string named, counted;
};
inline ModsPart mods_part(const ModChanges& ch, const std::string& counted, const std::string& order, const char* sep = ", ") {
    ModsPart p;
    if (ch.switched.empty()) {
        if (ch.moved) p.named = order;
        return p;
    }
    const std::string tail = ch.moved ? sep + order : "";
    if (ch.switched.size() == 1) p.named = ch.switched[0] + tail;
    p.counted = counted + tail;
    return p;
}

/// The forms the "Restart needed" line can take, the fullest first: the menu shows the first that fits its width. The rows
/// by name, then fewer of them by name and the rest counted ("A and 2 more"), then none by name (rows_counted, "3
/// settings"); after the rows, the mods' part: mods_named when there is one (one mod's switch, or the order), then
/// mods_counted ("2 mods"). An empty text is a part that is not there
inline std::vector<std::string> line_forms(const std::vector<std::string>& rows, const std::string& rows_counted,
                                           const std::string& mods_named, const std::string& mods_counted,
                                           const char* and_ = " and ", const char* more = " more", const char* sep = ", ") {
    std::vector<std::string> out;
    for (size_t keep = rows.size() + 1; keep-- > 0;) {
        const std::string r = keep == rows.size() ? list(rows, keep, sep, sep)
                              : keep ? list(rows, keep, sep, sep) + and_ + std::to_string(rows.size() - keep) + more : rows_counted;
        bool mods = false;
        for (const std::string* m : {&mods_named, &mods_counted}) {
            if (m->empty()) continue;
            out.push_back(r.empty() ? *m : r + sep + *m);
            mods = true;
        }
        if (!mods) out.push_back(r);
    }
    return out;
}

} // namespace mkwvk::menu_restart
