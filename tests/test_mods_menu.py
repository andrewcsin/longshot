"""The Insert menu's Mods tab (gpu/vk/vk_menu.cpp) and what the host gives it (gpu/vk/vk_api.h, host/rx_backend.c).

Builds the tab's lines and keys (mod_lines, mods_step, mods_tick, mods_back and a page line's keys, mods_page_tick: from
the source as it is) against a fake host whose rows are a GameModsSnapshot (game/game.h, version 50: the game side's
loader), and checks: the list, the mods in their order, then the cheats of a folder that has no row under a heading; Up and Down step over headings and stop at the ends; Left and Right switch a mod off and on, by its
id; a required system mod is not switched off; Enter opens a mod's page: its switch (Enter accepts the warning of a mod
whose code asks, op 4), its Permissions line, its declared settings (a toggle, a slider's steps and its default again,
sent by the mod's id and the setting's: game_mod_setting_set), its screen effects with the player's switch, a folder's
cheats (a file's own headings shown, never chosen), what it has, and Move in the list, which picks it up on
the list: Up and Down move it a place by its id (not past the ends, never above a system mod), Enter puts it down; its
Permissions page switches an optional permission, asked twice to grant (game_mod_permission_set); Back goes up a page to
the line that opened it; a data cheat switches with Left, Right and Enter, a master code does not; a host without the Mods tab's functions shows no Mods tab. And by text: the API's version and functions, the host's
table, the tab strip's title, the restart question's slot for the mods. The list's own lines: Reload the map first while
one is offered (op 6), Restart now while the order or a switch waits for the next start, Safe start last (op 7, then the
restart; in the tab's Safe start a restart alone; set for the game, nothing).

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
#include <cstdlib>
#include <cstring>
#include <string>
#include <cstddef>
#include <vector>
#ifndef _Static_assert
#define _Static_assert static_assert   /* (rx_nvn.h is C) */
#endif
#include "vk_api.h"
#ifndef VK_ESCAPE
enum { VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0D, VK_ESCAPE = 0x1B, VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27,
       VK_DOWN = 0x28, VK_INSERT = 0x2D, VK_DELETE = 0x2E, VK_F1 = 0x70 };
#endif
enum MenuTab { TAB_GRAPHICS = 0, TAB_MODS = 4 };
const MkwVkHost* host;
struct FakeMod { std::string id; int on, system, required, asks; };
static std::vector<FakeMod> fmods = {{"system/x", 1, 1, 1, 0}, {"local/a", 1, 0, 0, 0}, {"local/b", 0, 0, 0, 0},
                                     {"local/c", 1, 0, 0, 1}};
struct FakeCheat { const char* name; const char* mod; int kind, on; };
// (local/b's folder brings three; one of a folder that has no row stays on the list)
static FakeCheat fcheats[4] = {{"Section", "b", MKWVK_CHEAT_HEADING, 0}, {"Rupees", "b", MKWVK_CHEAT_DATA, 0},
                               {"Master", "b", MKWVK_CHEAT_MASTER, 1}, {"Orphan", "z", MKWVK_CHEAT_DATA, 0}};
static int nmods = 4, accepted;
static uint64_t edits;
static GameModRow frows[8];
static GameModsSnapshot fsnap;
// (local/a's page: a toggle and a slider, a required permission granted and an optional one not)
static GameModSetting fsettings[3];
static GameModPermission fperms[2];
static int toggle_on, slider_at = 3, net_granted;
// (across mods, while shared_on: local/a's keybind setting and local/b's entry share F6; local/a's command and HUD root)
static int shared_on;
static const int clash0[] = {1}, clash1[] = {0};
static const GameModKeybind fkeys[2] = {{"local/a", "go", "Go", "F6", "", 1, 1, clash0}, {"local/b", "x", "X", "F6", "", 0, 1, clash1}};
static const char* const kinds[] = {"Octorok", "Keese"};
static const GameModCommandArg fargs[3] = {{"kind", "Kind", GAME_ARG_CHOICE, 2, kinds, 0, 0, 0, 0, 0, ""},
                                           {"count", "Count", GAME_ARG_NUMBER, 0, nullptr, 1, 4, 1, 0, 1, ""},
                                           {"say", "Say", GAME_ARG_TEXT, 0, nullptr, 0, 0, 0, 0, 0, "hi \"you\""}};
static const GameModCommand fcmds[1] = {{"local/a", "spawn", "Spawn", "", 3, fargs}};
static const GameModHudRoot fhud[1] = {{"local/a", "#1", "HUD", 1, -1, 0}};
static std::string last_set;   // (the last game_mod_setting_set: "id key json", json "null" for its default)
static std::string last_perm;  // (the last game_mod_permission_set: "id name on")
// (the list's own lines: the reload offered, a change waiting for the next start, the Safe start mode; the tab's ops sent)
static uint32_t reload_paths;
static int changed_now, safe_mode, restarts;
static std::string tab_ops;
static const GameModsSnapshot* mods_snapshot(int) {
    for (int i = 0; i < nmods; i++) {
        GameModRow r{};
        r.id = fmods[i].id.c_str(), r.detail = "", r.note = "", r.warning = fmods[i].asks ? "It changes the game's code." : "";
        r.enabled = fmods[i].on, r.system = fmods[i].system, r.required = fmods[i].required, r.asks = fmods[i].asks;
        r.cheats_folder = fmods[i].id == "local/b" ? "b" : "";
        r.modules = fmods[i].id == "local/c" ? "Code module subsdk0: waits for a build (Longshot Builder)." : "";
        r.changes = fmods[i].id == "local/c" ? "Turned off: 2 changes undone." : nullptr;
        if (fmods[i].id == "local/a") {
            r.has_page = 1;
            r.page.id = "local/a", r.page.name = "Alpha", r.page.version = "1.0", r.page.author = "", r.page.state = "Running.";
            r.page.status = GAME_MOD_RUNNING, r.page.running = 1, r.page.live = 1;
            GameModSetting t{};
            t.id = "on", t.label = "On", t.help = "", t.type = GAME_MOD_SETTING_TOGGLE, t.editable = 1, t.on = toggle_on;
            t.text = t.key = t.pad = t.unit = "";
            GameModSetting s = t;
            s.id = "speed", s.label = "Speed", s.type = GAME_MOD_SETTING_SLIDER, s.min = 1, s.max = 5, s.step = 1;
            s.has_min = s.has_max = 1, s.number = slider_at;
            GameModSetting g = t;
            g.id = "go", g.label = "Go", g.type = GAME_MOD_SETTING_KEYBIND, g.key = "F6";
            fsettings[0] = t, fsettings[1] = s, fsettings[2] = g;
            r.nsettings = shared_on ? 3 : 2, r.settings = fsettings, r.page.settings = r.nsettings;
            fperms[0] = GameModPermission{"storage", "keeps its own files", 0, 0, 1};
            fperms[1] = GameModPermission{"net:example.org", "talks to example.org", 2, 1, net_granted};
            r.npermissions = 2, r.permissions = fperms, r.page.permissions = 2;
        }
        frows[i] = r;
    }
    fsnap = GameModsSnapshot{};
    fsnap.count = nmods, fsnap.rows = frows, fsnap.edits = edits;
    fsnap.reload_paths = reload_paths, fsnap.changed = (uint64_t)changed_now, fsnap.safe_start = safe_mode, fsnap.reload_why = "";
    if (shared_on) fsnap.nkeybinds = 2, fsnap.keybinds = fkeys, fsnap.ncommands = 1, fsnap.commands = fcmds, fsnap.nhud = 1, fsnap.hud = fhud;
    return &fsnap;
}
static void mod_edit_id(const char* id, int op) {
    if (!*id) {   /* (the tab's own: no row's edit) */
        tab_ops += std::to_string(op) + ";";
        return;
    }
    edits++;
    int i = 0;
    while (i < nmods && fmods[i].id != id) i++;
    if (i == nmods) return;
    if (op <= 1) fmods[i].on = op;
    else if (op == 4) accepted++, fmods[i].on = 1;
    else if (op <= 3) std::swap(fmods[i], fmods[op == 2 ? i - 1 : i + 1]);
}
static int mod_setting_set(const char* id, const char* key, const char* json) {
    last_set = std::string(id) + " " + key + " " + (json ? json : "null");
    if (!strcmp(key, "on") && json) toggle_on = !strcmp(json, "true");
    if (!strcmp(key, "speed")) slider_at = json ? atoi(json) : 3;
    return 1;
}
static void mod_permission_set(const char* id, const char* name, int on) {
    last_perm = std::string(id) + " " + name + " " + (on ? "1" : "0");
    if (!strcmp(name, "net:example.org")) net_granted = on;
}
static void mod_prompt_answer(uint32_t, int) {}
static int cheat_info(int i, const char** name, const char** mod, const char** note, int* kind, int* on) {
    if (i < 0 || i >= 4) return 0;
    *name = fcheats[i].name, *mod = fcheats[i].mod, *note = "", *kind = fcheats[i].kind, *on = fcheats[i].on;
    return 1;
}
static void cheat_set(int i, int on) { fcheats[i].on = on; }
// (what a page line's keys use of the rest of the menu and of the mods' UI)
struct TextField { char text[64]; int len = 0, caret = 0, max = 63; bool (*allow)(char) = nullptr;
                   const char* (*pad_chars)(const TextField&) = nullptr; };
static TextField* editing;
static void text_set(TextField& f, const char* t) { snprintf(f.text, sizeof f.text, "%s", t), f.len = (int)strlen(f.text); }
static void edit_start(TextField& f, const char* (*)()) { editing = &f; }
static const char* modui_key_name(int vk) { return vk == 'K' ? "K" : nullptr; }
namespace {
''' + "%BODY%" + r'''
bool mods_has_page(const char*) { return false; }
bool mods_has_debug(const char*) { return false; }
void mods_open_debug(const GameModRow&) {}
// (local/a has one screen effect: its line, and the player's switch, op by op)
static std::string fx_switched;
int mods_effect_count(const GameModRow& r) { return r.id && !strcmp(r.id, "local/a") ? 1 : 0; }
void mods_effect_switch(const GameModRow& r, int k, int op) { fx_switched += std::string(r.id) + " " + std::to_string(k) + " " + std::to_string(op) + ";"; }
int64_t mods_now_ns() { return 1; }
void mods_restart_now() { restarts++; }
// (Longshot's own keys: the menu's F1, and a game control on F6, which local/a's and local/b's keybinds share)
int longshot_key_count() { return 2; }
bool longshot_key(int i, std::string& label, std::string& key, std::string& where) {
    if (i < 0 || i > 1) return false;
    label = i ? "A" : "Open the menu", key = i ? "F6" : "F1", where = "the Controls page";
    return true;
}
int longshot_key_of(const char* key) { return key && !strcmp(key, "F1") ? 0 : key && !strcmp(key, "F6") ? 1 : -1; }
''' + "%PAGE%" + r'''
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
static bool press[18];
static void key(int k) {
    std::fill(press, press + 18, false);
    press[k] = true;
    bool changed = false;
    mods_tick(press, changed);
}
static void back() {   /* (Esc, as menu_tick gives it to the tab first) */
    mods_back();
}
static std::string kinds_now() {
    std::string kinds;
    for (const ModLine& l : mod_lines(mods_now(false))) kinds += l.kind;
    return kinds;
}
static char sel_kind() { return mod_lines(mods_now(false))[mods_sel].kind; }
enum { UP = 1, DOWN = 2, LEFT = 3, RIGHT = 4, ESC = 5, ENTER = 7, DEL = 8 };
int main() {
    MkwVkHost h{};
    h.version = MKWVK_API_VERSION, h.mods_snapshot = mods_snapshot, h.mod_edit_id = mod_edit_id,
    h.mod_setting_set = mod_setting_set, h.mod_permission_set = mod_permission_set, h.mod_prompt_answer = mod_prompt_answer,
    h.cheat_info = cheat_info, h.cheat_set = cheat_set;
    host = &h;
    CHECK(tab_shown(TAB_MODS) && tab_shown(TAB_GRAPHICS));
    CHECK(kinds_now() == "mmmmhcS");
    CHECK(!strcmp(mod_name(mods_now(false)->rows[1]), "Alpha") && !strcmp(mod_name(mods_now(false)->rows[2]), "b"));
    /* (the list: Left and Right switch a mod by its id) */
    key(DOWN), key(DOWN), key(RIGHT);
    CHECK(mods_sel == 2 && fmods[2].on == 1);
    key(LEFT);
    CHECK(fmods[2].on == 0);
    /* (Enter opens its page: its switch, its folder's cheats, what it has, Move in the list) */
    key(ENTER);
    CHECK(mods_view == MODS_PAGE && mods_view_id == "local/b" && kinds_now() == "tehsccaiM");
    key(UP);   /* (the title is never chosen) */
    CHECK(sel_kind() == 'e');
    key(RIGHT);
    CHECK(fmods[2].on == 1);
    key(ENTER);
    CHECK(fmods[2].on == 0);
    key(DOWN);   /* (over the headings to the first cheat: a data cheat switches) */
    CHECK(mods_sel == 4 && sel_kind() == 'c');
    key(RIGHT);
    CHECK(fcheats[1].on == 1);
    key(ENTER);
    CHECK(fcheats[1].on == 0);
    key(DOWN), key(RIGHT);
    CHECK(mods_sel == 5 && fcheats[2].on == 1);
    key(LEFT);
    CHECK(fcheats[2].on == 1);   /* (a master code: always on) */
    key(DOWN), key(DOWN);
    CHECK(sel_kind() == 'M');
    key(ENTER);   /* (Move in the list: back on the list, the mod picked up) */
    CHECK(mods_view == MODS_LIST && mods_grab == 2 && mods_grab_id == "local/b");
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
    key(UP), key(LEFT);   /* (the system mod: required, never switched off) */
    CHECK(mods_sel == 0 && fmods[0].on == 1 && edits == before + 2);
    key(ENTER);   /* (a system mod's page has no Move) */
    CHECK(mods_view == MODS_PAGE && kinds_now() == "teai");
    back();
    CHECK(mods_view == MODS_LIST && mods_sel_line.kind == 'm' && mods_sel_line.index == 0);
    /* (local/c asks: its page's switch, Enter, accepts its code's warning) */
    for (int i = 0; i < 3; i++) key(DOWN);
    CHECK(mods_sel == 3 && fmods[3].id == "local/c");
    key(ENTER), key(ENTER);
    CHECK(accepted == 1 && mods_view == MODS_PAGE && kinds_now() == "teaiiiM");   /* (its stop's changes, what it has, its code modules) */
    back();
    /* (local/a's page: its permissions, its settings, what it has) */
    key(UP);
    CHECK(fmods[mods_sel].id == "local/a");
    key(ENTER), key(UP);   /* (its page: the title is never chosen) */
    CHECK(kinds_now() == "tepgvvFfaiiiM" && sel_kind() == 'e');
    key(DOWN), key(DOWN);
    CHECK(sel_kind() == 'v');
    key(RIGHT);
    CHECK(last_set == "local/a on true" && toggle_on == 1);
    key(ENTER);
    CHECK(last_set == "local/a on false");
    key(DOWN), key(RIGHT);
    CHECK(last_set == "local/a speed 4" && slider_at == 4);
    key(LEFT), key(LEFT);
    CHECK(slider_at == 2);
    key(DEL);
    CHECK(last_set == "local/a speed null");
    /* (its screen effect, under the heading: Left Off, Right On, Enter the other) */
    key(DOWN);
    CHECK(sel_kind() == 'f');
    key(LEFT), key(RIGHT), key(ENTER);
    CHECK(fx_switched == "local/a 0 0;local/a 0 1;local/a 0 2;");
    key(UP);
    CHECK(sel_kind() == 'v');
    key(UP), key(UP);
    CHECK(sel_kind() == 'p');
    key(ENTER), key(UP);   /* (its Permissions; the title is never chosen) */
    CHECK(mods_view == MODS_PERMS && kinds_now() == "tqq" && sel_kind() == 'q');
    key(ENTER);   /* (a required one: not switched here) */
    CHECK(last_perm.empty());
    key(DOWN), key(ENTER);   /* (an optional one: asked once, then granted) */
    CHECK(last_perm.empty());
    key(ENTER);
    CHECK(last_perm == "local/a net:example.org 1" && net_granted == 1);
    key(LEFT);   /* (taken back at once) */
    CHECK(last_perm == "local/a net:example.org 0");
    back();
    CHECK(mods_view == MODS_PAGE && mods_sel_line.kind == 'p');
    back();
    CHECK(mods_view == MODS_LIST && mods_sel_line.kind == 'm' && mods_sel_line.index == 2);
    CHECK(!mods_back());   /* (on the list: the menu closes) */
    /* (a cheat of no row's folder, under the mods) */
    key(DOWN);
    key(DOWN);   /* (over its heading) */
    CHECK(mods_sel == 5);
    key(RIGHT);
    CHECK(fcheats[3].on == 1);
    key(ENTER);
    CHECK(fcheats[3].on == 0);
    key(DOWN), key(DOWN);   /* (Safe start, the last) */
    CHECK(mods_sel == 6 && sel_kind() == 'S');
    for (int i = 0; i < 10; i++) key(UP);
    CHECK(mods_sel == 0);
    /* (across mods: Keybinds, Commands, HUD layout under the mods, each a page) */
    shared_on = 1;
    CHECK(kinds_now() == "mmmmTKCUhcS");
    for (int i = 0; i < 4; i++) key(DOWN);
    CHECK(sel_kind() == 'K');
    key(ENTER), key(UP);
    CHECK(mods_view == MODS_KEYS && kinds_now() == "TbbToo" && sel_kind() == 'b');   /* (then Longshot's own keys) */
    {
        std::string title, help, hint;
        mods_shared_help(mods_now(false), ModLine{'b', 0}, title, help, hint);
        CHECK(help.find("Longshot: A") != std::string::npos);   /* (a mod's key that is one of Longshot's) */
        mods_shared_help(mods_now(false), ModLine{'o', 1}, title, help, hint);
        CHECK(title == "Longshot: A" && help.find("Alpha: Go") != std::string::npos);
    }
    key(ENTER);   /* (a keybind setting: waits for a key, as on its mod's page) */
    CHECK(mods_listening && mods_listen_mod == "local/a" && mods_listen_k == 2);
    key(ESC);
    CHECK(!mods_listening);
    key(9);   /* (Backspace: no key) */
    CHECK(last_set == "local/a go {\"key\":null,\"pad\":null}");
    key(DOWN), key(ENTER), key(9);   /* (an entry of the registry: its mod binds it, nothing here) */
    CHECK(!mods_listening && last_set == "local/a go {\"key\":null,\"pad\":null}");
    back();
    CHECK(mods_view == MODS_LIST && mods_sel_line.kind == 'K');
    key(DOWN), key(ENTER), key(UP);
    CHECK(mods_view == MODS_COMMANDS && kinds_now() == "Tkrrr" && sel_kind() == 'k');
    key(DOWN), key(RIGHT), key(DOWN), key(RIGHT), key(RIGHT), key(RIGHT), key(RIGHT);   /* (Keese; 1 up to 4, held there) */
    key(UP), key(UP), key(ENTER);
    CHECK(last_set == "local/a $command {\"id\":\"spawn\",\"args\":{\"kind\":\"Keese\",\"count\":4,\"say\":\"hi \\\"you\\\"\"}}");
    key(DOWN), key(DOWN), key(DOWN), key(ENTER);   /* (the text: typed in the menu's field, its quotes undone) */
    CHECK(editing == &cmd_field && !strcmp(cmd_field.text, "hi \"you\""));
    text_set(cmd_field, "go");
    CHECK(cmd_field_apply() == nullptr);
    editing = nullptr;
    key(UP), key(UP), key(UP), key(ENTER);
    CHECK(last_set == "local/a $command {\"id\":\"spawn\",\"args\":{\"kind\":\"Keese\",\"count\":4,\"say\":\"go\"}}");
    back();
    CHECK(mods_view == MODS_LIST && mods_sel_line.kind == 'C');
    mods_view = MODS_COMMANDS, mods_palette_overlay = true;   /* (opened by the palette's key in play: Back closes the menu) */
    CHECK(!mods_back() && mods_view == MODS_LIST && !mods_palette_overlay);
    mods_select({'C', 0});
    key(DOWN), key(ENTER), key(UP);
    CHECK(mods_view == MODS_HUD && kinds_now() == "Tu" && sel_kind() == 'u');
    key(RIGHT);
    CHECK(last_set == "local/a $hud {\"key\":\"#1\",\"region\":\"top-left\",\"hidden\":false}");
    key(LEFT);   /* (from its own place, back round: hidden) */
    CHECK(last_set == "local/a $hud {\"key\":\"#1\",\"region\":null,\"hidden\":true}");
    back();
    CHECK(mods_view == MODS_LIST && mods_sel_line.kind == 'U');
    shared_on = 0;
    /* (the list's own: Reload the map first while offered, Restart now while a change waits for the next start, Safe start
       last) */
    reload_paths = 2, changed_now = 1;
    CHECK(kinds_now() == "LRmmmmhcS");
    for (int i = 0; i < 12; i++) key(UP);
    CHECK(sel_kind() == 'L');
    key(ENTER);
    CHECK(tab_ops == "6;");
    key(DOWN), key(ENTER);
    CHECK(sel_kind() == 'R' && restarts == 1 && tab_ops == "6;");
    for (int i = 0; i < 12; i++) key(DOWN);
    CHECK(sel_kind() == 'S');
    key(ENTER);   /* (Safe start: the builder's alone, LONGSHOT_SAFE_START=1; the line says how, nothing to press) */
    CHECK(tab_ops == "6;" && restarts == 1);
    safe_mode = 2;
    key(ENTER);   /* (this start is the builder's safe start: said, nothing here) */
    CHECK(tab_ops == "6;" && restarts == 1);
    safe_mode = 1;
    key(ENTER);   /* (Safe start set for the game: nothing here) */
    CHECK(restarts == 1);
    reload_paths = 0, changed_now = 0, safe_mode = 0;
    CHECK(kinds_now() == "mmmmhcS");
    nmods = 0;
    CHECK(!tab_shown(TAB_MODS));
    h.mods_snapshot = nullptr;
    nmods = 4;
    CHECK(!tab_shown(TAB_MODS));
    printf("PASS: the Mods tab: its lines, the switches and moves by id, a mod's page (its switch, a code's acceptance, its "
           "settings, its permissions, its cheats, Move), Back, a cheat of no mod's, Reload the map, Restart now, Safe start, the pages across mods (Keybinds, Commands, HUD layout); hidden "
           "without mods\n");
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
    body = menu[menu.index("bool can_mods() {"):menu.index("// ---- (end of the Mods tab's lines and keys")]
    page = menu[menu.index("int64_t mods_listen_end = 0;"):menu.index("/// The page's lines' help")]
    with tempfile.TemporaryDirectory(prefix="mods-menu-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture.cpp").write_text(FIXTURE.replace("%BODY%", body).replace("%PAGE%", page), encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([a.cxx, "-std=c++20", "-I", str(ROOT / "gpu/vk"), str(tmp / "fixture.cpp"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_mods_menu: failed (exit %d)" % r.returncode)


if __name__ == "__main__":
    main()
