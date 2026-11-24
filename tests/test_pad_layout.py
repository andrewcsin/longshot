"""The Controls page's Layout preset gives the four face buttons the preset's inputs, also after one was cleared.

gpu/vk/vk_menu.cpp apply_pad_layout binds A, B, X and Y's Input 1 one at a time through host/nn_hid.c hos_bind. The host
leaves an empty Input 1 as it is when the input asked for is the only one of another button, so with A cleared, Xbox / PC
asked for South while B still had it: B then moved to East and A stayed unbound, and the row said Xbox / PC. The preset
is now asked again while a face button is not the preset's, and the row takes its value from detect_pad_layout, so a
preset that cannot be had (South the only input of a button outside the four) shows Custom. The Switch 2 Pro preset gives
every button the pad's own input.
A row's Reset (reset_control) puts that row alone back: Input 1 the preset's, no Input 2, its default keys, no hold-to-toggle
(its default taken from its own Input 2 too; when it is another button's only input, the row keeps its Input 2);
an input it takes back from another button gives that one the row's input before, so none is on two buttons.
The menu's apply_pad_layout, detect_pad_layout and reset_control are compiled with host/nn_hid.c's real binding table as the host.
python -I -B tests/test_pad_layout.py   (needs a C and a C++ compiler)
"""
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def block(text, start):
    opening = text.index("{", start)
    depth = 0
    for at in range(opening, len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated block at %d" % start)


def definition(text, name):
    match = re.search(re.escape(name) + r"\([^;{]*\)\s*\{", text)
    if not match:
        raise SystemExit("missing definition: " + name)
    return block(text, match.start())


# host/nn_hid.c's binding table and hos_bind, alone (as tests/test_bound_keys.py compiles them); no options file
HID = r"""
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "vk_api.h"
#include "../../host/hold_toggle.h"
typedef long LONG;
typedef unsigned long DWORD;
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static void AcquireSRWLockExclusive(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { (void)p; }
static void AcquireSRWLockShared(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockShared(SRWLOCK *p) { (void)p; }
#define VK_LBUTTON 0x01
#define VK_RBUTTON 0x02
#define VK_MBUTTON 0x04
#define VK_XBUTTON1 0x05
#define VK_XBUTTON2 0x06
#define VK_TAB 0x09
#define VK_RETURN 0x0D
#define VK_SHIFT 0x10
#define VK_CONTROL 0x11
#define VK_MENU 0x12
#define VK_CAPITAL 0x14
#define VK_SPACE 0x20
#define VK_LEFT 0x25
#define VK_UP 0x26
#define VK_RIGHT 0x27
#define VK_DOWN 0x28
#define MAX_PATH 260
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { LONG o = *p; if (o == c) *p = v; return o; }
static void Sleep(int ms) { (void)ms; }
static void hos_log(const char *f, ...) { (void)f; }
static const char *hos_options_file(void) { return ""; }   /* (no options file: the defaults; host/options_path.c) */
/* TABLE */
"""

FIXTURE = r"""
#include <cstdint>
#include <cstdio>
/* BINDING ENUMS */
extern "C" int hos_binding(int set, int button, int slot);
extern "C" void hos_bind(int set, int button, int slot, int code);
extern "C" int hos_binding_default(int set, int button, int slot);
struct Host {
    uint32_t version;
    int (*binding)(int, int, int);
    void (*bind)(int, int, int, int);
    int (*binding_default)(int, int, int);
} host_value{37, hos_binding, hos_bind, hos_binding_default}, *host = &host_value;
bool can_bind() { return true; }
struct { int pad_layout = 0; int prompts = 0; int hold_toggle = 0; } opts;
static int saved;
static void save() { saved++; }
/* OWN */
/* APPLY */
/* DETECT */
/* CONTROLS */   // (the rows, keys_only, can_reset_control, reset_control)

static int fails;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)
static const int face[4] = {HOS_SW_A, HOS_SW_B, HOS_SW_X, HOS_SW_Y};
static const int want[3][4] = {{HOS_PAD_EAST, HOS_PAD_SOUTH, HOS_PAD_NORTH, HOS_PAD_WEST},
                               {HOS_PAD_SOUTH, HOS_PAD_EAST, HOS_PAD_WEST, HOS_PAD_NORTH},
                               {HOS_PAD_SOUTH, HOS_PAD_EAST, HOS_PAD_NORTH, HOS_PAD_WEST}};
static void defaults() { hos_bind(HOS_BIND_PAD, -1, 0, 0); }

int main() {
    // From each preset, each face button's Input 1 cleared, then each preset chosen: the four are the preset's
    for (int from = 0; from < 3; from++)
        for (int cleared = 0; cleared < 4; cleared++)
            for (int layout = 0; layout < 3; layout++) {
                defaults();
                apply_pad_layout(from);
                hos_bind(HOS_BIND_PAD, face[cleared], 0, -1);
                CHECK(hos_binding(HOS_BIND_PAD, face[cleared], 0) == -1);
                apply_pad_layout(layout);
                for (int i = 0; i < 4; i++)
                    if (hos_binding(HOS_BIND_PAD, face[i], 0) != want[layout][i])
                        std::printf("from %d, %d cleared, preset %d: face button %d has %d\n", from, cleared, layout, i,
                                    hos_binding(HOS_BIND_PAD, face[i], 0)), fails++;
                CHECK(detect_pad_layout() == layout);
            }
    // South the only input of ZL and A cleared: Xbox / PC cannot give A South; the row says Custom
    defaults();
    hos_bind(HOS_BIND_PAD, HOS_SW_ZL, 0, HOS_PAD_SOUTH);
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 0, -1);
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_ZL, 0) == HOS_PAD_SOUTH && hos_binding(HOS_BIND_PAD, HOS_SW_ZL, 1) == -1);
    apply_pad_layout(1);
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_ZL, 0) == HOS_PAD_SOUTH);   // (not taken from ZL)
    CHECK(detect_pad_layout() == 4);
    // Switch 2 Pro (3): from each preset, each button's Input 1 cleared: every button is the pad's own and the prompts the
    // Switch's; the row says Switch 2 Pro, and Nintendo when Nintendo is chosen over the same inputs
    for (int from = 0; from < 3; from++)
        for (int cleared = 0; cleared < HOS_SW_N; cleared++) {
            defaults();
            opts.prompts = 0;
            opts.pad_layout = from, apply_pad_layout(from);
            hos_bind(HOS_BIND_PAD, cleared, 0, -1);
            opts.pad_layout = 3, apply_pad_layout(3);
            for (int i = 0; i < HOS_SW_N; i++) CHECK(hos_binding(HOS_BIND_PAD, i, 0) == kPadOwn[i]);
            CHECK(opts.prompts == 1 && detect_pad_layout() == 3);
            opts.pad_layout = 0, apply_pad_layout(0);
            CHECK(detect_pad_layout() == 0);
            opts.pad_layout = 1, apply_pad_layout(1);
            CHECK(detect_pad_layout() == 1);
        }
    // (a preset over the defaults leaves the second inputs as they were)
    defaults();
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_RPADDLE1);
    apply_pad_layout(1);
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == HOS_PAD_RPADDLE1 && detect_pad_layout() == 1);
    // A row's Reset, under each preset: A's Input 1 taken from L (L got A's), an Input 2, a key moved to it, hold-to-toggle
    // on; reset: the preset's Input 1 back (L's back to L), no Input 2, its default keys, no toggle, the preset kept
    auto row = [](int button) { for (int i = 0; i < kControls; i++) if (controls[i].button == button) return i; return -1; };
    for (int layout = 0; layout < 4; layout++) {
        defaults();
        opts.prompts = layout == 3, opts.pad_layout = layout, apply_pad_layout(layout);
        opts.pad_layout = detect_pad_layout();
        const int a1 = hos_binding(HOS_BIND_PAD, HOS_SW_A, 0), l1 = hos_binding(HOS_BIND_PAD, HOS_SW_L, 0);
        hos_bind(HOS_BIND_PAD, HOS_SW_A, 0, l1);
        hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_RPADDLE1);
        hos_bind(HOS_BIND_KEY, HOS_SW_A, 0, 'Q');
        opts.hold_toggle = 1 << HOS_SW_A | 1 << HOS_SW_B;
        CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_L, 0) == a1);
        const int before = saved;
        reset_control(row(HOS_SW_A));
        CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 0) == a1 && hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == -1);
        CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_L, 0) == l1);
        CHECK(hos_binding(HOS_BIND_KEY, HOS_SW_A, 0) == 'E' && hos_binding(HOS_BIND_KEY, HOS_SW_A, 1) == 0);
        CHECK(opts.hold_toggle == 1 << HOS_SW_B && opts.pad_layout == layout && saved == before + 1);
        for (int p = 0; p < HOS_PAD_N; p++) {   // (no gamepad input on two buttons)
            int on = 0;
            for (int i = 0; i < HOS_SW_N; i++) on += (hos_binding(HOS_BIND_PAD, i, 0) == p) + (hos_binding(HOS_BIND_PAD, i, 1) == p);
            CHECK(on <= 1);
        }
    }
    // a face button reset under Custom: the defaults' own (Nintendo's) input
    defaults();
    apply_pad_layout(1);
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 0, HOS_PAD_LTRIGGER);
    opts.pad_layout = detect_pad_layout();
    CHECK(opts.pad_layout == 4);
    reset_control(row(HOS_SW_A));
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 0) == HOS_PAD_EAST);
    // A with no Input 1 and its default as Input 2: that one back as Input 1
    defaults();
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_RPADDLE1);
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 0, HOS_PAD_WEST);
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_EAST);
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 0, -1);
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 0) == -1 && hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == HOS_PAD_EAST);
    reset_control(row(HOS_SW_A));
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 0) == HOS_PAD_EAST && hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == -1);
    // A with no Input 1, its default now another button's only input: not taken (hos_bind), so A keeps its Input 2
    defaults();
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_RPADDLE1);
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 0, -1);
    hos_bind(HOS_BIND_PAD, HOS_SW_L, 0, HOS_PAD_EAST);
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_L, 0) == HOS_PAD_EAST && hos_binding(HOS_BIND_PAD, HOS_SW_L, 1) == -1);
    reset_control(row(HOS_SW_A));
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == HOS_PAD_RPADDLE1 && hos_binding(HOS_BIND_PAD, HOS_SW_L, 0) == HOS_PAD_EAST);
    // keys only (Walk): its key back; an ocarina note row: unset again (no gamepad input, no key)
    defaults();
    hos_bind(HOS_BIND_KEY, HOS_KEY_WALK, 0, 'P');
    reset_control(row(HOS_KEY_WALK));
    CHECK(hos_binding(HOS_BIND_KEY, HOS_KEY_WALK, 0) == hos_binding_default(HOS_BIND_KEY, HOS_KEY_WALK, 0) &&
          hos_binding(HOS_BIND_KEY, HOS_KEY_WALK, 0) != 'P');
    hos_bind(HOS_BIND_PAD, HOS_KEY_OC_NOTE_L, 0, HOS_PAD_NORTH);
    hos_bind(HOS_BIND_KEY, HOS_KEY_OC_NOTE_L, 0, 'K');
    reset_control(row(HOS_KEY_OC_NOTE_L));
    CHECK(hos_binding(HOS_BIND_PAD, HOS_KEY_OC_NOTE_L, 0) == -1 && hos_binding(HOS_BIND_KEY, HOS_KEY_OC_NOTE_L, 0) == 0);
    // A's default key is in another row: refuse the whole reset and leave both rows unchanged.
    defaults();
    hos_bind(HOS_BIND_KEY, HOS_SW_B, 0, hos_binding_default(HOS_BIND_KEY, HOS_SW_A, 0));
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_RPADDLE1);
    const int before_conflict = saved;
    reset_control(row(HOS_SW_A));
    CHECK(reset_key_conflict == row(HOS_SW_A) && saved == before_conflict);
    CHECK(hos_binding(HOS_BIND_KEY, HOS_SW_B, 0) == hos_binding_default(HOS_BIND_KEY, HOS_SW_A, 0));
    CHECK(hos_binding(HOS_BIND_KEY, HOS_SW_A, 0) == 0 && hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == HOS_PAD_RPADDLE1);
    hos_bind(HOS_BIND_KEY, HOS_SW_B, 0, 0);
    reset_control(row(HOS_SW_A));
    CHECK(reset_key_conflict == -1 && hos_binding(HOS_BIND_KEY, HOS_SW_A, 0) == hos_binding_default(HOS_BIND_KEY, HOS_SW_A, 0));
    // an older host (no binding_default): nothing changes
    defaults();
    hos_bind(HOS_BIND_PAD, HOS_SW_A, 1, HOS_PAD_RPADDLE1);
    host_value.version = 34;
    reset_control(row(HOS_SW_A));
    CHECK(hos_binding(HOS_BIND_PAD, HOS_SW_A, 1) == HOS_PAD_RPADDLE1);
    host_value.version = 35;
    if (!fails) std::puts("PASS");
    return fails != 0;
}
"""


def sources(root):
    # (the Layout preset's engine: the Controls page module's, gpu/vk/menu/bindings.cpp, #1633)
    menu = (root / "gpu" / "vk" / "menu" / "bindings.cpp").read_text(encoding="utf-8")
    api = (root / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    hid = (root / "host" / "nn_hid.c").read_text(encoding="utf-8")
    # (the Controls grid and its row Reset: vk_menu.cpp's)
    grid = (root / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
    # (the controls' enums from gpu/vk/vk_api.h: the header itself is C, with C's _Static_assert)
    enums = [re.search(r"enum \{ " + first + r"\b.*?\};", api, re.S) for first in ("HOS_SW_A", "HOS_PAD_SOUTH", "HOS_BIND_PAD", "HOS_KEY_MOVE_UP")]
    if not all(enums):
        raise SystemExit("gpu/vk/vk_api.h: the controls' enums are missing")
    cxx = (FIXTURE.replace("/* BINDING ENUMS */", "\n".join(e.group(0) for e in enums))
           .replace("/* OWN */", re.search(r"constexpr int kPadOwn\[HOS_SW_N\] = \{.*?\};", menu, re.S).group(0) + "\n" +
                    re.search(r"constexpr int kFaceButtons\[4\] = .*?\n\};", menu, re.S).group(0))
           .replace("/* APPLY */", definition(menu, "void apply_pad_layout"))
           .replace("/* DETECT */", definition(menu, "int detect_pad_layout"))
           .replace("/* CONTROLS */", grid[grid.index("struct Control {"):grid.index("// a pad input's name on the controller")]))
    table_from = hid.rindex("\n", 0, hid.index("static const char *const bind_names[HOS_KEY_N]")) + 1
    table = hid[table_from:hid.index("\nvoid hos_bind(")] + "\n" + definition(hid, "void hos_bind")
    return HID.replace("/* TABLE */", table), cxx, menu


class PadLayoutTests(unittest.TestCase):
    def test_the_row_takes_what_the_preset_gave(self):
        # (the row's own on_change, gpu/vk/menu/bindings.cpp: the preset bound, then the row read back from the bindings)
        module = (ROOT / "gpu" / "vk" / "menu" / "bindings.cpp").read_text(encoding="utf-8")
        chosen = block(module, module.index("void pad_layout_chosen(int v)"))
        self.assertLess(chosen.index("apply_pad_layout(v);"), chosen.index("opts.pad_layout = detect_pad_layout();"))
        self.assertIn(".on_change = MENU_HOOK(pad_layout_chosen)", module,
                      "the Layout preset row no longer takes its value from detect_pad_layout after the preset")

    def test_presets(self):
        cc = shutil.which("gcc") or shutil.which("clang")
        cxx = shutil.which("g++") or shutil.which("clang++")
        if not cc or not cxx:
            self.skipTest("no C or C++ compiler")
        hid, fixture, _ = sources(ROOT)
        with tempfile.TemporaryDirectory(prefix="longshot-pad-layout-") as tmp:
            tmp = Path(tmp)
            (tmp / "hid.c").write_text(hid, encoding="utf-8")
            (tmp / "menu.cpp").write_text(fixture, encoding="utf-8")
            binary = tmp / ("t.exe" if sys.platform == "win32" else "t")
            build = subprocess.run([cc, "-std=gnu11", "-Wall", "-Wno-unused-function", "-Wno-unused-variable", "-I", str(ROOT / "gpu" / "vk"),
                                    "-I", str(ROOT / "gpu"),
                                    "-c", str(tmp / "hid.c"), "-o", str(tmp / "hid.o")], text=True, capture_output=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            build = subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", str(tmp / "menu.cpp"), str(tmp / "hid.o"), "-o", str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(binary)], text=True, capture_output=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    raise SystemExit(unittest.main(verbosity=1))
