"""The Insert menu's Mods tab (gpu/vk/vk_menu.cpp) and what the host gives it (gpu/vk/vk_api.h, host/rx_backend.c).

Builds the tab's lines and keys (mod_lines, mods_step, mods_tick: from the source as it is) against a fake host whose
rows are a GameModsSnapshot (game/game.h, version 50: the game side's loader), and checks: the mods in their order, then
each mod's cheats under a heading (a file's own headings shown, never chosen); Up and Down step over headings and stop
at the ends; Left and Right switch a mod off and on, by its id; a required system mod is not switched off nor picked up;
Enter picks a mod up, Up and Down move it a place by its id (not past the ends, never above a system mod), Enter puts it
down; Enter on a mod whose code asks accepts its warning (op 4); a data cheat switches with Left, Right and Enter, a
master code or an unsupported cheat does not; a host without the Mods tab's functions shows no Mods tab. And by text:
the API's version and functions, the host's table, the tab strip's title, the restart question's slot for the mods.

Ported from the version over game/mods.c's hos_mod_info, hos_mod_edit and hos_mods_changed (by index), which are gone.

python -I -B tests/test_mods_menu.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cxx", "{cxx}"]

FIXTURE = r'''#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <cstddef>
#include <vector>
#ifndef _Static_assert
#define _Static_assert static_assert   /* (rx_nvn.h is C) */
#endif
#include "vk_api.h"
enum MenuTab { TAB_GRAPHICS = 0, TAB_MODS = 4 };
const MkwVkHost* host;
struct FakeMod { std::string id; int on, system, required, asks; };
static std::vector<FakeMod> fmods = {{"system/x", 1, 1, 1, 0}, {"local/a", 1, 0, 0, 0}, {"local/b", 0, 0, 0, 0},
                                     {"local/c", 1, 0, 0, 1}};
struct FakeCheat { const char* name; const char* mod; int kind, on; };
static FakeCheat fcheats[3] = {{"Section", "a", MKWVK_CHEAT_HEADING, 0}, {"Rupees", "a", MKWVK_CHEAT_DATA, 0},
                               {"Master", "a", MKWVK_CHEAT_MASTER, 1}};
static int nmods = 4, accepted;
static uint64_t edits;
static GameModRow frows[8];
static GameModsSnapshot fsnap;
static const GameModsSnapshot* mods_snapshot(int) {
    for (int i = 0; i < nmods; i++) {
        GameModRow r{};
        r.id = fmods[i].id.c_str(), r.detail = "", r.note = "", r.warning = fmods[i].asks ? "It changes the game's code." : "";
        r.enabled = fmods[i].on, r.system = fmods[i].system, r.required = fmods[i].required, r.asks = fmods[i].asks;
        frows[i] = r;
    }
    fsnap = GameModsSnapshot{};
    fsnap.count = nmods, fsnap.rows = frows, fsnap.edits = edits;
    return &fsnap;
}
static void mod_edit_id(const char* id, int op) {
    edits++;
    int i = 0;
    while (i < nmods && fmods[i].id != id) i++;
    if (i == nmods) return;
    if (op <= 1) fmods[i].on = op;
    else if (op == 4) accepted++;
    else if (op <= 3) std::swap(fmods[i], fmods[op == 2 ? i - 1 : i + 1]);
}
static int mod_setting_set(const char*, const char*, const char*) { return 0; }
static void mod_permission_set(const char*, const char*, int) {}
static void mod_prompt_answer(uint32_t, int) {}
static int cheat_info(int i, const char** name, const char** mod, const char** note, int* kind, int* on) {
    if (i < 0 || i >= 3) return 0;
    *name = fcheats[i].name, *mod = fcheats[i].mod, *note = "", *kind = fcheats[i].kind, *on = fcheats[i].on;
    return 1;
}
static void cheat_set(int i, int on) { fcheats[i].on = on; }
namespace {
''' + "%BODY%" + r'''
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
static bool press[17];
static void key(int k) {
    std::fill(press, press + 17, false);
    press[k] = true;
    bool changed = false;
    mods_tick(press, changed);
}
enum { UP = 1, DOWN = 2, LEFT = 3, RIGHT = 4, ESC = 5, ENTER = 7 };
int main() {
    MkwVkHost h{};
    h.version = MKWVK_API_VERSION, h.mods_snapshot = mods_snapshot, h.mod_edit_id = mod_edit_id,
    h.mod_setting_set = mod_setting_set, h.mod_permission_set = mod_permission_set, h.mod_prompt_answer = mod_prompt_answer,
    h.cheat_info = cheat_info, h.cheat_set = cheat_set;
    host = &h;
    CHECK(tab_shown(TAB_MODS) && tab_shown(TAB_GRAPHICS));
    const std::vector<ModLine> lines = mod_lines(mods_now(false));
    std::string kinds;
    for (const ModLine& l : lines) kinds += l.kind;
    CHECK(kinds == "mmmmhscc");
    CHECK(!strcmp(mod_name(mods_now(false)->rows[1]), "a"));
    key(DOWN), key(DOWN), key(RIGHT);
    CHECK(mods_sel == 2 && fmods[2].on == 1);
    key(LEFT);
    CHECK(fmods[2].on == 0);
    key(ENTER);
    CHECK(mods_grab == 2 && mods_grab_id == "local/b");
    key(DOWN);
    CHECK(mods_grab == 3 && mods_sel == 3 && fmods[3].id == "local/b" && fmods[2].id == "local/c");
    const uint64_t before = edits;
    key(DOWN);   /* (the last place: nothing) */
    CHECK(mods_grab == 3 && edits == before);
    key(UP), key(UP);
    CHECK(mods_grab == 1 && fmods[1].id == "local/b");
    key(UP);   /* (never above the system mod) */
    CHECK(mods_grab == 1 && edits == before + 2 && fmods[0].id == "system/x");
    key(ENTER);
    CHECK(mods_grab == -1);
    key(UP), key(LEFT), key(ENTER);   /* (the system mod: required, never picked up) */
    CHECK(mods_sel == 0 && fmods[0].on == 1 && mods_grab == -1 && edits == before + 2);
    key(DOWN), key(DOWN), key(DOWN), key(ENTER);   /* (local/c asks: Enter accepts its code's warning) */
    CHECK(mods_sel == 3 && fmods[3].id == "local/c" && accepted == 1 && mods_grab == -1);
    key(DOWN);   /* (over the headings to the first cheat) */
    CHECK(mods_sel == 6);
    key(RIGHT);
    CHECK(fcheats[1].on == 1);
    key(ENTER);
    CHECK(fcheats[1].on == 0);
    key(DOWN), key(RIGHT);
    CHECK(mods_sel == 7 && fcheats[2].on == 1);
    key(LEFT);
    CHECK(fcheats[2].on == 1);   /* (a master code: always on) */
    key(DOWN);
    CHECK(mods_sel == 7);
    for (int i = 0; i < 10; i++) key(UP);
    CHECK(mods_sel == 0);
    nmods = 0;
    CHECK(!tab_shown(TAB_MODS));
    h.mods_snapshot = nullptr;
    nmods = 4;
    CHECK(!tab_shown(TAB_MODS));
    printf("PASS: the Mods tab: its lines, the switches and moves by id, a code's acceptance, the cheats; hidden without mods\n");
    return 0;
}
'''


def need(ok, what):
    if not ok:
        raise SystemExit("test_mods_menu: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    ver = int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1))
    need(ver >= 50 and all(f in api for f in ("(*mods_snapshot)", "(*mod_edit_id)", "(*mod_setting_set)", "(*mod_permission_set)",
                                               "(*mod_prompt_answer)", "(*cheat_info)", "(*cheat_set)")),
         "MkwVkHost has no Mods tab functions (API version 50)")
    need(re.search(r"hos_prompts_live_parts,\s*host_screen_size,\s*host_take_text,\s*hos_options_file,\s*hos_audio_output_count,\s*hos_audio_output_info,\s*hos_audio_output_select,\s*hos_audio_output_state,\s*hos_mic_test,\s*hos_perf_info,\s*host_main_thread_times,\s*host_out_of_memory,\s*hos_monitor_count,\s*hos_monitor_info,\s*hos_monitor_select,\s*hos_perf_tracking,\s*hos_sdl_rumble_test,\s*hos_nfc_count,\s*hos_nfc_name,\s*hos_nfc_tap,\s*hos_nfc_state,\s*hos_nfc_dir,\s*hos_nfc_scan,\s*hos_nfc_scan_name,\s*hos_ab_frame,[^\n]*\s*game_mods_snapshot,\s*game_mod_edit,\s*game_mod_setting_set,\s*game_mod_permission_set,\s*game_mod_prompt_answer,\s*hos_cheat_info,\s*hos_cheat_set", backend),
         "host/rx_backend.c does not give the back end the mods' functions, in MkwVkHost's order")
    titles = re.search(r"tab_titles\[TAB_COUNT\] = \{([^}]*)\}", menu).group(1)
    need('"Mods"' in titles and titles.index('"Mods"') < titles.index('"Debug"'), "the tab strip has no Mods title before Debug")
    need("if (!tab_shown(i)) continue;" in menu and "while (!tab_shown(cur_tab));" in menu,
         "the Mods tab is not left out of the strip and the tab keys without mods")
    need("draw_mods(c, cx0, cx1, hx0, hx1, narrow, hh);" in menu and "mods_tick(press, changed);" in menu,
         "the Mods tab is not drawn or not given its keys")
    need('restart_names[mods_slot] = "the mods"' in menu and "m ? m->changed : 0" in menu,
         "the restart question does not count the mods' order and switches")
    body = menu[menu.index("bool can_mods() {"):menu.index("/// The Mods tab's rows and help")]
    with tempfile.TemporaryDirectory(prefix="mods-menu-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.cpp").write_text(FIXTURE.replace("%BODY%", body), encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([a.cxx, "-std=c++20", "-I", str(ROOT / "gpu/vk"), str(tmp / "fixture.cpp"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_mods_menu: failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
