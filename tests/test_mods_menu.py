"""The Insert menu's Mods tab (gpu/vk/vk_menu.cpp) and what the host gives it (gpu/vk/vk_api.h, host/rx_backend.c).

Builds the tab's pages, their lines and keys (mod_lines, mods_step, mods_tick, mods_back, mods_click_press: from the source
as it is) against a fake host, and checks: the tab is the list of mods alone, in their order (no switch, cheat or page line
on it); Enter, or a click, opens a mod's page: its switch first (Left, Right, Enter, the halves' clicks), its Permissions
line (Enter opens their own page), its settings, its cheats (a file's own headings shown, never chosen), what it has, and
Move in the list, which goes back to the list with the mod picked up (Up and Down move it a place, not past the ends, Enter
or Esc put it down); Back goes from the Permissions to the page's Permissions line and from the page to the mod's line on
the list, and is the menu's on the list; the page follows its mod when its place changes and goes back to the list when it
went. A master code or an unsupported cheat does not switch; an older host (version 34) shows no Mods tab. With a version
36 host, On for a mod whose code waits for acceptance opens its warning instead of turning it on: Left or Esc closes it,
Enter accepts (mod_edit op 4), and an accepted mod switches as any other; Off for a library that running mods need asks
again first; Restart now under the list, Start again on the page (and no Reload line: the mod inspector's); the list's
words for a mod; the Built in group of system mods, whose page has no Move; a mod with a debug page: its Open debug page
key among its settings and its Debug line last, which opens the page, and Back from the page to that line. And by text:
the API's version and functions (version 46: the snapshot and the edits by id, tests/test_mods_menu_race.py), the host's
table, the tab strip's title, the restart question's slot for the mods, that its texts name the mods switched
(by behaviour: tests/test_menu_restart.cpp), that a mod's change is told to the restart state, and that menu_tick gives the
tab its Back and its clicks.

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
#include <cstdlib>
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
/* (version 45: a script mod's page; b is one, with two settings and a permission) */
static int page_keys, setting_sets;
static int b_can_restart;   /* (version 45: b stopped by its faults) */
static int mod_page(int i, MkwVkModPage* out) {
    if (i < 0 || i >= nmods || strcmp(fmods[i].name, "b")) return 0;
    *out = MkwVkModPage{};
    out->id = "local/b", out->name = "b", out->version = "1.0.0", out->author = "", out->state = "", out->settings = 2,
    out->permissions = 1, out->live = 1, out->can_restart = b_can_restart;
    return 1;
}
/* (version 45: b is a script mod whose switch applies at once, and a running mod, App, needs it) */
static int mod_restarts, restarts_now;
static bool restart_offered;
static int mod_live_fake(int i) { return i >= 0 && i < nmods && !strcmp(fmods[i].name, "b"); }
static int mod_dependents(int i, const char** names) {
    *names = mod_live_fake(i) ? "App" : "";
    return mod_live_fake(i);
}
static int mod_restart(int i) { (void)i; return ++mod_restarts; }
static int mod_setting(int i, int k, MkwVkModSetting* out) {
    if (k == MKWVK_MOD_SETTING_DEBUG_KEY && i >= 0 && i < nmods) {   /* (the host's Open debug page row: a keybind, none) */
        *out = MkwVkModSetting{};
        out->id = "$debugKey", out->label = "Open debug page", out->help = "", out->unit = "", out->text = "", out->key = "",
        out->pad = "", out->type = MKWVK_SETTING_KEYBIND, out->editable = 1, out->is_default = 1;
        return 1;
    }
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
/* (outside the cut, before it: a version 45 host's mod_live, as vk_menu.cpp's) */
bool mod_live(int i) { return host && host->version >= 45 && host->mod_live && host->mod_live(i); }
''' + "%BODY%" + r'''
/* (outside the cut, after it: Restart now's offer and press, the menu's clock) */
bool mods_restart_offer() { return can_mod_live() && restart_offered; }
void mods_restart_now() { restarts_now++; }
int64_t mods_now_ns() { return 0; }
/* (outside the cut: the page lines' keys and the own page's test, vk_menu.cpp's own after it) */
bool mods_has_page(const char* id) { (void)id; return false; }
/* (b's debug page: mounted while b_debug; its Debug line opens it, mods_open_debug, and the menu closes over it) */
static bool b_debug;
static int debug_opened = -1;
bool mods_has_debug(const char* id) { return b_debug && id && !strcmp(id, "local/b"); }
void mods_open_debug(int i) { debug_opened = i; }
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
    if (k == 5 && mods_back()) return;   /* (Esc: as menu_tick, the tab's Back first) */
    mods_tick(press, changed);
}
enum { UP = 1, DOWN = 2, LEFT = 3, RIGHT = 4, ESC = 5, ENTER = 7 };
static std::string kinds_now() {
    std::string k;
    for (const ModLine& l : mod_lines()) k += l.kind;
    return k;
}
/* (the selected line, as the next tick or drawing finds it) */
static ModLine selected() {
    const std::vector<ModLine> lines = mod_lines();
    int i = std::clamp(mods_sel_of(lines), 0, (int)lines.size() - 1);
    if (!mod_line_chosen(lines[i])) i = mods_step(lines, i, 1);   /* (as the tick and the drawing: the first line chosen) */
    return lines[i];
}
int main() {
    MkwVkHost h{};
    h.version = 34, h.mod_info = mod_info, h.mod_edit = mod_edit, h.mods_changed = mods_changed, h.cheat_info = cheat_info,
    h.cheat_set = cheat_set;
    host = &h;
    CHECK(!tab_shown(TAB_MODS) && tab_shown(TAB_GRAPHICS));   /* (a host before version 35: no Mods tab) */
    h.version = 35;
    CHECK(tab_shown(TAB_MODS));
    /* (the tab is the list of mods alone: no switch, no cheat, no page line on it) */
    CHECK(kinds_now() == "mmm");
    key(DOWN), key(RIGHT), key(LEFT);
    CHECK(mods_sel == 1 && fmods[1].on == 0 && mods_view == MODS_LIST);   /* (Left and Right switch nothing on the list) */
    CHECK(mods_click_press(1, 0) == ENTER && mods_click_press(1, 1) == ENTER);   /* (a click on a mod's line opens it) */
    key(UP), key(ENTER);   /* (a's page: its switch, its cheats, what it has, Move in the list) */
    CHECK(mods_view == MODS_PAGE && mods_view_mod == 0 && kinds_now() == "tehsccaiM");
    CHECK(selected().kind == 'e');   /* (its switch first) */
    CHECK(mods_click_press(1, -1) == LEFT && mods_click_press(1, 1) == RIGHT);   /* (the switch's halves: Off, On) */
    key(LEFT);
    CHECK(fmods[0].on == 0);
    key(RIGHT);
    CHECK(fmods[0].on == 1);
    key(ENTER);
    CHECK(fmods[0].on == 0);   /* (Enter: the other) */
    key(ENTER);
    CHECK(fmods[0].on == 1);
    key(DOWN);   /* (over its cheats' headings to the first cheat) */
    CHECK(selected().kind == 'c' && selected().index == 1);
    key(RIGHT);
    CHECK(fcheats[1].on == 1);
    key(ENTER);
    CHECK(fcheats[1].on == 0);
    key(DOWN), key(RIGHT), key(LEFT);
    CHECK(selected().index == 2 && fcheats[2].on == 1);   /* (a master code: always on) */
    key(DOWN);   /* (over the About heading to what it has) */
    CHECK(selected().kind == 'i' && selected().sub == MOD_INFO_HAS);
    key(DOWN);
    CHECK(selected().kind == 'M');
    key(DOWN);
    CHECK(selected().kind == 'M');   /* (the page's end) */
    /* (Move in the list: to the list with the mod picked up; Up and Down move it a place, not past the ends) */
    key(ENTER);
    CHECK(mods_view == MODS_LIST && mods_grab == 0 && selected().kind == 'm' && selected().index == 0);
    key(DOWN);
    CHECK(mods_grab == 1 && !strcmp(fmods[1].name, "a") && !strcmp(fmods[0].name, "b"));
    const int before = edits;
    key(DOWN), key(DOWN);   /* (to the last place, then nothing) */
    CHECK(mods_grab == 2 && edits == before + 1 && !strcmp(fmods[2].name, "a"));
    key(UP), key(UP), key(UP);
    CHECK(mods_grab == 0 && edits == before + 3 && !strcmp(fmods[0].name, "a"));
    key(ENTER);
    CHECK(mods_grab == -1 && mods_view == MODS_LIST && selected().index == 0);
    key(ENTER), key(DOWN), key(DOWN), key(DOWN), key(DOWN), key(ENTER), key(ESC);   /* (picked up again; Esc puts it down) */
    CHECK(mods_grab == -1 && mods_view == MODS_LIST);
    /* (Back: from a mod's page to the list, its line selected; on the list Back is the menu's, which closes) */
    key(DOWN), key(DOWN), key(ENTER);
    CHECK(mods_view == MODS_PAGE && mods_view_mod == 2);
    key(ESC);
    CHECK(mods_view == MODS_LIST && selected().kind == 'm' && selected().index == 2);
    CHECK(!mods_back());
    /* (a version 45 host: a mod whose code waits for acceptance) */
    h.version = 45, h.mod_code = mod_code;
    fmods[1].asks = 1, fmods[1].on = 0;
    key(UP), key(ENTER);
    CHECK(mods_view == MODS_PAGE && mods_view_mod == 1 && selected().kind == 'e');
    key(RIGHT);
    CHECK(mods_warn == 1 && fmods[1].on == 0);   /* (On: its warning, not on) */
    CHECK(mods_click_press(1, 1) == ENTER);   /* (On again, its warning open: Accept) */
    key(LEFT);
    CHECK(mods_warn == -1 && fmods[1].on == 0);   /* (closed: still off) */
    key(RIGHT), key(ESC);
    CHECK(mods_warn == -1 && mods_view == MODS_PAGE && fmods[1].on == 0);   /* (Esc: the warning closed, the page kept) */
    key(RIGHT), key(ENTER);
    CHECK(mods_warn == -1 && last_op == 4 && fmods[1].on == 1 && fmods[1].asks == 0);   /* (accepted) */
    key(LEFT);
    CHECK(fmods[1].on == 0);
    key(RIGHT);
    CHECK(fmods[1].on == 1 && mods_warn == -1);   /* (accepted once: no warning again) */
    key(ESC);
    /* (version 45: b's page: its switch, its Permissions line, its settings, what it has; Permissions opens its own page) */
    h.mod_page = mod_page, h.mod_setting = mod_setting, h.mod_setting_set = mod_setting_set, h.mod_permission = mod_permission,
    h.mod_permission_set = mod_permission_set;
    int b = 0;
    while (strcmp(fmods[b].name, "b")) b++;
    CHECK(kinds_now() == "mmm");
    mods_go(MODS_PAGE, b);
    CHECK(kinds_now() == "tepgvvaiiM");   /* (its version and what it has) */
    key(DOWN);
    CHECK(selected().kind == 'p');
    key(ENTER);
    CHECK(mods_view == MODS_PERMS && mods_view_mod == b && kinds_now() == "tq" && selected().kind == 'q');
    key(UP);
    CHECK(selected().kind == 'q');   /* (the title is never chosen) */
    key(ESC);   /* (back to the page, on its Permissions line) */
    CHECK(mods_view == MODS_PAGE && selected().kind == 'p' && selected().index == b);
    key(DOWN);   /* (over the Settings heading to the first setting: its keys are the page's) */
    CHECK(selected().kind == 'v' && selected().sub == 0);
    key(RIGHT);
    CHECK(page_keys == 1 && setting_sets == 1 && selected().kind == 'v');
    key(ESC);   /* (back to the list, on b's line) */
    CHECK(mods_view == MODS_LIST && selected().kind == 'm' && selected().index == b);
    /* (the page follows its mod should its place change, and goes back to the list when the mod went) */
    mods_go(MODS_PAGE, b);
    host->mod_edit(b, b > 0 ? 2 : 3);
    const int b_now = b > 0 ? b - 1 : b + 1;
    CHECK(mods_view == MODS_PAGE && kinds_now() == "tepgvvaiiM" && mods_view_mod == b_now);
    host->mod_edit(b_now, b > 0 ? 3 : 2);
    fmods[b].name = "b2";
    CHECK(kinds_now() == "mmm" && mods_view == MODS_LIST);
    fmods[b].name = "b";
    /* (version 45: Off for b, which App needs, asks again first; Restart now under the mods while a switch waits for a
       restart; Start again for b, stopped by its faults, on its page) */
    h.mod_live = mod_live_fake, h.mod_dependents = mod_dependents, h.mod_restart = mod_restart;
    fmods[b].on = 1, restart_offered = true, b_can_restart = 1;
    CHECK(kinds_now() == "mmmR");
    mods_go(MODS_PAGE, b);
    CHECK(kinds_now() == "tepgvvaiixM");
    const int edits_41 = edits;
    key(DOWN), key(UP), key(LEFT);   /* (on its switch) */
    CHECK(fmods[b].on == 1 && edits == edits_41 && mods_off_confirm == b && mods_off_names == "App");   /* (asked first) */
    key(LEFT);
    CHECK(fmods[b].on == 0 && edits == edits_41 + 1 && mods_off_confirm == -1);   /* (Off again: off, App with it) */
    key(RIGHT);
    CHECK(fmods[b].on == 1 && mods_off_confirm == -1);
    for (int i = 0; i < 9; i++) key(DOWN);
    CHECK(selected().kind == 'M');
    key(UP), key(ENTER);
    CHECK(selected().kind == 'x' && mod_restarts == 1);
    key(ESC);
    for (int i = 0; i < 4; i++) key(DOWN);
    CHECK(mods_view == MODS_LIST && selected().kind == 'R');
    key(ENTER);
    CHECK(restarts_now == 1);
    h.mod_live = nullptr, h.mod_dependents = nullptr, h.mod_restart = nullptr;   /* (a host without the live switch: none of
                                                                                    those lines) */
    CHECK(kinds_now() == "mmm");
    mods_go(MODS_PAGE, b);
    CHECK(kinds_now() == "tepgvvaiiM");
    /* (a debug page mounted: the Open debug page key under its settings (the host's row), the Debug line last, at the
       bottom of About; Enter or a click on it opens the page; Back from the page comes to the Debug line again) */
    b_debug = true;
    CHECK(kinds_now() == "tepgvvvaiiMD");
    {
        const std::vector<ModLine> lines = mod_lines();
        CHECK(lines[6].kind == 'v' && lines[6].sub == MKWVK_MOD_SETTING_DEBUG_KEY && lines.back().kind == 'D' &&
              lines.back().index == b);
        CHECK(mods_click_press((int)lines.size() - 1, 0) == ENTER);
    }
    for (int i = 0; i < 12; i++) key(DOWN);
    CHECK(selected().kind == 'D');   /* (the page's end) */
    key(UP), key(UP), key(UP), key(UP);   /* (Move, what it has twice, over the About heading) */
    CHECK(selected().kind == 'v' && selected().sub == MKWVK_MOD_SETTING_DEBUG_KEY);   /* (its key: the page's keys) */
    const int keys_before = page_keys;
    key(RIGHT);
    CHECK(page_keys == keys_before + 1);
    for (int i = 0; i < 12; i++) key(DOWN);
    key(LEFT);
    CHECK(debug_opened == -1);   /* (Left does nothing on it) */
    key(ENTER);
    CHECK(debug_opened == b);
    debug_opened = -1;
    mods_go(MODS_LIST, -1);   /* (the player went elsewhere in the tab, the menu closed over the page) */
    mods_debug_back(b);
    CHECK(mods_view == MODS_PAGE && mods_view_mod == b && selected().kind == 'D' && selected().index == b);
    key(ESC);   /* (and Back from there is the page's own: to the list, on b's line) */
    CHECK(mods_view == MODS_LIST && selected().kind == 'm' && selected().index == b);
    b_debug = false;
    mods_go(MODS_PAGE, b);
    CHECK(kinds_now() == "tepgvvaiiM");   /* (no debug page: neither line) */
    h.version = 35;   /* (an older host: no page lines) */
    CHECK(kinds_now() == "teaiM");
    mods_go(MODS_LIST, -1);
    /* (the list's words for a mod) */
    CHECK(mod_status_text(true, MKWVK_MOD_STATUS_RUNNING, false, false, false, false) == "On");
    CHECK(mod_status_text(false, MKWVK_MOD_STATUS_OFF, false, true, true, true) == "Off, needs a rebuild, unsafe");
    CHECK(mod_status_text(true, MKWVK_MOD_STATUS_FILES, false, true, false, false) == "On, waits for restart");
    CHECK(mod_status_text(true, MKWVK_MOD_STATUS_STOPPED, true, false, false, false) == "Faulted");
    CHECK(mod_status_text(true, MKWVK_MOD_STATUS_WAITING, false, false, false, false) == "On, waits for permissions");
    /* (longshot) a system mod (its id system/...: only the host's loader gives one), first in the host's list: under "Built
       in", the player's mods under their own heading; its page has no Move in the list, and no mod moves above it */
    const char* was = fmods[0].name;
    fmods[0].name = "system/insp";
    CHECK(kinds_now() == "bmumm");
    mods_grab = -1, mods_sel = 1, mods_sel_known = false;
    key(UP);
    CHECK(mods_sel == 1);   /* (the heading above it is never chosen) */
    key(ENTER);
    CHECK(mods_view == MODS_PAGE && kinds_now().find('M') == std::string::npos);
    key(ESC), key(DOWN);
    CHECK(selected().kind == 'm' && selected().index == 1);   /* (over "Your mods" to the first of the player's) */
    key(ENTER);
    for (int i = 0; i < 8; i++) key(DOWN);
    CHECK(selected().kind == 'M');
    const int edits_sys = edits;
    key(ENTER), key(UP);
    CHECK(mods_grab == 1 && edits == edits_sys && !strcmp(fmods[0].name, "system/insp"));   /* (not above the system mod) */
    key(DOWN);
    CHECK(mods_grab == 2 && selected().index == 2 && edits == edits_sys + 1);   /* (down a place: its line follows it) */
    key(ENTER);
    fmods[0].name = was;
    CHECK(kinds_now() == "mmm");   /* (no system mod: no heading) */
    nmods = 0;
    CHECK(!tab_shown(TAB_MODS));
    printf("PASS: the Mods tab: the list of mods alone, each opening its page (its switch, Permissions and their page, its "
           "settings, cheats and what it has, a debug page's key and Debug line), Back to the line it came from, moving a mod on the list, a code mod's warning, a "
           "library's dependents asked about, Restart now and Start again, the Built in group; hidden without mods or "
           "an older host\n");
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
    need(ver >= 45 and "int (*mod_code)(int i, const char **warning);" in api and
         re.search(r"hos_cheat_set,\s*host_ab_value,[^\n]*\s*(?:nvn_output_preview_request,\s*)?(?:host_input_record,[^\n]*\s*hos_input_recording_at,\s*)?(?:hos_reset_binding,\s*hos_rebind_control,\s*hos_binding_is_default,\s*)?hos_mod_code,", backend) and "host->version >= 45 && host->mod_code" in menu,
         "MkwVkHost has no mod_code (API version 45), or the host or the menu does not use it")
    # (version 45: whether a switched mod's code waits for a build; the restart line and question say "needs a build" for it,
    # and the question what applies when)
    need(ver >= 45 and "int (*mod_build)(int i);" in api and re.search(r"hos_mod_code,[^\n]*\s*hos_mod_build,", backend) and
         "host->version >= 45 && host->mod_build && host->mod_build(i)" in menu,
         "MkwVkHost has no mod_build (API version 45), or the host or the menu does not use it")
    need("mod_needs_build(i), mod_live(i)," in block(menu, "std::vector<mr::Mod> mods_now() {") and
         'i18n::tr("its code needs a build")' in block(menu, "RestartTexts restart_texts() {"),
         "the restart texts do not say which switched mods' code waits for a build (menu_restart.h mod_changes' build)")
    need("if (m.build)" in block(menu, "std::string counted_mods(const mr::ModChanges& m) {"),
         "the Restart needed line's count of mods does not say how many need a build")
    need(re.search(r"hos_prompts_live_parts,\s*host_screen_size,\s*host_take_text,\s*hos_options_file,\s*hos_audio_output_count,\s*hos_audio_output_info,\s*hos_audio_output_select,\s*hos_audio_output_state,\s*hos_mic_test,\s*hos_perf_info,\s*host_main_thread_times,\s*host_out_of_memory,\s*hos_monitor_count,\s*hos_monitor_info,\s*hos_monitor_select,\s*hos_perf_tracking,\s*hos_sdl_rumble_test,\s*hos_nfc_count,\s*hos_nfc_name,\s*hos_nfc_tap,\s*hos_nfc_state,\s*hos_nfc_dir,\s*hos_nfc_scan,\s*hos_nfc_scan_name,\s*hos_ab_frame,[^\n]*\s*hos_mod_info,\s*hos_mod_edit,\s*hos_mods_changed,\s*hos_cheat_info,\s*hos_cheat_set", backend),
         "host/rx_backend.c does not give the back end the mods' functions, in MkwVkHost's order")
    # (version 45: a script mod's switch while the game runs; after the texture packs' functions, last in MkwVkHost and in
    # host/rx_backend.c's vk_host)
    need(ver >= 45 and "int (*mod_live)(int i);" in api and "int (*mod_dependents)(int i, const char **names);" in api and
         "int (*mod_restart)(int i);" in api and
         re.search(r"hos_texture_replacement_free,[^\n]*\s*hos_mod_live,\s*hos_mod_dependents,\s*hos_mod_restart,", backend) and
         "host->version >= 45 && host->mod_live && host->mod_live(i)" in menu,
         "MkwVkHost has no mod_live, mod_dependents and mod_restart (API version 45), or the host or the menu does not use them")
    # (version 46: the Mods tab from the host's snapshot, built on the game's thread, and its edits by id; MkwVkHost's five
    # last, the host's in vk_host's order; the renderer's table answered from it (gpu/vk/mods_view.cpp, installed at
    # mkwvk_init) and the snapshot taken as the frame begins, before menu_tick: tests/test_mods_menu_race.py runs it)
    vk_main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    need(ver >= 46 and "const struct MkwVkModsSnapshot *(*mods_snapshot)(int reading);" in api and
         "void (*mod_edit_id)(const char *id, int op);" in api and
         re.search(r"modrt_world_take, modrt_world_give,[^\n]*\s*hos_mods_snapshot, hos_mod_edit_id, hos_mod_setting_set_id, "
                   r"hos_mod_permission_set_id,\s*hos_mod_restart_id,", backend) and
         "h->version < 46 ? offsetof(MkwVkHost, mods_snapshot) :" in vk_main and "mods_view_install(&host_storage);" in vk_main and
         "mods_view_frame();   // (version 46" in replay,
         "MkwVkHost has no Mods tab snapshot (API version 46), or the host, the renderer's start or its frame does not use it")
    modpage = (ROOT / "gpu/vk/modpage.h").read_text(encoding="utf-8")
    need(all(f in modpage for f in ("int status;", "int live;", "int can_restart;", "MKWVK_MOD_STATUS_STOPPED")),
         "gpu/vk/modpage.h: a mod's page has no live state (version 45)")
    # (a live mod is never a restart's: neither its line's mark nor the restart texts name it)
    need("return !m.live && m.on != on;" in block(menu, "bool mod_switched(const char* name, bool on) {") and
         "mod_live(i)," in block(menu, "std::vector<mr::Mod> mods_now() {"),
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
    tick = block(menu, "void menu_tick() {")
    # (a mod's debug page: its Debug line closes the menu under the page; the page's close opens the menu again on the mod's
    # page at the next tick, before the window's keys are read; its key read in play)
    need("modui_open_debug(pg.id, true)" in block(menu, "void mods_open_debug(int i) {") and
         "open_now = false" in block(menu, "void mods_open_debug(int i) {"),
         "the Debug line does not open the debug page from the Mods tab, or leaves the menu open over it")
    need("mods_debug_back(i);" in block(menu, "void mods_debug_reopen() {") and
         "cur_tab = TAB_MODS" in block(menu, "void mods_debug_reopen() {"),
         "a debug page's close does not come back to its mod's page in the Mods tab")
    need(0 <= tick.index("mods_debug_reopen();") < tick.index("modui_tick();"),
         "menu_tick opens the menu again after the window's keys, so the press that closed a debug page is the menu's too")
    need("if (mods_present()) mods_debug_keys();" in tick, "menu_tick does not read the debug pages' keys")
    keys = block(menu, "void mods_debug_keys() {")
    need("MKWVK_MOD_SETTING_DEBUG_KEY" in keys and "(was_open && !open)" in keys and "if (open || keys.empty()" in keys,
         "mods_debug_keys reads the keys every frame, or while the menu is open")
    need("if (press[5] && cur_tab == TAB_MODS && mods_back()) press[5] = false, changed = true;" in tick and
         tick.index("cur_tab == TAB_MODS && mods_back()") < tick.index("else if (press[5]) open_now = false"),
         "menu_tick does not give the Mods tab's pages their Back (mods_back) before Esc closes the menu")
    need("mods_click_press(hit.index, hit.side)" in tick, "menu_tick does not route a click on a Mods tab line by what it is")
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
