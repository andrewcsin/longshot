"""The Insert menu's confirm and back on a controller: the buttons the Switch's A and B are bound to (gpu/vk/vk_menu_keys.h),
so A opens a page and B goes back as in the game. A Pro Controller's A (the right face button, the Nintendo layout's default)
went back instead of opening the debug tools, Motion or Controls.

The mapping is compiled and run for each layout preset's A and B (host/nn_hid.c's defaults: Nintendo, Xbox / PC, Swap Face)
and for bindings the menu cannot use. Then gpu/vk/vk_menu.cpp is checked for how menu_tick uses it: the pad's confirm and back
are those positions (press[7], press[5]), and RX_VK_MENU_SCRIPT's PADS/PADE/PADW/PADN go through the same mapping (the
pages and their links are the menu system mod's now, game/mods/menu, whose tests check them).
The real keyboard polling block is also compiled to exercise both shortcut keys with queued presses and with polling.
With it, menu_tick's Esc block, gpu/vk/vk_menu.h's real Options and the Menu shortcut row's names: out of the box (no
options file, or one without menu_shortcut=) the shortcut is "Insert, F1 or Esc", and Esc opens a closed menu, as a PC
game's pause menu, without that press also going back a page; open, the press is left to go back or close it. And
menu_init's reading of longshot_options.ini: a file from before options_version 5 wrote Insert or F1, the default then,
whether chosen or not, and loads as Insert, F1 or Esc; F1 only stays, and a file from version 5 on, up to the version
save() writes now, keeps each choice.

    python -I -B tests/test_menu_keys.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from menu_model_fixture import menu_model_prelude, menu_model_member  , menu_text# noqa: E402
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include "gpu/vk/vk_menu_keys.h"
#include "gpu/vk/vk_menu_hit.h"
#include "gpu/vk/monitor_choice.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <initializer_list>
#include <mutex>
#include <cstdarg>
#include <string>
#include <vector>
#include <cerrno>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif
// API_ENUMS
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk::menu_keys;
namespace monitor_choice = mkwvk::monitor_choice;
static void expect(int a, int b, int confirm, int back, int line) {
    int c = -9, k = -9;
    confirm_back(a, b, &c, &k);
    if (c != confirm || k != back) {
        std::fprintf(stderr, "FAIL:%d A at %d, B at %d: confirm %d back %d, wanted %d and %d\n", line, a, b, c, k, confirm, back);
        std::exit(1);
    }
}
// KEYBOARD_FIXTURE
int main(int argc, char** argv) {
    CHECK(argc == 2);   // (the options file to write: in the test's own folder)
    ini_file = argv[1];
    test_keyboard();
    test_esc();
    test_saved();
    expect(kEast, kSouth, kEast, kSouth, __LINE__);    // (Nintendo, the default: A right, B bottom)
    expect(kSouth, kEast, kSouth, kEast, __LINE__);    // (Xbox / PC)
    expect(kWest, kNorth, kWest, kNorth, __LINE__);    // (bound by hand elsewhere on the face)
    expect(-1, -1, kSouth, kEast, __LINE__);           // (none: the bottom confirms, the right goes back)
    expect(9, 10, kSouth, kEast, __LINE__);            // (shoulders: the menu's own tabs, not usable)
    expect(kEast, -1, kEast, kSouth, __LINE__);        // (A usable alone: B the other of the two)
    expect(-1, kSouth, kSouth, kEast, __LINE__);       // (B on the default confirm: moved off it)
    expect(kNorth, kNorth, kNorth, kEast, __LINE__);   // (both on one button: B moved off it)
    for (int a = -1; a < 12; a++)
        for (int b = -1; b < 12; b++) {
            int c, k;
            confirm_back(a, b, &c, &k);
            CHECK(c >= kSouth && c <= kNorth && k >= kSouth && k <= kNorth && c != k);
            const int clear = paste(c, k);
            CHECK(clear >= kSouth && clear <= kNorth && clear != c && clear != k);
        }
    CHECK(paste(kEast, kSouth) == kNorth);
    CHECK(paste(kNorth, kEast) == kWest);
    CHECK(paste(kNorth, kWest) == kEast);
    CHECK(dot(kSouth) == 3 && dot(kEast) == 1 && dot(kWest) == 2 && dot(kNorth) == 0);
    std::printf("PASS: confirm and back follow A and B\n");
}
'''


KEYBOARD = r'''
enum {
    VK_INSERT = 0x2d, VK_UP = 0x26, VK_DOWN = 0x28, VK_LEFT = 0x25, VK_RIGHT = 0x27,
    VK_ESCAPE = 0x1b, VK_F1 = 0x70, VK_RETURN = 0x0d, VK_DELETE = 0x2e, VK_BACK = 8,
    VK_TAB = 9, VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_HOME = 0x24, VK_END = 0x23, VK_F10 = 0x79
};
using HWND = int;
using DWORD = unsigned;
#ifdef _WIN32
static constexpr DWORD INVALID_FILE_ATTRIBUTES = ~0u, FILE_ATTRIBUTE_READONLY = 1, FILE_ATTRIBUTE_REPARSE_POINT = 0x400;
static constexpr DWORD MOVEFILE_REPLACE_EXISTING = 1;
static DWORD GetFileAttributesA(const char*) { return INVALID_FILE_ATTRIBUTES; }
static DWORD GetLastError() { return 0; }
static bool MoveFileExA(const char* from, const char* to, DWORD) { std::remove(to); return std::rename(from, to) == 0; }
#endif
static int down_key, queued_key;
static bool focused, pad_last;
// The key-poll extraction contains its lifetime guard. Full mic state is checked in test_microphone_test_gain.py.
static int mic_lifetime_calls;
static bool mic_lifetime_focus;
static void mic_test_tick(bool has_focus) { mic_lifetime_calls++; mic_lifetime_focus = has_focus; }
// OPTIONS
static Options opts;
static HWND GetForegroundWindow() { return 1; }
static DWORD GetCurrentProcessId() { return 1; }
static void GetWindowThreadProcessId(HWND, DWORD* pid) { *pid = focused ? 1 : 2; }
static int GetAsyncKeyState(int key) { return key == down_key ? 0x8000 : 0; }
static bool queued_bridge;   // (the queued press is the control bridge's: MKW_VK_KEY_PRESS_BRIDGE)
static int take_key_press(int key) {
    if (key != queued_key) return 0;
    queued_key = 0;
    return queued_bridge ? MKW_VK_KEY_PRESS_BRIDGE : MKW_VK_KEY_PRESS_OWN;
}
static int host_sprint_toggle;
static int binding_a = 'E', binding_b = 'V';
static void bind_test(int set, int button, int, int value) {
    if (set == HOS_BIND_SPRINT_TOGGLE) host_sprint_toggle = value;
    if (set == HOS_BIND_PAD && button == -1) binding_a = 'E', binding_b = 'V';
}
static int binding_test(int set, int button, int slot) {
    if (set == HOS_BIND_SPRINT_TOGGLE) return host_sprint_toggle;
    if (set == HOS_BIND_KEY && slot == 0) return button == HOS_SW_A ? binding_a : button == HOS_SW_B ? binding_b : 0;
    return -1;
}
static int reset_binding_test(int button) {
    CHECK(button == HOS_SW_A);
    if (binding_b == 'E') return 0;
    binding_a = 'E';
    return 1;
}
static int binding_is_default_test(int button) {
    return button == HOS_SW_A ? binding_a == 'E' : button == HOS_SW_B ? binding_b == 'V' : 1;
}
static int rebind_test(int set, int button, int slot, int code, uint64_t approved, uint64_t* conflicts) {
    CHECK(set == HOS_BIND_KEY && button == HOS_SW_A && slot == 0 && code == 'V');
    const uint64_t owner = UINT64_C(1) << HOS_SW_B;
    if (binding_b == code && approved != owner) { *conflicts = owner; return 0; }
    binding_a = code;
    binding_b = 0;
    return 1;
}
static struct {
    int version;
    void (*bind)(int, int, int, int);
    int (*take_key_press)(int);
    float (*aspect_ratio)();
    int64_t (*now_ns)();
    void (*audio_output_select)(const char*);
    void (*monitor_select)(const char*);
    int (*binding)(int, int, int);
    int (*reset_binding)(int);
    int (*rebind_control)(int, int, int, int, uint64_t, uint64_t*);
    int (*binding_is_default)(int);
    void (*game_options_load)(const char*, const char*);   // (the game's file, once it owns it: #2434 d)
} queue_host{40, bind_test, take_key_press, nullptr, nullptr, nullptr, nullptr, binding_test,
             reset_binding_test, rebind_test, binding_is_default_test, nullptr}, *host;

static bool keyboard_toggle(int mode, int key, bool queued, bool has_focus = true) {
    opts.menu_shortcut = mode;
    focused = has_focus;
    pad_last = true;
    host = queued ? &queue_host : nullptr;
    down_key = queued ? 0 : key;
    queued_key = queued ? key : 0;
    // KEY_POLL
    CHECK(!queued_key);   // Disabled keys still have to be consumed from the host queue.
    const bool toggle = press[0] || press[6];
    CHECK(pad_last != toggle);
    return toggle;
}

static void test_keyboard() {
    for (bool queued : {false, true}) {
        for (int mode = 0; mode <= 2; mode++) {   // (2: Insert, F1 or Esc)
            CHECK(!keyboard_toggle(mode, 0, queued));
            CHECK(keyboard_toggle(mode, VK_INSERT, queued) == (mode != 1));
            CHECK(!keyboard_toggle(mode, VK_INSERT, queued, false));
            CHECK(keyboard_toggle(mode, VK_F1, queued));   // (F1 always opens the menu)
            CHECK(!keyboard_toggle(mode, VK_F1, queued, false));
        }
    }
    // (a press the control bridge sent counts with the window unfocused, as a windowed test run is; a real one does not)
    queued_bridge = true;
    CHECK(keyboard_toggle(0, VK_INSERT, true, false));
    CHECK(keyboard_toggle(0, VK_F1, true, false));
    CHECK(!keyboard_toggle(1, VK_INSERT, true, false));   // (Menu shortcut F1 only: Insert stays off, the bridge's too)
    queued_bridge = false;
    CHECK(!keyboard_toggle(0, VK_INSERT, true, false));
    CHECK(!keyboard_toggle(1, VK_INSERT, false));
    CHECK(!keyboard_toggle(0, VK_INSERT, false));   // A held key still needs a new press after re-enabling it.
    CHECK(!keyboard_toggle(0, 0, false));
    CHECK(keyboard_toggle(0, VK_INSERT, false));
    const int before = mic_lifetime_calls;
    CHECK(!keyboard_toggle(0, 0, false, false));
    CHECK(mic_lifetime_calls == before + 1 && !mic_lifetime_focus);
    std::puts("PASS: menu shortcuts respect the saved mode, focus and key edges");
}

// (menu_tick's Esc block, after the keys are read: what it reaches, stubbed)
static std::atomic<bool> open_now;
static int page, ask_sel, listening;
[[maybe_unused]] static bool editing, tab_left, tab_right;
namespace reshade_menu { static bool comparing() { return false; } }
[[maybe_unused]] static int cur_tab;
[[maybe_unused]] static int warp_warning_action;
static bool changed;
static std::mutex options_save_mu;
struct { unsigned w; } output_preview_target{};
int output_preview_countdown;
void answer_native_preview(bool) { CHECK(false); }   // This fixture opens and closes the normal menu.
static bool restart_ask() { return false; }
static int detect_pad_layout() { return 0; }
static void dlss_probe() {}
static void dlss_fg_probe() {}
static void fsr4_probe() {}
static void xess_probe() {}
static void refresh_mics() {}
static void refresh_outputs() {}   // Playback discovery is covered by test_audio_output_devices.py.
static void refresh_monitors() {}  // Monitor discovery is covered by test_fullscreen_monitor_menu.py.
static bool can_outputs() { return false; }
static bool can_monitors() { return false; }
static void refresh_nfc() {}
// TX_MENU_SHORTCUT

// One tick with key pressed (0: none) and the options o, the menu open before it or not: whether it is open after. *back:
// the Esc press left for menu_tick's pages below (back a page, or close the menu)
static bool tick_key(const Options& o, int key, bool queued, bool open_before, bool* back) {
    opts = o;
    focused = true;
    host = queued ? &queue_host : nullptr;
    down_key = queued ? 0 : key;
    queued_key = queued ? key : 0;
    // KEY_POLL
    open_now = open_before;
    page = 0, listening = 0, changed = false;
    MkwVkPointer ptr{};
    auto later = [] {};
    // ESC_BLOCK
    CHECK(changed == (open_now.load() != open_before) && page == 0 && listening == 0);
    (void)ask_sel;
    (void)tab_left;
    (void)cur_tab;
    *back = press[5];
    return open_now.load();
}
// Esc pressed and let go
static bool esc(const Options& o, bool queued, bool open_before, bool* back) {
    const bool open = tick_key(o, VK_ESCAPE, queued, open_before, back);
    bool none = true;
    CHECK(tick_key(o, 0, queued, open, &none) == open && !none);
    return open;
}

static void test_esc() {
    const Options fresh{};   // (no options file, or none of its lines menu_shortcut=: the struct's defaults, menu_init)
    CHECK(!std::strcmp(tx_menu_shortcut(fresh.menu_shortcut), "Insert, F1 or Esc"));
    for (bool queued : {false, true}) {
        bool back = false;
        CHECK(esc(fresh, queued, false, &back) && !back);   // (Esc opens a closed menu; that press does not go back too)
        CHECK(esc(fresh, queued, true, &back) && back);     // (open: the press goes back a page or closes it, further down)
        for (int mode = 0; mode <= 2; mode++) {   // (each choice as loaded: Esc opens the menu with 2 alone)
            Options saved = fresh;
            saved.menu_shortcut = mode;
            CHECK(esc(saved, queued, false, &back) == (mode == 2) && back == (mode != 2));
            CHECK(esc(saved, queued, true, &back) && back);
        }
    }
    std::puts("PASS: out of the box, Esc opens the closed menu (Insert, F1 or Esc); Insert or F1 and F1 only leave it closed");
}

// (menu_init's reading of longshot_options.ini, stubbed around: the Menu shortcut row as the only row)
static std::string ini_file;
static std::string ini_path() { return ini_file; }
static int parse_output(const char*) { return 0; }
static std::string mic_want;
[[maybe_unused]] static std::string gpu_saved_card;   // (menu_init reads gpu_device_id=: gpu_choice.h)
static std::string output_want, output_saved_name;
static int monitor_pick;
static std::string monitor_want, monitor_saved_name;
static std::string output_id_key(const char* text) { return text; }
static std::string output_name_key(const char* text) { return text; }
[[maybe_unused]] static uint64_t auto_for = 0, auto_tuned = 0;   // (the Quality preset Auto (this PC)'s fingerprints, which save() writes)
static struct { int steps = 0; bool went_down = false; } auto_tuning;   // (and its tuning's steps)
static std::string mic_key(const char* name) { return name; }
static void mic_tell_host() {}
static int rumble_step(int v) { return v; }
struct Row { int tab; const char* name; int* value; int lo, hi; // MODEL_MEMBER
};
// INI_KEY
// BIND_NAMES
// TOGGLE_HELPERS
static Row rows[] = {{0, "Menu shortcut", &opts.menu_shortcut, 0, 2}};
struct Out { unsigned w, h; };
static int output_pick;
static int saved_value(int* v) { return *v; }
static int custom_index() { return 1; }
static bool env_holds(const int*) { return false; }
static Out player_custom_output{};
static Out output_at(int) { return {1280, 800}; }
static int aspect_started, ultrawide_read;
static bool aspect_follows_host(int) { return true; }
namespace gpu_choice { struct Card {}; static std::string card_id(const std::vector<Card>&, int) { return {}; } }
static std::vector<gpu_choice::Card> gpu_device_cards;
static bool gpu_card_missing;
static bool can_bind() { return host && host->binding; }
static void logf(const char*, ...) {}
static void apply_sprint_layout(bool) {}
static bool menu_game_setting(const char*, int*) { return false; }   // (the Sprint system mod's row: none here)
// (the game side, game/game.h: its settings, of which Sprint's is read here, and the options file's lines it keeps; the
// keys it is handed as the file is read are noted)
static int game_sprint;
[[maybe_unused]] static int cheat_setting(const char* key) { return std::strcmp(key, "sprint") == 0 ? game_sprint : 0; }
static std::vector<std::string> game_keys_read;
static void menu_game_options_load(const char* key, const char*) { game_keys_read.push_back(key); }
static bool menu_game_options_has(const char*) { return false; }
static const char* menu_game_options_key(int) { return nullptr; }
static std::string menu_game_options_value(const char*) { return {}; }
static std::atomic<bool> game_owns_options{false};   // (the renderer's own file here: the game owns it from its first snapshot)
// APPENDF
// SAVE
static void reset_controls() {
    // RESET_CONTROLS
}

// The Menu shortcut after menu_init reads a file with menu_shortcut=<shortcut> and options_version=<version> (-1: no line)
static int reload() {
    opts = Options{};
    mic_want.clear();
    bool has_options = false;
    [[maybe_unused]] bool has_memory_budget = false;
    [[maybe_unused]] bool has_output = false;   // (menu_init's: an output_res= line read)
    // LOAD_OPTIONS
    CHECK(has_options);
    return opts.menu_shortcut;
}
static int loaded_as(int shortcut, int version, const char* toggles = "") {
    if (FILE* w = fopen(ini_file.c_str(), "w")) {
        fputs("output_res=2560x1440\n", w);
        fputs(toggles, w);
        if (shortcut >= 0) fprintf(w, "menu_shortcut=%d\n", shortcut);
        if (version >= 0) fprintf(w, "options_version=%d\n", version);
        fclose(w);
    }
    return reload();
}

static int input_option(int id) {
    // TOGGLE_OPTION
    return 0;
}

static void test_saved() {
    CHECK(Options{}.hold_toggle == 0);
    CHECK(!has_toggle(HOS_SW_PLUS) && !has_toggle(HOS_SW_MINUS));
    loaded_as(2, SAVED_VERSION, "toggle_r=1\ntoggle_zl=0\ntoggle_a=9\ntoggle_move_up=1\ntoggle_plus=1\ntoggle_minus=1\ntoggle_walk=1\n");
    CHECK(opts.hold_toggle == (1 << HOS_SW_R));
    CHECK(input_option(HOS_OPT_HOLD_TOGGLE) == opts.hold_toggle);
    // (toggle_walk is not a Walk mode setting, the sprint-walk system mod's walk_mode: the game side is handed the line by
    // its own key, never as walk_mode)
    CHECK(std::find(game_keys_read.begin(), game_keys_read.end(), std::string("toggle_walk")) != game_keys_read.end());
    CHECK(std::find(game_keys_read.begin(), game_keys_read.end(), std::string("walk_mode")) == game_keys_read.end());
    loaded_as(2, SAVED_VERSION, "toggle_r=1\ntoggle_r=0\n");
    CHECK(opts.hold_toggle == 0);
    loaded_as(2, SAVED_VERSION, "toggle_sprint=4294967297\n");
    CHECK(opts.sprint_toggle == 0);
    loaded_as(2, SAVED_VERSION, "toggle_sprint=1\n");
    CHECK(opts.sprint_toggle == 1);
    loaded_as(2, SAVED_VERSION, "toggle_sprint=1junk\n");
    CHECK(opts.sprint_toggle == 0);
    host = &queue_host;
    toggle_set(HOS_KEY_SPRINT, true);
    save();
    opts = Options{}; host_sprint_toggle = -1;
    reload();
    CHECK(opts.sprint_toggle == 1 && host_sprint_toggle == 1 && input_option(HOS_OPT_SPRINT_TOGGLE) == 1);
    toggle_set(HOS_KEY_SPRINT, false);
    reset_controls();
    CHECK(opts.sprint_toggle == 1 && host_sprint_toggle == 1 && input_option(HOS_OPT_SPRINT_TOGGLE) == 1);
    opts.sprint_toggle = 0; host_sprint_toggle = -1;
    reload();
    CHECK(opts.sprint_toggle == 1 && host_sprint_toggle == 1 && input_option(HOS_OPT_SPRINT_TOGGLE) == 1);
    // (Sprint's Toggle is on by default: no line, on, and the host told so; Hold chosen in a file saved now, kept; a
    // file from before options_version 7 wrote toggle_sprint=0, the held default then, whether chosen or not: on)
    CHECK(Options{}.sprint_toggle == 1);
    host_sprint_toggle = -1;
    loaded_as(2, SAVED_VERSION);
    CHECK(opts.sprint_toggle == 1 && host_sprint_toggle == 1);
    loaded_as(2, SAVED_VERSION, "toggle_sprint=0\n");
    CHECK(opts.sprint_toggle == 0 && host_sprint_toggle == 0);
    for (int old = -1; old < 7; old++) {
        host_sprint_toggle = -1;
        loaded_as(2, old, "toggle_sprint=0\n");
        CHECK(opts.sprint_toggle == 1 && host_sprint_toggle == 1);
    }
    CHECK(SAVED_VERSION >= 7);
    // (from before the version Esc came with, ESC_FROM (-1, no line: before 2): Insert or F1 was the default, written
    // whether chosen or not, and moves to Insert, F1 or Esc; F1 only was chosen and stays; no line: the default)
    for (int old = -1; old < ESC_FROM; old++) {
        CHECK(loaded_as(0, old) == 2);
        CHECK(loaded_as(1, old) == 1);
        CHECK(loaded_as(2, old) == 2);
        CHECK(loaded_as(-1, old) == 2);
    }
    // (a file from ESC_FROM on, up to the version save() writes now: each choice kept, Insert or F1 too, picked after the
    // change; a later bump of save()'s version for another row must not move it again)
    for (int v = ESC_FROM; v <= SAVED_VERSION; v++) {
        for (int mode = 0; mode <= 2; mode++) CHECK(loaded_as(mode, v) == mode);
        CHECK(loaded_as(-1, v) == 2);
    }
    std::puts("PASS: an older file's Insert or F1 moves to Insert, F1 or Esc; F1 only and a file saved now keep theirs");
}
'''


def need(text, pattern, what):
    if not re.search(pattern, text, re.S):
        raise SystemExit("FAIL: vk_menu.cpp: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    menu = menu_text()   # (vk_menu.cpp and its modules' rows, #1633)
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    # The public header pulls in C-only NVN assertions; use its real enums as test_pad_layout does.
    enums = [re.search(r"enum \{ " + first + r"\b.*?\};", api, re.S).group(0)
             for first in ("HOS_SW_A", "HOS_KEY_MOVE_UP", "HOS_OPT_HOLD_TOGGLE", "HOS_OPT_SPRINT_TOGGLE", "HOS_BIND_PAD",
                           "HOS_MOUSE_LEFT")]
    enums.append(re.search(r"typedef struct MkwVkPointer \{.*?\} MkwVkPointer;", api, re.S).group(0))
    # (what take_key_press gives, and whether a press counts: the control bridge's whatever has the focus)
    enums.append(re.search(r"enum \{ MKW_VK_KEY_PRESS_OWN\b.*?\};", api, re.S).group(0))
    enums.append(re.search(r"static inline int mkw_vk_key_press_counts\(.*?\n\}", api, re.S).group(0))
    tick = menu[menu.index("void menu_tick() {"):]
    key_poll = tick[tick.index("    enum { K_N ="):tick.index("    // (longshot) the gamepads")]
    esc_at = tick.index("    const bool esc_opens")
    # The shortcut fixture stops before the Controls confirmation's cleanup.
    esc_block = tick[esc_at:tick.index("    if (comparing) {", esc_at)]
    tx_at = menu.index("const char* tx_menu_shortcut(int v) {")
    tx = menu[tx_at:menu.index("\n}\n", tx_at) + 3]
    header = (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
    options = re.search(r"struct Options \{.*?\n\};", header, re.S)
    if not options:
        raise SystemExit("FAIL: vk_menu.h: the menu's Options are missing")
    # (menu_init's reading of the options file, its moves of old defaults included, and the version save() writes now)
    init = menu[menu.index("void menu_init() {"):]
    # (the renderer's own file, read before the game owned it: the lines' moves are the game's now, longshot-game
    # options_store.rs migrate, whose test an_older_files_values_move_as_the_renderer_moved_them checks Esc's, #2434 d)
    load_at = init.index('    } else if (FILE* f = owned ? nullptr : fopen(ini_path().c_str(), "r")) {')
    load = init[load_at:init.index("    first_start = !has_options;", load_at)]
    load = ("    const bool owned = false;\n    std::vector<std::string> file_lines;\n    bool has_file = false;\n    "
            + load[len("    } else "):])
    key_at = menu.index("const char* ini_key(const Row& r) {")
    ini_key = menu[key_at:menu.index("\n}\n", key_at) + 3]
    saved_version = re.search(r'appendf\(o, "options_version=(\d+)\\n"\);', menu[menu.index("void save() {"):])
    if not saved_version:
        raise SystemExit("FAIL: vk_menu.cpp: save() does not write options_version")
    # (the version from which a file's Menu shortcut was chosen: menu_init moves an older file's Insert or F1)
    esc_from = re.search(r"if \(version < (\d+) && opts\.menu_shortcut == 0\) opts\.menu_shortcut = 2;", load)
    if not esc_from:
        raise SystemExit("FAIL: vk_menu.cpp: menu_init does not move an older file's Insert or F1 to Insert, F1 or Esc")
    store = (ROOT / "game/crates/longshot-game/src/options_store.rs").read_text(encoding="utf-8")
    if 'if version < %s && matches!(values.get("menu_shortcut"), Some(Saved::Int(0))) {' % esc_from.group(1) not in store or \
            int(re.search(r"pub const OPTIONS_VERSION: i64 = (\d+);", store).group(1)) < int(esc_from.group(1)):
        raise SystemExit("FAIL: options_store.rs: the game does not move an older file's Insert or F1 as the renderer did")
    if int(esc_from.group(1)) > int(saved_version.group(1)):
        raise SystemExit("FAIL: vk_menu.cpp: save() writes a version below the Menu shortcut's move: a choice would move again")
    bind_names = re.search(r"const char\* const bind_names\[HOS_KEY_N\] = \{.*?\};", menu, re.S).group(0)
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    toggle_option = (re.search(r"if \(id == HOS_OPT_HOLD_TOGGLE\) return opts.hold_toggle;", replay).group(0) + "\n" +
                     re.search(r"if \(id == HOS_OPT_SPRINT_TOGGLE\)\s*return [^;]+;", replay).group(0))
    # (Reset to defaults, answered yes: bindings_reset_all's body, as the fixture's reset_controls)
    reset_all = block(menu, "void bindings_reset_all() {")
    reset_controls = reset_all[reset_all.index("{") + 1:reset_all.rindex("}")]
    keyboard = (KEYBOARD.replace("// OPTIONS", options.group(0)).replace("// TX_MENU_SHORTCUT", tx)
                .replace("    // KEY_POLL", key_poll).replace("    // ESC_BLOCK", esc_block)
                .replace("// INI_KEY", ini_key).replace("// BIND_NAMES", bind_names)
                .replace("// TOGGLE_HELPERS", menu[menu.index("bool has_toggle(int button) {"):menu.index("// a pad input's name")])
                .replace("// SAVE", block(menu, "void save()"))
                .replace("// APPENDF", block(menu, "void appendf(std::string& o, const char* fmt, ...) {"))
                .replace("    // RESET_CONTROLS", reset_controls)
                .replace("// TOGGLE_OPTION", toggle_option).replace("    // LOAD_OPTIONS", load)
                .replace("SAVED_VERSION", saved_version.group(1)).replace("ESC_FROM", esc_from.group(1)))
    fixture = (FIXTURE.replace("// API_ENUMS", "\n".join(enums)).replace("// KEYBOARD_FIXTURE", keyboard)
               )
    with tempfile.TemporaryDirectory(prefix="menu-keys-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        cpp.write_text(menu_model_prelude() + fixture.replace("// MODEL_MEMBER", menu_model_member()), encoding="utf-8")
        # (_CRT_SECURE_NO_WARNINGS: the MSVC CRT's fopen deprecation, as the game's own Windows build passes)
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS", "-I" + str(ROOT), str(cpp),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe), str(Path(tmp) / "longshot_options.ini")], check=True)

    need(menu, r'\{TAB_CONTROLS, "Menu shortcut", &opts\.menu_shortcut, 0, 2, 1, tx_menu_shortcut,[^}]*nullptr, false, true\}',
         "the shortcut choice must be saved in Controls and exempt from presets")
    # (Insert, F1 or Esc: Esc on a closed menu opens it, and that press does not also go back a page)
    need(tick, r"const bool esc_opens = opts\.menu_shortcut == 2 && press\[5\] && !open_now\.load\(\);\s*"
               r"if \(esc_opens\) press\[5\] = false;", "Esc does not open a closed menu with the Esc shortcut")
    need(tick, r"\} else if \(press\[0\] \|\| press\[6\] \|\| esc_opens\) \{\s*open_now = !open_now\.load\(\)",
         "the Esc shortcut's press does not open the menu")
    # (the pad: confirm and back from A's and B's bindings, every tick, not fixed positions)
    need(tick, r"menu_keys::confirm_back\(host->binding\(HOS_BIND_PAD, HOS_SW_A, 0\), host->binding\(HOS_BIND_PAD, HOS_SW_B, 0\)",
         "confirm and back are not taken from A's and B's bindings")
    need(tick, r"press\[5\] \|= pad\(pad_back\)", "the pad's back is not B's button")
    need(tick, r"press\[7\] \|= pad\(pad_confirm\)", "the pad's confirm is not A's button")
    if re.search(r"press\[[57]\] \|= pad\(HOS_PAD_(SOUTH|EAST)\)", tick):
        raise SystemExit("FAIL: vk_menu.cpp: a fixed face button still confirms or goes back")
    need(tick, r'"PADS", "PADE", "PADW", "PADN".*?press\[5\] \|= p == pad_back, press\[7\] \|= p == pad_confirm',
         "RX_VK_MENU_SCRIPT's pad presses do not go through the same mapping")
    print("PASS: A and B, Enter and Esc open, leave and close the menu")


if __name__ == "__main__":
    main()
