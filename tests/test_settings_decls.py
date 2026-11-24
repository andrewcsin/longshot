"""The Insert menu's rows, the renderer's declarations of them and what the Settings system mod draws: one list
(docs/dev/reference/settings-declarations.md).

The menu as built (tests/menu_model_fixture.py: vk_menu.cpp's own rows and every module's, gpu/vk/menu/*.cpp, in the
model's order, with no game) is made the declarations as gpu/vk/vk_menu.cpp's decl_build makes them: each tab and page,
then each page's headings and rows, each row's key as the menu saves it and its kind (decl_kind's rules: a debug tool's
row is CUSTOM, Custom output size a TEXT row, the Controls row a LINK to its page, whose grid is the CUSTOM bindings
row). That list is game/mods/settings/tests/menu_rows.tsv, which the mod's own test draws whole (every row and
heading, on every page, in this order: cargo test -p sysmod-settings). So the menu's rows, the declarations and the mod
are checked to be the same rows:

- the list here is the file's (--write makes it again after a change of the menu's rows);
- decl_build and decl_kind still go by the rules this check copies;
- every saved key of tests/test_menu_ini_keys.py's FROZEN that is the renderer's is declared (a row that moved into a
  system mod, MOVED, is the game side's: the renderer declares it at run time, flagged GAME, as the game side lists it).

    python -I -B tests/test_settings_decls.py [--cxx g++] [--write]
"""
import argparse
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
    for must in ("for (int t = 0; t <= TAB_PAGE; t++)", "for (int i : row_order(t))", 'd.widget = "bindings"',
                 '"@bindings"', 'd.widget = "debug_tool"', 'r.value ? ini_key(r) :', '"@" + std::string(r.name)',
                 "kTabIds[TAB_PAGE]"):
        if must not in build:
            raise SystemExit("vk_menu.cpp decl_build: %r is gone: this check no longer copies its rules" % must)
    for must in ("if (r.cheat >= 0) return MKWVK_SETTING_CUSTOM;", "if (field_row(r)) return MKWVK_SETTING_TEXT;",
                 "return r.value ? MKWVK_SETTING_CHOICE : MKWVK_SETTING_LINK;"):
        if must not in kind:
            raise SystemExit("vk_menu.cpp decl_kind: %r is gone" % must)
    fields = re.findall(r'\{"([^"]+)", &\w+, \w+\}', block(menu, "const FieldRow field_rows[] = {"))
    return fields


def declarations(cxx):
    menu = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    pages, count = tabs(menu)
    fields = rules_hold(menu)
    cheats = {name for tab, name, value, heading in core_rows(menu) if tab == "TAB_DEBUG" and value == "nullptr" and not heading}
    main = MAIN.replace("{PAGES}", "{" + ", ".join('"%s"' % p for p, _ in pages) + "}")
    with tempfile.TemporaryDirectory(prefix="settings-decls-") as tmp:
        exe = compile_menu(cxx, main, tmp)
        out = subprocess.run([str(exe)], check=True, capture_output=True, encoding="utf-8").stdout
    lines = ["\t%s\t%s\t%s\t" % ("tab" if i < count else "page", pid, label) for i, (pid, label) in enumerate(pages)]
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
                k = "custom"
            elif page == "controls" and name == "Controls":
                k, opens = "link", "controls_page"
        if k in ("line", "custom") and not key.startswith("@"):
            continue   # (a module's line or custom row: row_table leaves it out, logged)
        lines.append("%s\t%s\t%s\t%s\t%s" % (page, k, key, label, opens))
    lines.append("controls_page\tcustom\t@bindings\tControls\t")
    if diags:
        raise SystemExit("FAIL: the menu as built has diagnostics: %s" % diags)
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--write", action="store_true", help="write the list to game/mods/settings/tests/menu_rows.tsv")
    args = parser.parse_args()
    lines = declarations(args.cxx)
    text = "# page\tkind\tkey\tlabel\topens (tests/test_settings_decls.py --write makes it)\n" + "\n".join(lines) + "\n"
    if args.write:
        GOLDEN.parent.mkdir(parents=True, exist_ok=True)
        GOLDEN.write_text(text, encoding="utf-8")
        print("wrote %s: %d declarations" % (GOLDEN.relative_to(ROOT), len(lines)))
        return
    failures = []
    if not GOLDEN.exists() or GOLDEN.read_text(encoding="utf-8") != text:
        failures.append("%s is not the menu's rows as built now: run this check with --write, then "
                        "cargo test -p sysmod-settings" % GOLDEN.relative_to(ROOT))
    rows = [line.split("\t")[2] for line in lines if line.split("\t")[1] not in ("tab", "page", "heading")]
    keys = set(rows)
    ini_keys = (ROOT / "tests" / "test_menu_ini_keys.py").read_text(encoding="utf-8")
    moved = dict(re.findall(r'"([^"]+)": "([^"]+)"', block(ini_keys, "MOVED = {")))
    for key, value in re.findall(r'"([^"]+)": "([^"]+)"', block(ini_keys, "FROZEN = {")):
        # (a row moved into a system mod is the game side's, declared at run time beside the renderer's: GAME)
        game = value.startswith("game:") or moved.get(value, "").startswith("game:")
        if not game and key not in keys:
            failures.append("FROZEN's %s (%s) is not declared" % (key, value))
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
