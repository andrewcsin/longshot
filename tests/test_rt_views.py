"""The live Ray tracing: view selector (gpu/vk/rt_views.h, the Graphics tab's row, the F7 key): its rules built as C++ and run
(tests/test_rt_views.cpp), that each part asks it where it reads its debug setting (and that those hook lines stay few and
where the selector's frame needs them), that the table's bits and names are the parts' own, that the reflections' picture build
is linked by RX_VK_RT_VIEWS as well as by a reflection view at the start, that the row is not saved and is Off at every start, that
the key is read as the menu's keys are and cannot be bound, and that the row, key and switch are documented. No game, GPU or
Vulkan.

python -I -B tests/test_rt_views.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def function(text, marker):
    start = text.index(marker)
    depth = 0
    for at in range(text.index("{", start), len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated: " + marker)


def names_of(text, marker):
    """The quoted names of the string table that follows marker, in order"""
    start = text.index(marker)
    return re.findall(r'"([^"]*)"', text[start:text.index("};", start)])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the rules, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_views.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_views.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_views.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_views.cpp failed:\n" + r.stderr + r.stdout)

    header = (VK / "rt_views.h").read_text(encoding="utf-8")
    need("Vk" not in header and "vulkan" not in header.lower().replace("nothing of vulkan here", ""), "rt_views.h stays free of Vulkan")

    # 2. the table is the parts' own: their bits, and the names their debug settings know
    rt_h = (VK / "vk_rt.h").read_text(encoding="utf-8")
    mask = (VK / "vk_rt_mask.cpp").read_text(encoding="utf-8")
    gi = (VK / "vk_rt_gi.cpp").read_text(encoding="utf-8")
    refl = (VK / "vk_rt_refl.cpp").read_text(encoding="utf-8")
    need("kAO = 1, kShadow = 2, kGI = 4" in rt_h and "kRefl = 8" in rt_h, "the table's RX_VK_RT bits (1, 2, 4, 8) are the parts'")
    table = re.search(r'kViews\[kViewCount\] = \{(.*?)\};', header, re.S).group(1)
    rows = re.findall(r'\{"([^"]*)", "([^"]*)", (\d+), (\w+)\}', table)
    need([r[0] for r in rows] == ["Off", "AO", "Sun shadows", "GI", "Reflections"], "the views, in the order the key steps")
    need([r[2] for r in rows] == ["0", "1", "2", "4", "8"], "the views' bits")
    need([r[3] for r in rows] == ["kViewPartNone", "kViewPartMask", "kViewPartMask", "kViewPartGI", "kViewPartRefl"], "each view's part")
    mask_names = names_of(mask, "static const char* const names[] = {\"\", \"worldpos\"")
    need("ao" in mask_names and "shadow" in mask_names, "the mask part knows the debug names ao and shadow")
    need("gi" in names_of(gi, "static const char* const names[] = {\"gi\""), "GI knows the debug name gi")
    refl_names = names_of(refl, "static const char* const names[] = {\"refl\"")
    need("refl" in refl_names and all(n.startswith("refl") for n in refl_names),
         "every reflection view begins with refl (rt_views.h refl_views_linked takes a debug name by that)")

    # 3. the parts ask the selector: one line each, where they read their debug setting
    hook_gi = "if (const char* v = view_name(kViewPartGI)) tune_now().debug = Tune::view_of(v);"
    hook_refl = "if (const char* v = view_name(kViewPartRefl)) tune_now().debug = Tune::view_of(v);"
    hook_mask = "if (const char* v = view_name(kViewPartMask)) k.tune.debug = debug_of(v);"
    need(re.search(r"\n    read_ctl\(\);\n    " + re.escape(hook_gi) + r"[^\n]*\n\}", gi), "gi: the selector's view after the control file, in new_frame (once a frame)")
    need(re.search(r"\n    apply_menu\(\);\n    read_ctl\(\);\n    " + re.escape(hook_refl), refl), "refl: the selector's view after the control file, in new_frame (once a frame)")
    run_pass = function(mask, "void run_pass(")
    at = run_pass.index(hook_mask)
    need(run_pass.index("const Tune& t = k.tune;") < at < run_pass.index("hidden(mode(), opts.rt_shown)") and at < run_pass.index("t.bits"),
         "mask: the selector's view over k.tune.debug after the tune is read (the tune file resets it every 20 frames) and before the pass reads it")
    need(function(mask, "void mask_present()").count("views_present();") == 1, "mask: the selector's frame is ticked at the present")
    need(mask.count("view_name(") == 1 and gi.count("view_name(") == 1 and refl.count("view_name(") == 1, "each part asks once")
    need("static const bool views = Tune::view_of(debug_view()) != 0 || views_switch();" in function(refl, "const rt_refl_spirv::Lookup& lookup()"),
         "refl: RX_VK_RT_VIEWS links the picture-storing build as a reflection debug view at the start does")
    for text, name in ((mask, "mask"), (gi, "gi"), (refl, "refl")):
        need(text.count('#include "rt_views.h"') == 1, name + ": includes rt_views.h")
    # (nothing else of the parts is changed for the selector: the one reading of the debug setting at a start stays as it was)
    need("t.debug = debug_of(debug_view());" in function(mask, "void tune_env(") and "Tune() { debug = view_of(debug_view()); }" in gi + refl,
         "RX_VK_RT_DEBUG is still read at the start as before")

    # 4. the row: not saved, Off at every start, applied at once; the key: read as the menu's keys, a free key, never bindable
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    h = (VK / "vk_menu.h").read_text(encoding="utf-8")
    need("int rt_view = 0;" in h, "opts.rt_view starts Off")
    row = re.search(r'\{TAB_GRAPHICS, "Ray tracing: view", &opts\.rt_view, 0, rt::kViewCount - 1, 1, tx_rt_view,.*?, nullptr, (\w+), (\w+)\}', menu, re.S)
    need(row and row.group(1) == "false" and row.group(2) == "true", "the row is applied at once and preset-exempt")
    table_text = menu[menu.index("Row rows[] = {"):]
    need(table_text.index('"Ray tracing: show"') < table_text.index('"Ray tracing: view"') < table_text.index('"GPU and memory"'),
         "the row follows the Ray tracing: show row")
    need("return rt::view_info(v).label;" in function(menu, "const char* tx_rt_view("), "the row's texts are the views' labels")
    need("r.value != &opts.rt_view" in function(menu, "void save() {"), "the row is not saved: it is Off at every start")
    tick = function(menu, "void menu_tick() {")
    need(re.search(r"VK_F8,\s*//[^\n]*\n\s*VK_F7\};", tick) and "K_N = 19" in tick, "F7 is read with the menu's keys, after F8's place")
    need("if (press[18]) opts.rt_view = rt::next_view(opts.rt_view, rt::mode(), rt::refl_views_linked());" in tick, "the key steps the row")
    need("c != VK_F8 && c != VK_F7" in function(menu, "const std::vector<int>& bindable_keys()"), "F7 cannot be bound to a game button")
    present = function(menu, "void rt::views_present()")
    need('logf("vk: rt: view now %s", rt::view_info(r.view).label)' in present and "opts.rt_view = r.view;" in present and "RX_VK_RT_VIEWS" in present,
         "each change is logged as vk: rt: view now <name>, the row is the settled value, the skipped reflections are explained")
    need("rt::debug_view()" in present and "opts.rt_shown != 0" in present, "the tick gets RX_VK_RT_DEBUG and the show row")
    for path in (ROOT / "gpu" / "vk" / "vk_replay.cpp", ROOT / "host" / "display.c", ROOT / "host" / "posix" / "display_sdl.c"):
        need("VK_F7" not in path.read_text(encoding="utf-8", errors="replace").replace("VK_F1 + i", ""), "F7 is used by " + path.name)

    # 5. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    need("Ray tracing: view" in doc and "F7" in doc and "vk: rt: view now" in doc and "RX_VK_RT_VIEWS" in doc,
         "docs/ray-tracing.md: the row, the key, the log line and the start switch")
    need("| `RX_VK_RT_VIEWS=1` |" in doc, "docs/ray-tracing.md: the switch table has RX_VK_RT_VIEWS")
    need("| | Ray tracing: view |" in readme and "F7" in readme, "README.md: the option table's line and the key")
    print("ok: test_rt_views")


if __name__ == "__main__":
    main()
