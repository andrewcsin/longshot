"""UI's confirm and back on a controller are the buttons the Switch's A and B are bound to (gpu/vk/vk_ui_keys.h), and a
held key or D-pad direction repeats. The mapping and the repeats are compiled and run, and so are the renderer's held
keys (gpu/vk/vk_ui.cpp repeat_keys, cut out): the letters that repeat are the four at W A S D's places on the Keyboard
layout's keyboard, as UI's output names them (MkwUiOutput.moves, repeat_moves), so AZERTY's Z and Q move held and its A,
a tab key there, changes the tab once.

The Insert menu's own keys and buttons (opening and closing, Esc, the permission prompt, the compact key, the test
script) are the game's: api services/menu_input.rs, tested there. Checked here besides: the Menu shortcut row's
declaration, an older options file's value, and that the window records a key's press only when the Keyboard row allows
it then (a controller hot-plugged before the menu's frame loses no allowed press, nor replays a refused one).
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from area_settings import setting  # noqa: E402
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include "gpu/vk/vk_ui_keys.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <initializer_list>
#include <mutex>
#include <cstdarg>
#include <string>
#include <vector>
#include <cerrno>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk::ui_keys;
static void expect(int a, int b, int confirm, int back, int line) {
    int c = -9, k = -9;
    confirm_back(a, b, &c, &k);
    if (c != confirm || k != back) {
        std::fprintf(stderr, "FAIL:%d A at %d, B at %d: confirm %d back %d, wanted %d and %d\n", line, a, b, c, k, confirm, back);
        std::exit(1);
    }
}
int main(int argc, char** argv) {
    (void)argc, (void)argv;
    expect(kEast, kSouth, kEast, kSouth, __LINE__);    // (Nintendo, the default: A right, B bottom)
    expect(kSouth, kEast, kSouth, kEast, __LINE__);    // (Xbox / PC)
    expect(kWest, kNorth, kWest, kNorth, __LINE__);    // (bound by hand elsewhere on the face)
    expect(-1, -1, kSouth, kEast, __LINE__);           // (none: the bottom confirms, the right goes back)
    expect(9, 10, kSouth, kEast, __LINE__);            // (shoulders: the menu's own tabs, not usable)
    expect(kEast, -1, kEast, kSouth, __LINE__);        // (A usable alone: B the other of the two)
    expect(-1, kSouth, kSouth, kEast, __LINE__);       // (B on the default confirm: moved off it)
    expect(kNorth, kNorth, kNorth, kEast, __LINE__);   // (both on one button: B moved off it)
    for (int a = -1; a < 12; a++)
        for (int b = -1; b < 12; b++) {
            int c, k;
            confirm_back(a, b, &c, &k);
            CHECK(c >= kSouth && c <= kNorth && k >= kSouth && k <= kNorth && c != k);
        }
    {   // (a held key repeats: after 0.35 s, 12 a second, 30 a second once held 1.5 s)
        HeldRepeats r;
        const int64_t ms = 1000000;
        CHECK(!r.tick(true, true, 1000 * ms) && !r.tick(false, true, 1349 * ms) && r.tick(false, true, 1350 * ms));
        CHECK(!r.tick(false, true, 1432 * ms) && r.tick(false, true, 1433 * ms));
        CHECK(r.tick(false, true, 2600 * ms) && !r.tick(false, true, 2632 * ms) && r.tick(false, true, 2633 * ms));
        CHECK(!r.tick(false, false, 2700 * ms) && !r.tick(false, true, 4000 * ms));   // (let go; held with no press taken)
        CHECK(!r.tick(true, false, 5000 * ms) && !r.tick(false, true, 6000 * ms));    // (tapped between two presents)
    }
    std::printf("PASS: confirm and back follow A and B\n");
}
'''

# the renderer's held keys (vk_ui.cpp's repeat_keys and repeat_moves, cut out at @CUT@) against stand-ins for the window
REPEAT_FIXTURE = r'''#include "gpu/vk/ui_draw.h"
#include "gpu/vk/vk_ui_keys.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
enum { VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28 };
static bool held[256];
static int GetAsyncKeyState(int vk) { return held[vk & 255] ? 0x8000 : 0; }
namespace mkwvk {
std::atomic<uint32_t> asked{0};
@CUT@
}  // namespace mkwvk
using namespace mkwvk;
static int64_t at = 0;
/// Key vk pressed and held 0.4 s, then let go: whether a repeat of it came (and the moves it gave)
static bool repeats(int vk, uint32_t* nav = nullptr) {
    const int64_t ms = 1000000;
    MkwUiInput in{};
    std::vector<uint16_t> keys{(uint16_t)vk};
    held[vk] = true;
    repeat_keys(in, keys, true, (at += 1000) * ms);
    keys.clear(), in.nav = 0;
    repeat_keys(in, keys, true, (at += 400) * ms);
    const bool got = std::count(keys.begin(), keys.end(), (uint16_t)vk) == 1;
    if (nav) *nav = in.nav;
    held[vk] = false, keys.clear();
    repeat_keys(in, keys, true, (at += 100) * ms);
    CHECK(keys.empty());
    return got;
}
int main() {
    uint32_t nav = 0;
    // (QWERTY, and an older game's output, all 0: W A S D)
    const uint8_t us[4] = {0, 0, 0, 0}, azerty[4] = {'Z', 'Q', 'S', 'D'}, dvorak[4] = {0xBC, 'A', 'O', 'E'};
    repeat_moves(us);
    CHECK(repeats('W') && repeats('A') && repeats('S') && repeats('D'));
    CHECK(!repeats('Q') && !repeats('E') && !repeats('Z'));   // (the tab keys: one press)
    CHECK(repeats(VK_UP, &nav) && nav == MKW_UI_NAV_UP);
    repeat_moves(azerty);
    CHECK(repeats('Z') && repeats('Q') && repeats('S') && repeats('D'));
    CHECK(!repeats('A'));   // (AZERTY's A is the previous tab: held, one press, not the tabs flicking by)
    CHECK(!repeats('W') && !repeats('E'));
    repeat_moves(dvorak);
    CHECK(repeats(0xBC) && repeats('O') && repeats('E') && repeats('A'));
    CHECK(!repeats('W') && !repeats('S') && !repeats('D'));
    CHECK(repeats(VK_NEXT));
    asked = MKW_UI_OUT_LISTENS;   // (a Keybind listens: no repeat is a key chosen)
    CHECK(!repeats('O'));
    std::printf("PASS: the held keys that repeat are the Keyboard layout's moves\n");
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    row = setting("menu_shortcut")
    if not row or row.get("options") != ["Insert or F1", "F1 only", "Insert, F1 or Esc"] or row.get("default") != 2 or \
            row["place"]["tab"] != "controls" or not row.get("presetExempt"):
        raise SystemExit("FAIL: the Menu shortcut row is not Insert or F1, F1 only, Insert, F1 or Esc (the default), on the "
                         "Controls tab, outside the presets")
    store = (ROOT / "game/crates/longshot-game/src/options_store.rs").read_text(encoding="utf-8")
    if 'if version < 5 && matches!(values.get("menu_shortcut"), Some(Saved::Int(0))) {' not in store:
        raise SystemExit("FAIL: options_store.rs: the game does not move an older file's Insert or F1 to Insert, F1 or Esc")
    with tempfile.TemporaryDirectory(prefix="menu-keys-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        cpp.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(cpp), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)
        ui = (ROOT / "gpu/vk/vk_ui.cpp").read_text(encoding="utf-8")
        cut = "\n".join([between(ui, "int repeat_vks[] =", "bool told_version"), block(ui, "static uint32_t nav_of(int vk)"),
                         block(ui, "static void repeat_keys("), block(ui, "static void repeat_moves(")])
        cpp.write_text(REPEAT_FIXTURE.replace("@CUT@", cut), encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(cpp), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)
    ui = (ROOT / "gpu/vk/vk_ui.cpp").read_text(encoding="utf-8")
    if not re.search(r"take_keys\(in, keys\);\s*repeat_keys\(in, keys, front, now\);", ui):
        raise SystemExit("FAIL: vk_ui.cpp: the hosted page's held keys do not repeat")
    if not re.search(r"frame = host->ui_present\(&in, tw, th, &out\);\s*repeat_moves\(out\.moves\);", ui):
        raise SystemExit("FAIL: vk_ui.cpp: the held letters that repeat are not those UI's output names (repeat_moves)")
    win = (ROOT / "host/display.c").read_text(encoding="utf-8")
    if "if (first && (counts || way_out)) hos_vk_note_key_press((unsigned)wp);" not in win:
        raise SystemExit("FAIL: display.c: the window does not record presses under the policy of their own moment")
    print("PASS: A and B confirm and go back, held keys repeat")


if __name__ == "__main__":
    main()
