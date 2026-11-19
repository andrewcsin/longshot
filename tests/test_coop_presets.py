"""The Room rules page's presets (gpu/vk/coop_presets.h and the Preset row of gpu/vk/vk_menu.cpp), without the game, a window or a network.

tests/coop_presets_test.cpp compiles the header as it is: the table's shape, what a preset gives a row, what a page adds up to (a preset, or Custom for any
other). It writes the table as text, and tests/coop_presets_engine_test.c reads that against the real engine (host/coop_state.c, compiled as it is): every rule
a preset names is labelled in the registry (it has a row) and in range, the presets are pairwise different pages and Co-op classic is the registry's
defaults, and the shared world, down but not out and the duel's terms read each preset as designed (the boss bit is in none, the PvP presets satisfy
coop_duel_terms with the sword-practice kit's three rules written by hand, the others refuse), the room's own refusals have nothing to say of any of them, and a room
signed with each preset's rules through the real charter is offered and accepted as such (a Co-op room opens the progress gate, a PvP setup room never does).

tests/coop_presets_menu_test.cpp runs the menu's side: the real functions of gpu/vk/vk_menu.cpp (the Preset row and its words, apply, detect, the hand-over from set_row,
the page's order, the key) are cut out by their text and compiled with the real registry as the host gives it to the menu. The Preset row is first on the page above
Mode, each preset sets the categories and every rule row to its table (from a page that is off every value), Co-op at start and the other rows stay, one save a pick,
the arrows go round Custom, a change makes it Custom and changing it back restores the name, the file's line is not trusted. The wiring that is not a function (the hand-over
in set_row, the start's reading, the bridge's cap, the signed page's rows, the row's place in the table) is read from the source.

--mutation NAME breaks one place of the production source and the chain must fail; --mutations runs every one in turn, and each must fail.

    python -I -B tests/test_coop_presets.py [--cc gcc] [--cxx g++] [--mutation NAME | --mutations] [--source-root OLD_CHECKOUT]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
HEADER = "gpu/vk/coop_presets.h"
MENU = "gpu/vk/vk_menu.cpp"
DOCS = "docs/coop.md"

# (file, the text once, what it becomes): each is a way the table, its logic or the menu could go wrong; the chain must notice every one
MUTATIONS = {
    # the table
    "boss-bit": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 35}, {51, 1}, {52, 1}}"),
    "world-unsupported-bit": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 7}, {51, 1}, {52, 1}}"),
    "world-without-enemies": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 1}, {51, 1}, {52, 1}}"),
    "difficulty-dropped": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 3}, {52, 1}}"),
    "damage-dropped": (HEADER, "{{48, 3}, {51, 1}, {52, 1}}", "{{48, 3}, {51, 1}}"),
    "downed-mode-off": (HEADER, "{{56, 1}, {58, 45}", "{{56, 0}, {58, 45}"),
    "spectate-off": (HEADER, "{61, 1}, {62, 12}", "{61, 0}, {62, 12}"),
    "bleed-changed": (HEADER, "{58, 45}", "{58, 46}"),
    "hold-out-of-range": (HEADER, "{59, 30}", "{59, 3}"),
    "hearts-changed": (HEADER, "{62, 12}", "{62, 13}"),
    "place-dropped": (HEADER, "{99, 67}", "{99, 3}"),
    "bodies-dropped": (HEADER, "{99, 67}", "{99, 64}"),
    "presence-unsupported-bit": (HEADER, "{99, 67}", "{99, 227}"),
    "pvp-mode-missing": (HEADER, "{{80, 1}, {16, 1}, {18, 200}", "{{80, 0}, {16, 1}, {18, 200}"),
    "pvp-combat-missing": (HEADER, "{{80, 1}, {16, 1}, {18, 100}", "{{80, 1}, {16, 0}, {18, 100}"),
    "quick-hearts": (HEADER, "{31, 5}", "{31, 10}"),
    "quick-damage": (HEADER, "{18, 200}", "{18, 100}"),
    "native-hearts": (HEADER, "{31, 10}", "{31, 20}"),
    "native-damage": (HEADER, "{18, 100}", "{18, 150}"),
    "quick-shield": (HEADER, "{20, 700}, {21, 0}, {31, 5}", "{20, 700}, {21, 1}, {31, 5}"),
    "quick-arena-off": (HEADER, "{31, 5}, {34, 3}, {35, 0}, {36, 0}, {37, 1}", "{31, 5}, {34, 3}, {35, 0}, {36, 0}, {37, 0}"),
    "native-rounds": (HEADER, "{31, 10}, {34, 3}", "{31, 10}, {34, 5}"),
    "native-grace": (HEADER, "{18, 100}, {19, 1}, {20, 700}", "{18, 100}, {19, 1}, {20, 500}"),
    "native-healing": (HEADER, "{34, 3}, {35, 0}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}};\n\n/// The rules", "{34, 3}, {35, 1}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}};\n\n/// The rules"),
    "categories-keys-per-player": (HEADER, "{1, 1, 1, 1, 2, 0, 0}", "{1, 1, 1, 1, 0, 0, 0}"),
    "categories-rupees-pool": (HEADER, "{1, 1, 1, 1, 2, 0, 0}", "{1, 1, 1, 1, 2, 2, 0}"),
    # the header's logic
    "value-ignores-table": (HEADER, "if (t.rule[i].id == id) return t.rule[i].value;", "if (t.rule[i].id == id) return def;"),
    "value-for-custom": (HEADER, "    default: return {nullptr, 0};", "    default: return {kPvpNativeRules, 1};"),
    "matches-skips-categories": (HEADER, "if (category[i] != kCategoryDefault[i]) return false;", "if (category[i] == 99) return false;"),
    "matches-skips-rows": (HEADER, "if (row[i].value != value(preset, row[i].id, row[i].def)) return false;", "if (false) return false;"),
    "matches-needs-no-row": (HEADER, "if (!found) return false;", "if (!found) continue;"),
    "matches-custom": (HEADER, "if (preset < 0 || preset >= kCount) return false;", "if (preset < 0) return false;"),
    "detect-says-classic": (HEADER, "    return kCustom;\n}\n\n}  // namespace", "    return kClassic;\n}\n\n}  // namespace"),
    "detect-skips-last": (HEADER, "for (int p = 0; p < kCount; p++)\n        if (matches(p, category, row, n)) return p;", "for (int p = 0; p < kCount - 1; p++)\n        if (matches(p, category, row, n)) return p;"),
    # the menu
    "menu-mode-first": (MENU, "            if (local_idx == lead) return (int)std::size(rows) + first;\n            if (local_idx > lead) local_idx--;",
                        "            if (!local_idx) return (int)std::size(rows) + first;\n            local_idx--;\n            (void)lead;"),
    "menu-preset-not-first": (MENU, "{ lead = rows[i].value == &opts.coop_preset; break; }", "{ lead = 0 * i; break; }"),
    "menu-apply-skips-categories": (MENU, "    for (int i = 0; i < coop_presets::kCategories; i++) *category[i] = coop_presets::kCategoryDefault[i];\n", "    (void)category;\n"),
    "menu-apply-keeps-unnamed": (MENU, "coop_presets::value(preset, f.def.id, f.def.def)", "coop_presets::value(preset, f.def.id, f.value)"),
    "menu-apply-touches-co-op-at-start": (MENU, "    for (int i = 0; i < coop_presets::kCategories; i++) *category[i] = coop_presets::kCategoryDefault[i];\n",
                                          "    for (int i = 0; i < coop_presets::kCategories; i++) *category[i] = coop_presets::kCategoryDefault[i];\n    opts.coop = 0;\n"),
    "menu-detect-ignores-rupees": (MENU, "opts.coop_keys, opts.coop_rupees, opts.coop_ammo};\n    coop_presets::RuleRow row", "opts.coop_keys, 0, opts.coop_ammo};\n    coop_presets::RuleRow row"),
    "menu-rules-set-no-follow": (MENU, "        *r.value = v > r.hi ? r.lo : v < r.lo ? r.hi : v;\n    }\n    opts.coop_preset = detect_coop_preset();\n}",
                                 "        *r.value = v > r.hi ? r.lo : v < r.lo ? r.hi : v;\n    }\n}"),
    "menu-left-from-first": (MENU, "        if (v < 0) v = coop_presets::kCount - 1;", "        if (v < 0) v = 0;"),
    "menu-right-from-last": (MENU, "if (v >= coop_presets::kCount) v = dir > 0 ? 0 : coop_presets::kCount - 1;", "if (v >= coop_presets::kCount) v = coop_presets::kCount - 1 + 0 * dir;"),
    "menu-set-row-handoff-gone": (MENU, "    if (r.tab == TAB_RULES) {   // (the Room rules page's rows: the Preset row fills in the others, and follows them)\n"
                                        "        coop_rules_set(r, v, dir);\n        if (keep) save();\n        return;\n    }\n", ""),
    "menu-set-row-no-save": (MENU, "        coop_rules_set(r, v, dir);\n        if (keep) save();\n        return;", "        coop_rules_set(r, v, dir);\n        return;"),
    "menu-init-no-detect": (MENU, "    opts.coop_preset = detect_coop_preset();   // (what the file's rows add up to: its coop_preset line is not trusted)\n", ""),
    "menu-bridge-sets-custom": (MENU, "if (r.value == &opts.coop_preset) top = r.hi - 1;", "if (r.value == &opts.coop_preset) top = r.hi;"),
    "menu-bridge-custom-request": (MENU, " && !(r.value == &opts.coop_preset && value > top)) {", ") {"),
    "menu-key-missing": (MENU, '{&opts.coop_direct, "coop_direct"}, {&opts.coop_preset, "coop_preset"}};', '{&opts.coop_direct, "coop_direct"}};'),
    "menu-signed-page-has-preset": (MENU, "if (rows[i].tab == TAB_RULES && coop_rules_readonly) return false;", "if (false) return false;"),
    "menu-preset-hi": (MENU, '{TAB_RULES, "Preset", &opts.coop_preset, 0, coop_presets::kCustom, 1,', '{TAB_RULES, "Preset", &opts.coop_preset, 0, coop_presets::kCount - 1, 1,'),
    "menu-names-swapped": (MENU, '{"Co-op classic", "Shared world", "Down but not out",', '{"Co-op classic", "Down but not out", "Shared world",'),
    "menu-boss-hint": (MENU, "Bosses are not shared by a preset yet.", "Bosses are shared too."),
    "menu-quick-hint-no-switch": (MENU, '"with the test switch (HOS_COOP_PVP_NATIVE=1). No progress is shared.",', '"with the test switch. No progress is shared.",'),
    # the documentation's table (docs/coop.md, "Room presets") is the table
    "docs-boss-bit": (DOCS, "| **Shared world** | 48 = 3, 51 = 1, 52 = 1 |", "| **Shared world** | 48 = 35, 51 = 1, 52 = 1 |"),
    "docs-quick-hearts": (DOCS, "18 = 200, 19 = 1, 20 = 700, 21 = 0, 31 = 5,", "18 = 200, 19 = 1, 20 = 700, 21 = 0, 31 = 6,"),
    "docs-downed-row-gone": (DOCS, "| **Down but not out** | 56 = 1, 58 = 45, 59 = 30, 61 = 1, 62 = 12, 99 = 67 |\n", ""),
}


PRESET_NAMES = ["Co-op classic", "Shared world", "Down but not out", "PvP: Quick duel", "PvP: Native"]


def sources(root, mutation):
    """The production files and the documentation, with the mutation made"""
    texts = {name: (root / name).read_text(encoding="utf-8") for name in (HEADER, MENU, DOCS)}
    if mutation:
        name, old, new = MUTATIONS[mutation]
        if texts[name].count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: " + mutation)
        texts[name] = texts[name].replace(old, new, 1)
    return texts


def source_checks(menu):
    """What the menu's source must say where no function of it can be run: the problems found, as words"""
    problems = []
    if not re.search(r"if \(row_fixed\(r\.value\)\) return;\n(?:    //[^\n]*\n)*(?:    if \(r\.setting && r\.setting->step_fn[^\n]*\n)?    if \(r\.tab == TAB_RULES\) \{[^\n]*\n        coop_rules_set\(r, v, dir\);\n        if \(keep\) save\(\);\n        return;\n    \}\n", menu):
        problems.append("set_row does not hand the Room rules page's rows to coop_rules_set, and save once for them, before any other work")
    init = block(menu, "void menu_init()")
    if "    opts.coop_preset = detect_coop_preset();" not in init:
        problems.append("menu_init does not work the Preset out from the rows it read")
    bridge = block(menu, "int menu_setting_set(const char* key, int value, MkwVkSetting* out)")
    if "if (r.value == &opts.coop_preset) top = r.hi - 1;" not in bridge or "!(r.value == &opts.coop_preset && value > top)" not in bridge:
        problems.append("the control bridge can set the Preset to Custom, which is only what the rows are")
    if "if (rows[i].tab == TAB_RULES && coop_rules_readonly) return false;" not in block(menu, "bool row_shown(int i)"):
        problems.append("a signed room's read-only page does not hide the rows of the maker's (the Preset among them)")
    heads = re.findall(r'^    \{TAB_RULES, "([^"]+)"', menu, re.M)
    if not heads or heads[0] != "Preset":
        problems.append("the Preset is not the first row of the Room rules page's table: %s" % heads[:2])
    return problems


MENU_FIXTURE = r"""
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <iterator>
#include COOP_PRESETS_HEADER
@@PRELUDE@@
@@API@@
@@OPTIONS@@
Options opts;
@@TABS@@
@@ROW@@
@@TEXTS@@
@@ROWS@@
constexpr int kRows = (int)std::size(rows);
std::vector<int> row_order(int t) {   // (the model's order of a tab's rows: here the table's)
    std::vector<int> order;
    for (int i = 0; i < (int)std::size(rows); i++)
        if (rows[i].tab == t) order.push_back(i);
    return order;
}
extern "C" int hos_coop_menu_feature(int, MkwVkCoopFeature*);
struct Host { int (*coop_feature)(int, MkwVkCoopFeature*); } host_value{hos_coop_menu_feature}, *host = &host_value;
@@FEATURES@@
@@COOP_OPTIONS@@
bool row_shown(int i) { return !(rows[i].tab == TAB_RULES && coop_rules_readonly); }   // (the real one's clause for the signed page: read from the source)
@@TAB_COUNT@@
@@TAB_TO_GLOBAL@@
@@PRESET@@
int g_saves = 0;
void save() { g_saves++; }
// stand-ins for the rest of set_row, which a Room rules row never reaches: the other rows' choices and their hooks
bool debug_warning = false;
int debug_warning_choice = 0;
void sync_transition_autosave() {}
bool menu_refresh = false;
void apply_pad_layout(int) {}
int detect_pad_layout() { return opts.pad_layout; }
void apply_preset(int) {}
void env_release(const int*) {}
bool row_fixed(const int*) { return false; }
int upscaler() { return 0; }
namespace ur {
int step_upscaler(int, int, bool) { return 0; }
int step(int, int v, int dir) { return v + dir; }
int snap(int, int v) { return v; }
int snap_render(int, int v) { return v; }
bool full_scale(int) { return false; }
int step_engine(int, int, unsigned) { return 0; }
void step_render(int up, int v, int dir, int* u, int* r) { *u = up, *r = v + dir; }
}
namespace mr { constexpr int kMax = 8; }
namespace i18n { inline void set_game_language(int) {} }
void restart_values(int*) {}
struct { void note(const int*) {} } restart_state;
@@STOPS@@
int monitor_pick;
int output_pick;
bool output_forced() { return false; }
void output_chosen() {}
void monitor_chosen() {}
bool can_mic() { return false; }
unsigned upscalers_available() { return 1; }
void mic_chosen() {}
void samplers_changed() {}
void temporal_reset_failure() {}
void prompts_at_once(const Row&) {}
void coop_direct_apply() {}
void menu_debug_rows(bool, bool) {}
int step_output_choice(int id, int dir) { return id + dir; }
int output_for_aspect(int) { return opts.output_res; }
bool framegen_by_dlss_offered() { return true; }
int dlss_fg_most() { return 0; }
int framegen_capped(int framegen, int) { return framegen; }
@@SET_ROW@@
"""


def menu_cut(root, menu, header_text):
    api = (root / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    options_h = (root / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    module_h = (root / "gpu/vk/menu_module.h").read_text(encoding="utf-8")
    feature_type = block(api, "typedef struct MkwVkCoopFeature {") + " MkwVkCoopFeature;"
    enums = re.search(r"enum \{ HOS_COOP_RULE_CATEGORIES = \d+, HOS_COOP_FEATURES = \d+ \};", api).group(0)
    stops = re.search(r"^bool stops_at_ends\(.*$", menu, re.M).group(0)
    # (the model's header, and the hints' helper and macro as menu_module.h has them: that header needs the renderer's, which this does not)
    hints = ("namespace mkwvk { namespace menu_text {\n" + block(module_h, "inline const char* hint_in(") + "\n}}\n" +
             between(module_h, "#define MODULE_HINTS(fn, lo, ...)", "\n    }\n") + "\n    }\n")
    pieces = {
        "@@PRELUDE@@": '#include "menu_model.h"\nnamespace menu = mkwvk::menu;\n' + hints,
        "@@API@@": enums + "\n" + feature_type,
        "@@OPTIONS@@": re.search(r"struct Options \{.*?\n\};", options_h, re.S).group(0),
        "@@TABS@@": re.search(r"enum MenuTab \{.*?\};", menu, re.S).group(0),
        "@@ROW@@": block(menu, "struct Row {") + ";",
        "@@TEXTS@@": "\n".join([between(menu, "const char* tx_rule_shared(int v)", "const char* tx_coop_labels("), block(menu, "const char* tx_onoff(int v)"),
                                block(menu, "const char* hn_rule_follows("), block(menu, "const char* hn_rule_keys("),
                                between(menu, "// (longshot) the Room rules page's Preset row (coop_presets.h;", "/// HDR: on, when the swapchain stayed SDR")]),
        "@@ROWS@@": "Row rows[] = {\n" + between(menu, '    {TAB_RULES, "Preset"', "    // (longshot) Co-op (host/coop_menu.c)") + "};",
        "@@FEATURES@@": between(menu, "struct CoopTermRow {", "\nint cur_tab ="),
        "@@COOP_OPTIONS@@": between(menu, "const struct { int* value; const char* key; } coop_options[]", "/// A line of the options file (its key"),
        "@@TAB_COUNT@@": block(menu, "int tab_row_count(int t)"),
        "@@TAB_TO_GLOBAL@@": block(menu, "int tab_row_to_global(int t, int local_idx)"),
        "@@PRESET@@": between(menu, "/// (longshot) The Preset row chosen (coop_presets.h)", "// ---- (longshot) the Co-op tab: the room as host"),
        "@@STOPS@@": stops,
        "@@SET_ROW@@": block(menu, "void set_row(Row& r, int v, int dir, bool keep = true)"),
    }
    text = MENU_FIXTURE
    for key, piece in pieces.items():
        text = text.replace(key, piece)
    return text


def compile_run(cmd, what, mutation):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:   # (a mutation that does not compile is no proof that anything notices it)
        sys.stdout.write(r.stdout + r.stderr)
        raise SystemExit("FAIL: %s does not compile%s" % (what, " (mutation %s)" % mutation if mutation else ""))


def docs_problems(docs, dump):
    """docs/coop.md's table of the presets against the header's (as the fixture dumped it): the problems found, as words"""
    table = {}
    for m in re.finditer(r"^\| \*\*([^*]+)\*\* \| ([^|]*) \|$", between(docs, "#### Room presets", "\n### "), re.M):
        table[m.group(1)] = sorted((int(a), int(b)) for a, b in re.findall(r"(\d+) = (-?\d+)", m.group(2)))
    if sorted(table) != sorted(PRESET_NAMES):
        return ["docs/coop.md's Room presets table names %s, not %s" % (sorted(table), sorted(PRESET_NAMES))]
    made = {}
    for line in dump.read_text(encoding="utf-8").splitlines():
        if line.startswith("rule "):
            _, p, rule, value = line.split()
            made.setdefault(int(p), []).append((int(rule), int(value)))
    return ["docs/coop.md says %s names %s, the header %s" % (name, table[name], sorted(made.get(p, [])))
            for p, name in enumerate(PRESET_NAMES) if table[name] != sorted(made.get(p, []))]


def run(cxx, root, temp, mutation=None):
    """The whole chain once; (ok, output)"""
    folder = temp / (mutation or "plain")
    folder.mkdir()
    texts = sources(root, mutation)
    problems = source_checks(texts[MENU])
    if problems:
        return False, "\n".join("FAIL: " + p for p in problems) + "\n"
    header = folder / "coop_presets.h"
    header.write_text(texts[HEADER], encoding="utf-8")
    exe = ".exe" if os.name == "nt" else ""
    include = '-DCOOP_PRESETS_HEADER="%s"' % header.as_posix()
    flags = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", include]
    # the table and its logic
    logic = folder / ("logic" + exe)
    compile_run(flags + [str(root / "tests/coop_presets_test.cpp"), "-o", str(logic)], "the header's fixture", mutation)
    r = subprocess.run([str(logic), "--dump", str(folder / "dump.txt")], capture_output=True, text=True)
    out = r.stdout + r.stderr
    if r.returncode:
        return False, out
    r = subprocess.run([str(temp / ("engine" + exe)), str(folder / "dump.txt")], capture_output=True, text=True)
    out += r.stdout + r.stderr
    if r.returncode:
        return False, out
    problems = docs_problems(texts[DOCS], folder / "dump.txt")
    if problems:
        return False, out + "\n".join("FAIL: " + p for p in problems) + "\n"
    # the menu's side
    cut = folder / "menu_cut.h"
    cut.write_text(menu_cut(root, texts[MENU], texts[HEADER]), encoding="utf-8")
    menu = folder / ("menu" + exe)
    compile_run(flags + ['-DMENU_CUT="%s"' % cut.as_posix(), "-I" + str(root / "gpu/vk"), "-I" + str(root / "host"), str(root / "tests/coop_presets_menu_test.cpp"),
                         str(temp / "meta.o"), str(temp / "state.o"), str(temp / "proto.o"), str(temp / "mono.o"), "-o", str(menu)], "the menu's fixture", mutation)
    r = subprocess.run([str(menu)], capture_output=True, text=True)
    out += r.stdout + r.stderr
    return r.returncode == 0, out


def build_objects(cc, root, temp):
    host = root / "host"
    mono = root / "third_party/monocypher"
    base = [cc, "-std=gnu11", "-D_POSIX_C_SOURCE=200809L", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-I" + str(host), "-I" + str(mono), "-I" + str(root)]
    sanitize = [] if os.name == "nt" else ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-pie", "-no-pie"]
    r = subprocess.run([cc, "-std=c99", "-O1", "-c", str(mono / "monocypher.c"), "-o", str(temp / "mono.o")], capture_output=True, text=True)
    if r.returncode:
        raise SystemExit("FAIL: monocypher does not compile\n" + r.stdout + r.stderr)
    # the menu's fixture links the registry as the host gives it to the menu: host/coop_state.c itself, and hos_coop_menu_feature cut from host/coop_menu.c
    (temp / "meta.c").write_text('#include <stddef.h>\n#include "coop_proto.h"\n#include "coop_state.h"\n#include "gpu/vk/vk_api.h"\n' +
                                 block((host / "coop_menu.c").read_text(encoding="utf-8"), "int hos_coop_menu_feature(int index, MkwVkCoopFeature *out)") + "\n", encoding="utf-8")
    for name, path in (("meta", temp / "meta.c"), ("state", host / "coop_state.c"), ("proto", host / "coop_proto.c")):
        r = subprocess.run(base + ["-c", str(path), "-o", str(temp / (name + ".o"))], capture_output=True, text=True)
        if r.returncode:
            raise SystemExit("FAIL: %s does not compile\n%s" % (name, r.stdout + r.stderr))
    command = base + sanitize + [str(root / "tests/coop_presets_engine_test.c"), str(host / "coop_proto.c"), str(host / "coop_arena.c"), str(host / "coop_duel.c"),
                                 str(host / "coop_downed_room.c"), str(host / "coop_downed.c"), str(host / "coop_world.c"), str(host / "coop_owner.c"),
                                 str(host / "coop_ledger.c"), str(temp / "mono.o"), "-o", str(temp / ("engine.exe" if os.name == "nt" else "engine"))]
    if os.name != "nt":
        command += ["-lm", "-pthread"]
    r = subprocess.run(command, capture_output=True, text=True)
    if r.returncode:
        sys.stdout.write(r.stdout + r.stderr)
        raise SystemExit("FAIL: the engine fixture does not compile")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    p.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="break one place of the production source: the chain must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail")
    a = p.parse_args()
    root = a.source_root.resolve()
    if not (root / HEADER).exists():
        print("FAIL: %s does not exist" % HEADER)
        return 1
    with tempfile.TemporaryDirectory(prefix="longshot-coop-presets-") as name:
        temp = Path(name)
        build_objects(a.cc, root, temp)
        if a.mutations:
            alive = []
            for mutation in sorted(MUTATIONS):
                ok, out = run(a.cxx, root, temp, mutation)
                print("mutation %-34s %s" % (mutation, "SURVIVED" if ok else "killed"))
                if ok:
                    alive.append(mutation)
            if alive:
                print("FAIL: the chain passed with these places broken: " + ", ".join(alive))
                return 1
            print("PASS: the chain fails with each of %d places broken" % len(MUTATIONS))
            return 0
        ok, out = run(a.cxx, root, temp, a.mutation)
        sys.stdout.write(out)
        if a.mutation:
            print(("FAIL: the chain passed with %s broken" if ok else "PASS: the chain fails with %s broken (expected)") % a.mutation)
            return 1 if ok else 0
        if not ok:
            print("FAIL: the presets' table or the menu's row does not hold")
            return 1
        return 0


if __name__ == "__main__":
    sys.exit(main())
