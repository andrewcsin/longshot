// The Insert menu's New Game+ rows (#1633), on the Gameplay tab after Skip opening: New Game+ itself (turning it on asks
// first and makes this save New Game+ for good: vk_menu.cpp set_row's warning, ngplus_sync; Off is then locked), its difficulty, and Record
// New Game+ gear. Their status line is the game side's reports (host/oot_ngplus.c, gpu/vk/oot_ngplus.h);
// docs/dev/reference/new-game-plus.md has the rules.
#include "menu_module.h"

#include "menu/ngplus.h"
#include "oot_ngplus.h"

#include <atomic>
#include <string>

namespace mkwvk {

std::atomic<int> ngplus_cycle{0}, ngplus_active{0}, ngplus_run{0}, ngplus_best{0}, ngplus_result{0}, ngplus_action{0};
std::atomic<int> ngplus_split{0}, ngplus_split_time{0}, ngplus_split_best{0};
std::atomic<int> ngplus_locked{0};
bool ngplus_is_locked() { return ngplus_locked.load(std::memory_order_relaxed) != 0; }

namespace {
const char* tx_ngplus(int v) { return ngplus_is_locked() ? "On, for good" : v ? "On" : "Off"; }
// (host/oot_ngplus.c hos_ngplus_damage_step)
const char* tx_ngplus_hero(int v) {
    static const char* const names[] = {"Auto", "Normal", "Double", "Quadruple"};
    return names[v >= 0 && v < 4 ? v : 0];
}
#define NGPLUS_DUNGEON_NAME(map, name) name,
const char* const ngplus_dungeons[] = {OOT_NGPLUS_DUNGEONS(NGPLUS_DUNGEON_NAME)};
std::string ngplus_hms(int seconds) {
    char t[32];
    snprintf(t, sizeof t, "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60);
    return t;
}
/// The New Game+ rows' line: what is recorded, the file being played, the times; after a press, what came of it
const char* ngplus_status() {
    static thread_local std::string said;   // (the menu's thread and the control bridge's)
    const int cycle = ngplus_cycle.load(std::memory_order_relaxed), active = ngplus_active.load(std::memory_order_relaxed);
    const int run = ngplus_run.load(std::memory_order_relaxed), best = ngplus_best.load(std::memory_order_relaxed);
    switch (ngplus_result.load(std::memory_order_relaxed)) {
    case OOT_NGPLUS_RESULT_NOT_CLEARED: return "Not recorded: Ganon's Castle's barriers are not cleared on this file.";
    case OOT_NGPLUS_RESULT_NO_FILE: return "Not recorded: load a file first.";
    case OOT_NGPLUS_RESULT_WRITE_FAILED: return "Not done: user/ngplus.json could not be written.";
    case OOT_NGPLUS_RESULT_NO_CLEAR:
        return "Not turned on: no finished game is recorded. Turn it on with your finished save loaded (the one at Ganon's "
               "Castle, its barriers cleared).";
    case OOT_NGPLUS_RESULT_BACKUP_FAILED: return "Not turned on: your save could not be backed up, so it was left as it is.";
    default: break;
    }
    if (cycle < 0 || ngplus_result.load(std::memory_order_relaxed) == OOT_NGPLUS_RESULT_UNREADABLE)
        return "user/ngplus.json is not New Game+'s record: it is left as it is, and nothing is carried until it is moved away.";
    const bool locked = ngplus_is_locked();
    if (!locked && opts.ngplus) return "Turns on when your save is loaded.";
    if (cycle == 0) return "No clear recorded yet. Turn New Game+ on with your finished save loaded.";
    said = "Clears recorded: " + std::to_string(cycle) + ".";
    if (locked) said += " This save is New Game+ for good; its backup from before is in user/ngplus-backup.";
    if (active > 0) said += " Playing New Game+ " + std::to_string(active) + ", this run " + ngplus_hms(run) + ".";
    if (best > 0) said += " Best run: " + ngplus_hms(best) + ".";
    const int split = ngplus_split.load(std::memory_order_relaxed);
    if (active > 0 && split > 0 && split <= OOT_NGPLUS_DUNGEON_COUNT) {
        const int split_best = ngplus_split_best.load(std::memory_order_relaxed);
        said += std::string(" Split: ") + ngplus_dungeons[split - 1] + " at " +
                ngplus_hms(ngplus_split_time.load(std::memory_order_relaxed)) +
                (split_best > 0 ? " (best " + ngplus_hms(split_best) + ")." : ".");
    }
    return said.c_str();
}
/// The status line now (variant -1), or the longest it can be, so the help box keeps its height
const char* hn_ngplus(int, int variant) {
    if (variant < 0) return ngplus_status();
    return variant == 0 ? "Clears recorded: 999. This save is New Game+ for good; its backup from before is in user/ngplus-backup. "
                          "Playing New Game+ 999, this run 999:59:59. Best run: 999:59:59. Split: "
                          "Gerudo Training Ground at 999:59:59 (best 999:59:59)."
         : variant == 1 ? "user/ngplus.json is not New Game+'s record: it is left as it is, and nothing is carried until it is moved away."
                        : nullptr;
}
} // namespace

MENU_MODULE(ngplus) {
    menu::tab("gameplay")
        .row({.key = "new_game+",
              .label = "New Game+",
              .help = "Makes this save New Game+, for good: it's backed up first. A finished save waits for your next new game; any "
                      "other gets the hearts, wallet and rupees you finished with now. Bigger bags come when the story gives the bag. "
                      "No story item, song or event is ever given.",
              .kind = menu::Kind::Toggle,
              .value = &opts.ngplus,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              // (Off refused once this save is New Game+; turning it on asks first: vk_menu.cpp set_row)
              .locked = [] { return ngplus_is_locked() ? "This save is New Game+ for good: only restoring its backup goes back." : nullptr; },
              .text = [](int v) { return std::string(tx_ngplus(v)); },
              .hint = hn_ngplus}, menu::before("bug_report").order(610))
        .row({.key = "new_game+_difficulty",
              .label = "New Game+ difficulty",
              .help = "How much health Link loses from a hit on a New Game+ file. Auto doubles it at New Game+ 1 and quadruples it "
                      "after. The Debug tab's Damage taken, when not Normal, takes priority.",
              .value = &opts.ngplus_hero,
              .lo = 0, .hi = 3,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_ngplus_hero(v)); },
              .hint = hn_ngplus}, menu::before("bug_report").order(620))
        .row({.key = "record_new_game+_gear",
              .label = "Record New Game+ gear",
              .help = "Records the gear of the file you are playing for your next new file, if Ganon's Castle's barriers are cleared "
                      "on it. New Game+ does this itself during the ending; use this for a file finished before New Game+ was on (the "
                      "game goes back to the save made before the final battle).",
              .kind = menu::Kind::Action,
              .choices = {"Record"},
              .text = [](int) { return std::string("Record"); },
              .hint = hn_ngplus,
              .on_activate = [] { ngplus_result.store(0), ngplus_action.store(1); },
              .verb = "Record"}, menu::before("bug_report").order(630));
}

} // namespace mkwvk
