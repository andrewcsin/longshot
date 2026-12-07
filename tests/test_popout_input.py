"""A popped-out mod window's keys (MkwVkHost version 94, #3175): a list key held there repeats as in the game's picture.

The game window hands over a key's first press alone and the renderer makes a held list key's repeats (vk_ui.cpp
repeat_keys, kRepeatKeys: the arrows, W A S D, Page Up and Page Down). A pop-out window's keys come from its own host
window instead, so:
- each host gives a held key's repeats too, marked MKW_VK_POPOUT_REPEAT, at most one of a key between two reads:
  Windows' pop_wndproc (host/display.c, a WM_KEYDOWN with lParam's bit 30) and Linux's popout_event
  (host/posix/display_sdl.c, an SDL key event with repeat set);
- the renderer (vk_ui.cpp ui_tick, a focused pop-out's keys) takes a repeat only of a list key and not while a Keybind
  listens, as repeat_keys does, so a held Down moves a list on and a held Enter confirms once.

And on Linux, an event at the id of a pop-out window already gone (SDL2 sends a destroyed window's focus lost and leave
as it goes) is taken away from the game window's switch (popout_event), where a close would end the game.

The two hosts' key handling, Linux's popout_event and the renderer's loop are cut out of the sources and run with
stand-ins. No window, SDL or game required.

python -I -B tests/test_popout_input.py [--cc COMPILER] [--cxx COMPILER]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from compiler_command import compiler_command, parse_compiler  # noqa: E402
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

# (the contract's numbers, read from gpu/vk/vk_api.h; the repeat's mark as the hosts and the renderer agree on it)
NUMBERS = r'''enum { MKW_VK_POPOUT_KEYS = /* KEYS */, MKW_VK_POPOUT_TEXT = /* TEXT */ };
#define MKW_VK_POPOUT_REPEAT /* REPEAT */
static int fails;
#define CHECK(what, x) do { if (!(x)) { printf("FAIL: %s\n", what); fails++; } } while (0)
'''

COMMON = r'''#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
''' + NUMBERS + r'''enum { HOS_TEXT_KEY = 0x40000000 };
static void AcquireSRWLockExclusive(void *l) { (void)l; }
static void ReleaseSRWLockExclusive(void *l) { (void)l; }
static int pop_lock;
/* (the keys a host gave, as text: "28 128") */
static const char *keys_of(const uint16_t *keys, uint32_t n) {
    static char s[256];
    s[0] = 0;
    for (uint32_t i = 0; i < n; i++) snprintf(s + strlen(s), sizeof s - strlen(s), "%s%x", i ? " " : "", keys[i]);
    return s;
}
'''

WINDOWS = COMMON + r'''
typedef void *HWND;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
typedef intptr_t LRESULT;
typedef unsigned UINT;
enum { WM_KEYDOWN = 0x100, WM_SYSKEYDOWN = 0x104, VK_F10 = 0x79, VK_LEFT = 0x25, VK_RIGHT = 0x27, VK_HOME = 0x24, VK_END = 0x23,
       VK_BACK = 8, VK_DELETE = 0x2e, VK_RETURN = 0xd, VK_ESCAPE = 0x1b, VK_CONTROL = 0x11, VK_SHIFT = 0x10, VK_INSERT = 0x2d,
       VK_DOWN = 0x28 };
/* POP */
static Pop pop;
static HWND const the = (HWND)&pop;
static Pop *pop_of_window(HWND w) { return w == the ? &pop : NULL; }
static short GetKeyState(int vk) { (void)vk; return 0; }
static uint32_t clipboard_line(HWND w, uint32_t *out, uint32_t max) { (void)w, (void)out, (void)max; return 0; }
/* (pop_wndproc's key case, as the source has it) */
static LRESULT key(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    /* KEYDOWN */
    default: break;
    }
    return -1;
}
int main(void) {
    const LPARAM again = (LPARAM)1 << 30;   /* (bit 30: the key was down before: a repeat) */
    key(the, WM_KEYDOWN, VK_DOWN, 1);
    key(the, WM_KEYDOWN, VK_DOWN, again | 1);
    key(the, WM_KEYDOWN, VK_DOWN, again | 1);
    key(the, WM_KEYDOWN, VK_RETURN, 1);
    key(the, WM_KEYDOWN, VK_RETURN, again | 1);
    printf("Windows: Down pressed then repeated twice, Enter pressed then repeated: keys %s\n", keys_of(pop.keys, pop.nkeys));
    CHECK("Windows: a held Down's press, then one repeat of it between two reads (the second one more alike), then Enter's "
          "press and repeat", pop.nkeys == 4 && pop.keys[0] == VK_DOWN && pop.keys[1] == (MKW_VK_POPOUT_REPEAT | VK_DOWN)
          && pop.keys[2] == VK_RETURN && pop.keys[3] == (MKW_VK_POPOUT_REPEAT | VK_RETURN));
    pop.nkeys = 0;   /* (read: the next present's) */
    key(the, WM_KEYDOWN, VK_DOWN, again | 1);
    CHECK("Windows: still held after a read: its repeat again", pop.nkeys == 1 && pop.keys[0] == (MKW_VK_POPOUT_REPEAT | VK_DOWN));
    return fails ? 1 : 0;
}
'''

LINUX = COMMON + r'''#include "host/hos_sdl.h"
/* VK */
/* POP */
static Pop pops[POP_MAX];
void hos_sdl_text_input(void *window, int on) { (void)window, (void)on; }
char *hos_sdl_clipboard(void) { return NULL; }
void hos_sdl_free(void *p) { (void)p; }
void *window = &fails;   /* (the game window: id 3) */
static uint32_t game_id = 3;   /* (0: SDL cannot say) */
uint32_t hos_sdl_window_id(void *w) { return w == window ? game_id : 0; }
static void pop_focus_publish(void) {}
static void hos_background_focus_changed(void) {}
static uint32_t sdl_button_bit(int b) { return 1u << (b - 1); }
static void pop_text_utf8(Pop *p, const char *utf8, int first_line) { (void)p, (void)utf8, (void)first_line; }
enum { SDLK_DOWN = 0x40000051, SDLK_RETURN = 13 };
static int ui_key_vk(int keycode, int scancode) {
    (void)scancode;
    return keycode == SDLK_DOWN ? VK_DOWN : keycode == SDLK_RETURN ? VK_RETURN : 0;
}
/* POPOUT_EVENT */
static void key(int keycode, int repeat) {
    HosSdlEvent e;
    memset(&e, 0, sizeof e);
    e.type = HOS_SDL_EV_KEY_DOWN, e.key = keycode, e.repeat = repeat, e.window = 7;
    CHECK("Linux: a pop-out window's key is its own", popout_event(&e) == 1);
}
/* (whether popout_event takes an event of window id away from the game window's switch: 1 taken) */
static int routed(int type, uint32_t id) {
    HosSdlEvent e;
    memset(&e, 0, sizeof e);
    e.type = type, e.window = id;
    return popout_event(&e);
}
int main(void) {
    Pop *p = &pops[2];
    p->w = &pops, p->id = 7;
    key(SDLK_DOWN, 0);
    key(SDLK_DOWN, 1);
    key(SDLK_DOWN, 1);
    key(SDLK_RETURN, 0);
    key(SDLK_RETURN, 1);
    printf("Linux: Down pressed then repeated twice, Enter pressed then repeated: keys %s\n", keys_of(p->keys, p->nkeys));
    CHECK("Linux: a held Down's press, then one repeat of it between two reads (the second one more alike), then Enter's "
          "press and repeat", p->nkeys == 4 && p->keys[0] == VK_DOWN && p->keys[1] == (MKW_VK_POPOUT_REPEAT | VK_DOWN)
          && p->keys[2] == VK_RETURN && p->keys[3] == (MKW_VK_POPOUT_REPEAT | VK_RETURN));
    p->nkeys = 0;
    key(SDLK_DOWN, 1);
    CHECK("Linux: still held after a read: its repeat again", p->nkeys == 1 && p->keys[0] == (MKW_VK_POPOUT_REPEAT | VK_DOWN));
    /* (a pop-out window destroyed while it had the keyboard and the mouse: SDL2 sends its focus lost and leave at its id
       as it goes, read after popouts_turn emptied its slot; a close at a gone id ends no game either) */
    static const int gone[] = {HOS_SDL_EV_FOCUS_LOST, HOS_SDL_EV_MOUSE_LEAVE, HOS_SDL_EV_CLOSE};
    for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++) {
        CHECK("Linux: an event of a pop-out window already gone is no event of the game window's", routed(gone[i], 9) == 1);
        CHECK("Linux: the game window's own event is its own", routed(gone[i], 3) == 0);
    }
    CHECK("Linux: an event of no window (quit) is the game's", routed(HOS_SDL_EV_QUIT, 0) == 0);
    game_id = 0;
    CHECK("Linux: when SDL cannot give the game window's id, every event not a pop-out's stays the game's",
          routed(HOS_SDL_EV_FOCUS_LOST, 9) == 0);
    return fails ? 1 : 0;
}
'''

RENDERER = r'''#include "gpu/vk/ui_draw.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>
''' + NUMBERS + r'''enum { VK_UP = 0x26, VK_DOWN = 0x28, VK_LEFT = 0x25, VK_RIGHT = 0x27, VK_PRIOR = 0x21, VK_NEXT = 0x22, VK_RETURN = 0xd,
       VK_ESCAPE = 0x1b, VK_DELETE = 0x2e };
/* REPEAT_KEYS */
uint32_t reserved_keys[8] = {};
static bool pad_last = false;
struct MkwVkPopout { uint32_t nkeys; uint16_t keys[MKW_VK_POPOUT_KEYS]; };
/* NAV_OF */
/* RESERVED */
/* UI_HEARS */
/* PUT_KEY */
/* (ui_tick's keys of a focused pop-out, as the source has them) */
static void pop_keys(MkwUiInput& in, std::vector<uint16_t>& keys, const MkwVkPopout* pop_focus, uint32_t last) {
    /* LOOP */
}
static std::string named(const std::vector<uint16_t>& keys) {
    std::string s;
    for (uint16_t k : keys) s += (s.empty() ? "" : " ") + std::to_string(k);
    return s;
}
int main() {
    (void)std::size(kRepeatKeys), (void)pad_last;
    MkwVkPopout pop{};
    const uint16_t got[] = {VK_DOWN, MKW_VK_POPOUT_REPEAT | VK_DOWN, VK_RETURN, MKW_VK_POPOUT_REPEAT | VK_RETURN,
                            MKW_VK_POPOUT_REPEAT | VK_ESCAPE, MKW_VK_POPOUT_REPEAT | 'S'};
    pop.nkeys = (uint32_t)std::size(got);
    std::copy(std::begin(got), std::end(got), pop.keys);
    MkwUiInput in{};
    std::vector<uint16_t> keys;
    pop_keys(in, keys, &pop, 0);
    printf("renderer: Down, its repeat, Enter, its repeat, Esc's repeat, S's repeat: keys %s\n", named(keys).c_str());
    CHECK("renderer: a held Down's repeat is a press of Down, as the game window's (repeat_keys); Enter's and Esc's repeats "
          "are none (Enter confirms once); S, a list key, repeats",
          keys == std::vector<uint16_t>({VK_DOWN, VK_DOWN, VK_RETURN, 'S'}) && (in.nav & MKW_UI_NAV_DOWN)
          && (in.nav & MKW_UI_NAV_CONFIRM) && !(in.nav & MKW_UI_NAV_BACK));
    MkwUiInput listening{};
    keys.clear();
    pop_keys(listening, keys, &pop, MKW_UI_OUT_LISTENS);
    CHECK("renderer: while a Keybind listens, a repeat is no key chosen (its presses are)",
          keys == std::vector<uint16_t>({VK_DOWN, VK_RETURN}));
    return fails ? 1 : 0;
}
'''


def number(api, name, fallback=None):
    m = re.search(r"\b%s\s*=\s*(0x[0-9A-Fa-f]+|\d+)" % name, api)
    if m:
        return m.group(1)
    if fallback is None:
        raise SystemExit("gpu/vk/vk_api.h: no %s" % name)
    return fallback


def pop_struct(source):
    return block(source, "typedef struct Pop {") + " Pop;"


def run(command, source, code, name, tmp):
    src, exe = Path(tmp) / (name + source), Path(tmp) / (name + ".exe")
    src.write_text(code, encoding="utf-8")
    r = subprocess.run(command + ["-I", str(ROOT), "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)],
                       capture_output=True, text=True)
    if r.returncode:
        return "FAIL: %s did not compile:\n%s%s" % (name, r.stdout, r.stderr)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    sys.stdout.write(r.stdout)
    return r.stderr + ("FAIL: %s (exit %d)\n" % (name, r.returncode) if r.returncode else "")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    p.add_argument("--cxx")
    a = p.parse_args()
    cc = parse_compiler(a.cc) if a.cc else compiler_command("CC", "gcc", "clang")
    cxx = parse_compiler(a.cxx) if a.cxx else compiler_command("CXX", "g++", "clang++")
    if not cc or not cc[0] or not cxx or not cxx[0]:
        raise SystemExit("missing C or C++ compiler (set CC and CXX or install gcc and g++, or clang and clang++)")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    # (main has no mark: its hosts give no repeat; 0x100, past every key code, is the one this change adds)
    common = {"/* KEYS */": number(api, "MKW_VK_POPOUT_KEYS"), "/* TEXT */": number(api, "MKW_VK_POPOUT_TEXT"),
              "/* REPEAT */": number(api, "MKW_VK_POPOUT_REPEAT", "0x100")}

    def fill(code, parts):
        for k, v in {**common, **parts}.items():
            assert code.count(k) == 1, k
            code = code.replace(k, v)
        return code

    win = (ROOT / "host/display.c").read_text(encoding="utf-8")
    proc = block(win, "static LRESULT CALLBACK pop_wndproc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {")
    windows = fill(WINDOWS, {"/* POP */": pop_struct(win), "/* KEYDOWN */": between(proc, "case WM_KEYDOWN:", "case WM_SYSCHAR:")})

    sdl = (ROOT / "host/posix/display_sdl.c").read_text(encoding="utf-8")
    vk = "\n".join(m.group(0) for m in re.finditer(r"^#define VK_\w+ 0x[0-9A-Fa-f]+", (ROOT / "host/posix/windows.h").read_text(encoding="utf-8"), re.M))
    linux = fill(LINUX, {"/* VK */": vk + "\nenum { POP_MAX = %s };" % number(sdl, "POP_MAX"), "/* POP */": pop_struct(sdl),
                         "/* POPOUT_EVENT */": block(sdl, "static int popout_event(const HosSdlEvent *e) {")})

    ui = (ROOT / "gpu/vk/vk_ui.cpp").read_text(encoding="utf-8")
    tick = block(ui, "void ui_tick() {")
    loop = between(tick, "const bool listens = (last & MKW_UI_OUT_LISTENS) != 0;", "if (pop_focus->nkeys || pop_focus->ntext)")
    loop = loop.rstrip()
    assert loop.endswith("}"), "vk_ui.cpp: the pop-out's keys end its else branch"
    repeat_keys = re.search(r"^constexpr int kRepeatKeys\[\] = \{[^}]*\};", ui, re.M)
    if not repeat_keys:
        raise SystemExit("gpu/vk/vk_ui.cpp: no kRepeatKeys")
    renderer = fill(RENDERER, {"/* REPEAT_KEYS */": repeat_keys.group(0),
                               "/* NAV_OF */": block(ui, "static uint32_t nav_of(int vk) {"),
                               "/* RESERVED */": between(ui, "static bool reserved(int vk)", "\n"),
                               "/* UI_HEARS */": block(ui, "static bool ui_hears(int vk, bool listens) {"),
                               "/* PUT_KEY */": block(ui, "static void put_key(MkwUiInput& in, std::vector<uint16_t>& keys, int vk) {"),
                               "/* LOOP */": loop[:-1]})

    failures = []
    with tempfile.TemporaryDirectory(prefix="popout-keys-") as tmp:
        failures.append(run(cc + ["-std=c11"], ".c", windows, "windows", tmp))
        failures.append(run(cc + ["-std=c11"], ".c", linux, "linux", tmp))
        failures.append(run(cxx + ["-std=c++20"], ".cpp", renderer, "renderer", tmp))
    failures = "".join(failures)
    if failures:
        raise SystemExit(failures + "FAIL: a popped-out window's input, above")
    print("PASS: a list key held in a popped-out window repeats as in the game's picture (Windows' and Linux's hosts, the "
          "renderer); on Linux, a gone pop-out's events are not the game window's")


if __name__ == "__main__":
    main()
