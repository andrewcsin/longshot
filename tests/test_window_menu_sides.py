"""Execute the live host -> renderer menu-side contract, without a game or GPU."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "clang", "--cxx", "{cxx}"]
sys.path.insert(0, str(ROOT / "tests"))
from test_wide_ui import FIXTURE_HEAD

RUN_ALL_SKIP = {"windows": "compiles the Linux POSIX host shim"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--cxx", default="clang++")
    args = parser.parse_args()
    backend = (ROOT / "host/rx_backend.c").read_text()
    start = backend.index("static float host_wide_menus(")
    host = backend[start:backend.index("\nint hos_mouse_pointer", start)]
    renderer = (ROOT / "gpu/vk/vk_framegen.cpp").read_text()
    start = renderer.index("struct WideSides {")
    sides = renderer[start:renderer.index("\nstd::atomic<WideSides> wide_now", start)]
    source = r'''
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdlib>
extern "C" {
#include "host/hos_wide.h"
float hos_aspect_ratio;
/* (host/hos_main.c's widescreen values) */
volatile uint64_t hos_wide_out, hos_wide_scene;
volatile float hos_wide_ratio, hos_wide_squeeze, hos_wide_margin;
volatile uint32_t hos_wide_keep_mask = 0x1f;
uint32_t hos_output_size(int height) { return height ? 1440 : 2560; }
void hos_log(const char *, ...) {}
void hos_wide_ui_tick(void);   /* (game/hos_wide_ui.c, linked below) */
HOST
}
#include "game/options.h"
static int wide_menus_value;   /* (the game's Ultrawide menus row, gpu/vk/vk_menu.h) */
int* menu_game_value(int id) { return id == HOS_OPT_WIDE_MENUS ? &wide_menus_value : nullptr; }
static void side_log(const char *, ...) {}
#define logf side_log
struct { float (*wide_menus)(uint32_t); } callbacks = {host_wide_menus}, *host = &callbacks;
std::atomic<int64_t> world_drawn_at{0}, wheel_drawn_at{0};
int64_t presents_now = 10;
SIDES
int main() {
    hos_wide_window = 1;
    hos_wide_start(1280,720);
    const float jitter = hos_wide_ratio;
    for (int mode = 0; mode <= 2; ++mode) {
        wide_menus_value = mode;
        hos_wide_resize(2520,1080);
        const WideSides wide = wide_sides();
        assert(wide.side == mode);
        assert(std::fabs(wide.x0 - (mode ? (1-(16.0f/9)/(21.0f/9))/2 : 0)) < 1e-5f);
        hos_wide_resize(1280,720);
        const WideSides restored = wide_sides();
        assert(restored.x0 == 0 && restored.side == 0 && !wide_possible.load());
        hos_wide_resize(2448,1848);
        const WideSides narrow = wide_sides();
        assert(narrow.x0 == 0 && narrow.side == 0);
        extern volatile uint32_t hos_wide_keep_mask;
        assert(!(hos_wide_keep_mask & 2u));
        assert(hos_wide_ratio == jitter);
    }
}
'''.replace("HOST", host).replace("SIDES", sides)
    with tempfile.TemporaryDirectory(prefix="window-menu-sides-") as temp:
        work = Path(temp)
        fixture, obj, exe = work / "test.cpp", work / "wide.o", work / "test"
        fixture.write_text(source)
        planner = "".join(line for line in (ROOT / "game/hos_wide_ui.c").read_text().splitlines(keepends=True)
                          if not line.startswith("#include"))
        head = FIXTURE_HEAD.replace("volatile float hos_wide_squeeze, hos_wide_ratio;", "extern volatile float hos_wide_squeeze, hos_wide_ratio;")
        head = head.replace("int hos_wide_window;", "extern int hos_wide_window;").replace(
            "static float live_aspect;\nfloat hos_wide_aspect(void) { return live_aspect; }", "float hos_wide_aspect(void);")
        ui, ui_obj = work / "ui.c", work / "ui.o"
        ui.write_text(head + planner + "\nextern volatile uint32_t hos_wide_keep_mask;\nA64Fn a64_lookup(uint64_t addr) { (void)addr; return NULL; }\n")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-include", str(ROOT / "gpu/vk/compat/longshot_env.h"), "-c", str(ui), "-o", str(ui_obj)], check=True)
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_GNU_SOURCE",
                        "-I", str(ROOT / "host/posix"), "-c", str(ROOT / "host/hos_wide.c"), "-o", str(obj)], check=True)
        subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT),
                        str(fixture), str(obj), str(ui_obj), "-pthread", "-lm", "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: live host margin reaches blurred/black menu sides; 16:9 restores without bars; DLSS ratio fixed")


if __name__ == "__main__":
    main()
