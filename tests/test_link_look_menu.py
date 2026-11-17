"""The Link's colours row and page of the Insert menu (gpu/vk/vk_menu.cpp, gpu/vk/look_picker.h), with no game and no GPU.

The option (Options::link_tunic: -1 the game's own, else 0xRRGGBB), read as the contract says (CONTRACT.md 2) and kept consistent with
every place a row goes through:

- the row "Link's colours" on the Gameplay tab, with a value, so the control bridge lists it (key link_tunic, -1 to 0xFFFFFF) and
  sets it live (menu_setting_set -> link_tunic_set: the row, link_look::set_tunic, the file);
- the options file: link_tunic=RRGGBB, link_tunic=off for the game's own, a bad value read as off; the real save() and the real
  file-reading block of menu_init compiled over stand-ins, every case round-tripped;
- HOS_LINK_TUNIC over the file for one run (env_override: the file keeps the player's value; off, empty or a bad value is the game's
  own), the real block cut out of menu_init;
- menu_init calls link_look::set_tunic once the options and the environment are read;
- the arrows and Enter never step the colour as a number (the row opens its page).

    python -I -B tests/test_link_look_menu.py [--cxx g++] [PlumbingTests | PageTests]
"""
import argparse
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from menu_model_fixture import built_menu, menu_model_prelude, menu_text, unbroken  # noqa: E402
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
CXX = "g++"
MENU = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
HEADER = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
MODULE = (ROOT / "gpu/vk/menu/link_colours.cpp").read_text(encoding="utf-8")   # (the row: #1633's module, gpu/vk/menu/)
MODULE_H = (ROOT / "gpu/vk/menu_module.h").read_text(encoding="utf-8")


def definition(text, name):
    match = re.search(re.escape(name) + r"\([^;{]*\)\s*(?:const\s*)?\{", text)
    if not match:
        raise SystemExit("missing definition: " + name)
    return block(text, match.group(0))


# ---- the file-reading and writing fixture ----
FIXTURE = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <cerrno>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <string>
#include <utility>
#include <vector>
#include "auto_settings.h"
#include "look_picker.h"
#include "monitor_choice.h"
using namespace mkwvk;
namespace look_picker = mkwvk::look_picker;
#ifdef _WIN32
static int setenv(const char* name, const char* value, int) { return _putenv_s(name, value); }
#endif
int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)

// (the renderer's side: what the menu tells it)
namespace mkwvk::link_look {
static int told = -99, told_times = 0;
void set_tunic(int rgb) { told = rgb, told_times++; }
int tunic() { return told; }
bool available() { return true; }
uint32_t generation() { return 1; }
}
/* OPTIONS */
/* AUTO_PRESET */
Options opts;
/* TABS */
/* ROW */
const char* tx_plain(int) { return ""; }
/* TEXT */
Row rows[] = {
    {TAB_GRAPHICS, "Frame pacing", &opts.pace, 0, 1, 1, tx_plain, ""},
    /* LINK_ROW */,
    {TAB_GAMEPLAY, "Game speed", &opts.realtime, 0, 1, 1, tx_plain, ""},
};
constexpr int kRows = sizeof rows / sizeof rows[0];
struct Out { uint32_t w, h; };
/* OVERRIDES */
int logged = 0;
void logf(const char*, ...) { logged++; }
// (Out: above, for the player's own size that OVERRIDES holds)
Out output_at(int) { return {1920, 1080}; }
int custom_index() { return 0; }
int parse_output(const char*) { return 0; }
// (player_custom_output: in OVERRIDES)
int ultrawide_read = 0, aspect_started = 0;
bool aspect_follows_host(int) { return false; }
int monitor_pick, output_pick;
std::string monitor_want, monitor_saved_name, output_want, output_saved_name, mic_want;
std::string output_id_key(const char* text) { return text; }
std::string output_name_key(const char* text) { return text; }
std::string mic_key(const char* v) { return v; }
bool can_outputs() { return false; }
void refresh_outputs() {}
bool can_monitors() { return false; }
void refresh_monitors() {}
void mic_tell_host() {}
void refresh_mics() {}
int rumble_step(int v) { return v; }
constexpr int HOS_KEY_N = 1, HOS_SW_N = 1, HOS_SW_PLUS = 10, HOS_SW_MINUS = 11, HOS_BIND_PAD = 0, HOS_BIND_KEY = 1;
constexpr int HOS_KEY_OC_NOTE_L = 1, HOS_KEY_OC_NOTE_X = 1;
const char* bind_names[1] = {"a"};
struct Host { int (*binding)(int, int, int); float (*aspect_ratio)(); void (*audio_output_select)(const char*);
              void (*monitor_select)(const char*); } *host = nullptr;
bool can_bind() { return false; }
uint64_t auto_for = 0, auto_tuned = 0;
#include "gpu_choice.h"
namespace gpu_choice = mkwvk::gpu_choice;
std::vector<gpu_choice::Card> gpu_device_cards;
std::string gpu_saved_card;
bool gpu_card_missing = false;
struct { int steps = 0; bool went_down = false; } auto_tuning;
std::string ini_file;
std::string ini_path() { return ini_file; }
/* INI_KEY */
/* SAVE */
/* LINK_SET */
bool row_fixed(const int*) { return false; }
struct MkwVkSetting {
    char key[64], name[128], tab[32], text[256];
    int value, lo, hi, step;
    bool restart, fixed;
};
/* BRIDGE_FILL */

void load() {   // (a start: the options file read by the real block of menu_init)
    opts = Options{};
    env_override_count = 0;
    bool has_options = false, has_output = false, has_memory_budget = false;
    /* LOAD */
    (void)has_options, (void)has_output, (void)has_memory_budget;
}
void environment() {   // (and the environment over it: the real block)
    /* ENV */
}
void write_file(const char* text) {
    FILE* f = std::fopen(ini_file.c_str(), "w");
    std::fputs(text, f);
    std::fclose(f);
}
std::string slurp() {
    std::string text;
    if (FILE* f = std::fopen(ini_file.c_str(), "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f)) text += line;
        std::fclose(f);
    }
    return text;
}
bool has(const char* line) { return ("\n" + slurp()).find(std::string("\n") + line) != std::string::npos; }

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    ini_file = argv[1];
    // The file's values: what is written is what is read
    CHECK(opts.link_tunic == -1);   // (the default: the game's own)
    for (const int colour : {0x1FA67A, 0x2E6FD0, 0x000000, 0xFFFFFF, 0x00000F, 0xFF0000, -1}) {
        opts = Options{};
        opts.link_tunic = colour;
        save();
        char want[32];
        if (colour < 0) std::snprintf(want, sizeof want, "link_tunic=off\n");
        else std::snprintf(want, sizeof want, "link_tunic=%06X\n", colour);
        CHECK(has(want));
        load();
        CHECK(opts.link_tunic == colour);
    }
    // (the line is written whatever the colour, and once)
    opts.link_tunic = 0x1FA67A;
    save();
    save();
    CHECK(slurp().find("link_tunic=") == slurp().rfind("link_tunic="));
    // A bad value is read as off, and nothing else of the file is lost
    const char* const bad[] = {"banana", "1FA67", "1FA67AB", "", "-1", "0x1FA67A", "16754290", "GGGGGG", "off off", "  "};
    for (const char* text : bad) {
        std::string file = std::string("options_version=6\nframe_pacing=1\nlink_tunic=") + text + "\ngame_speed=0\n";
        write_file(file.c_str());
        load();
        CHECK(opts.link_tunic == -1 && opts.pace == 1 && opts.realtime == 0);
    }
    for (const auto& [text, colour] : {std::pair{"1FA67A", 0x1FA67A}, {"1fa67a", 0x1FA67A}, {"#2E6FD0", 0x2E6FD0}, {"off", -1}, {"OFF", -1},
                                       {" 00FF00 ", 0x00FF00}, {"000000", 0}}) {
        std::string file = std::string("link_tunic=") + text + "\nframe_pacing=1\n";
        write_file(file.c_str());
        load();
        CHECK(opts.link_tunic == colour && opts.pace == 1);
    }
    write_file("frame_pacing=1\n");   // (no line: the game's own)
    load();
    CHECK(opts.link_tunic == -1);

    // HOS_LINK_TUNIC over the file, for the run
    write_file("link_tunic=1FA67A\nframe_pacing=1\n");
    load();
    CHECK(opts.link_tunic == 0x1FA67A);
    setenv("HOS_LINK_TUNIC", "2E6FD0", 1);
    environment();
    CHECK(opts.link_tunic == 0x2E6FD0);   // (the run's)
    opts.realtime = 1;
    save();                               // (another row saved: the file keeps the player's colour)
    CHECK(has("link_tunic=1FA67A\n") && has("game_speed=1\n"));
    // the player picks one (the page, the bridge): theirs from then on, also the one the environment forced
    link_look::told = -99;
    link_tunic_set(0x2E6FD0);
    CHECK(opts.link_tunic == 0x2E6FD0 && link_look::told == 0x2E6FD0 && has("link_tunic=2E6FD0\n"));
    link_tunic_set(-1);
    CHECK(opts.link_tunic == -1 && link_look::told == -1 && has("link_tunic=off\n"));
    link_tunic_set(0x1000000 + 0x123456);   // (anything past 0xFFFFFF is cut to a colour)
    CHECK(opts.link_tunic == 0x123456 && link_look::told == 0x123456);
    link_tunic_set(-5);   // (and any negative is the game's own)
    CHECK(opts.link_tunic == -1 && link_look::told == -1);
    for (const char* env : {"off", "OFF", "", "banana", "1FA67"}) {   // (off, empty or no colour at all: the game's own)
        write_file("link_tunic=1FA67A\n");
        load();
        setenv("HOS_LINK_TUNIC", env, 1);
        const int before = logged;
        environment();
        CHECK(opts.link_tunic == -1);
        const bool said = std::strcmp(env, "") && std::strcmp(env, "off") && std::strcmp(env, "OFF");   // (a bad one is said in the log)
        CHECK(logged == before + (said ? 1 : 0));
        save();
        CHECK(has("link_tunic=1FA67A\n"));
    }
    setenv("HOS_LINK_TUNIC", "#c8321e", 1);
    write_file("");
    load();
    environment();
    CHECK(opts.link_tunic == 0xC8321E);
    save();
    CHECK(has("link_tunic=off\n"));   // (the file's own value was the default: the environment's colour is not kept)
#ifdef _WIN32
    _putenv_s("HOS_LINK_TUNIC", "");
#else
    unsetenv("HOS_LINK_TUNIC");
#endif
    opts = Options{};
    opts.link_tunic = 0x1FA67A;
    environment();   // (no environment: the row as it is)
    CHECK(opts.link_tunic == 0x1FA67A);

    // The control bridge lists it and reads it
    MkwVkSetting out{};
    opts.link_tunic = 0x1FA67A;
    bridge_fill(1, &out);
    CHECK(!std::strcmp(out.key, "link_tunic") && !std::strcmp(out.name, "Link's colours") && !std::strcmp(out.tab, "gameplay"));
    CHECK(out.value == 0x1FA67A && out.lo == -1 && out.hi == 0xFFFFFF && out.step == 1 && !out.restart && !out.fixed);
    CHECK(!std::strcmp(out.text, "#1FA67A"));
    opts.link_tunic = -1;
    bridge_fill(1, &out);
    CHECK(out.value == -1 && !std::strcmp(out.text, "Game's own"));
    if (!failures) std::printf("PASS: %d checks\n", checks);
    return failures;
}
'''


def fixture():
    init = definition(MENU, "void menu_init")
    load_from = init.index('    if (FILE* f = fopen(ini_path().c_str(), "r")) {')
    replacements = {
        "OPTIONS": block(HEADER, "struct Options {") + ";",
        "AUTO_PRESET": re.search(r"constexpr int kAutoPreset = \d+;", HEADER).group(0),
        "TABS": block(MENU, "enum MenuTab {") + ";",
        "ROW": block(MENU, "struct Row {") + ";",
        "TEXT": definition(MODULE, "const char* tx_link_tunic"),   # (the row's text: its module's, gpu/vk/menu/link_colours.cpp)
        "OVERRIDES": unbroken(between(MENU, "struct EnvOverride {", "std::string ini_path() {")),
        "INI_KEY": definition(MENU, "const char* ini_key"),
        "SAVE": definition(MENU, "void save"),
        "LINK_SET": definition(MENU, "void link_tunic_set"),
        "BRIDGE_FILL": definition(MENU, "void bridge_fill"),
        "LOAD": init[load_from:init.index("    first_start = !has_options;", load_from)],
        "ENV": block(init, 'if (const char* e = getenv("HOS_LINK_TUNIC"))'),
        "LINK_ROW": block(menu_text(ROOT), '{TAB_GAMEPLAY, "Link\'s colours"'),   # (the module's row as the table wrote it)
    }
    text = FIXTURE
    for marker, value in replacements.items():
        text = text.replace("/* " + marker + " */", value)
    return menu_model_prelude(ROOT) + text


class PlumbingTests(unittest.TestCase):
    def test_options_field(self):
        self.assertTrue(re.search(r"struct Options \{.*?\n    int link_tunic = -1;.*?\n\};", HEADER, re.S), "Options::link_tunic, -1 the game's own")

    def test_the_row(self):
        row = block(menu_text(ROOT), '{TAB_GAMEPLAY, "Link\'s colours"')
        self.assertTrue(re.match(r"\{TAB_GAMEPLAY, \"Link's colours\", &opts\.link_tunic, -1, 0xFFFFFF, 1, tx_link_tunic,", row), row[:120])
        self.assertTrue(re.search(r"nullptr, false,\s*true\}$", row), "the Quality preset has nothing to do with it (preset_exempt), and no restart")
        self.assertNotIn("hn_link", row)
        # (a button with a value: Enter, A or a click opens its page, the arrows never step it)
        self.assertIn(".key = \"link_tunic\"", MODULE)
        self.assertIn(".kind = menu::Kind::Action,", MODULE)
        self.assertIn(".on_activate = MENU_HOOK(menu_open_link_colours)", MODULE)
        self.assertIn("void menu_open_link_colours();", MODULE_H)
        self.assertIn("void menu_open_link_colours() { look_open(), page = 6; }", MENU)
        # (on the Gameplay tab, after Skip opening and before the Bug report, Restart and Quit that stay its last three, as the model builds it)
        pages, diagnostics = built_menu(CXX, ROOT)
        self.assertEqual(diagnostics, [])
        labels = [item.label for item in pages["gameplay"] if not item.heading]
        self.assertEqual(labels.index("Link's colours"), labels.index("Skip opening") + 1)
        self.assertLess(labels.index("Link's colours"), labels.index("Bug report"))
        # (a row with a hint would be walked value by value by measure_help: 16 million of them)
        self.assertNotIn("hn_link", MENU)
        self.assertNotIn(".hint", MODULE)

    def test_ini_key(self):
        key = definition(MENU, "const char* ini_key")
        self.assertIn('if (r.value == &opts.link_tunic) return "link_tunic";', key)

    def test_save_writes_it_as_the_contract_says(self):
        save = definition(MENU, "void save")
        self.assertIn("r.value == &opts.link_tunic", save)
        self.assertIn("look_picker::format_ini(saved_value(r.value), text)", save)   # (the player's, not the environment's)

    def test_menu_init_reads_and_tells_the_renderer(self):
        init = definition(MENU, "void menu_init")
        self.assertIn("look_picker::parse_ini(eq + 1).rgb", init)
        env = init.index('getenv("HOS_LINK_TUNIC")')
        self.assertIn("env_override(&opts.link_tunic,", init[env:env + 300])
        told = init.index("link_look::set_tunic(opts.link_tunic);")
        self.assertGreater(told, env, "the renderer is told after the environment's colour is in")
        self.assertGreater(told, init.index("restart_init();"), "...and after the options and every override are read")
        self.assertEqual(init.count("link_look::set_tunic("), 1, "once")
        self.assertIn('#include "link_look.h"', MENU)
        self.assertIn('#include "look_picker.h"', MENU)

    def test_the_bridge_sets_it(self):
        setter = definition(MENU, "int menu_setting_set")
        at = setter.index("r.value == &opts.link_tunic")
        self.assertIn("link_tunic_set(", setter[at:at + 300])
        # (before the walks and set_row, which step a value by its arrows)
        self.assertLess(at, setter.index("set_row("))
        self.assertLess(at, setter.index("walk_to("))
        link = definition(MENU, "void link_tunic_set")
        for needle in ("opts.link_tunic = ", "env_release(&opts.link_tunic);", "link_look::set_tunic(opts.link_tunic);", "save();"):
            self.assertIn(needle, link)

    def test_the_arrows_never_step_the_colour(self):
        tick = definition(MENU, "void menu_tick")
        self.assertIn("if ((press[3] || press[4] || press[7]) && r.value && !is_link_row(r)) {", tick)
        self.assertIn("else if (is_link_row(d)) press[7] = true;", tick)   # (a click on the row is Enter, not a half's arrow)
        self.assertIn("is_link_row(", tick)
        self.assertIn("bool is_link_row(const Row& r) { return r.value == &opts.link_tunic; }", MENU)

    def test_it_runs(self):
        with tempfile.TemporaryDirectory(prefix="link-look-menu-") as tmp:
            src, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
            src.write_text(fixture(), encoding="utf-8")
            command = [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/vk"), "-I", str(ROOT / "gpu/vk/compat"),
                       "-I", str(ROOT / "host"), str(src), "-o", str(exe)]
            made = subprocess.run(command, cwd=tmp, capture_output=True, text=True)
            self.assertEqual(made.returncode, 0, made.stderr[-3000:])
            ran = subprocess.run([str(exe), str(Path(tmp) / "longshot_options.ini")], cwd=tmp, capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr[-2000:] + ran.stdout)


# ---- the page's own logic: look_open, look_tell, look_close, the hex box, the face buttons and the mouse, cut out and compiled ----
PAGE_FIXTURE = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include "look_picker.h"
#include "vk_menu_hit.h"
#include "vk_menu_keys.h"
using namespace mkwvk;
int failures = 0, checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); } } while (0)

namespace mkwvk::link_look {   // (the renderer's side: what the page tells it)
static int told = -99, told_times = 0;
void set_tunic(int rgb) { told = rgb, told_times++; }
int tunic() { return told; }
bool available() { return true; }
uint32_t generation() { return 1; }
}
struct Options { int link_tunic = -1; } opts;
int64_t now_ns = 1000000000LL;
int64_t prof_now() { return now_ns; }
int saves = 0;
void save() { saves++; }
void env_release(const int*) {}
enum { HOS_BIND_PAD = 0, HOS_SW_X = 2, HOS_SW_Y = 3, HOS_MOUSE_LEFT = 1, HOS_MOUSE_RIGHT = 2 };
struct MkwVkPointer { int32_t x, y, width, height; uint32_t held, pressed; int32_t wheel; };
struct Host { int (*binding)(int, int, int); } host_value{nullptr}, *host = &host_value;
int pad_confirm = 1, pad_back = 0;   // (a Nintendo layout: A the right face button, B the bottom one)
int page = 6;
menu_hit::Map hits;
/* TEXTFIELD */
/* TEXTSET */
/* EDITING */
/* LINK_SET */
/* LOOK */

int x_bound = -1, y_bound = -1;
int binding(int, int button, int) { return button == HOS_SW_X ? x_bound : button == HOS_SW_Y ? y_bound : -1; }

int main() {
    namespace lp = look_picker;
    host->binding = binding;
    // B puts back what it opened with: the renderer told, the row and the file as they were
    opts.link_tunic = 0x2E6FD0;
    look_open();
    CHECK(look_active && look.before[0] == 0x2E6FD0 && look.colour[0] == 0x2E6FD0 && look.parts == 1);
    CHECK(!std::strcmp(look_hex.text, "#2E6FD0"));
    lp::Input in;
    in.click_swatch = lp::preset_index(0xC8321E);
    lp::feed(look, in);
    look_tell(true);
    CHECK(link_look::told == 0xC8321E && opts.link_tunic == 0x2E6FD0 && saves == 0);   // (live only: nothing kept yet)
    look_close(false);
    CHECK(link_look::told == 0x2E6FD0 && opts.link_tunic == 0x2E6FD0 && saves == 0 && !look_active && page == 0);
    // Esc keeps it: the row, the renderer and the file follow
    page = 6;
    look_open();
    in = lp::Input{};
    in.click_swatch = lp::preset_index(0xC8321E);
    lp::feed(look, in);
    look_tell(true);
    look_close(true);
    CHECK(opts.link_tunic == 0xC8321E && link_look::told == 0xC8321E && saves == 1 && !look_active && page == 0);
    // nothing changed: nothing saved, and the renderer is not told again
    page = 6;
    saves = 0;
    const int times = link_look::told_times;
    look_open();
    look_close(true);
    CHECK(saves == 0 && link_look::told_times == times);
    // X held when the menu closes: the renderer gets its colour back
    page = 6;
    look_open();
    in = lp::Input{};
    in.compare = true;
    lp::feed(look, in);
    look_tell(true);
    CHECK(link_look::told == lp::kGameColour);
    now_ns += 1000000;
    look_close(true);
    CHECK(link_look::told == 0xC8321E && opts.link_tunic == 0xC8321E && saves == 0);
    // B from the game's own: back to it
    page = 6;
    opts.link_tunic = lp::kGameColour;
    look_open();
    in = lp::Input{};
    in.hex_rgb = 0x123456;
    lp::feed(look, in);
    look_tell(true);
    CHECK(link_look::told == 0x123456);
    now_ns += 1000000;
    look_close(false);
    CHECK(link_look::told == lp::kGameColour && opts.link_tunic == lp::kGameColour && saves == 0);

    // The hex box: six digits, or why not
    page = 6;
    look_open();
    text_set(look_hex, "#abc");
    CHECK(!std::strcmp(look_hex_apply(), "Type six hex digits, like #1FA67A."));
    text_set(look_hex, "");
    CHECK(!std::strcmp(look_hex_apply(), "Type six hex digits, like #1FA67A."));
    text_set(look_hex, "#GGGGGG");
    CHECK(!std::strcmp(look_hex_apply(), "Only the digits 0 to 9 and the letters A to F."));
    CHECK(look.colour[0] == lp::kGameColour);   // (nothing taken)
    text_set(look_hex, " 1fa67a");   // (the box holds seven characters: a space and six digits)
    now_ns += 1000000;
    CHECK(look_hex_apply() == nullptr);
    CHECK(look.colour[0] == 0x1FA67A && link_look::told == 0x1FA67A && !std::strcmp(look_hex.text, "#1FA67A"));
    CHECK(!look_hex_char('G') && look_hex_char('a') && look_hex_char('F') && look_hex_char('#') && look_hex_char('0'));
    // (the box takes the keyboard with Enter on it: edit_start, and Esc puts the text back)
    look_edit();
    CHECK(editing == &look_hex);
    text_set(look_hex, "zzz");
    edit_end(false);
    CHECK(editing == nullptr && !std::strcmp(look_hex.text, "#1FA67A"));
    look_close(false);

    // The live stream: a burst of moves in one frame tells the renderer once; the last colour lands a gap later, and at the stream's end at once
    page = 6;
    opts.link_tunic = 0x2E6FD0;
    look_open();
    now_ns += 1000000000LL;
    const int before_burst = link_look::told_times;
    for (int i = 0; i < 100; i++) {
        in = lp::Input{};
        in.dt = 0.0001f, in.wheel = 1;
        look_tell(!lp::feed(look, in).smooth);
    }
    CHECK(link_look::told_times == before_burst + 1);
    now_ns += lp::kLiveGapNs;
    look_tell(true);   // (the stream's end, the frame after: at once)
    CHECK(link_look::told_times == before_burst + 2 && link_look::told == look.colour[0]);
    look_close(false);

    // The face buttons the Switch's X (compare) and Y (reset) are bound to
    int compare = -1, reset = -1;
    pad_confirm = 1, pad_back = 0;   // (Nintendo: A east, B south)
    look_face_buttons(&compare, &reset);
    CHECK(compare == menu_keys::kNorth && reset == menu_keys::kWest);
    pad_confirm = 0, pad_back = 1;   // (Xbox / PC: A south, B east)
    look_face_buttons(&compare, &reset);
    CHECK(compare == menu_keys::kNorth && reset == menu_keys::kWest);
    x_bound = menu_keys::kWest, y_bound = menu_keys::kNorth;   // (X on the left, Y on the top: swapped)
    look_face_buttons(&compare, &reset);
    CHECK(compare == menu_keys::kWest && reset == menu_keys::kNorth);
    x_bound = y_bound = -1;
    pad_confirm = menu_keys::kEast, pad_back = menu_keys::kWest;   // (A and B on the east and the west ones: what is left is the top and the bottom)
    look_face_buttons(&compare, &reset);
    CHECK(compare == menu_keys::kNorth && reset == menu_keys::kSouth);
    CHECK(compare != pad_confirm && compare != pad_back && reset != pad_confirm && reset != pad_back && compare != reset);
    pad_confirm = 1, pad_back = 0;

    // The mouse: a click on a swatch, a part, the hex box; a press in the square or on the bar, which then follows the cursor, held to its edges
    hits.clear(0, 0, 800, 600);
    hits.add(10, 10, 40, 40, menu_hit::kListLine, 5);
    hits.add(10, 100, 90, 140, menu_hit::kRow, 0);
    hits.add(100, 100, 300, 300, menu_hit::kButton, kLookSquare);
    hits.add(310, 100, 330, 300, menu_hit::kButton, kLookBar);
    hits.add(340, 100, 500, 140, menu_hit::kButton, kLookHex);
    look_square[0] = 100, look_square[1] = 100, look_square[2] = 300, look_square[3] = 300;
    look_bar[0] = 310, look_bar[1] = 100, look_bar[2] = 330, look_bar[3] = 300;
    MkwVkPointer ptr{};
    in = lp::Input{};
    ptr.pressed = HOS_MOUSE_LEFT, ptr.held = HOS_MOUSE_LEFT;
    look_mouse(in, ptr, 20, 20);
    CHECK(in.click_swatch == 5 && !in.square_on && look_drag == 0);
    in = lp::Input{};
    look_mouse(in, ptr, 50, 120);
    CHECK(in.part_pick == 0);
    in = lp::Input{};
    look_mouse(in, ptr, 400, 120);
    CHECK(in.hex_focus);
    in = lp::Input{};
    look_mouse(in, ptr, 200, 150);   // (pressed in the square)
    CHECK(look_drag == kLookSquare && in.square_on && std::fabs(in.square_x - 0.5f) < 1e-4f && std::fabs(in.square_y - 0.25f) < 1e-4f);
    in = lp::Input{};
    ptr.pressed = 0;
    look_mouse(in, ptr, 700, 500);   // (held and dragged far outside: it still follows, and the picker holds it to the edge)
    CHECK(in.square_on && in.square_x > 1 && in.square_y > 1 && !in.bar_on);
    look_open();
    lp::feed(look, in);
    CHECK(std::fabs(look.hsv[0].s - 1) < 1e-4f && std::fabs(look.hsv[0].v) < 1e-4f);
    look_close(false);
    in = lp::Input{};
    ptr.held = 0;
    look_mouse(in, ptr, 700, 500);   // (let go)
    CHECK(!in.square_on && look_drag == 0);
    in = lp::Input{};
    ptr.pressed = HOS_MOUSE_LEFT, ptr.held = HOS_MOUSE_LEFT;
    look_mouse(in, ptr, 320, 200);   // (pressed on the bar)
    CHECK(look_drag == kLookBar && in.bar_on && std::fabs(in.bar_y - 0.5f) < 1e-4f && !in.square_on);
    ptr.pressed = 0, ptr.held = 0;
    look_mouse(in, ptr, 320, 200);
    CHECK(look_drag == 0);
    in = lp::Input{};
    ptr.pressed = HOS_MOUSE_RIGHT, ptr.wheel = 3;
    look_mouse(in, ptr, 0, 0);
    CHECK(in.keep && in.wheel == 3);   // (a right click is Esc: keep and close)
    if (!failures) std::printf("PASS: %d checks\n", checks);
    return failures;
}
'''


def page_fixture():
    editing = between(MENU, "TextField* editing = nullptr;", "// ---- (longshot) the Controls page")
    replacements = {
        "TEXTFIELD": block(MENU, "struct TextField {") + ";",
        "TEXTSET": definition(MENU, "void text_set"),
        "EDITING": editing,
        "LINK_SET": definition(MENU, "void link_tunic_set"),
        "LOOK": between(MENU, "struct LookPart {", "void draw_look(ui::Ctx& c) {"),
    }
    text = PAGE_FIXTURE
    for marker, value in replacements.items():
        text = text.replace("/* " + marker + " */", value)
    return text


class PageTests(unittest.TestCase):
    def test_the_row_opens_the_page_and_the_page_is_drawn_and_fed(self):
        tick = definition(MENU, "void menu_tick")
        # (Enter or A: the module's button press, menu/link_colours.cpp's on_activate, before the step below it that the row's arrows would take)
        self.assertIn("r.setting->on_activate(), press[7] = false, changed = true;", tick)
        self.assertLess(tick.index("r.setting->on_activate(), press[7] = false, changed = true;"),
                        tick.index("&& r.value && !is_link_row(r)) {"))
        self.assertIn("} else if (open_now.load() && page == 6) {", tick)
        self.assertIn("look_picker::feed(look, in)", tick)
        menu = definition(MENU, "void draw_menu")
        self.assertIn("else if (page == 6) draw_look(k);", menu)
        # (the page is kept or put back whenever it stops being the page shown: Esc, Start, B, the menu closing, another page)
        self.assertIn("if (look_active && !(open_now.load() && page == 6)) look_close(true);", tick)
        self.assertIn("look_close(!in.cancel);", tick)
        # (the text field that takes the hex code is the one a click on its box does not end)
        self.assertIn("hit.index == kLookHex", tick)

    def test_every_input_is_wired_by_the_menus_own_input_path(self):
        branch = between(definition(MENU, "void menu_tick"), "} else if (open_now.load() && page == 6) {", "} else if (open_now.load() && page == 4) {")
        wired = (
            # (the pad: the D-pad, A, B, X, Y, the shoulders, the triggers, L3 and Start, as the menu reads them: pad(), the mask, press[], held[])
            "in.dx = press[4] - press[3], in.dy = press[2] - press[1];",
            "in.held_x = (held[4] || pad_held(HOS_PAD_RIGHT)) - (held[3] || pad_held(HOS_PAD_LEFT));",
            "in.held_y = (held[2] || pad_held(HOS_PAD_DOWN)) - (held[1] || pad_held(HOS_PAD_UP));",
            "in.hue_dir = (held[14] || pad_held(HOS_PAD_RTRIGGER)) - (held[13] || pad_held(HOS_PAD_LTRIGGER));",
            "in.use = press[7];",
            "in.cancel = back_pad || press[9];",
            "in.keep = (press[5] && !back_pad) || (pad(HOS_PAD_START) && !pad_held(HOS_PAD_BACK));",
            "in.compare = pad_held(face_compare) || key_down('X');",
            "in.reset = pad(face_reset) || (y_down && !y_was);",
            "in.square_toggle = pad(HOS_PAD_LSTICK);",
            "in.hex_focus = press[12];",
            "in.part_step = (press[11] || pad(HOS_PAD_RSHOULDER)) - (press[10] || pad(HOS_PAD_LSHOULDER));",
            "in.shift = key_down(VK_SHIFT);",
            "if (mouse) look_mouse(in, ptr, mx, my);",
        )
        for line in wired:
            self.assertIn(line, branch)
        # (and no analog stick: the host gives the menu a digital mask only)
        self.assertNotIn("stick_x", branch)
        # (B is the gamepad's back button as the menu reads it, not Esc: the rest of the menu cannot tell them apart, so the page is told)
        tick = definition(MENU, "void menu_tick")
        self.assertIn("back_pad = pad(pad_back);", tick)
        self.assertIn("back_pad |= p == pad_back;", tick)   # (RX_VK_MENU_SCRIPT's PADE: a controller's press)

    def test_the_page_says_what_is_true(self):
        draw = definition(MENU, "void draw_look")
        self.assertIn("link_look::available()", draw)
        self.assertIn('"Not found in this game: your choice is saved, but nothing changes on screen."', draw)
        self.assertIn('"Pick a quiet place: the game keeps running behind this page."', draw)
        self.assertIn("look_picker::lightness_class(colour)", draw)
        self.assertIn("look_picker::differs(look)", draw)
        # (the prompts are the ones wired)
        for needle in ('{ui::kConfirm, "Colour"}', '{ui::kBack, "Cancel"}', '{ui::kKey, "Compare", "X"}', '{ui::kKey, "Reset", "Y"}',
                       '{ui::kTabs, "Part"}', '{ui::kKey, "Hue", "LT / RT"}', '{ui::kKey, "Keep", "Start"}',
                       '{ui::kKey, "Cancel", "Backspace"}', '{ui::kKey, "Hex box", "Tab"}', '{ui::kBack, "Keep"}'):
            self.assertIn(needle, draw)
        # (and the lines about the controls say the same, for the pad, for the pad with L3 on, and for the keyboard)
        for needle in ("LT and RT turn the hue; hold to go faster. L3 sends the D-pad into the square.",
                       "The D-pad moves in the square; hold to go faster. L3 sends it back to the swatches.",
                       "The wheel turns the hue, with Shift the brightness. Shift and the arrows move in the square; Page Up and Page Down turn the hue."):
            self.assertIn(needle, draw)

    def test_the_parts_are_data(self):
        parts = between(MENU, "const LookPart look_parts[] = {", "constexpr int kLookParts")
        self.assertIn('{"Kokiri tunic", [] { return opts.link_tunic; }, link_look::set_tunic, link_tunic_set},', parts)
        self.assertIn("static_assert(kLookParts >= 1 && kLookParts <= look_picker::kMaxParts", MENU)
        # (the list, the picker and the pad's part keys take as many as the table has)
        draw = definition(MENU, "void draw_look")
        self.assertIn("for (int i = 0; i < kLookParts; i++) {", draw)

    def test_the_logic_runs(self):
        with tempfile.TemporaryDirectory(prefix="link-look-page-") as tmp:
            src, exe = Path(tmp) / "page.cpp", Path(tmp) / "page"
            src.write_text(page_fixture(), encoding="utf-8")
            command = [CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-I", str(ROOT / "gpu/vk"), str(src), "-o", str(exe)]
            made = subprocess.run(command, cwd=tmp, capture_output=True, text=True)
            self.assertEqual(made.returncode, 0, made.stderr[-3000:])
            ran = subprocess.run([str(exe)], cwd=tmp, capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr[-2000:] + ran.stdout)


def main():
    global CXX
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args, rest = parser.parse_known_args()
    CXX = args.cxx
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=1)


if __name__ == "__main__":
    main()
