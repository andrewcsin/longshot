"""Mods by their names where the player reads them (gpu/vk/vk_menu.cpp), cut from the source and run against a fake host (no
game required).

The host names a manifest mod by its id (mod_info: "local/enemy-names", what the menu matches it by) and gives its manifest's
name on its page (mod_page: "Enemy Names", the id when mod.json names none); an emulator mod has its folder's name alone.
Checked by behaviour: the restart texts (mods_now, then menu_restart.h's mod_changes) say "Enemy Names (On)", not the id; a
name two mods share is followed by the id ("Twins (local/a)"); a mod without a name, and an emulator mod, keep what they
have. And the Mods tab's helpers (mod_names, mod_shown), where they are. By text: the list, a mod's page title and its
Permissions title, the help's title, a cheat's mod and the dev overlay draw the names, not mod_info's id.

    python -I -B tests/test_mod_names.py [--cxx g++]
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
#include <cstring>
#include <string>
#include <vector>
#ifndef _Static_assert
#define _Static_assert static_assert   /* (rx_nvn.h is C) */
#endif
#include "vk_api.h"
#include "menu_restart.h"
namespace mkwvk {
const MkwVkHost* host;
bool can_mods() { return host != nullptr; }
namespace mr = menu_restart;
struct Fake { const char* id; const char* name; int on; };   /* (name nullptr: an emulator mod, no page) */
static Fake fmods[] = {{"local/enemy-names", "Enemy Names", 0}, {"system/mod-inspector", "Mod inspector", 1},
                       {"Emu Folder", nullptr, 1}, {"local/a", "Twins", 0}, {"local/b", "Twins", 1},
                       {"local/plain", "local/plain", 0}};
static const int nfake = sizeof fmods / sizeof fmods[0];
static int mod_info(int i, const char** name, const char** detail, const char** note, int* on) {
    if (i < 0 || i >= nfake) return 0;
    *name = fmods[i].id, *detail = "", *note = "", *on = fmods[i].on;
    return 1;
}
static int mod_page(int i, MkwVkModPage* out) {
    if (i < 0 || i >= nfake || !fmods[i].name) return 0;
    *out = MkwVkModPage{};
    out->id = fmods[i].id, out->name = fmods[i].name, out->version = "1.0.0", out->author = "", out->state = "";
    return 1;
}
namespace {
%BODY%
}
}
using namespace mkwvk;
static int failed;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); failed++; } } while (0)
int main() {
    MkwVkHost h{};
    h.version = MKWVK_API_VERSION, h.mod_info = mod_info, h.mod_page = mod_page;
    host = &h;
    using Texts = std::vector<std::string>;
    const std::vector<mr::Mod> start = mods_now();
    for (Fake& f : fmods) f.on = !f.on;
    const mr::ModChanges ch = mr::mod_changes(start, mods_now(), "On", "Off");
    for (const std::string& t : ch.switched) std::printf("  switched: %s\n", t.c_str());
    CHECK(ch.switched == (Texts{"Enemy Names (On)", "Mod inspector (Off)", "Emu Folder (Off)", "Twins (local/a) (On)",
                                "Twins (local/b) (Off)", "local/plain (On)"}) && !ch.moved);
#ifdef HAVE_NAMES
    const ModNames n = mod_names();
    CHECK(mod_shown(n, "local/enemy-names") == "Enemy Names" && mod_shown(n, "system/mod-inspector") == "Mod inspector");
    CHECK(mod_shown(n, "local/a") == "Twins (local/a)" && mod_shown(n, "local/b") == "Twins (local/b)");
    CHECK(mod_shown(n, "Emu Folder") == "Emu Folder" && mod_shown(n, "local/plain") == "local/plain");
    CHECK(mod_shown(n, "local/gone") == "local/gone");   /* (not on the list: what it was called) */
    CHECK(n.names.size() == (size_t)nfake && n.names[3] == "Twins" && n.names[2] == "Emu Folder");   /* (the page's title) */
#else
    std::printf("FAIL: vk_menu.cpp has no mod_names and mod_shown (the Mods tab's names)\n");
    failed++;
#endif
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
    body = srccut.between(menu, "/// (a version 37 host) Whether mod i, as it is switched now",
                          "/// Keeps the mods as the game started with them", where)
    have = "ModNames mod_names()" in body and "std::string mod_shown(" in body
    src = ("#define HAVE_NAMES 1\n" if have else "") + FIXTURE.replace("%BODY%", body)
    with tempfile.TemporaryDirectory() as d:
        tmp = Path(d)
        (tmp / "fixture.cpp").write_text(src, encoding="utf-8")
        exe = tmp / "fixture"
        subprocess.run([a.cxx, "-std=c++20", "-I", str(ROOT / "gpu/vk"), str(tmp / "fixture.cpp"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        sys.stdout.write(r.stdout)
        if r.returncode:
            failures.append("%s mods_now, mod_names: the mods' names (above)" % where)

    # (by text: what the Mods tab and the dev overlay draw)
    draw = srccut.block(menu, "void draw_mods(ui::Ctx& c,", where)
    if "mod_names()" not in draw:
        failures.append("%s draw_mods: the mods' names are not asked (mod_names)" % where)
    if re.search(r"case 'm':[^}]*name_cell\(c, na, nb, n,", draw):
        failures.append("%s draw_mods: the list draws a mod by its id (mod_info's name), not its name" % where)
    if re.search(r"l\.kind == 't' \? \(mods_view == MODS_PERMS \? std::string\(n\)", draw):
        failures.append("%s draw_mods: a mod's page and its Permissions are titled by its id" % where)
    if re.search(r"title = sel_kind == 'm' \? name :", draw) or '"What " + mod_name +' in draw:
        failures.append("%s draw_mods: the help names the mod by its id" % where)
    if 'std::string("A cheat of ") + mod +' in draw:
        failures.append("%s draw_mods: a cheat's help names its mod by its id" % where)
    overlay = srccut.block(menu, "void draw_dev_overlay(ui::Ctx& c) {", where)
    if re.search(r"ui::kInkBright, d\.id\)", overlay):
        failures.append("%s draw_dev_overlay: a mod's row is its id" % where)
    for f in failures:
        print("FAIL:", f)
    if not failures:
        print("test_mod_names: ok")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
