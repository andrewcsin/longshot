"""The Debug tab's Inventory page while the game takes no actions (#2980): gpu/vk/vk_menu.cpp's page, its edits' way to the
game (menu_take_cheat_action, which game/oot_tools.c's oot_update_player_cheats asks once an update of Link's).

Link does not update while the game's own pause menu is open, so the game takes none of the Debug tab's actions there. The
page kept one action: Enter or A on a locked card left it Locked (nothing taken, no count back), and of several edits made
there only the last reached the game once play went on; the others were lost. Seen in the game (Windows, a player's save):
with the pause screen open under the Insert menu, Enter and A on the Lens of Truth's card did nothing; closing the pause
screen applied one Unlock.

The page's own code is cut out of vk_menu.cpp (its items, its state and its edits' wait; menu_tick's Inventory branch;
menu_take_cheat_action) and run with the keys pressed while the game asks for nothing, then as play goes on: every edit
reaches the game, an item at a time, in the order entered (two masks share a slot, so the last entered is the one held); a second Enter on the same card takes its Unlock back; an amount's changes
add up; the tools' own action (a teleport) still goes first; a return to the title screen (game/oot_sites.c's button wait
on Title_00, told to the menu's menu_option_set) drops the edits still waiting, so the next save loaded gets none; and while
edits wait with the game not asking, the page says
so (inventory_waiting). No game, no GPU.

    python -I -B tests/test_debug_inventory_wait.py [--cxx c++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "game/oot_cheat_items.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
static int64_t clock_ns = 1000000000LL;
static int64_t prof_now() { return clock_ns; }
struct TeleportSection { const char* name; int first; };
struct MkwVkPointer { int x; };
static std::atomic<bool> open_now{true};
static int page = 4;
static std::atomic<int> cheat_action{0};
// PAGE_CODE
static void inventory_mouse(const MkwVkPointer&, int, int, bool*, bool&) {}
static bool menu_refresh = false;
#ifndef OOT_CHEAT_TITLE_ID
#define OOT_CHEAT_TITLE_ID 4091   // (main: no such report; the site below tells no one)
#endif
static void menu_option_set(int id, int value);
static void rx_option_set(int id, int value) { menu_option_set(id, value); }   // (host/rx_backend.c: straight to the menu)
// (game/oot_sites.c's button wait over a guest memory of a node, its ScreenName input and the name)
struct Ctx { uint64_t x[32]; };
#define A64_NOESC
static unsigned char guest[0x1000];
static uint64_t recomp_load64(Ctx *, uint64_t a) { uint64_t v; std::memcpy(&v, guest + a, 8); return v; }
static unsigned char recomp_load8(Ctx *, uint64_t a) { return guest[a]; }
static int hos_oot_autoload_watching(void) { return 0; }
static void hos_oot_autoload_wait(const char *) {}
// SITE_CODE
static void menu_option_set(int id, int value) {
    (void)id, (void)value;
    // TITLE_CODE
}
/* a screen starts waiting for a button: the game's button wait site, as the lift calls it */
static void button_wait(const char *screen) {
    const uint64_t node = 0x100, input = 0x200, text = 0x300;
    std::memcpy(guest + node + OOT_BUTTON_WAIT_SCREEN, &input, 8);
    std::memcpy(guest + input, &text, 8);
    std::strcpy((char *)guest + text, screen);
    Ctx c{};
    c.x[0] = node;
    hos_site_menu_button_wait(&c);
}
// TAKE_CODE
static void tick(bool* press, bool tab_left = false, bool tab_right = false) {
    const bool mouse = false;
    MkwVkPointer ptr{0};
    int mx = 0, my = 0;
    bool changed = false;
    (void)changed;
    if (false) {   // (the cut begins with the } that closes this: "} else if (open_now.load() && page == 4) {")
    // BRANCH_CODE
}
static void key(int k) { bool press[20] = {}; press[k] = true; tick(press); }
enum { UP = 1, DOWN = 2, LEFT = 3, RIGHT = 4, BACK = 5, CONFIRM = 7 };
static int item(const char *label) {
    for (int i = 0; i < kItems; i++) if (!std::strcmp(item_names[i], label)) return i;
    std::fprintf(stderr, "FAIL: no item %s\n", label);
    std::exit(1);
}
static void choose(int i) { item_choice = i, inventory_amount = false; }
/* play goes on: the game asks once an update until nothing is left (the menu's action, then an edit an update) */
static std::vector<int> play() {
    std::vector<int> taken;
    for (int a; (a = menu_take_cheat_action()) != 0;) taken.push_back(a), clock_ns += 16000000LL;
    return taken;
}
static int op(int i, int o) { return OOT_CHEAT_ITEM_ACTION + i * 256 + o; }
int main() {
    for (auto& count : item_counts) count.store(0);
    const int lens = item("Lens of Truth"), bow = item("Fairy Bow"), bombs = item("Bombs");
    CHECK(!item_kinds[lens] && !item_kinds[bow] && item_kinds[bombs]);
    // the game's pause menu open: Unlock the Lens, then the Bow, then Bombs +2; nothing is taken meanwhile
    choose(lens), key(CONFIRM);
    choose(bow), key(CONFIRM);
    choose(bombs), key(CONFIRM), key(RIGHT), key(RIGHT), key(CONFIRM);
    clock_ns += 2000000000LL;
    const std::vector<int> taken = play();
    int lens_n = 0, bow_n = 0, bombs_sum = 0, other = 0;
    for (int a : taken) {
        if (a == op(lens, 200)) lens_n++;
        else if (a == op(bow, 200)) bow_n++;
        else if ((a - OOT_CHEAT_ITEM_ACTION) / 256 == bombs && (a - OOT_CHEAT_ITEM_ACTION) % 256 < 128)
            bombs_sum += (a - OOT_CHEAT_ITEM_ACTION) % 256 - 64;
        else other++;
    }
    if (lens_n != 1 || bow_n != 1 || bombs_sum != 2 || other) {
        std::fprintf(stderr, "FAIL: edits made while the game took none (its pause menu open): Lens Unlock x%d, Bow Unlock x%d, "
                     "Bombs %+d, other %d reached the game once play went on (want 1, 1, +2, 0)\n", lens_n, bow_n, bombs_sum, other);
        return 1;
    }
    CHECK(taken.size() == 3);
    // in the order entered, not the table's (Bombs, the Fairy Bow, then the Lens there)
    if (taken[0] != op(lens, 200) || taken[1] != op(bow, 200) || taken[2] != op(bombs, 64 + 2)) {
        std::fprintf(stderr, "FAIL: edits reached the game out of the order entered (Lens, Bow, Bombs +2): %d %d %d\n",
                     taken[0], taken[1], taken[2]);
        return 1;
    }
    // two masks while paused, the table's later one first: a mask's Unlock returns the mask held, so the one held after must
    // be the last entered (Keaton Mask), as when each is unlocked in play
    const int truth = item("Mask of Truth"), keaton = item("Keaton Mask");
    CHECK(keaton < truth);
    choose(truth), key(CONFIRM);
    choose(keaton), key(CONFIRM);
    const std::vector<int> masks = play();
    if (masks.size() != 2 || masks[0] != op(truth, 200) || masks[1] != op(keaton, 200)) {
        std::fprintf(stderr, "FAIL: Mask of Truth then Keaton Mask, unlocked while paused, reached the game as %d, %d (want Truth, "
                     "then Keaton: the mask held after is the last one entered)\n", masks.size() > 0 ? masks[0] : 0,
                     masks.size() > 1 ? masks[1] : 0);
        return 1;
    }
    // a second Enter on a card with its Unlock waiting takes it back: nothing reaches the game
    choose(bow), key(CONFIRM), key(CONFIRM);
    if (!play().empty()) { std::fprintf(stderr, "FAIL: Unlock then Undo while paused still reached the game\n"); return 1; }
    // an amount's changes add up (Right x3, Left x1: +2), and the tools' own action (a teleport) is taken first
    choose(bombs), key(CONFIRM), key(RIGHT), key(RIGHT), key(RIGHT), key(LEFT), key(CONFIRM);
    cheat_action.store(1005);
    const std::vector<int> two = play();
    CHECK(two.size() == 2 && two[0] == 1005 && two[1] == op(bombs, 64 + 2));
    // Left on an amount at 0 while paused: nothing to take away, so nothing waits (the card read "Quantity 0 -1")
    item_counts[bombs].store(0);
    choose(bombs), key(CONFIRM), key(LEFT), key(CONFIRM);
    if (!play().empty()) { std::fprintf(stderr, "FAIL: Left on Bombs at 0 left a removal waiting\n"); return 1; }
    // while the game asks each update, an edit goes at the next one, as before
    menu_take_cheat_action();
    choose(lens), key(CONFIRM);
    CHECK(menu_take_cheat_action() == op(lens, 200) && menu_take_cheat_action() == 0);
    // an edit waits (the game paused), then the player goes back to the title and loads another save: the title screen's
    // button wait drops it before the next save's first update of Link's, which takes actions before counting the items.
    // Another screen's button wait (a save's check) leaves the edits as they are
    choose(lens), key(CONFIRM);
    button_wait("SystemSaveLoad_00");
    const std::vector<int> kept = play();
    CHECK(kept.size() == 1 && kept[0] == op(lens, 200));
    choose(lens), key(CONFIRM);
    button_wait("Title_00");
    for (auto& count : item_counts) count.store(0);   // (the next save's counts, as its first refresh reports them)
    const std::vector<int> after = play();
    if (!after.empty()) {
        std::fprintf(stderr, "FAIL: an edit made before a return to the title reached the next save loaded (%d)\n", after[0]);
        return 1;
    }
    // the page tells of waiting edits only when the game has stopped asking
    clock_ns += 16000000LL, menu_take_cheat_action();
    choose(bow), key(CONFIRM);
    CHECK(!inventory_waiting());
    clock_ns += 400000000LL;
    CHECK(inventory_waiting());
    CHECK(menu_take_cheat_action() == op(bow, 200) && !inventory_waiting());
    std::puts("PASS: Inventory edits made while the game takes none are all kept and reach it in the order entered; a second press undoes");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    page = between(source, "// the Inventory page (game/oot_cheat_items.h): items and their section headings",
                   "constexpr int kCheatRows")
    take = block(source, "int menu_take_cheat_action()")
    branch = block(source, "} else if (open_now.load() && page == 4) {")
    sites = (ROOT / "game/oot_sites.c").read_text(encoding="utf-8")
    site = (between(sites, "#define OOT_BUTTON_WAIT_SCREEN", "\n") + "\n" +
            block(sites, "int hos_site_menu_button_wait(Ctx *A64_NOESC c) {"))
    title = block(source, "    if (id == OOT_CHEAT_TITLE_ID) {") if "if (id == OOT_CHEAT_TITLE_ID)" in source else ""
    if "bool inventory_waiting()" not in source:   # (main: no wait, so nothing to say; the check above fails first)
        take += "\nstatic bool inventory_waiting() { return false; }\n"
    fixture = (FIXTURE.replace("// PAGE_CODE", page).replace("// TAKE_CODE", take).replace("// BRANCH_CODE", branch)
               .replace("// SITE_CODE", site).replace("// TITLE_CODE", title))
    with tempfile.TemporaryDirectory(prefix="debug-inventory-wait-") as tmp:
        src, exe = Path(tmp) / "wait.cpp", Path(tmp) / "wait.exe"
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-Wno-unused-variable", "-Wno-unused-but-set-variable", "-Wno-unused-parameter",
                        "-I" + str(ROOT), str(src), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
