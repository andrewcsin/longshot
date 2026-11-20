"""The Insert menu's Mods tab (gpu/vk/vk_menu.cpp) and what the host gives it (gpu/vk/vk_api.h, host/rx_backend.c).

Builds the tab's lines and keys (mod_lines, mods_step, mods_tick: from the source as it is) against a fake host, and checks:
the mods in their order, then each mod's cheats under a heading (a file's own headings shown, never chosen); Up and Down
step over headings and stop at the ends; Left and Right switch a mod off and on; Enter picks a mod up, Up and Down move it a
place (not past the ends), Enter puts it down; a data cheat switches with Left, Right and Enter, a master code or an
unsupported cheat does not; an older host (version 22) shows no Mods tab. With a version 36 host, On for a mod whose code
waits for acceptance opens its warning instead of turning it on: Left closes it, Enter accepts (mod_edit op 4), and an
accepted mod switches as any other. And by text: the API's version and functions, the
host's table, the tab strip's title, the restart question's slot for the mods, that its texts name the mods switched
(by behaviour: tests/test_menu_restart.cpp) and that a mod's change is told to the restart state.

python -I -B tests/test_mods_menu.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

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
struct FakeMod { const char* name; int on, asks; };
static FakeMod fmods[3] = {{"a", 1, 0}, {"b", 0, 0}, {"c", 1, 0}};
struct FakeCheat { const char* name; const char* mod; int kind, on; };
static FakeCheat fcheats[3] = {{"Section", "a", MKWVK_CHEAT_HEADING, 0}, {"Rupees", "a", MKWVK_CHEAT_DATA, 0},
                               {"Master", "a", MKWVK_CHEAT_MASTER, 1}};
static int nmods = 3, edits, last_op = -1;
static int mod_info(int i, const char** name, const char** detail, const char** note, int* on) {
    if (i < 0 || i >= nmods) return 0;
    *name = fmods[i].name, *detail = "", *note = "", *on = fmods[i].on;
    return 1;
}
static void mod_edit(int i, int op) {
    edits++, last_op = op;
    if (op == 4) fmods[i].on = 1, fmods[i].asks = 0;   /* (accepted: on, and it asks no more) */
    else if (op <= 1) fmods[i].on = op == 1 && fmods[i].asks ? fmods[i].on : op;   /* (as the host: no On while it asks) */
    else std::swap(fmods[i], fmods[op == 2 ? i - 1 : i + 1]);
}
static int mod_code(int i, const char** warning) {
    *warning = fmods[i].asks ? "This mod changes the game's code." : "";
    return fmods[i].asks;
}
static uint64_t mods_changed() { return 0; }
static int cheat_info(int i, const char** name, const char** mod, const char** note, int* kind, int* on) {
    if (i < 0 || i >= 3) return 0;
    *name = fcheats[i].name, *mod = fcheats[i].mod, *note = "", *kind = fcheats[i].kind, *on = fcheats[i].on;
    return 1;
}
static void cheat_set(int i, int on) { fcheats[i].on = on; }
/* (version 36: a script mod's page; b is one, with two settings and a permission) */
static int page_keys, setting_sets;
static int b_can_restart;   /* (version 36: b stopped by its faults) */
static int mod_page(int i, MkwVkModPage* out) {
    if (i < 0 || i >= nmods || strcmp(fmods[i].name, "b")) return 0;
    *out = MkwVkModPage{};
    out->id = "local/b", out->name = "b", out->version = "1.0.0", out->author = "", out->state = "", out->settings = 2,
    out->permissions = 1, out->live = 1, out->can_restart = b_can_restart;
    return 1;
}
/* (version 36: b is a script mod whose switch applies at once, and a running mod, App, needs it) */
static int mod_restarts, restarts_now;
static bool restart_offered;
static int mod_live_fake(int i) { return i >= 0 && i < nmods && !strcmp(fmods[i].name, "b"); }
static int mod_dependents(int i, const char** names) {
    *names = mod_live_fake(i) ? "App" : "";
    return mod_live_fake(i);
}
static int mod_restart(int i) { (void)i; return ++mod_restarts; }
static int mod_setting(int i, int k, MkwVkModSetting* out) {
    if (i < 0 || i >= nmods || k < 0 || k > 1) return 0;
    *out = MkwVkModSetting{};
    out->id = k ? "big" : "show", out->label = k ? "Big" : "Show", out->help = "", out->unit = "", out->text = "",
    out->key = "", out->pad = "", out->type = MKWVK_SETTING_TOGGLE, out->editable = 1, out->on = k;
    return 1;
}
static int mod_setting_set(int i, int k, const char* json) { (void)i, (void)k, (void)json; setting_sets++; return 1; }
static int mod_permission(int i, int k, MkwVkModPermission* out) {
    if (i < 0 || i >= nmods || k) return 0;
    *out = MkwVkModPermission{};
    out->name = "ui.hud", out->told = "Can draw on your screen over the game", out->optional = 0, out->granted = 1;
    return 1;
}
static void mod_permission_set(int i, int k, int on) { (void)i, (void)k, (void)on; }
namespace {
/* (outside the cut, before it: a version 36 host's mod_live, as vk_menu.cpp's) */
bool mod_live(int i) { return host && host->version >= 36 && host->mod_live && host->mod_live(i); }
''' + "%BODY%" + r'''
/* (outside the cut, after it: Restart now's offer and press, the menu's clock) */
bool mods_restart_offer() { return can_mod_live() && restart_offered; }
void mods_restart_now() { restarts_now++; }
int64_t mods_now_ns() { return 0; }
/* (outside the cut: the page lines' keys and the own page's test, vk_menu.cpp's own after it) */
bool mods_has_page(const char* id) { (void)id; return false; }
void mods_page_tick(const ModLine& l, const bool* press, bool& used) {
    used = false;
    if (l.kind == 'v' && (press[3] || press[4])) page_keys++, host->mod_setting_set(l.index, l.sub, press[4] ? "true" : "false"), used = true;
}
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
    h.version = 34, h.mod_info = mod_info, h.mod_edit = mod_edit, h.mods_changed = mods_changed, h.cheat_info = cheat_info,
    h.cheat_set = cheat_set;
    host = &h;
    CHECK(!tab_shown(TAB_MODS) && tab_shown(TAB_GRAPHICS));   /* (a host before version 35: no Mods tab) */
    h.version = 35;
    CHECK(tab_shown(TAB_MODS));
    const std::vector<ModLine> lines = mod_lines();
    std::string kinds;
    for (const ModLine& l : lines) kinds += l.kind;
    CHECK(kinds == "mmmhscc");
    key(DOWN), key(RIGHT);
    CHECK(mods_sel == 1 && fmods[1].on == 1);
    key(LEFT);
    CHECK(fmods[1].on == 0);
    key(ENTER);
    CHECK(mods_grab == 1);
    key(DOWN);
    CHECK(mods_grab == 2 && mods_sel == 2 && !strcmp(fmods[2].name, "b") && !strcmp(fmods[1].name, "c"));
    const int before = edits;
    key(DOWN);   /* (the last place: nothing) */
    CHECK(mods_grab == 2 && edits == before);
    key(UP), key(UP);
    CHECK(mods_grab == 0 && !strcmp(fmods[0].name, "b"));
    key(UP);
    CHECK(mods_grab == 0 && edits == before + 2);
    key(ENTER);
    CHECK(mods_grab == -1);
    key(DOWN), key(DOWN), key(DOWN);   /* (over the headings to the first cheat) */
    CHECK(mods_sel == 5);
    key(RIGHT);
    CHECK(fcheats[1].on == 1);
    key(ENTER);
    CHECK(fcheats[1].on == 0);
    key(DOWN), key(RIGHT);
    CHECK(mods_sel == 6 && fcheats[2].on == 1);
    key(LEFT);
    CHECK(fcheats[2].on == 1);   /* (a master code: always on) */
    key(DOWN);
    CHECK(mods_sel == 6);
    for (int i = 0; i < 8; i++) key(UP);
    CHECK(mods_sel == 0);
    /* (a version 36 host: a mod whose code waits for acceptance) */
    h.version = 36, h.mod_code = mod_code;
    fmods[1].asks = 1, fmods[1].on = 0;
    key(DOWN);
    CHECK(mods_sel == 1);
    key(RIGHT);
    CHECK(mods_warn == 1 && fmods[1].on == 0);   /* (On: its warning, not on) */
    key(LEFT);
    CHECK(mods_warn == -1 && fmods[1].on == 0);   /* (closed: still off) */
    key(RIGHT), key(ENTER);
    CHECK(mods_warn == -1 && last_op == 4 && fmods[1].on == 1 && fmods[1].asks == 0);   /* (accepted) */
    key(LEFT);
    CHECK(fmods[1].on == 0);
    key(RIGHT);
    CHECK(fmods[1].on == 1 && mods_warn == -1);   /* (accepted once: no warning again) */
    /* (version 36: b's page after the mods, its settings then its permissions, before the cheats; its lines chosen) */
    h.version = 36, h.mod_page = mod_page, h.mod_setting = mod_setting, h.mod_setting_set = mod_setting_set,
    h.mod_permission = mod_permission, h.mod_permission_set = mod_permission_set;
    kinds.clear();
    for (const ModLine& l : mod_lines()) kinds += l.kind;
    CHECK(kinds == "mmmgvvrqhscc");
    mods_sel = 0;
    key(DOWN), key(DOWN), key(DOWN);   /* (the three mods, then over the heading to b's first setting) */
    CHECK(mods_sel == 4);
    key(RIGHT);
    CHECK(page_keys == 1 && setting_sets == 1 && mods_sel == 4);
    key(DOWN), key(DOWN);   /* (the second setting, then over the heading to the permission) */
    CHECK(mods_sel == 7);
    /* (version 36: Off for b, which App needs, asks again first; Restart now under the mods while a switch waits for a
       restart; Start again for b, stopped by its faults, before its page's lines) */
    h.version = 36, h.mod_live = mod_live_fake, h.mod_dependents = mod_dependents, h.mod_restart = mod_restart;
    fmods[0].on = 1, restart_offered = true, b_can_restart = 1;
    kinds.clear();
    for (const ModLine& l : mod_lines()) kinds += l.kind;
    CHECK(kinds == "mmmRxgvvrqhscc");
    mods_sel = 0;
    const int edits_41 = edits;
    key(LEFT);
    CHECK(fmods[0].on == 1 && edits == edits_41 && mods_off_confirm == 0 && mods_off_names == "App");   /* (asked first) */
    key(LEFT);
    CHECK(fmods[0].on == 0 && edits == edits_41 + 1 && mods_off_confirm == -1);   /* (Off again: off, App with it) */
    key(RIGHT);
    CHECK(fmods[0].on == 1 && mods_off_confirm == -1);
    key(DOWN), key(LEFT);   /* (a: no mod needs it, off at once) */
    CHECK(mods_sel == 1 && fmods[1].on == 0 && mods_off_confirm == -1);
    key(DOWN), key(DOWN);   /* (c, then Restart now) */
    CHECK(mods_sel == 3);
    key(ENTER);
    CHECK(restarts_now == 1);
    key(DOWN);
    CHECK(mods_sel == 4);
    key(ENTER);
    CHECK(mod_restarts == 1);
    h.mod_live = nullptr, h.mod_dependents = nullptr, h.mod_restart = nullptr;   /* (a host without the live switch: neither
                                                                                     line, and Off at once) */
    kinds.clear();
    for (const ModLine& l : mod_lines()) kinds += l.kind;
    CHECK(kinds == "mmmgvvrqhscc");
    h.version = 35;   /* (an older host: no page lines) */
    kinds.clear();
    for (const ModLine& l : mod_lines()) kinds += l.kind;
    CHECK(kinds == "mmmhscc");
    /* (longshot) a system mod (its id system/...: only the host's loader gives one), first in the host's list: under "Built
       in", the player's mods under their own heading; it is never picked up, and no mod moves above it */
    const char* was = fmods[0].name;
    fmods[0].name = "system/insp";
    kinds.clear();
    for (const ModLine& l : mod_lines()) kinds += l.kind;
    CHECK(kinds == "bmummhscc");
    mods_grab = -1, mods_sel = 1;
    key(UP);
    CHECK(mods_sel == 1);   /* (the heading above it is never chosen) */
    const int edits_sys = edits;
    key(ENTER);
    CHECK(mods_grab == -1 && edits == edits_sys);   /* (not picked up) */
    key(DOWN);
    CHECK(mods_sel == 3);   /* (over "Your mods" to the first of the player's) */
    key(ENTER);
    CHECK(mods_grab == 1);
    key(UP);
    CHECK(mods_grab == 1 && edits == edits_sys && !strcmp(fmods[0].name, "system/insp"));   /* (not above the system mod) */
    key(DOWN);
    CHECK(mods_grab == 2 && mods_sel == 4 && edits == edits_sys + 1);   /* (down a place: its line follows it) */
    key(ENTER);
    fmods[0].name = was;
    kinds.clear();
    for (const ModLine& l : mod_lines()) kinds += l.kind;
    CHECK(kinds == "mmmhscc");   /* (no system mod: no heading) */
    nmods = 0;
    CHECK(!tab_shown(TAB_MODS));
    printf("PASS: the Mods tab: its lines, the switches, moving a mod, the cheats, a library's dependents asked about, Restart "
           "now and Start again, the Built in group of system mods; hidden without mods or an older host\n");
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
    need(ver >= 35 and all(f in api for f in ("(*mod_info)", "(*mod_edit)", "(*mods_changed)", "(*cheat_info)", "(*cheat_set)")),
         "MkwVkHost has no Mods tab functions (API version 35)")
    need(ver >= 36 and "int (*mod_code)(int i, const char **warning);" in api and
         re.search(r"hos_cheat_set,\s*hos_mod_code,", backend) and "host->version >= 36 && host->mod_code" in menu,
         "MkwVkHost has no mod_code (API version 36), or the host or the menu does not use it")
    # (version 36: whether a switched mod's code waits for a build; the restart line and question say "needs a build" for it,
    # and the question what applies when)
    need(ver >= 36 and "int (*mod_build)(int i);" in api and re.search(r"hos_mod_code,[^\n]*\s*hos_mod_build,", backend) and
         "host->version >= 36 && host->mod_build && host->mod_build(i)" in menu,
         "MkwVkHost has no mod_build (API version 36), or the host or the menu does not use it")
    need("mod_needs_build(i), mod_live(i)})" in block(menu, "std::vector<mr::Mod> mods_now() {") and
         'i18n::tr("its code needs a build")' in block(menu, "RestartTexts restart_texts() {"),
         "the restart texts do not say which switched mods' code waits for a build (menu_restart.h mod_changes' build)")
    need("if (m.build)" in block(menu, "std::string counted_mods(const mr::ModChanges& m) {"),
         "the Restart needed line's count of mods does not say how many need a build")
    need(re.search(r"hos_prompts_live_parts,\s*host_screen_size,\s*host_take_text,\s*hos_options_file,\s*hos_audio_output_count,\s*hos_audio_output_info,\s*hos_audio_output_select,\s*hos_audio_output_state,\s*hos_mic_test,\s*hos_perf_info,\s*host_main_thread_times,\s*host_out_of_memory,\s*hos_monitor_count,\s*hos_monitor_info,\s*hos_monitor_select,\s*hos_perf_tracking,\s*hos_sdl_rumble_test,\s*hos_nfc_count,\s*hos_nfc_name,\s*hos_nfc_tap,\s*hos_nfc_state,\s*hos_nfc_dir,\s*hos_nfc_scan,\s*hos_nfc_scan_name,\s*hos_ab_frame,[^\n]*\s*hos_mod_info,\s*hos_mod_edit,\s*hos_mods_changed,\s*hos_cheat_info,\s*hos_cheat_set", backend),
         "host/rx_backend.c does not give the back end the mods' functions, in MkwVkHost's order")
    # (version 36: a script mod's switch while the game runs; after the texture packs' functions, last in MkwVkHost and in
    # host/rx_backend.c's vk_host)
    need(ver >= 36 and "int (*mod_live)(int i);" in api and "int (*mod_dependents)(int i, const char **names);" in api and
         "int (*mod_restart)(int i);" in api and
         re.search(r"hos_texture_replacement_free,[^\n]*\s*hos_mod_live,\s*hos_mod_dependents,\s*hos_mod_restart,", backend) and
         "host->version >= 36 && host->mod_live && host->mod_live(i)" in menu,
         "MkwVkHost has no mod_live, mod_dependents and mod_restart (API version 36), or the host or the menu does not use them")
    modpage = (ROOT / "gpu/vk/modpage.h").read_text(encoding="utf-8")
    need(all(f in modpage for f in ("int status;", "int live;", "int can_restart;", "MKWVK_MOD_STATUS_STOPPED")),
         "gpu/vk/modpage.h: a mod's page has no live state (version 36)")
    # (a live mod is never a restart's: neither its line's mark nor the restart texts name it)
    need("return !m.live && m.on != on;" in block(menu, "bool mod_switched(const char* name, bool on) {") and
         "mod_live(i)})" in block(menu, "std::vector<mr::Mod> mods_now() {"),
         "a script mod switched while the game runs is marked or named as waiting for a restart")
    need("Takes effect when you restart" in menu and "Needs a rebuild" in menu,
         "the Mods tab does not say when a switch that is not live takes effect")
    titles = re.search(r"tab_titles\[TAB_COUNT\] = \{([^}]*)\}", menu).group(1)
    need('"Mods"' in titles and titles.index('"Mods"') < titles.index('"Debug"'), "the tab strip has no Mods title before Debug")
    need("if (!tab_shown(i)) continue;" in menu and "while (!tab_shown(cur_tab));" in menu,
         "the Mods tab is not left out of the strip and the tab keys without mods")
    need("draw_mods(c, cx0, cx1, hx0, hx1, narrow, hh);" in menu and "mods_tick(press, changed);" in menu,
         "the Mods tab is not drawn or not given its keys")
    need('restart_names[mods_slot] = "the mods"' in menu and "host->mods_changed()" in menu,
         "the restart question does not count the mods' order and switches")
    # (the restart line and question name the mods switched, from the mods as the game started: kept before the tab's first
    # change, and a change told to the restart state as set_row tells a row's, so Later is asked again after another one)
    need("mr::mod_changes(mods_start, mods_now()," in menu,
         "the restart line and question do not name the mods a restart would switch (menu_restart.h mod_changes)")
    line = block(menu, "std::string restart_line(")
    need("mr::line_forms(t.rows," in line and "mr::mods_part(t.mods, counted_mods(t.mods)," in line,
         "the Restart needed line does not group the mods after the rows (one by name, more as a count, the order after them: "
         "menu_restart.h mods_part and line_forms)")
    # (restart_texts asks the host for every mod: the line takes the caller's, so the Mods tab asks once a frame, not twice)
    need("const RestartTexts& t" in line and "restart_texts()" not in line,
         "restart_line makes its own restart_texts (mod_info for every mod again) where its caller has them")
    need("waiting.all && !only_this ? restart_line(c, waiting," in menu,
         "the Mods tab shows the Restart needed line when only the selected mod's own switch waits for a restart, or asks the "
         "host for its texts twice a frame")
    # (Russian and Polish ask for a third form for 5 and up, as the settings' count has; untranslated it falls back to " mods")
    need('counted_text(n, " mod", " mods", " mods (many)")' in menu and "if (form == 2 && !strcmp(word, many))" in menu,
         "the mods' count has not the settings' plural forms, or shows an untranslated many form as its key")
    ask = menu[menu.index("void draw_ask(ui::Ctx& c) {"):]
    ask = ask[:ask.index("\n}\n")]
    need("counted_settings(" in ask and "counted_mods(" in ask and "t.mods.switched" in ask and "ui::diamond(" in ask,
         "the restart question does not count the settings and the mods and list them under it")
    need("t.mods.build ?" in ask and "build_h" in ask and "Everything else applies at the restart." in ask,
         "the restart question does not say, when a mod's code waits for a build, what applies at the restart and what at a build")
    at = menu.find("if (cur_tab == TAB_MODS) {   // (the Mods tab: its own lines, draw_mods)")
    keys = menu[at:menu.find("} else {", at)] if at >= 0 else ""
    order = [keys.find(s) for s in ("mods_tick(press, changed);", "restart_state.note(now);")]
    need(min(order) >= 0 and order == sorted(order), "menu_tick does not tell the restart state of a mod's change")
    # (the start's mods are kept once, in restart_init (menu_init), before any frame or the control bridge: restart_values runs
    # on the draw path without menu_mu and on the bridge's thread, and two of those at once wrote mods_start and called mod_info)
    need("mods_keep_start();" in block(menu, "void restart_init() {"),
         "restart_init does not keep the mods as the game started (mods_keep_start)")
    need(menu.count("mods_keep_start();") == 1,
         "mods_keep_start is called outside restart_init: from the draw path or the control bridge it races itself")
    need("mod_switched(n, e != 0)" in menu, "a mod switched otherwise than at the start is not marked on its line")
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
