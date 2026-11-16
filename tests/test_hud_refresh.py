"""The HUD's refresh of a dungeon's map, compass and boss key, on the game's side: what a menu screen's update does with the
HUD screen (host/oot_hud_refresh.c, called by hos_oot_menu_tick on every platform) and that Linux runs the same path.

The minimap and the Map page draw from the HUD screen's own copy of the three flags (`+0x1538`: map, compass, boss key),
read in only at the screen's init and by the game's refresh of it (f_83404200: x0 the HUD screen). A map, compass or boss
key that co-op sets during play (host/oot_coop.c progress_write, tests/oot_coop_test.c) reached neither, so the receiver's
minimap stayed blank until the Map page or a room load. hos_oot_menu_tick (f_802f1380's hook: every menu screen's
update, on the game's thread that runs it) now asks co-op whether the refresh is owed (hos_oot_coop_hud_due) when the
screen is the HUD's, and runs the game's refresh on that screen when it is.

The fixture compiles host/oot_menu.c as the Linux build does (without _WIN32, whose branch is the game's menus' mouse) and
host/oot_hud_refresh.c against a fake guest, a fake refresh in place of the game's and a fake co-op, and checks that:

- an update of the HUD screen (vtable 0x84c08300) with the refresh owed calls the game's refresh once with the screen, the
  guest's registers as they were afterwards, and logs the screen's copy before and after; the next updates call nothing;
- nothing is asked of co-op, and nothing called, for another screen (the pause menu's, a screen with no vtable), a null
  screen, an address in the null page or outside the guest;
- a game without the routine (a build other than the supported one) is left alone: no call, nothing taken from co-op,
  no crash;
- the source is not Windows-only: host/oot_hud_refresh.c has no _WIN32 branch and no Win32 call, both platforms' ticks
  call it, and the Windows one before it takes the mouse's lock.

python -I -B tests/test_hud_refresh.py   (the fixture is the Linux build's: on Windows it is skipped; the Windows tick is tests/test_oot_menu_mouse.py's)
"""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

HOS_H = r"""
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef struct Ctx { uint64_t x[32]; uint64_t vreg[32][2]; } Ctx;
typedef void (*A64Fn)(Ctx *);
A64Fn a64_lookup(uint64_t addr);
extern uint8_t *fake_heap;
#define FAKE_BASE 0x100000ULL
#define FAKE_SIZE (4ULL << 20)
#define HOS_SPACE_END (FAKE_BASE + FAKE_SIZE)
#define HOS_GUEST_SPACE HOS_SPACE_END
/* (no check: an address below the region is a host address far from the heap; the loads below end the fixture on one, as a read of the null page
   would end the game on Windows) */
#define GP(a) ((void *)(fake_heap + ((uint64_t)(a) - FAKE_BASE)))
/* (as hos.h: any range inside the guest's window, the null page too) */
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    return a < HOS_SPACE_END && n <= HOS_SPACE_END - a ? GP(a) : (void *)0;
}
void fake_outside(uint64_t a);
static inline uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; if (a < FAKE_BASE) fake_outside(a); return *(const uint8_t *)GP(a); }
static inline uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v; (void)c; if (a < FAKE_BASE) fake_outside(a); memcpy(&v, GP(a), 8); return v; }
void hos_log(const char *fmt, ...);
int64_t hos_now_ns(void);
"""

FIXTURE = r"""
#include "hos.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t *fake_heap;
void fake_outside(uint64_t a) {
    fprintf(stderr, "FAIL: a guest read at %#llx, below the fixture's memory (the null page)\n", (unsigned long long)a);
    exit(3);
}
static char logbuf[4096];
void hos_log(const char *fmt, ...) {
    va_list a;
    size_t n = strlen(logbuf);
    va_start(a, fmt);
    vsnprintf(logbuf + n, sizeof logbuf - n - 2, fmt, a);
    va_end(a);
    strcat(logbuf, "\n");
}
int64_t hos_now_ns(void) { return 1000000000LL; }
void hos_input_clear_toggles(void) {}
void hos_oot_menu_tick(Ctx *c, uint64_t screen);

static int fails;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); fails++; } } while (0)
static int count(const char *text, const char *what) {
    int n = 0;
    for (const char *at = text; (at = strstr(at, what)) != NULL; at++) n++;
    return n;
}

/* co-op: the refresh is owed once while `due` is set (the real one takes it), each ask counted */
static int due, due_calls;
int hos_oot_coop_hud_due(Ctx *c) {
    const int d = due;
    (void)c;
    due_calls++, due = 0;
    return d;
}

/* the game's refresh (f_83404200: x0 the HUD screen): copies what the flags say now into the screen's own copy (+0x1538),
   and clobbers every register it likes, as a callee does */
static int refresh_calls, have_refresh = 1;
static uint64_t refresh_screen;
static uint8_t flags_now[3];
static void game_refresh(Ctx *c) {
    refresh_calls++, refresh_screen = c->x[0];
    for (int i = 0; i < 3; i++) *(uint8_t *)GP(c->x[0] + 0x1538 + i) = flags_now[i];
    for (int i = 0; i < 31; i++) c->x[i] ^= 0xdead0000ULL + (uint64_t)i;
    c->x[31] -= 0x100;
    c->vreg[3][0] = 7, c->vreg[3][1] = 9;
}
A64Fn a64_lookup(uint64_t addr) { return have_refresh && addr == 0x83404200ULL ? game_refresh : NULL; }

static uint64_t heap_top = FAKE_BASE + 0x1000;
static uint64_t screen_new(uint64_t vtable) {
    const uint64_t s = heap_top;
    heap_top += 0x2400;
    memcpy(GP(s), &vtable, 8);
    return s;
}
static uint8_t copy_at(uint64_t screen, int i) { return *(const uint8_t *)GP(screen + 0x1538 + i); }

int main(void) {
    fake_heap = calloc(1, FAKE_SIZE);
    Ctx c, before;
    for (int i = 0; i < 32; i++) c.x[i] = 0x1000ULL + (uint64_t)i, c.vreg[i][0] = 100u + (unsigned)i, c.vreg[i][1] = 200u + (unsigned)i;
    before = c;
    const uint64_t hud = screen_new(0x84c08300ULL), pause = screen_new(0x84c0bc18ULL), blank = screen_new(0);

    /* the refresh is owed and the HUD screen updates: the game's refresh runs on it, once */
    flags_now[0] = 1, flags_now[1] = 0, flags_now[2] = 1;
    due = 1;
    hos_oot_menu_tick(&c, hud);
    CHECK(refresh_calls == 1 && refresh_screen == hud);
    CHECK(copy_at(hud, 0) == 1 && copy_at(hud, 1) == 0 && copy_at(hud, 2) == 1);
    CHECK(memcmp(&c, &before, sizeof c) == 0);   /* the guest's registers as they were */
    CHECK(strstr(logbuf, "the game's HUD refresh ran at the HUD screen's update: the screen's copy of the map, compass and boss key 0 0 0 -> 1 0 1"));
    CHECK(due_calls == 1);
    for (int i = 0; i < 3; i++) hos_oot_menu_tick(&c, hud);   /* nothing owed: asked each update, nothing called */
    CHECK(refresh_calls == 1 && due_calls == 4);
    CHECK(count(logbuf, "the game's HUD refresh ran") == 1);

    /* another screen's update never asks and never calls, whatever is owed */
    due = 1;
    const int asked = due_calls;
    hos_oot_menu_tick(&c, pause);
    hos_oot_menu_tick(&c, blank);
    hos_oot_menu_tick(&c, 0);
    hos_oot_menu_tick(&c, 0x50);                    /* the null page */
    hos_oot_menu_tick(&c, FAKE_BASE + FAKE_SIZE);   /* outside the guest */
    hos_oot_menu_tick(&c, FAKE_BASE + FAKE_SIZE - 4);   /* a vtable that is not wholly inside */
    CHECK(refresh_calls == 1 && due_calls == asked && due == 1);
    CHECK(memcmp(&c, &before, sizeof c) == 0);

    /* a game without the routine: nothing called, nothing taken from co-op's debt, no crash */
    have_refresh = 0;
    hos_oot_menu_tick(&c, hud);
    CHECK(refresh_calls == 1 && due_calls == asked && due == 1);
    have_refresh = 1;

    /* the debt is still there for the screen: run once more, and again nothing */
    flags_now[1] = 1;
    hos_oot_menu_tick(&c, hud);
    CHECK(refresh_calls == 2 && copy_at(hud, 1) == 1 && due == 0);
    hos_oot_menu_tick(&c, hud);
    CHECK(refresh_calls == 2);
    CHECK(memcmp(&c, &before, sizeof c) == 0);
    if (!fails) printf("PASS\n");
    return fails != 0;
}
"""


def between(text, start, end):
    first = text.index(start)
    return text[first:text.index(end, first)]


class HudRefreshTests(unittest.TestCase):
    def test_the_linux_build_runs_the_refresh(self):
        if sys.platform == "win32":
            self.skipTest("the Linux build's tick (host/oot_menu.c's #else): on Windows the tick is the mouse's, tests/test_oot_menu_mouse.py")
        compiler = shutil.which("gcc") or shutil.which("clang")
        if not compiler:
            self.skipTest("no C compiler")
        with tempfile.TemporaryDirectory(prefix="longshot-hud-refresh-") as tmp:
            tmp = Path(tmp)
            (tmp / "host").mkdir()
            (tmp / "gpu" / "vk" / "compat").mkdir(parents=True)
            (tmp / "host" / "hos.h").write_text(HOS_H, encoding="utf-8")
            shutil.copy(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h", tmp / "gpu" / "vk" / "compat" / "longshot_env.h")
            sources = [tmp / "host" / "t.c", tmp / "host" / "oot_menu.c"]
            shutil.copy(ROOT / "host" / "oot_menu.c", sources[1])
            (tmp / "host" / "t.c").write_text(FIXTURE, encoding="utf-8")
            refresh = ROOT / "host" / "oot_hud_refresh.c"
            if refresh.exists():   # (before the change there is none: the fixture then fails on the behaviour, not on a missing file)
                shutil.copy(refresh, tmp / "host" / "oot_hud_refresh.c")
                sources.append(tmp / "host" / "oot_hud_refresh.c")
            binary = tmp / "t.exe"
            build = subprocess.run([compiler, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-g",
                                    *[str(s) for s in sources], "-o", str(binary)], text=True, capture_output=True)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(binary)], text=True, capture_output=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_both_platforms_call_it(self):
        menu = (ROOT / "host" / "oot_menu.c").read_text(encoding="utf-8")
        windows, linux = menu[:menu.rindex("#else")], menu[menu.rindex("#else"):]
        self.assertIn("#if defined(_WIN32)", windows)
        for name, part in (("Windows", windows), ("Linux", linux)):
            start = part.index("void hos_oot_menu_tick(Ctx *c, uint64_t screen)")
            tick = part[start:part.index("\n}\n", start) if name == "Windows" else part.index("}", start)]
            self.assertIn("hos_oot_hud_tick(c, screen);", tick, "the %s tick runs the HUD's refresh" % name)
        # (before the mouse's lock: a call into the game's code is made holding nothing of the mouse's)
        win_tick = windows[windows.index("void hos_oot_menu_tick(Ctx *c, uint64_t screen)"):]
        self.assertLess(win_tick.index("hos_oot_hud_tick(c, screen);"), win_tick.index("AcquireSRWLockExclusive(&seen_lock);"))

    def test_the_refresh_is_not_windows_only(self):
        source = (ROOT / "host" / "oot_hud_refresh.c").read_text(encoding="utf-8")
        for word in ("_WIN32", "windows.h", "SRWLOCK", "Interlocked", "HANDLE", "GetTickCount"):
            self.assertNotIn(word, source)
        # (daurosk's offset 0x33e4200 into the main module is f_83404200: our address is theirs plus 0x80020000, not plus 0x80000000)
        self.assertIn("0x83404200ULL", source)
        self.assertNotIn("833e4200", source.lower())
        self.assertIn("0x84c08300ULL", source)
        header = (ROOT / "host" / "oot_coop.h").read_text(encoding="utf-8")
        self.assertRegex(header, r"int hos_oot_coop_hud_due\(Ctx \*c\);")


if __name__ == "__main__":
    raise SystemExit(unittest.main(verbosity=1))
