"""For the checks of the Insert menu (#1633), whose rows are gpu/vk/vk_menu.cpp's own (the core module) and the feature modules'
(gpu/vk/menu/*.cpp, menu_model.h). Standard library only.

    sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
    from menu_model_fixture import menu_model_prelude, menu_model_member, menu_sources, built_menu

menu_model_prelude(root): the #include of root's gpu/vk/menu_model.h and `namespace menu = mkwvk::menu;`, to put first in a
fixture that compiles vk_menu.cpp's Row, ini_key, row_shown, is_slider or set_row by their text (a row there can be a
module's, Row.setting); "" for a checkout without the model (an older one a check is run against, --source).
menu_model_member(root): the member a fixture's own Row stub needs for those to compile, "" likewise.

menu_sources(root): the menu's source text, vk_menu.cpp's and every module's, for a check that looks for the menu's texts.

built_menu(cxx): the menu as the model orders it, tab by tab: the model and every module compiled (gpu/vk/menu_module.h with
vk_menu.h's Options in place of vk_menu.h, no Vulkan) over a stand-in for the core module made from vk_menu.cpp's own text
(core_module), run, and read back: {page: [Item]}, plus build()'s diagnostics. For a check of the menu's order or sections.
"""
from collections import namedtuple
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
TABS = ["TAB_GRAPHICS", "TAB_AUDIO", "TAB_GAMEPLAY", "TAB_CONTROLS", "TAB_NFC", "TAB_MODS", "TAB_DEBUG", "TAB_MOTION", "TAB_FPS_DEV", "TAB_PAGE"]

# (an item of a page as built: heading, its key (a section's id), label, shown (a module's row with a shown() of its own, which
# can hide it), and value: the core row's value expression in vk_menu.cpp ("&opts.x", "nullptr"), "" for a module's)
Item = namedtuple("Item", "heading key label shown value")


def _vk(root):
    return Path(root or ROOT) / "gpu" / "vk"


def menu_model_prelude(root=None):
    header = _vk(root) / "menu_model.h"
    if not header.exists():
        return ""
    return '#include "%s"\nnamespace menu = mkwvk::menu;\n' % header.resolve().as_posix()


def menu_model_member(root=None):
    return "const menu::Setting* setting = nullptr; " if (_vk(root) / "menu_model.h").exists() else ""


def menu_sources(root=None):
    vk = _vk(root)
    return "\n".join(p.read_text(encoding="utf-8") for p in [vk / "vk_menu.cpp", vk / "menu_module.h"] +
                     sorted((vk / "menu").glob("*.cpp")))


def core_rows(menu):
    """vk_menu.cpp's own rows in the table's order: (tab, label, value expression, heading)"""
    table = re.sub(r"//[^\n]*", "", block(menu, "Row rows[] = {"))
    rows = re.findall(r'\{\s*(TAB_\w+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*(&[\w.]+|nullptr)', table)
    headings = set(re.findall(r'\{\s*TAB_\w+\s*,\s*"((?:[^"\\]|\\.)*)"\s*,\s*nullptr\s*,\s*0\s*,\s*0\s*,\s*0\s*,\s*nullptr\s*,\s*nullptr'
                              r'\s*,\s*nullptr\s*,\s*(?:true|false)\s*,\s*(?:true|false)\s*,\s*-1\s*,\s*true\s*\}', table))
    return [(tab, name, value, name in headings and value == "nullptr") for tab, name, value in rows]


def core_module(menu):
    """The core module as vk_menu.cpp registers it (MENU_MODULE(core)), from its text: C++, and the value of each row by its
    key ({key: value expression})"""
    tab_ids = re.findall(r'"([a-z_]+)"', block(menu, "const char* const kTabIds[TAB_PAGE + 1] = {"))
    sections = dict(re.findall(r'\{"([^"]+)", "([a-z_]+)"\}', block(menu, "const char* const kCoreSections[][2] = {")))
    if len(tab_ids) != len(TABS) or not sections:
        raise SystemExit("vk_menu.cpp: kTabIds or kCoreSections not as menu_model_fixture.py reads them")
    fn = block(menu, "const char* ini_key(const Row& r) {")
    keys = dict(re.findall(r'\{"((?:[^"\\]|\\.)*)", "([^"]+)"\}', fn[:fn.index("};")]))
    by_value = dict(re.findall(r'if \(r\.value == (&[\w.]+)\) return "([^"]+)";', fn))
    rows = core_rows(menu)
    values = {}
    out = ["static int core_value[%d];" % max(1, len(rows)), "MENU_MODULE(core) {"]
    for t, tab in enumerate(TABS):
        label = tab_ids[t]
        out.append('    { auto b = %s;' % ('menu::tab("%s", "%s", menu::order(%d))' % (label, label, (t + 1) * 100) if t < 6 else
                                           'menu::page("%s", "%s")' % (label, label)))
        for i, (row_tab, name, value, heading) in enumerate(rows):
            if row_tab != tab:
                continue
            if heading:
                key = sections.get(name, "@" + name)
                out.append('      b.heading("%s", "%s");' % (key, name))
            elif value != "nullptr":
                key = by_value.get(value) or keys.get(name)
                if not key:
                    raise SystemExit("vk_menu.cpp: the row %s has no key in ini_key's table" % name)
                out.append('      b.row({.key = "%s", .label = "%s", .value = &core_value[%d]});' % (key, name, i))
            else:
                key = "@" + name
                out.append('      b.row({.key = "%s", .label = "%s", .kind = menu::Kind::Action});' % (key, name))
            values[key] = value
        out.append("      (void)b;")   # (a page whose rows all moved to modules)
        out.append("    }")
    out.append("}")
    return "\n".join(out), values


def module_header(root=None):
    """gpu/vk/menu_module.h as a module compiles it with no Vulkan: vk_menu.h's Options in place of vk_menu.h"""
    vk = _vk(root)
    module_h = (vk / "menu_module.h").read_text(encoding="utf-8")
    if '#include "vk_menu.h"\n' not in module_h:
        raise SystemExit("gpu/vk/menu_module.h does not include vk_menu.h as menu_model_fixture.py replaces it")
    options = block((vk / "vk_menu.h").read_text(encoding="utf-8"), "struct Options {") + ";\n"
    return ('#pragma once\n#include "%s"\nnamespace mkwvk {\n%s\nextern Options opts;\n}\n' % ((vk / "menu_model.h").as_posix(), options) +
            module_h.split('#include "vk_menu.h"\n', 1)[1])


def compile_menu(cxx, main_cpp, tmp, root=None):
    """The model, every module and main_cpp (which includes "menu_module.h" and has // CORE where the core module goes)
    compiled in tmp: the executable's path"""
    vk = _vk(root)
    core, _ = core_module((vk / "vk_menu.cpp").read_text(encoding="utf-8"))
    (Path(tmp) / "menu_module.h").write_text(module_header(root), encoding="utf-8")
    (Path(tmp) / "main.cpp").write_text(main_cpp.replace("// CORE", core), encoding="utf-8")
    exe = Path(tmp) / "menu"
    # (the stand-in menu_module.h first, then gpu/vk for a module's own includes: fps_stats.h)
    subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + str(tmp), "-I" + str(vk), str(Path(tmp) / "main.cpp")] +
                   [str(m) for m in sorted((vk / "menu").glob("*.cpp"))] + [str(vk / "menu_model.cpp"), "-o", str(exe)],
                   check=True)
    return exe


LAYOUT_MAIN = r'''#include "menu_module.h"
#include <cstdio>
namespace mkwvk { Options opts; }
namespace mkwvk { const char* hdr_sdr_hint(int, int) { return nullptr; } }   // (vk_menu.cpp's: the device's)
using namespace mkwvk;
// CORE
int main() {
    mkwvk::menu::set_log([](const char*) {});
    mkwvk::menu::build();
    for (const auto& d : mkwvk::menu::diagnostics()) printf("D\t%s\n", d.c_str());
    for (const char* page : {"graphics", "audio", "gameplay", "controls", "nfc", "mods", "debug", "motion", "fps_details",
                             "controls_page"})
        for (const auto& it : mkwvk::menu::layout(page))
            printf("I\t%s\t%d\t%s\t%s\t%d\n", page, it.heading ? 1 : 0, it.key ? it.key : "", it.label ? it.label : "",
                   it.setting && it.setting->shown ? 1 : 0);
    return 0;
}
'''


def built_menu(cxx, root=None):
    """({page: [Item]}, [diagnostic]) of the menu as built"""
    _, values = core_module((_vk(root) / "vk_menu.cpp").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="menu-built-") as tmp:
        exe = compile_menu(cxx, LAYOUT_MAIN, tmp, root)
        out = subprocess.run([str(exe)], check=True, capture_output=True, encoding="utf-8").stdout
    pages, diags = {}, []
    for line in out.splitlines():
        cells = line.split("\t")
        if cells[0] == "D":
            diags.append(cells[1])
        elif cells[0] == "I":
            _, page, heading, key, label, shown = cells
            pages.setdefault(page, []).append(Item(heading == "1", key, label, shown == "1", values.get(key, "")))
    return pages, diags
