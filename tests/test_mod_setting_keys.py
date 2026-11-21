"""A mod's setting lines' keys in the Insert menu's Mods tab (gpu/vk/vk_menu.cpp mods_page_tick), cut from the source and run
against a fake host (no game required).

R, as Delete, puts back a setting's default (mod_setting_set with "null"); R is one of the keys menu_tick reads (its keys
table, which gives its press its place). While a keybind waits for its key, R binds R, not the default. While a text setting's
field has the keyboard, R types an "r" (text_edit, cut too), and by text: menu_tick gives the field its keys before the Mods
tab's (the editing branch comes before mods_tick in the same chain), so the page never sees R then.

    python -I -B tests/test_mod_setting_keys.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import srccut   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

FIXTURE = r'''#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#ifndef _Static_assert
#define _Static_assert static_assert   /* (rx_nvn.h is C) */
#endif
#include "vk_api.h"
enum { VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0D, VK_ESCAPE = 0x1B, VK_END = 0x23, VK_HOME = 0x24, VK_LEFT = 0x25,
       VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2D, VK_DELETE = 0x2E, VK_F1 = 0x70 };
enum { R_PRESS = %R_PRESS%, N_PRESS = %N_PRESS% };
static const bool menu_takes_r = %MENU_TAKES_R%;   /* (R in menu_tick's keys: its press taken from the queue before the page) */
%TEXT%
TextField* editing = nullptr;
void edit_start(TextField& f, const char* (*)()) { editing = &f; }
const MkwVkHost* host;
struct ModLine { char kind; int index; int sub = 0; };
int mods_page_open = -1;
float mods_page_scroll = 0;
bool mods_listening = false;
bool mod_is_system(const char* name) { return name && !strncmp(name, "system/", 7); }
bool can_mods() { return true; }
bool can_mod_pages() { return true; }
int64_t prof_now() { return 1; }
const char* modui_key_name(int vk) {
    static char b[2];
    if (vk >= 'A' && vk <= 'Z') return b[0] = (char)vk, b[1] = 0, b;
    return nullptr;
}
bool modui_has_settings(const char*) { return false; }
static int types[2] = {MKWVK_SETTING_TOGGLE, MKWVK_SETTING_TEXT};
static std::string last_json;
static int sets;
static int r_queued;   /* (R in the window's queue: what take_key_press would give the keybind's wait) */
static int mod_setting(int i, int k, MkwVkModSetting* out) {
    if (i || k < 0 || k > 2) return 0;
    *out = MkwVkModSetting{};
    out->id = "s", out->label = "S", out->help = "", out->unit = "", out->text = "abc", out->key = "", out->pad = "";
    out->type = k == 2 ? MKWVK_SETTING_KEYBIND : types[k], out->editable = 1, out->on = 1, out->is_default = 0, out->max_length = 63;
    return 1;
}
static int mod_setting_set(int, int, const char* json) { sets++, last_json = json; return 1; }
static int take_key_press(int vk) {
    if (vk == 'R' && r_queued) return r_queued = 0, 1;
    return 0;
}
namespace {
%BODY%
}
static int failed;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); failed++; } } while (0)
static bool tick(int k, int press_i) {
    bool press[N_PRESS] = {};
    if (press_i >= 0) press[press_i] = true;
    bool used = false;
    mods_page_tick(ModLine{'v', 0, k}, press, used);
    return used;
}
int main() {
    MkwVkHost h{};
    h.version = MKWVK_API_VERSION, h.mod_setting = mod_setting, h.mod_setting_set = mod_setting_set,
    h.take_key_press = take_key_press;
    host = &h;
    if (R_PRESS < 0) {
        std::printf("FAIL: R is not one of menu_tick's keys (its keys table)\n");
        return 1;
    }
    /* R on a changed toggle: its default, as Delete */
    sets = 0, last_json.clear();
    CHECK(tick(0, R_PRESS) && sets == 1 && last_json == "null");
    sets = 0, last_json.clear();
    CHECK(tick(0, 8) && sets == 1 && last_json == "null");   /* (Delete still) */
    /* R on a text setting (not typing): its default too, the field not opened */
    sets = 0, last_json.clear(), editing = nullptr;
    CHECK(tick(1, R_PRESS) && sets == 1 && last_json == "null" && !editing);
    /* Enter opens its field; there R types an "r" */
    CHECK(tick(1, 7) && editing == &mod_field && !strcmp(mod_field.text, "abc"));
    CHECK(text_edit(*editing, 'r') == kTextGoOn && !strcmp(mod_field.text, "abcr"));
    /* a keybind waiting for its key: R binds R (the menu's press, or the queue's), not its default */
    sets = 0, last_json.clear();
    CHECK(tick(2, 7) && mods_listening);
    r_queued = !menu_takes_r;
    CHECK(tick(2, R_PRESS) && !mods_listening && sets == 1 && last_json.find("\"key\":\"R\"") != std::string::npos);
    if (failed) return 1;
    std::printf("ok\n");
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="g++")
    a = ap.parse_args()
    where = "gpu/vk/vk_menu.cpp"
    menu = (ROOT / where).read_text(encoding="utf-8")
    failures = []
    tick = srccut.block(menu, "void menu_tick() {", where)
    m = re.search(r"enum \{ K_N = (\d+) \};\s*static bool held\[K_N\];\s*static const int keys\[K_N\] = \{(.*?)\};", tick, re.S)
    if not m:
        print("FAIL: %s menu_tick: no keys table" % where)
        return 1
    keys = [k.strip() for k in re.sub(r"//[^\n]*", "", m.group(2)).split(",") if k.strip()]
    r_press = keys.index("'R'") if "'R'" in keys else -1
    # (the field has the keyboard: its branch before the Mods tab's, in the same chain)
    at_edit = tick.find("} else if (open_now.load() && editing) {")
    at_mods = tick.find("mods_tick(press, changed)")
    if at_edit < 0 or at_mods < 0 or at_edit > at_mods:
        failures.append("%s menu_tick: a text field's keys are not taken before the Mods tab's (mods_tick)" % where)
    text = (srccut.between(menu, "struct TextField {", "/// A field's text set whole", where) +
            srccut.block(menu, "void text_set(TextField& f, const char* t) {", where))
    body = srccut.between(menu, "int mods_listen_mod = -1", "/// The page's lines' help", where)
    src = (FIXTURE.replace("%TEXT%", text).replace("%BODY%", body).replace("%R_PRESS%", str(r_press))
           .replace("%N_PRESS%", m.group(1)).replace("%MENU_TAKES_R%", "true" if r_press >= 0 else "false"))
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        (tmp / "fixture.cpp").write_text(src, encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([a.cxx, "-std=c++20", "-I", str(ROOT / "gpu/vk"), str(tmp / "fixture.cpp"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        sys.stdout.write(r.stdout)
        if r.returncode:
            failures.append("%s mods_page_tick: the setting lines' keys (above)" % where)
    for f in failures:
        print("FAIL:", f)
    if not failures:
        print("test_mod_setting_keys: ok")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
