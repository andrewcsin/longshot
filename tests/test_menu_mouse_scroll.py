"""The Insert menu's rows under the mouse stay put when the mouse chooses one (gpu/vk/vk_menu.cpp), and the keys reach the
players at the foot of the Co-op tab's list.

scroll_rows brings a new selection into view with a row of context above and below it, as the keys and the pad want. A
row chosen by the mouse is under the cursor, so in view already: scrolled to, the top row slid down under a cursor
that had not moved, and the next click landed on the row above. On the Graphics tab that is the Output resolution, above
the Upscaler: picking DLSS changed the Output resolution, and closing the menu asked to restart for it.

The Co-op tab's list is its rows, then the players of the room. No key moves the view further than the selection does, so
the players, whom the Accept row's help sends the player to read aloud, were reached with the wheel only: at the Medium size
not at all in a room's usual states, at Large never. With the last row selected by the keys, draw_coop_rows asks
scroll_rows (reach) to bring the foot of the list into view as well, as far as the selected row stays in view: a first
version scrolled to the foot whatever the size, and with four players at Large the selected row itself left the view. A
row chosen by the mouse (marked scrolled to, the last one too) moves nothing.

scroll_rows is compiled from the source with stubs and run: the keys' selection scrolls, the mouse's (marked scrolled to,
as menu_tick does) does not. menu_tick is checked for that mark.

    python -I -B tests/test_menu_mouse_scroll.py [--cxx g++] [--source-root OLD_CHECKOUT]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
enum { TAB_MOTION = 4 };
float scroll_at[TAB_MOTION + 2];
int wheel_rows[TAB_MOTION + 2];
int scrolled_to[TAB_MOTION + 2] = {-1, -1, -1, -1, -1, -1};
float scroll_want[TAB_MOTION + 2];
float ease_step = 1;
enum { TAB_COOP = 1, HOS_COOP_MEMBERS = 8 };
int tab_row_count(int tab) { return tab == TAB_COOP ? 13 : 0; }
%(scroll_rows)s
#define CHECK(name, c) do { if (!(c)) { std::fprintf(stderr, "FAIL %%s at line %%d\n", name, __LINE__); return 1; } } while (0)
int main() {
    // (30 rows, 10 fit: rows from top 0 to bottom 100, 10 apart. The Upscaler right below the Output resolution)
    const int kOutput = 11, kUpscaler = 12, kSharpness = 16;
    int shown = 0;
    // the keys: a new selection is brought into view with a row of context
    float first = scroll_rows(0, 30, 25, 0, 100, 10, &shown);
    CHECK("ten fit", shown == 10);
    CHECK("the keys keep a row of context below the selection", (int)first == 25 + 2 - 10);
    // the rows scrolled (the wheel) so the Upscaler is the top one shown; Sharpness, further down, is selected
    for (int mark = 0; mark < 2; mark++) {
        scroll_at[0] = scroll_want[0] = kUpscaler, scrolled_to[0] = kSharpness;
        first = scroll_rows(0, 30, kSharpness, 0, 100, 10, &shown);
        CHECK("the Upscaler on top", (int)first == kUpscaler);
        // the cursor goes to the top row: the mouse chooses the Upscaler (menu_tick marks it scrolled to; before, it did not)
        if (mark) scrolled_to[0] = kUpscaler;
        first = scroll_rows(0, 30, kUpscaler, 0, 100, 10, &shown);
        const int under_cursor = (int)first;   // (the top row's place)
        if (mark) CHECK("the mouse's choice stays under the cursor", under_cursor == kUpscaler);
        else CHECK("unmarked: the list slides down a row, the Output resolution under the cursor", under_cursor == kOutput);
    }
    for (int height : {240, 480, 720}) for (int members : {0, 1, 3, 8}) for (int sel = 0; sel < 13; sel++) {
        const float top = 20, bottom = (float)height, s = 1, pitch = 48, box_h = 70;
        const struct { int n; } v = {members};
        %(coop_scroll)s
        // (the rows, "In the room" as a row of the list, a row each player)
        CHECK("actions and members share one scroll extent", list_rows == 13 + (members ? members + 1 : 0));
        CHECK("every co-op action is reachable in the unified list",
              sel >= first && sel < first + shown && bottom >= top + box_h + 16 * s + pitch);
        // The keys reach the players: with the last row selected the foot of the list is in view, or, when the selected row
        // and the row of context above it fill the room first, the view stands at that row: the selection never leaves.
        const int margin = shown > 4 ? 1 : 0;
        if (sel == 12 && members) {
            CHECK("the last row selected: the players' foot is in view, or the view stands at the selection's context row",
                  first + shown >= list_rows || (int)first == sel - margin);
            CHECK("the last row selected: the selected row itself is in view", sel >= first + margin && sel < first + shown);
        }
        // Wheel through the same list to its last member, without moving the selected action.
        // Let the first unchanged draw observe a changed viewport before applying the wheel.
        scroll_rows(TAB_COOP, list_rows, sel, top + box_h + 16 * s, bottom, pitch, &shown);
        wheel_rows[TAB_COOP] = -100;
        const float last = scroll_rows(TAB_COOP, list_rows, sel, top + box_h + 16 * s, bottom, pitch, &shown);
        CHECK("the last member remains reachable", last + shown >= list_rows && scrolled_to[TAB_COOP] == sel);
        // A subsequent key/pad selection brings even the first action back from the member list.
        scrolled_to[TAB_COOP] = -1;
        const float back = scroll_rows(TAB_COOP, list_rows, sel, top + box_h + 16 * s, bottom, pitch, &shown);
        CHECK("actions remain reachable after scrolling through members", sel >= back && sel < back + shown);
        if (sel == 12) {
            // The mouse chooses the last row: it is under the cursor, marked scrolled to as menu_tick does, and the list stays
            // where it is: the foot is not scrolled to under the cursor, which would move the row the next click lands on.
            scroll_at[TAB_COOP] = scroll_want[TAB_COOP] = 0, scrolled_to[TAB_COOP] = sel;
            {
                %(coop_scroll)s
                CHECK("a click on the last row moves nothing", first == 0 && scrolled_to[TAB_COOP] == sel);
            }
            scroll_at[TAB_COOP] = scroll_want[TAB_COOP] = 0, scrolled_to[TAB_COOP] = -1;
        }
    }
    std::puts("PASS: a row chosen by the mouse stays under the cursor");
    return 0;
}
"""


def function(source, start):
    at = source.find(start)
    if at < 0:
        raise SystemExit("vk_menu.cpp: %s is missing" % start)
    body = source[at:]
    return body[:body.index("\n}\n") + 3]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--source-root", type=Path, default=ROOT, help="production checkout; the fixture always comes from this test driver")
    args = parser.parse_args()
    menu = (args.source_root.resolve() / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    tick = function(menu, "void menu_tick() {")
    if "sel = hit.index, scrolled_to[cur_tab] = sel, changed = true;" not in tick:
        raise SystemExit("menu_tick: a row chosen by the mouse is scrolled to as the keys' choice is (the rows slide under "
                         "the cursor, and the next click lands on another row)")
    if "scroll_rows(cur_tab, " not in menu:
        raise SystemExit("draw_menu: the options' rows do not scroll by the tab's slot (scrolled_to[cur_tab] would not match)")
    coop = function(menu, "void draw_coop_rows(")
    coop_scroll = coop[coop.index("    const int count = tab_row_count(TAB_COOP);"):coop.index("    scroll_bar(")]
    if "scroll_rows(TAB_COOP, list_rows, sel," not in coop_scroll:
        raise SystemExit("the co-op actions and member rows must use their one unified scroller")
    with tempfile.TemporaryDirectory(prefix="menu-mouse-scroll-") as tmp:
        src, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        src.write_text(FIXTURE % {"scroll_rows": function(menu, "float scroll_rows("), "coop_scroll": coop_scroll}, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
