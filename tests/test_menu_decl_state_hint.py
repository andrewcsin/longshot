"""renderer_setting_state gives a row's hint line, or "", for every row the menu's modules describe, at every value: a hint
that has no line for a value (hint(v, -1) returning nullptr, as most do) must not throw out of it.

The TS menu (system/menu) reads every row's state at the start (MkwVkTable.renderer_setting_state, gpu/vk/vk_menu.cpp
menu_decl_state). Its hint line was once made as std::string(hint(v, -1)), which throws std::logic_error ("basic_string:
construction from null") for a row with no line now, and the renderer stopped the game at start ("vk: FATAL:
std::logic_error came out of renderer_setting_state"). This cuts the lines of decl_state_locked (menu_decl_state's and
version 67's menu_decl_states' row read, the menu's lock held) that make the hint out of
the real source and runs them, with the real modules and model (tests/menu_model_fixture.py), over each row's every
value, the restart tag on and off.

    python -I -B tests/test_menu_decl_state_hint.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from menu_model_fixture import compile_menu  # noqa: E402
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
MENU = ROOT / "gpu" / "vk" / "vk_menu.cpp"

# (from the hint made to the line written into the state, both kept as they are in the source)
START, END = "std::string hint", "if (r.setting && r.setting->locked)"

MAIN = r'''#include "menu_module.h"
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <string>
using namespace mkwvk;
namespace mkwvk { Options opts; }

// CORE

namespace cut {
struct Row {   // (vk_menu.cpp's Row, what the cut reads of it: the value and the hint)
    const int* value = nullptr;
    std::function<const char*(int v, int variant)> hint;
};
struct State { int value; char hint[512]; };
static bool changed = false;
static bool restart_changed(const Row&) { return changed; }
static void copy_text(char* out, size_t cap, const char* t) { if (cap) snprintf(out, cap, "%s", t ? t : ""); }
static std::string hint_of(const Row& r, int v) {
    State state{};
    State* out = &state;
    out->value = v;
    // HINT
    return out->hint;
}
} // namespace cut

int main() {
    menu::set_log([](const char*) {});
    menu::build();
    int rows = 0, values = 0, none = 0, failures = 0;
    for (const char* page : {"graphics", "audio", "gameplay", "controls", "nfc", "mods", "debug", "motion", "controller_speaker",
                             "fps_details", "sim_turf_settings", "controls_page"})
        for (const auto& it : menu::layout(page)) {
            const menu::Setting* s = it.setting;
            if (!s || !s->hint || !s->value) continue;
            rows++;
            cut::Row r;
            r.value = s->value;
            r.hint = s->hint;
            const int lo = s->lo, hi = s->hi < s->lo + 64 ? s->hi : s->lo + 64;
            for (int v = lo; v <= hi; v++)
                for (bool changed : {false, true}) {
                    cut::changed = changed;
                    values++;
                    if (!s->hint(v, -1)) none++;
                    try {
                        const std::string line = cut::hint_of(r, v);
                        if (changed && line.find("Takes effect after a restart") == std::string::npos) {
                            fprintf(stderr, "FAIL %s = %d: the restart tag is missing: \"%s\"\n", s->key, v, line.c_str());
                            failures++;
                        }
                    } catch (const std::exception& e) {
                        fprintf(stderr, "FAIL %s = %d: %s came out of the hint line\n", s->key, v, e.what());
                        failures++;
                    }
                }
        }
    if (!rows || !none) {
        fprintf(stderr, "FAIL: %d rows with a hint, %d values with no line: nothing to check\n", rows, none);
        return 1;
    }
    if (failures) return 1;
    printf("renderer_setting_state's hint line: %d rows, %d values (%d with no line), none throws\n", rows, values, none);
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    state = block(MENU.read_text(encoding="utf-8"), "int decl_state_locked(const char* key, MkwVkSettingState* out) {")
    hint = between(state, START, END)
    with tempfile.TemporaryDirectory(prefix="menu-decl-state-") as tmp:
        subprocess.run([str(compile_menu(args.cxx, MAIN.replace("// HINT", hint), tmp))], check=True)
    print("PASS: renderer_setting_state's hint line, every module row at every value")


if __name__ == "__main__":
    main()
