"""The overlays (the start-up screen, the menu, the FPS counter, the controller notice) over the window's image: menu_record draws
them with Dear ImGui in one frame and one recording, the start-up screen under the menu, the counter over both and the notice
(a controller's battery low, a controller gone: host/pad_battery.c) over them all, and under everything the controller's
name and battery on the game's own pause menu (asked of the host only while neither the Insert menu nor the start-up screen
is up, drawn alone when nothing else shows); nothing at all (no ImGui frame,
no render pass, only ui::idle letting old textures go) while none shows (but one frame that bakes the glyphs after a resize), and no "0 FPS" over the start-up screen.
The notice is asked of the host once a frame, drawn alone when nothing else shows, and a host without one (the UI-only
fixture has no host at all) draws none.

python -I -B tests/test_fps_overlay_order.py [--cxx g++] [--source path/to/vk_menu.cpp]
Executes the real menu_record with recording stubs; no GPU or game data.
"""
import argparse
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--source", type=Path, default=ROOT / "gpu/vk/vk_menu.cpp")
    a = p.parse_args()
    fn = block(a.source.read_text(encoding="utf-8"), "void menu_record(")
    colour_mode = 2 if "int colour_vision" in fn else 0
    fixture = f"#define EXPECTED_COLOUR_MODE {colour_mode}\n" + r'''#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using VkCommandBuffer = int;
struct { bool show_fps = false; } opts;
std::atomic<bool> open_now{false}, startup_on{false};
std::string calls;
bool can_draw = true;
float ease_step = 0;
int64_t prof_now() { return 1000; }
namespace ui {
struct Ctx {};
bool begin(uint32_t, uint32_t) { calls += "b"; return can_draw; }
void idle() { calls += "i"; }
void record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h, int colour_mode = 0) {
    CHECK(cmd == 1 && index == 2 && w == 640 && h == 360);
    CHECK(colour_mode == EXPECTED_COLOUR_MODE);
    calls += "r";
}
}
namespace mkwvk::rec {   // (RX_VK_RECORDER: the boundary before each Dear ImGui recording, logged as "d")
enum Bound { B_DIRECT };
void boundary(Bound) { calls += "d"; }
}
ui::Ctx ui_ctx(uint32_t, uint32_t) { return {}; }
void prebake(const ui::Ctx&) { calls += "p"; }
bool resized = false;
bool prebake_needed(uint32_t, uint32_t) { return resized; }
void draw_startup(ui::Ctx&) { calls += "s"; }
void draw_menu(ui::Ctx&) { calls += "m"; }
void draw_fps(ui::Ctx&, bool under_banner) { calls += under_banner ? "F" : "f"; }
// (the controller notice: the host hands one while notice_up, kind 3; asked counts the frames that asked)
struct MkwVkPadNotice { int kind; };
// (the controller named on the game's pause menu: the host hands it while page_up, 65%; status_asked counts the askings)
struct MkwVkPadStatus { int percent; };
struct Host { int (*pad_notice)(MkwVkPadNotice*); int (*pad_status)(MkwVkPadStatus*); };
bool notice_up = false, page_up = false;
int asked = 0, status_asked = 0;
int host_pad_notice(MkwVkPadNotice* out) {
    asked++;
    if (notice_up) out->kind = 3;
    return notice_up;
}
int host_pad_status(MkwVkPadStatus* out) {
    status_asked++;
    if (page_up) out->percent = 65;
    return page_up;
}
const Host with_notices{host_pad_notice, host_pad_status}, without{nullptr, nullptr};
const Host* host = &with_notices;
void draw_pad_notice(ui::Ctx&, const MkwVkPadNotice& n, bool under_banner) { CHECK(n.kind == 3); calls += under_banner ? "N" : "n"; }
void draw_pad_status(ui::Ctx&, const MkwVkPadStatus& st) { CHECK(st.percent == 65); calls += "c"; }
''' + fn + r'''
int main() {
    for (bool startup : {false, true}) for (bool fps : {false, true}) for (bool menu : {false, true}) for (bool can : {true, false})
    for (bool notice : {false, true}) for (bool page : {false, true}) {
        opts.show_fps = fps;
        open_now = menu;
        startup_on = startup;
        can_draw = can;
        notice_up = notice, page_up = page;
        calls.clear(), asked = 0, status_asked = 0;
        menu_record(1, 2, 640, 360);
        CHECK(asked == 1);   // (once a frame, whatever shows)
        const bool status = page && !menu && !startup;   // (on the game's menu: not under the Insert menu or the start-up screen)
        CHECK(status_asked == (!menu && !startup ? 1 : 0));
        if (!startup && !fps && !menu && !notice && !status) {   // (nothing shows: no ImGui frame at all, only the reaping; after a resize, one bake)
            CHECK(calls == "i");
            calls.clear(), resized = true;
            menu_record(1, 2, 640, 360);
            CHECK(calls == (can ? "bpdr" : "bi"));
            resized = false;
            continue;
        }
        if (!can) { CHECK(calls == "b"); continue; }                           // (no ImGui here: nothing recorded)
        std::string want = "bp";
        if (startup) want += "s";
        if (status) want += "c";   // (under everything of ours)
        if (menu) want += "m";
        if (fps && !startup) want += menu ? "F" : "f";
        if (notice) want += menu ? "N" : "n";   // (over all of them; under the banner while the menu is open)
        want += "dr";   // (the recorder boundary right before the recording)
        CHECK(calls == want);
    }
    // (a host with no notices, and no host at all, as the UI-only fixture: none asked, none drawn, nothing while nothing shows)
    opts.show_fps = false, open_now = false, startup_on = false, can_draw = true, notice_up = true, page_up = true;
    for (const Host* h : {&without, (const Host*)nullptr}) {
        host = h;
        calls.clear(), asked = 0, status_asked = 0;
        menu_record(1, 2, 640, 360);
        CHECK(calls == "i" && asked == 0 && status_asked == 0);
    }
    std::printf("PASS: one ImGui frame and recording for whatever shows, in order, nothing while nothing shows\n");
}
'''
    with tempfile.TemporaryDirectory(prefix="fps-overlay-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / "fixture"
        if colour_mode:
            fixture = fixture.replace("menu_record(1, 2, 640, 360)", "menu_record(1, 2, 640, 360, EXPECTED_COLOUR_MODE)")
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
