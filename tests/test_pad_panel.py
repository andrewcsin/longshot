"""Where and when the controller's name and battery are drawn on the game's own pause menu (MkwVkHost.pad_status,
host/pad_battery.c, through game/game.h's game_controller_page): under the controller picture of its System page, while
that page is in front.

- the page in front (game/oot_menu.c, its part for every system, as it is, over a stand-in guest memory): a pane of the
  System page taking the focus puts it in front, by either way a pane holds its page; its screen's updates keep it there;
  a pane of another page, or of another screen, ends it; so does its screen not updating for 200 ms, after which the
  screen updating again is not enough (a System page pane has to take the focus again); how long it has been in front
  counts from the focus; game_controller_page gives that time and the picture's place, or -1 without either;
- the picture's place (game/hos_wide_ui.c, the part that notes the picture's pane and reads it, as it is, over stand-in
  layouts): only the pane P_Base_00 of the layout PaSystemController_00 is noted (the one that shows the panel's capture
  and moves on the screen; the picture's own pane is placed once, inside the capture); its place is read as it is when
  asked (the page slides), 550 canvas units below the pane's middle, less on a page drawn smaller; a pane that is no
  longer that layout's gives nothing; on a wider screen the canvas's middle 16:9 counts, at every Ultrawide menus
  setting (the page's screen is not one the keep mask keeps whole); a place outside the picture gives nothing;
- the wiring: both systems' hooks call the page's two functions, every pane placed is offered, whatever the screen's
  shape, and the host asks the game only through game.h (tests/test_game_boundary.py checks the line itself).

    python -I -B tests/test_pad_panel.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# (a guest memory of 64 KB at the heap's address, and what the cut code takes from hos.h and a64.h)
MEMORY = r'''#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
#define BASE 0x1000000000ULL
#define HOS_GUEST_SPACE (1ULL << 39)
static uint8_t mem[1 << 16];
#define GP(a) ((void *)(mem + ((a) - BASE)))
static void put64(uint64_t a, uint64_t v) { memcpy(GP(a), &v, 8); }
static void putf(uint64_t a, float f) { memcpy(GP(a), &f, 4); }
static void puts_at(uint64_t a, const char *s) { memcpy(GP(a), s, strlen(s) + 1); }
'''

PAGE = MEMORY + r'''static int64_t clock_ns = 5000000000LL;
static char logged[2048];
int64_t hos_now_ns(void) { return clock_ns; }
void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(logged + strlen(logged), sizeof logged - strlen(logged), fmt, ap);
    va_end(ap);
}
static int env_on(const char *name) { (void)name; return 1; }
#define MS 1000000LL
static int picture = 1;   /* (game/hos_wide_ui.c's answer: the panel's place known, or not) */
int hos_wide_ui_controller(float *x, float *y, float *unit) {
    if (!picture) return 0;
    *x = 0.64f, *y = 0.385f, *unit = 1.0f / 2160;
    return 1;
}
@@CUT@@
/* a pane at `pane` whose page object is at `obj`, the page's layout named `name` (obj+128 -> +248 -> +24: its text);
   indirect: the pane holds its page through another object (its flag 0x20) */
static void pane_of(uint64_t pane, uint64_t obj, const char *name, int indirect) {
    ((uint8_t *)GP(pane))[65] = indirect ? 0x20 : 0;
    if (indirect) put64(pane + 32, obj + 0x800), put64(obj + 0x800 + 48, obj);
    else put64(pane + 32, obj);
    put64(obj + 128, obj + 0x200), put64(obj + 0x200 + 248, obj + 0x400), put64(obj + 0x400 + 24, obj + 0x600);
    puts_at(obj + 0x600, name);
}
int main(void) {
    const uint64_t pause = BASE + 0x100, options = BASE + 0x180;
    const uint64_t sys_a = BASE + 0x1000, sys_b = BASE + 0x1100, items = BASE + 0x1200, opt = BASE + 0x1300, odd = BASE + 0x1400;
    pane_of(sys_a, BASE + 0x2000, "PaSystemMenu_00", 0);
    pane_of(sys_b, BASE + 0x3000, "PaSystemMenu_00", 1);
    pane_of(items, BASE + 0x4000, "PaItemMenu_00", 0);
    pane_of(opt, BASE + 0x5000, "SystemOption_00", 0);
    pane_of(odd, BASE + 0x6000, "PaMenuCategory_00", 0);
    CHECK(hos_oot_menu_system_page() == -1);
    system_page_tick(pause);
    CHECK(hos_oot_menu_system_page() == -1);          /* (the menu open on another page: nothing took the System page's focus) */
    system_page_focus(pause, items);
    CHECK(hos_oot_menu_system_page() == -1);
    system_page_focus(pause, sys_a);                  /* the System page */
    CHECK(hos_oot_menu_system_page() == 0 && strstr(logged, "the System page in front"));
    for (int i = 0; i < 30; i++) clock_ns += 16 * MS, system_page_tick(pause);
    CHECK(hos_oot_menu_system_page() == 480);
    system_page_focus(pause, sys_b);                  /* (another of its buttons, held the other way: still in front, not anew) */
    system_page_focus(pause, odd);                    /* (a pane of the pause menu that is no page's: still in front) */
    clock_ns += 16 * MS, system_page_tick(pause);
    CHECK(hos_oot_menu_system_page() == 496);
    system_page_tick(options);                        /* (other screens update too: the HUD's, a list's) */
    CHECK(hos_oot_menu_system_page() == 496);
    system_page_focus(pause, items);                  /* L or R: another page */
    CHECK(hos_oot_menu_system_page() == -1 && strstr(logged, "another page's pane has the focus"));
    system_page_focus(pause, sys_b);
    CHECK(hos_oot_menu_system_page() == 0);           /* (and back: counted from now) */
    system_page_focus(options, opt);                  /* the options opened over it: another screen has the focus */
    clock_ns += 16 * MS, system_page_tick(pause), system_page_tick(options);
    CHECK(hos_oot_menu_system_page() == -1 && strstr(logged, "another screen's pane has the focus"));
    system_page_focus(pause, sys_a);                  /* (closed again) */
    clock_ns += 100 * MS, system_page_tick(pause);    /* (a slow frame is not the menu closing) */
    CHECK(hos_oot_menu_system_page() == 100);
    clock_ns += 190 * MS;
    CHECK(hos_oot_menu_system_page() == 290);
    clock_ns += 20 * MS;                              /* the menu closed: no update of its screen for over 200 ms */
    CHECK(hos_oot_menu_system_page() == -1);
    clock_ns += 5000 * MS, system_page_tick(pause);   /* opened again: its screen updates */
    CHECK(hos_oot_menu_system_page() == -1 && strstr(logged, "its screen had stopped"));
    clock_ns += 16 * MS, system_page_tick(pause);
    CHECK(hos_oot_menu_system_page() == -1);          /* (not until one of the page's panes takes the focus) */
    system_page_focus(pause, sys_a);
    CHECK(hos_oot_menu_system_page() == 0);
    system_page_focus(pause, BASE - 0x1000 + sizeof mem);   /* (a pane whose pointers lead nowhere: read as no page's) */
    CHECK(hos_oot_menu_system_page() == 0);
    {   /* game.h's game_controller_page: the page's time and the line's place; -1 without the page or without its place */
        float x = -1, y = -1, unit = -1;
        clock_ns += 40 * MS, system_page_tick(pause);
        CHECK(game_controller_page(&x, &y, &unit) == 40 && x == 0.64f && y == 0.385f && unit == 1.0f / 2160);
        picture = 0;
        CHECK(game_controller_page(&x, &y, &unit) == -1);
        picture = 1;
        clock_ns += 300 * MS, system_page_tick(pause);   /* (the menu closed: its screen had stopped) */
        CHECK(game_controller_page(&x, &y, &unit) == -1);
    }
    puts("ok: the System page in front: by the focus and its screen's updates, ended by another page, another screen or the menu closing");
    return 0;
}
'''

PLACE = MEMORY + r'''typedef struct Ctx Ctx;
static uint64_t recomp_load64(Ctx *c, uint64_t a) { uint64_t v; (void)c; memcpy(&v, GP(a), 8); return v; }
static uint64_t recomp_load32(Ctx *c, uint64_t a) { uint32_t v; (void)c; memcpy(&v, GP(a), 4); return v; }
static uint64_t recomp_load8(Ctx *c, uint64_t a) { (void)c; return *(const uint8_t *)GP(a); }
volatile float hos_ui_qx, hos_ui_qy, hos_wide_squeeze;
volatile uint32_t hos_wide_keep_mask = 0xf;
@@CUT@@
/* a layout at `layout` named `name`, its resource and its panes' names after it, `n` panes at `panes` */
static void layout_of(uint64_t layout, const char *name, uint64_t panes, const char *const *pane_names, int n) {
    const uint64_t res = layout + 0x200, names = layout + 0x300, text = layout + 0x400;
    put64(layout + LAYOUT_RES, res), put64(layout + LAYOUT_PANES, panes);
    put64(res + RES_NAME, text), put64(res + RES_PANE_NAMES, names);
    puts_at(text, name);
    for (int k = 0; k < n; k++) {
        put64(names + 8 * (uint64_t)k, text + 0x40 * (uint64_t)(k + 1));
        puts_at(text + 0x40 * (uint64_t)(k + 1), pane_names[k]);
        put64(panes + PANE_SIZE * (uint64_t)k + PANE_LAYOUT, layout);
        putf(panes + PANE_SIZE * (uint64_t)k + PANE_XX, 1.0f), putf(panes + PANE_SIZE * (uint64_t)k + PANE_YY, 1.0f);
    }
}
static int near(float a, float b) { return fabsf(a - b) < 1e-5f; }
int main(void) {
    static const char *const menu_panes[] = {"RootPane", "N_All_00", "Pa_SystemController_00", "P_Base_00"};
    static const char *const panel_panes[] = {"RootPane", "N_All_00", "Pa_Controller_00", "P_Base_00", "P_Guide_00"};
    const uint64_t menu = BASE + 0x1000, menu_p = BASE + 0x2000, panel = BASE + 0x4000, panel_p = BASE + 0x5000;
    const uint64_t pic = panel_p + PANE_SIZE * 3;
    float x = -1, y = -1, unit = -1;
    layout_of(menu, "PaSystemMenu_00", menu_p, menu_panes, 4);
    layout_of(panel, "PaSystemController_00", panel_p, panel_panes, 5);
    putf(pic + PANE_X, 540.0f), putf(pic + PANE_Y, -86.0f);   /* (as in the game: the panel at 540, -146, P_Base_00 60 above) */
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    controller_note(NULL, menu_p + PANE_SIZE * 3);              /* (a pane of that name in another layout) */
    controller_note(NULL, panel_p + PANE_SIZE * 2);             /* (the picture's own pane: placed inside the capture) */
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    controller_note(NULL, pic);
    CHECK(hos_wide_ui_controller(&x, &y, &unit));
    CHECK(near(x, 0.5f + 0.5f * 540.0f / 1920.0f) && near(y, 0.5f - 0.5f * (-86.0f - 550.0f) / 1080.0f) && near(unit, 1.0f / 2160.0f));
    controller_note(NULL, panel_p + PANE_SIZE * 4);             /* (the panes after it are made too: it stays the one) */
    putf(pic + PANE_X, 1500.0f);                                /* the page slides: read where it is now */
    CHECK(hos_wide_ui_controller(&x, &y, &unit) && near(x, 0.5f + 0.5f * 1500.0f / 1920.0f));
    putf(pic + PANE_X, 540.0f);
    putf(pic + PANE_YY, 0.5f);                                  /* drawn at half its size: the line half as far up, half as large */
    CHECK(hos_wide_ui_controller(&x, &y, &unit) && near(y, 0.5f - 0.5f * (-86.0f - 275.0f) / 1080.0f) && near(unit, 0.5f / 2160.0f));
    putf(pic + PANE_YY, 0.0f);                                  /* (closed to nothing) */
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    putf(pic + PANE_YY, 1.0f);
    hos_wide_keep_mask = 0xd, hos_ui_qx = 0.75f, hos_ui_qy = 1.0f;   /* a 21:9 screen, the menus in its middle 16:9 */
    CHECK(hos_wide_ui_controller(&x, &y, &unit) && near(x, 0.5f + 0.5f * 540.0f / 1920.0f * 0.75f) && near(unit, 1.0f / 2160.0f));
    hos_ui_qx = 0.0f, hos_wide_squeeze = 0.75f;                 /* (before the first present) */
    CHECK(hos_wide_ui_controller(&x, &y, &unit) && near(x, 0.5f + 0.5f * 540.0f / 1920.0f * 0.75f));
    hos_wide_keep_mask = 0xf, hos_ui_qx = 0.75f;                /* (Full width: the page's screen is not one the mask keeps whole,
                                                                   so it is drawn in the middle 16:9 all the same) */
    CHECK(hos_wide_ui_controller(&x, &y, &unit) && near(x, 0.5f + 0.5f * 540.0f / 1920.0f * 0.75f));
    putf(pic + PANE_X, 3500.0f);                                /* (off the picture: mid-slide) */
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    putf(pic + PANE_X, NAN);
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    putf(pic + PANE_X, 540.0f);
    CHECK(hos_wide_ui_controller(&x, &y, &unit));
    put64(pic + PANE_LAYOUT, menu);                             /* the menu's layouts made again: the pane is another's now */
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    put64(pic + PANE_LAYOUT, panel);
    puts_at(panel + 0x400, "PaSystemOther_00");                 /* (or the memory holds another layout) */
    CHECK(!hos_wide_ui_controller(&x, &y, &unit));
    puts_at(panel + 0x400, "PaSystemController_00");
    CHECK(hos_wide_ui_controller(&x, &y, &unit));
    {   /* the new layout's pane is noted as it is placed */
        const uint64_t again = BASE + 0x8000, again_p = BASE + 0x9000;
        layout_of(again, "PaSystemController_00", again_p, panel_panes, 5);
        putf(again_p + PANE_SIZE * 3 + PANE_X, -300.0f);
        controller_note(NULL, again_p + PANE_SIZE * 3);
        CHECK(hos_wide_ui_controller(&x, &y, &unit) && near(x, 0.5f - 0.5f * 300.0f / 1920.0f * 0.75f));   /* (still 21:9) */
    }
    puts("ok: the controller picture's place: its pane alone, read as it is now, by the page's size and the screen's shape");
    return 0;
}
'''


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120, **kw)
    if r.returncode:
        raise SystemExit("FAIL: %s\n%s%s" % (" ".join(map(str, cmd)), r.stdout, r.stderr))
    return r.stdout


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def wiring(menu, wide):
    windows, other = menu.split("\n#else\n", 1) if "\n#else\n" in menu else (menu, "")
    need(other, "oot_menu.c: no part for the other systems was found")
    for name, part in (("Windows", windows), ("the other systems", other)):
        focus = block(part, "void hos_oot_menu_focus(Ctx *c, uint64_t screen, uint64_t pane, uint64_t lr) {")
        tick = block(part, "void hos_oot_menu_tick(Ctx *c, uint64_t screen) {")
        need("system_page_focus(screen, pane);" in focus, "oot_menu.c: on %s a pane's focus does not reach the System page's" % name)
        need("system_page_tick(screen);" in tick, "oot_menu.c: on %s a screen's update does not reach the System page's" % name)
    placed = block(wide, "void hos_wide_ui_placed(Ctx *c, uint64_t pane) {")
    # (before the planner's lock and its ui_on: on every shape of screen, and whatever the HUD's and the menus' plans are)
    need("controller_note(c, pane);" in placed and "if (!ui_on) { ui_unlock(); return; }" in placed and
         placed.index("controller_note(c, pane);") < placed.index("ui_lock();") < placed.index("if (!ui_on) { ui_unlock(); return; }"),
         "hos_wide_ui.c: a placed pane is not offered as the controller picture's on every shape of screen (before ui_on)")
    battery = (ROOT / "host/pad_battery.c").read_text(encoding="utf-8")
    status = block(battery, "int hos_pad_status(MkwVkPadStatus *out) {")
    need(re.search(r"float x, y, unit;\s*const int age = game_controller_page\(&x, &y, &unit\);\s*"
                   r"if \(age < 0\) return 0;\s*int found = 0;\s*AcquireSRWLockShared", status),
         "pad_battery.c: hos_pad_status does not ask the game for the page first (a frame without it would take the pads' lock)")
    game = (ROOT / "game/game.h").read_text(encoding="utf-8")
    need("int game_controller_page(float *x, float *y, float *unit);" in game, "game.h: no game_controller_page for the host")
    need("int game_controller_page(float *x, float *y, float *unit) {" in menu, "oot_menu.c: game_controller_page is not defined there")
    print("ok: the wiring: both systems' hooks, every pane placed, and the page asked for first")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    flags = ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function"]
    exe = ".exe" if os.name == "nt" else ""
    menu = (ROOT / "game/oot_menu.c").read_text(encoding="utf-8")
    wide = (ROOT / "game/hos_wide_ui.c").read_text(encoding="utf-8")
    page = between(menu, "#define SYSTEM_GONE_NS", "#if defined(_WIN32)")
    names = between(wide, "enum {\n    LAYOUT_RES", "};") + "};\n"
    canvas = "".join(re.findall(r"^static const float CANVAS_HALF(?:_Y)? = [^\n]*\n", wide, re.M))
    need(canvas.count("\n") == 2, "hos_wide_ui.c: the canvas's half sizes were not found")
    place = (names + canvas + block(wide, "static int guest_is(uint64_t g, const char *s) {") + "\n" +
             between(wide, "static const float CONTROLLER_LINE_DOWN", "void hos_wide_ui_placed(Ctx *c, uint64_t pane) {"))
    with tempfile.TemporaryDirectory(prefix="longshot-pad-panel-") as d:
        tmp = Path(d)
        for name, text, cut in (("page", PAGE, page), ("place", PLACE, place)):
            (tmp / (name + ".c")).write_text(text.replace("@@CUT@@", cut), encoding="utf-8")
            run([a.cc, *flags, str(tmp / (name + ".c")), "-lm", "-o", str(tmp / (name + exe))])
            print(run([str(tmp / (name + exe))]).strip())
    wiring(menu, wide)


if __name__ == "__main__":
    main()
