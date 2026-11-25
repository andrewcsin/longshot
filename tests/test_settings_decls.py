"""The Insert menu's rows, the renderer's declarations of them and what the Settings system mod draws: one list
(docs/dev/reference/settings-declarations.md).

The menu as built (tests/menu_model_fixture.py: vk_menu.cpp's own rows and every module's, gpu/vk/menu/*.cpp, in the
model's order, with no game) is made the declarations as gpu/vk/vk_menu.cpp's decl_build makes them: each tab and page
(Teleport's and Inventory's after them), then each page's headings and rows, each row's key as the menu saves it and its
kind, every one generic (decl_kind's rules: a debug tool's row a TOGGLE, CHOICE, BUTTON or LINK by its tool, Custom
output size a TEXT row, the Controls row a LINK to its page, whose grid is a BINDING for each control and Reset to
defaults; Teleport a BUTTON for each place, Inventory a TOGGLE or SLIDER for each item). That list is game/mods/settings/tests/menu_rows.tsv, which the mod's own test draws whole (every row and
heading, on every page, in this order: cargo test -p sysmod-settings). So the menu's rows, the declarations and the mod
are checked to be the same rows:

- the list here is the file's (--write makes it again after a change of the menu's rows);
- decl_build and decl_kind still go by the rules this check copies;
- every saved key of tests/test_menu_ini_keys.py's FROZEN that is the renderer's is declared (a row that moved into a
  system mod, MOVED, is the game side's: the renderer declares it at run time, flagged GAME, as the game side lists it).

    python -I -B tests/test_settings_decls.py [--cxx g++] [--write]
"""
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from menu_model_fixture import compile_menu, core_rows  # noqa: E402
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
GOLDEN = ROOT / "game" / "mods" / "settings" / "tests" / "menu_rows.tsv"
# (the same list for the menu's TypeScript system mod, whose parity tests import it: game/mods/menu/test/parity.test.ts)
GOLDEN_JSON = ROOT / "game" / "mods" / "menu" / "test" / "menu_rows.json"


def as_json(lines):
    """The list as the menu mod's tests read it: each declaration's page, kind, key, label and the page it opens."""
    names = ("page", "kind", "key", "label", "opens")
    return json.dumps([dict(zip(names, line.split("\t"))) for line in lines], indent=0, ensure_ascii=False) + "\n"


MAIN = r'''#include "menu_module.h"
#include <cstdio>
namespace mkwvk { Options opts; }
using namespace mkwvk;
// CORE
int main() {
    mkwvk::menu::set_log([](const char*) {});
    mkwvk::menu::build();
    for (const auto& d : mkwvk::menu::diagnostics()) printf("D\t%s\n", d.c_str());
    for (const char* page : {PAGES})
        for (const auto& it : mkwvk::menu::layout(page)) {
            const auto* s = it.setting;
            printf("I\t%s\t%d\t%s\t%s\t%d\t%s\n", page, it.heading ? 1 : 0, it.key ? it.key : "", it.label ? it.label : "",
                   s ? (int)s->kind : -1, s && s->opens ? s->opens : "");
        }
    return 0;
}
'''

# (menu_model.h's Kind, in its order: the declaration's kind of each)
KINDS = ["choice", "toggle", "slider", "button", "link", "heading", "line", "custom"]
# (a debug tool's kind by its index, Row::cheat, as decl_kind makes it; the links' pages)
CHEAT_KINDS = {0: "toggle", 1: "toggle", 7: "toggle", 4: "choice", 5: "choice", 6: "choice", 11: "choice", 8: "link", 10: "link"}
CHEAT_OPENS = {8: "teleport", 10: "inventory"}


def tabs(menu):
    ids = re.findall(r'"([a-z_]+)"', block(menu, "const char* const kTabIds[TAB_PAGE + 1] = {"))
    labels = re.findall(r'"([^"]+)"', block(menu, "const char* const kTabLabels[TAB_PAGE + 1] = {"))
    count = re.search(r"TAB_COUNT = (\d+),", menu)
    if len(ids) != len(labels) or not count:
        raise SystemExit("vk_menu.cpp: kTabIds, kTabLabels or TAB_COUNT not as this check reads them")
    return list(zip(ids, labels)), int(count.group(1))


def rules_hold(menu):
    """decl_build and decl_kind as this check copies them"""
    build = block(menu, "void decl_build(DeclList& l) {")
    kind = block(menu, "int decl_kind(const Row& r) {")
    for must in ("for (int t = 0; t <= TAB_PAGE; t++)", "for (int i : row_order(t))", 'r.value ? ini_key(r) :',
                 '"@" + std::string(r.name)', "kTabIds[TAB_PAGE]", 'for (const char* page : {"teleport", "inventory"})',
                 'heading(kTabIds[t], "bindings", "Controls")', 'std::string("bind_") + bind_names[controls[i].button]',
                 'd.key = "@Reset to defaults"', 'std::string("teleport_") + std::to_string(s)',
                 'std::string("@teleport:") + teleport_names[i]', 'std::string("inventory_") + std::to_string(s)',
                 'std::string("@item:") + item_names[i]',
                 "d.kind = item_kinds[i] ? MKWVK_SETTING_SLIDER : MKWVK_SETTING_TOGGLE;"):
        if must not in build:
            raise SystemExit("vk_menu.cpp decl_build: %r is gone: this check no longer copies its rules" % must)
    for must in ("case 0: case 1: case 7: return MKWVK_SETTING_TOGGLE;",
                 "case 4: case 5: case 6: case 11: return MKWVK_SETTING_CHOICE;", "case 8: case 10: return MKWVK_SETTING_LINK;",
                 "default: return MKWVK_SETTING_BUTTON;", "if (field_row(r)) return MKWVK_SETTING_TEXT;",
                 "return r.value ? MKWVK_SETTING_CHOICE : MKWVK_SETTING_LINK;"):
        if must not in kind:
            raise SystemExit("vk_menu.cpp decl_kind: %r is gone" % must)
    fields = re.findall(r'\{"([^"]+)", &\w+, \w+\}', block(menu, "const FieldRow field_rows[] = {"))
    return fields


def cheat_indices(menu):
    """The Debug tools' panel's rows: {label: its tool's index, Row::cheat}"""
    table = re.sub(r"//[^\n]*", "", block(menu, "Row rows[] = {"))
    found = re.findall(r'\{\s*TAB_DEBUG\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*nullptr\s*,\s*0\s*,\s*0\s*,\s*0\s*,\s*nullptr\s*,'
                       r'(?:\s*"(?:[^"\\]|\\.)*")+\s*,\s*nullptr\s*,\s*false\s*,\s*true\s*,\s*(\d+)\s*\}', table)
    if len(found) != 12:
        raise SystemExit("vk_menu.cpp: the Debug tools' 12 rows not as this check reads them: %s" % found)
    return {name: int(i) for name, i in found}


def controls_page(menu):
    """The Controls page's grid as decl_build declares it: a BINDING for each control (bind_ and its bind_names name), then
    Reset to defaults, under the grid's heading"""
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    sw = re.search(r"enum \{ (HOS_SW_A,.*?) HOS_SW_N \};", api, re.S)
    keys = re.search(r"enum \{ HOS_KEY_MOVE_UP = HOS_SW_N, (.*?) HOS_KEY_N \};", api, re.S)
    if not sw or not keys:
        raise SystemExit("vk_api.h: HOS_SW_* or HOS_KEY_* not as this check reads them")
    ids = re.findall(r"HOS_\w+", sw.group(1)) + ["HOS_KEY_MOVE_UP"] + re.findall(r"HOS_\w+", keys.group(1))
    names = re.findall(r'"(\w+)"', block(menu, "const char* const bind_names[HOS_KEY_N] = {"))
    controls = re.findall(r'\{(HOS_\w+), "([^"]+)"\}', block(menu, "const Control controls[] = {"))
    if len(names) != len(ids) or not controls:
        raise SystemExit("vk_menu.cpp: bind_names or controls not as this check reads them")
    lines = ["controls_page\theading\tbindings\tControls\t"]
    lines += ["controls_page\tbinding\tbind_%s\t%s\t" % (names[ids.index(button)], label) for button, label in controls]
    return lines + ["controls_page\tbutton\t@Reset to defaults\tReset to defaults\t"]


def teleport_page(menu):
    names = re.findall(r'"([^"]+)"', block(menu, "constexpr const char* teleport_names[] = {"))
    sections = re.findall(r'\{"([^"]+)", (\d+)\}', block(menu, "constexpr TeleportSection teleport_sections[] = {"))
    lines = []
    for s, (title, first) in enumerate(sections):
        end = int(sections[s + 1][1]) if s + 1 < len(sections) else len(names)
        lines.append("teleport\theading\tteleport_%d\t%s\t" % (s, title))
        lines += ["teleport\tbutton\t@teleport:%s\t%s\t" % (n, n) for n in names[int(first):end]]
    return lines


def inventory_page():
    src = (ROOT / "game" / "oot_cheat_items.h").read_text(encoding="utf-8")
    lines, s = [], 0
    for section, label, kind in re.findall(r'OOT_SECTION\("([^"]+)"\)|OOT_ITEM\("((?:[^"\\]|\\.)*)", "[^"]*", (\d)\)', src):
        if section:
            lines.append("inventory\theading\tinventory_%d\t%s\t" % (s, section))
            s += 1
        else:
            label = label.replace('\\"', '"')
            lines.append("inventory\t%s\t@item:%s\t%s\t" % ("slider" if kind != "0" else "toggle", label, label))
    if not s:
        raise SystemExit("game/oot_cheat_items.h: its sections not as this check reads them")
    return lines


def declarations(cxx):
    menu = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    pages, count = tabs(menu)
    fields = rules_hold(menu)
    cheats = cheat_indices(menu)
    main = MAIN.replace("{PAGES}", "{" + ", ".join('"%s"' % p for p, _ in pages) + "}")
    with tempfile.TemporaryDirectory(prefix="settings-decls-") as tmp:
        exe = compile_menu(cxx, main, tmp)
        out = subprocess.run([str(exe)], check=True, capture_output=True, encoding="utf-8").stdout
    lines = ["\t%s\t%s\t%s\t" % ("tab" if i < count else "page", pid, label) for i, (pid, label) in enumerate(pages)]
    lines += ["\tpage\tteleport\tTeleport\t", "\tpage\tinventory\tInventory\t"]
    diags = []
    for row in out.splitlines():
        cells = row.split("\t")
        if cells[0] == "D":
            diags.append(cells[1])
            continue
        _, page, heading, key, label, kind, opens = cells
        if heading == "1":
            if label:   # (a section with no title: the menu draws none)
                lines.append("%s\theading\t%s\t%s\t" % (page, key, label))
            continue
        k = KINDS[int(kind)] if int(kind) >= 0 else "choice"
        if key.startswith("@"):   # (vk_menu.cpp's own rows with no value: as decl_kind makes them)
            name = key[1:]
            if name in fields:
                k = "text"
            elif name in cheats:
                k = CHEAT_KINDS.get(cheats[name], "button")
                opens = CHEAT_OPENS.get(cheats[name], "")
            elif page == "controls" and name == "Controls":
                k, opens = "link", "controls_page"
        if k in ("line", "custom") and not key.startswith("@"):
            continue   # (a module's line or custom row: row_table leaves it out, logged)
        lines.append("%s\t%s\t%s\t%s\t%s" % (page, k, key, label, opens))
    lines += controls_page(menu) + teleport_page(menu) + inventory_page()
    if diags:
        raise SystemExit("FAIL: the menu as built has diagnostics: %s" % diags)
    if any(line.split("\t")[1] == "custom" for line in lines):
        raise SystemExit("FAIL: a CUSTOM declaration: every row is one of the generic kinds")
    return lines


def binding_flags():
    """A BINDING's question and Swap (MKWVK_BIND_ASK, MKWVK_BIND_SWAP) are the same bits for the renderer and the mod,
    past MKWVK_BIND's slot, and binding_set takes another control's input only with Swap (never silently)"""
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    rs = (ROOT / "game" / "crates" / "host-sys" / "src" / "renderer_settings.rs").read_text(encoding="utf-8")
    menu = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    failures = []
    for name in ("ASK", "SWAP"):
        c = re.search(r"#define MKWVK_BIND_%s \(1 << (\d+)\)" % name, api)
        r = re.search(r"pub const %s: i32 = 1 << (\d+);" % name, rs)
        if not c or not r or c.group(1) != r.group(1) or int(c.group(1)) < 24:
            failures.append("MKWVK_BIND_%s and host_sys bind::%s are not one bit past the slot" % (name, name))
    take = block(menu, "int binding_take(")
    if "if (!swap) return -3;" not in take or "HOS_REBIND_SWAP" not in take:
        failures.append("binding_take takes an input in use without the player's Swap")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--write", action="store_true",
                        help="write the list to game/mods/settings/tests/menu_rows.tsv and game/mods/menu/test/menu_rows.json")
    args = parser.parse_args()
    lines = declarations(args.cxx)
    text = "# page\tkind\tkey\tlabel\topens (tests/test_settings_decls.py --write makes it)\n" + "\n".join(lines) + "\n"
    if args.write:
        GOLDEN.parent.mkdir(parents=True, exist_ok=True)
        GOLDEN.write_text(text, encoding="utf-8")
        GOLDEN_JSON.write_text(as_json(lines), encoding="utf-8")
        print("wrote %s and %s: %d declarations" % (GOLDEN.relative_to(ROOT), GOLDEN_JSON.relative_to(ROOT), len(lines)))
        return
    failures = []
    if not GOLDEN.exists() or GOLDEN.read_text(encoding="utf-8") != text:
        failures.append("%s is not the menu's rows as built now: run this check with --write, then "
                        "cargo test -p sysmod-settings" % GOLDEN.relative_to(ROOT))
    if not GOLDEN_JSON.exists() or GOLDEN_JSON.read_text(encoding="utf-8") != as_json(lines):
        failures.append("%s is not the menu's rows as built now: run this check with --write, then the menu mod's "
                        "tests (Longshot.exe mod test game/mods/menu, or cargo test -p modtool)" % GOLDEN_JSON.relative_to(ROOT))
    rows = [line.split("\t")[2] for line in lines if line.split("\t")[1] not in ("tab", "page", "heading")]
    keys = set(rows)
    ini_keys = (ROOT / "tests" / "test_menu_ini_keys.py").read_text(encoding="utf-8")
    moved = dict(re.findall(r'"([^"]+)": "([^"]+)"', block(ini_keys, "MOVED = {")))
    for key, value in re.findall(r'"([^"]+)": "([^"]+)"', block(ini_keys, "FROZEN = {")):
        # (a row moved into a system mod is the game side's, declared at run time beside the renderer's: GAME)
        game = value.startswith("game:") or moved.get(value, "").startswith("game:")
        if not game and key not in keys:
            failures.append("FROZEN's %s (%s) is not declared" % (key, value))
    failures += binding_flags()
    if len(keys) != len(rows):
        failures.append("a row's key is declared twice: %s" % sorted(k for k in keys if rows.count(k) > 1))
    for f in failures:
        print("FAIL:", f)
    if failures:
        return 1
    print("the menu's %d rows, headings, tabs and pages are the declarations the Settings mod draws" % len(lines))
    return 0


if __name__ == "__main__":
    sys.exit(main())
