"""Restart-applied Hidden HUD: canvas construction and the real restart-state option, without a game or GPU."""
import argparse
import re
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "gcc"]
sys.path.insert(0, str(ROOT / "nx2"))
import oot_wide


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    host = ROOT / "host/oot_hud.c"
    assert host.exists(), "main has no Hidden HUD mode"
    api = (ROOT / "gpu/vk/vk_api.h").read_text()
    assert "HOS_OPT_HUD_MODE = 62" in api
    header = (ROOT / "gpu/vk/vk_menu.h").read_text()
    assert "int hud_mode = 1;" in header
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text()
    assert '"HUD mode", &opts.hud_mode, 0, 1, 1, tx_hud_mode' in menu
    assert '"Hidden", "Normal"' in menu
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text()
    assert "if (id == HOS_OPT_HUD_MODE) return menu_hud_mode();" in replay
    assert menu.index("int menu_hud_mode() {") > menu.index("} // namespace\n"), "the renderer callback must have public mkwvk linkage"
    row = re.search(r'\{TAB_GRAPHICS, "HUD mode".*?\},', menu, re.S).group(0)
    assert re.search(r", hn_hud_mode, true, true\},$", row), "HUD mode must use the existing restart tracking"
    assert "next start" in row
    # (HOS_HUD_MODE, one run's mode, is read before restart_init: it is then the value this start applies; the start's
    # value is logged after it)
    init = menu[menu.index("// (the environment over the saved rows"):]
    assert init.index('getenv("HOS_HUD_MODE")') < init.index("restart_init();") < init.index(
        'logf("vk: HUD mode %s from this start", tx_hud_mode(menu_hud_mode()));'), \
        "HOS_HUD_MODE must be read before restart_init and the start's HUD mode logged after it"
    restart = menu[menu.index("namespace mr = menu_restart;"):menu.index("void restart_values(int* now)")]
    accessor = menu[menu.index("int menu_hud_mode() {"):].split("\n}", 1)[0] + "\n}\n"
    restart += accessor
    restart_source = r'''
#include <cassert>
#include <cstdlib>
#include "gpu/vk/menu_restart.h"
namespace menu_restart = mkwvk::menu_restart;
struct { int audio_output = 1, output_res = 0, hud_mode = 1, game_lang = 0; } opts;
struct Row { const char* name; int* value; bool restart; };
Row rows[] = {{"Other", &opts.game_lang, false}, {"HUD mode", &opts.hud_mode, true}};
constexpr int kRows = sizeof rows / sizeof *rows;
struct Out { unsigned w, h; };
Out output_at(int) { return {1920, 1080}; }
namespace i18n { int game_lang_index() { return 0; } }
RESTART
int main(int argc, char** argv) {
    assert(argc == 2);
    const int boot = atoi(argv[1]);
    assert(menu_hud_mode() == 1); // no restart state before menu initialization
    opts.hud_mode = boot;
    restart_init();
    assert(menu_hud_mode() == boot && !restart_changed(rows[1]));
    opts.hud_mode = 1 - boot;
    assert(menu_hud_mode() == boot && restart_changed(rows[1]));
    opts.audio_output = 2; // unrelated changes do not change the applied HUD mode
    assert(menu_hud_mode() == boot && restart_changed(rows[1]));
    opts.hud_mode = boot;
    assert(menu_hud_mode() == boot && !restart_changed(rows[1]));
}
'''.replace("RESTART", restart)
    with tempfile.TemporaryDirectory(prefix="longshot-hud-restart-") as temp:
        cpp, exe = Path(temp) / "restart.cpp", Path(temp) / "restart"
        cpp.write_text(restart_source)
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT), str(cpp), "-o", str(exe)], check=True)
        for boot in (0, 1):
            subprocess.run([str(exe), str(boot)], check=True)
    # (the start's value, published once as a host global: rx_start reads the option, the hooks read only the global)
    text = host.read_text()
    assert "volatile int hos_oot_hud_hide;" in text
    hidden = "volatile int hos_oot_hud_hide;\n" + "void hos_oot_hud_start(void) {" + \
        text.split("void hos_oot_hud_start(void) {", 1)[1].split("\n}", 1)[0] + "\n}\n"
    backend = (ROOT / "host/rx_backend.c").read_text()
    start = backend[backend.index("int rx_start(void *hwnd) {"):].split("\n}", 1)[0]
    assert start.index("vk = r;") < start.index("hos_oot_hud_start();"), "HUD mode is read once rx_option answers"
    assert "rx_option" not in oot_wide.HUD_HIDE and "hos_oot_hud_hidden" not in oot_wide.HUD_HIDE
    source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "gpu/vk/vk_api.h"
static int mode = 1, reads, options;
int rx_option(int id, int otherwise) { assert(id == HOS_OPT_HUD_MODE && otherwise == 1); options++; return mode; }
typedef struct { uint64_t x[32]; unsigned char vreg[32][16]; } Ctx;
static uint64_t vtable;
static uint64_t recomp_load64(Ctx *c, uint64_t p) {
    assert(p == c->x[0] - 0x1b8); reads++; return vtable;
}
volatile float hos_wide_squeeze, hos_ui_qx, hos_ui_qy;
volatile uint32_t hos_wide_keep_mask = 0xf;
HIDDEN
static void hud(Ctx *c) { const int before = options; HOOK assert(options == before); }   /* (the hook never asks the option) */
static void hud_main(Ctx *c) { MAIN }   /* (main's hook, without HUD mode) */
static void start(int m) { mode = m; hos_oot_hud_start(); }   /* (a new start: rx_start reads the row's start value) */
static void canvas(Ctx *c) {
    memset(c, 0, sizeof *c); c->x[0] = 0x1000;
    const float x[] = {2.0f / 3840.0f, 0, 0, 0};
    const float y[] = {0, 2.0f / 2160.0f, 0, 0};
    memcpy(c->vreg[1], x, sizeof x); memcpy(c->vreg[4], y, sizeof y);
}
int main(void) {
    /* The plugin's screen identities, not a catch-all for UI or #95's dialogue layouts. */
    /* (UIPlayerStatusScreen, UIDoCommandScreen, UIActionGuideScreen, UIHorseGaugeScreen, UICtrlGuideScreen) */
    const uint64_t gameplay[] = {0x84c0b710ULL, 0x84c05a50ULL, 0x84c02d48ULL, 0x84c07400ULL, 0x84c05318ULL};
    /* (unknown; UIMapMenuScreen (host/oot_hud.c's); the KEEP_VTABLES screens; and the screens with information a player
       needs: UINumDisplayScreen, UIOcarinaScreen, UITimerScreen, UINumDisplayMiniGameScreen, UIPlayerStatusMiniGameScreen,
       UIShopBuyScreen) */
    const uint64_t kept[] = {0, 0xdeadbeef, 0x84c08300ULL, 0x84c0d098ULL, 0x84c04fb0ULL, 0x84c061c8ULL, 0x84c07b30ULL,
        0x84c0a140ULL, 0x84c0a4f8ULL, 0x84c10348ULL, 0x84c09da8ULL, 0x84c0b378ULL, 0x84c0cd00ULL};
    const float shapes[] = {0, 1, 0.75f, (2448.0f / 1848) / (16.0f / 9), 16.0f / 21};
    for (unsigned shape = 0; shape < sizeof shapes / sizeof *shapes; shape++) {
        hos_wide_squeeze = shapes[shape];
        hos_ui_qx = shape == 3 ? 1.2f : 0; hos_ui_qy = shape == 3 ? 0.8f : 0;
        for (unsigned i = 0; i < sizeof gameplay / sizeof *gameplay; i++) {
            vtable = gameplay[i];
            Ctx normal, hidden, restored;
            /* (Normal: main's own reads and result at every shape, nothing more) */
            Ctx upstream; canvas(&upstream); reads = 0; hud_main(&upstream); const int main_reads = reads;
            reads = 0; canvas(&normal); start(1); hud(&normal); assert(reads == main_reads);
            assert(!memcmp(&normal, &upstream, sizeof normal));
            canvas(&hidden); start(0); hud(&hidden);
            float x[4], y[4]; memcpy(x, hidden.vreg[1], 16); memcpy(y, hidden.vreg[4], 16);
            for (int k = 0; k < 4; k++) assert(x[k] == 0 && y[k] == 0);
            /* Construction changes only the temporary rows. Retaining this canvas does not poll the option again. */
            mode = 1;
            memcpy(x, hidden.vreg[1], 16); memcpy(y, hidden.vreg[4], 16);
            for (int k = 0; k < 4; k++) assert(x[k] == 0 && y[k] == 0);
            memcpy(hidden.vreg[1], normal.vreg[1], 16); memcpy(hidden.vreg[4], normal.vreg[4], 16);
            assert(!memcmp(&hidden, &normal, sizeof normal));
            /* A new start constructs a fresh Normal canvas, not a live restoration. */
            canvas(&restored); start(1); hud(&restored);
            assert(!memcmp(&normal, &restored, sizeof normal));
            for (int invalid = -1; invalid <= 2; invalid += 3) {
                canvas(&restored); start(invalid); hud(&restored);
                assert(!memcmp(&normal, &restored, sizeof normal));
            }
        }
        for (unsigned i = 0; i < sizeof kept / sizeof *kept; i++) {
            Ctx normal, hidden; vtable = kept[i];
            canvas(&normal); start(1); hud(&normal);
            canvas(&hidden); start(0); hud(&hidden);
            assert(!memcmp(&normal, &hidden, sizeof normal));
        }
    }
    /* No extra guest read in Normal at 16:9; unrecognized projections are left alone even in Hidden. */
    Ctx before, after; hos_wide_squeeze = 0; start(1); reads = 0;
    canvas(&before); after = before; hud(&after); assert(!memcmp(&before, &after, sizeof before) && !reads);
    start(0); vtable = gameplay[0]; memset(before.vreg[1], 0, 16); after = before; hud(&after);
    assert(!memcmp(&before, &after, sizeof before));
    puts("PASS: restart-tracked Hidden/Normal, canvas construction, invalid modes, gameplay allowlist, kept/unknown UI and every shape");
}
'''.replace("HOOK", oot_wide.HUD).replace("MAIN", oot_wide.HUD[len(oot_wide.HUD_HIDE):]).replace("HIDDEN", hidden)
    with tempfile.TemporaryDirectory(prefix="longshot-hud-mode-") as temp:
        c, exe = Path(temp) / "mode.c", Path(temp) / "mode"
        c.write_text(source)
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT),
                        str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
