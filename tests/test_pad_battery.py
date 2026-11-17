"""The controller notices: a pad's battery low, a pad gone, a pad connected (host/pad_battery.h, host/pad_battery.c).

The game never asks for a controller's battery: on the console the system shows the low-battery notice and the
controller screen. Nothing stood in for it here, so a pad whose battery ran out stopped answering with nothing on
screen. Compiled and run, no game, no SDL, no controller:

- the rules (pad_battery.h): what SDL calls a pad gives its family; SDL3's state and percentage, SDL2's and XInput's
  four steps, a wired pad and an unknown answer each become the right reading; low and very low lie where each family's
  readings put them (Sony's tenths: 20 and 10; SDL's four Xbox levels 10, 40, 70, 100: 40 and 10; its five Switch
  levels 0 to 100: 25 and 0; a step: low and empty), so an Xbox and a Switch pad are warned twice as a Sony pad is; a
  number is shown only where it is measured; the player is told once per stage, a wavering reading only once, again
  after the battery was clearly above low or the pad was plugged in for five readings (not for a knocked cable), never
  while plugged in; a reading that says nothing keeps what was known;
- the notices (pad_battery.c, as it is, with the clock, the log and "can the player be looking" stood in for): a pad
  there at the start is not said connected, one that connects later is, with its percentage when its first reading
  has one (SDL's pad that says nothing yet gets a second reading first, and a number that comes later still joins the
  notice; XInput's is said at once), and a low battery read then is told in its place; a pad gone says whether its
  battery was low, and what was waiting to be said of it is dropped; a pad whose coming and going is not said (a second
  face of another, whichever of the two opened first) still has its battery told; notices show one after another,
  none lost to another pad's: very low and gone ahead of low, low ahead of connected, never ahead of the one on
  screen; a newer one for the same pad takes the older one's place, but not that of the pad that had its slot before;
  a pad that connects takes down the "disconnected" of its name, whatever is said of it next; a full queue lets its
  least pressing waiting notice go; a notice's time counts only while it is drawn and the player can be looking, a gap
  in the drawing counting a quarter second at most; a pad that stays plugged in takes its warning down, a cable knocked
  for a moment does not; a pad with no reading is logged once; a long name is cut at a whole character; the Controls
  screens' status names the first pad; HOS_PAD_NOTICE=off shows and logs nothing (the project's off values, not only
  0); HOS_PAD_BATTERY_TEST=<percent> makes any pad read as on its battery at that level, a charging one too; with a
  family named it reads as that family's pad (an Xbox pad's low at 40, no number), with "plugged" as plugged in; a
  value that is no number leaves it alone;
- SDL's call (hos_sdl.c hos_sdl_pad_power, as it is, over a stand-in SDL): SDL3's is asked by the gamepad with a
  percentage, SDL2's by the pad's joystick; an SDL without the call answers 0 and nothing is called;
- XInput's pads (nn_hid.c pads_read and XInput's own thread, as they are, over a stand-in XInput, a turn of the thread
  after each read): reported only when SDL's controller support
  is not there (while it starts, and while it runs, nothing is, whatever XInput sees); then a pad there at the first
  pass is opened as there at the start, a later one not; its battery is asked as it opens and then every 5 s, not with
  every read; a pad that goes is closed once; an XInput without the battery call (9.1.0) reads as unknown;
- the wiring: the renderer's interface carries pad_notice and pad_status as its newest members at version 46 or later,
  the host's table has them in those places, SDL's scan reports what it opens, reads and closes, the renderer draws
  while a notice is up even when nothing else shows (the headless shots too), the controller's name and battery are
  drawn on the game's own pause menu (asked for while the Insert menu is not open, where the host says),
  and every language of the menu has the notice's five texts.

python -I -B tests/test_pad_battery.py [--cc gcc]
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

RULES = r'''#include <stdio.h>
#include <string.h>
#include "pad_battery.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
enum { OTHER = PAD_FAMILY_OTHER, SONY = PAD_FAMILY_SONY, XBOX = PAD_FAMILY_XBOX, SWITCH = PAD_FAMILY_SWITCH };
enum { OK = PAD_BATTERY_OK, LOW = PAD_BATTERY_LOW, CRITICAL = PAD_BATTERY_CRITICAL };
static int same(PadBattery b, int power, int percent, int step) {
    return b.power == power && b.percent == percent && b.step == step;
}
static PadBattery on(int percent) { return pad_battery_sdl3(1, percent); }
static PadBattery plugged(int percent) { return pad_battery_sdl3(3, percent); }
int main(void) {
    /* the family, by SDL3's SDL_GamepadType and SDL2's SDL_GameControllerType */
    CHECK(pad_battery_family(3, 6) == SONY && pad_battery_family(3, 5) == SONY && pad_battery_family(3, 4) == SONY);
    CHECK(pad_battery_family(3, 2) == XBOX && pad_battery_family(3, 3) == XBOX);
    CHECK(pad_battery_family(3, 7) == SWITCH && pad_battery_family(3, 10) == SWITCH);
    CHECK(pad_battery_family(3, 0) == OTHER && pad_battery_family(3, 1) == OTHER && pad_battery_family(3, 11) == OTHER);
    CHECK(pad_battery_family(2, 7) == SONY && pad_battery_family(2, 4) == SONY && pad_battery_family(2, 3) == SONY);
    CHECK(pad_battery_family(2, 1) == XBOX && pad_battery_family(2, 2) == XBOX);
    CHECK(pad_battery_family(2, 5) == SWITCH && pad_battery_family(2, 11) == SWITCH && pad_battery_family(2, 13) == SWITCH);
    CHECK(pad_battery_family(2, 6) == OTHER && pad_battery_family(2, 0) == OTHER && pad_battery_family(0, 6) == OTHER);
    /* SDL3: its state and its percentage */
    CHECK(same(pad_battery_sdl3(1, 65), PAD_POWER_BATTERY, 65, -1));
    CHECK(same(pad_battery_sdl3(1, -1), PAD_POWER_BATTERY, -1, -1));     /* on battery, no number */
    CHECK(same(pad_battery_sdl3(3, 40), PAD_POWER_CHARGING, 40, -1));
    CHECK(same(pad_battery_sdl3(4, 100), PAD_POWER_CHARGING, 100, -1));  /* charged, still plugged in */
    CHECK(same(pad_battery_sdl3(2, -1), PAD_POWER_WIRED, -1, -1));
    CHECK(same(pad_battery_sdl3(0, -1), PAD_POWER_UNKNOWN, -1, -1));
    CHECK(same(pad_battery_sdl3(-1, 50), PAD_POWER_UNKNOWN, -1, -1));    /* an error's percentage is not believed */
    CHECK(same(pad_battery_sdl3(1, 250), PAD_POWER_BATTERY, -1, -1));
    /* SDL2: four steps, wired, unknown */
    CHECK(same(pad_battery_sdl2(0), PAD_POWER_BATTERY, -1, 0));
    CHECK(same(pad_battery_sdl2(3), PAD_POWER_BATTERY, -1, 3));
    CHECK(same(pad_battery_sdl2(4), PAD_POWER_WIRED, -1, -1));
    CHECK(same(pad_battery_sdl2(-1), PAD_POWER_UNKNOWN, -1, -1));
    CHECK(same(pad_battery_sdl2(5), PAD_POWER_UNKNOWN, -1, -1));         /* SDL_JOYSTICK_POWER_MAX is no level */
    /* XInput: the type, then the same four steps */
    CHECK(same(pad_battery_xinput(1, 3), PAD_POWER_WIRED, -1, -1));
    CHECK(same(pad_battery_xinput(2, 1), PAD_POWER_BATTERY, -1, 1));     /* alkaline, low */
    CHECK(same(pad_battery_xinput(3, 0), PAD_POWER_BATTERY, -1, 0));     /* NiMH, empty */
    CHECK(same(pad_battery_xinput(0, 0), PAD_POWER_UNKNOWN, -1, -1));    /* disconnected: its level 0 is not "empty" */
    CHECK(same(pad_battery_xinput(0xFF, 1), PAD_POWER_UNKNOWN, -1, -1));
    /* the stages, where each family's readings put them */
    CHECK(pad_battery_stage(on(25), SONY) == OK && pad_battery_stage(on(15), SONY) == LOW && pad_battery_stage(on(5), SONY) == CRITICAL);
    CHECK(pad_battery_stage(on(21), OTHER) == OK && pad_battery_stage(on(20), OTHER) == LOW);
    CHECK(pad_battery_stage(on(11), OTHER) == LOW && pad_battery_stage(on(10), OTHER) == CRITICAL);
    /* (SDL's Xbox drivers: the pad's four levels as 10, 40, 70, 100. 40 is its "low", 10 its "empty") */
    CHECK(pad_battery_stage(on(100), XBOX) == OK && pad_battery_stage(on(70), XBOX) == OK);
    CHECK(pad_battery_stage(on(40), XBOX) == LOW && pad_battery_stage(on(10), XBOX) == CRITICAL);
    /* (SDL's Switch driver: five levels as 0, 25, 50, 75, 100. 25 is the last before empty) */
    CHECK(pad_battery_stage(on(50), SWITCH) == OK && pad_battery_stage(on(25), SWITCH) == LOW && pad_battery_stage(on(0), SWITCH) == CRITICAL);
    /* (a step: low is low, empty is very low, whatever the family) */
    CHECK(pad_battery_stage(pad_battery_sdl2(2), XBOX) == OK && pad_battery_stage(pad_battery_sdl2(1), SONY) == LOW);
    CHECK(pad_battery_stage(pad_battery_xinput(2, 0), XBOX) == CRITICAL);
    /* (only a pad on its battery with a known level is ever low) */
    CHECK(pad_battery_stage(on(-1), SONY) == OK && pad_battery_stage(plugged(5), SONY) == OK);
    CHECK(pad_battery_stage(pad_battery_sdl2(4), SONY) == OK && pad_battery_stage(pad_battery_sdl3(0, -1), SONY) == OK);
    /* the number shown: a measured one only */
    CHECK(pad_battery_number(on(65), SONY) == 65 && pad_battery_number(plugged(5), SONY) == 5 && pad_battery_number(on(33), OTHER) == 33);
    CHECK(pad_battery_number(on(40), XBOX) == -1 && pad_battery_number(on(25), SWITCH) == -1);
    CHECK(pad_battery_number(pad_battery_sdl2(1), SONY) == -1 && pad_battery_number(on(-1), SONY) == -1);
    CHECK(pad_battery_number(pad_battery_sdl2(4), SONY) == -1 && pad_battery_number(pad_battery_sdl3(0, -1), SONY) == -1);
    {   /* a DualSense running down: told at low once, at very low once */
        PadBatteryWatch w;
        memset(&w, 0, sizeof w);
        CHECK(pad_battery_tell(&w, pad_battery_sdl3(0, -1), SONY) == 0);    /* Bluetooth: nothing known at first */
        CHECK(pad_battery_tell(&w, on(45), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(25), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(15), SONY) == LOW);
        CHECK(pad_battery_tell(&w, on(15), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(25), SONY) == 0);                    /* wavering around the line: 25 is not past 25 */
        CHECK(pad_battery_tell(&w, on(15), SONY) == 0);
        CHECK(pad_battery_tell(&w, pad_battery_sdl3(0, -1), SONY) == 0);   /* a reading that says nothing */
        CHECK(w.last.percent == 15 && pad_battery_gone_low(&w, SONY));     /* ... keeps what was known */
        CHECK(pad_battery_tell(&w, on(5), SONY) == CRITICAL);
        CHECK(pad_battery_tell(&w, on(5), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(15), SONY) == 0);                    /* back over 10: not "low" a second time */
        CHECK(pad_battery_gone_low(&w, SONY));                             /* it goes now: its battery was low */
        /* a cable knocked for a moment: nothing told while plugged in, and nothing told again after */
        CHECK(pad_battery_tell(&w, plugged(15), SONY) == 0);
        CHECK(!pad_battery_gone_low(&w, SONY));                            /* (gone now: a cable pulled, not an empty battery) */
        CHECK(pad_battery_tell(&w, plugged(15), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(15), SONY) == 0);
        /* plugged in for five readings, then pulled off too soon: told again */
        for (int i = 0; i < PAD_BATTERY_PLUGGED_READS; i++) CHECK(pad_battery_tell(&w, plugged(15), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(18), SONY) == LOW);
        /* charged somewhere else and back clearly above low: armed again without a cable seen */
        CHECK(pad_battery_tell(&w, on(35), SONY) == 0);
        CHECK(pad_battery_tell(&w, on(15), SONY) == LOW);
        CHECK(pad_battery_tell(&w, on(5), SONY) == CRITICAL);
    }
    {   /* an Xbox pad through SDL3: 70, then its "low" 40, then its "empty" 10 */
        PadBatteryWatch w;
        memset(&w, 0, sizeof w);
        CHECK(pad_battery_tell(&w, on(100), XBOX) == 0 && pad_battery_tell(&w, on(70), XBOX) == 0);
        CHECK(pad_battery_tell(&w, on(40), XBOX) == LOW);
        CHECK(pad_battery_tell(&w, on(10), XBOX) == CRITICAL);
        CHECK(pad_battery_tell(&w, on(40), XBOX) == 0 && pad_battery_tell(&w, on(10), XBOX) == 0);   /* flickering at the edge */
        CHECK(pad_battery_tell(&w, on(70), XBOX) == 0 && pad_battery_tell(&w, on(40), XBOX) == LOW);   /* new batteries, run down again */
    }
    {   /* a Switch pad through SDL3: 50, 25, 0 */
        PadBatteryWatch w;
        memset(&w, 0, sizeof w);
        CHECK(pad_battery_tell(&w, on(50), SWITCH) == 0);
        CHECK(pad_battery_tell(&w, on(25), SWITCH) == LOW);
        CHECK(pad_battery_tell(&w, on(0), SWITCH) == CRITICAL);
    }
    {   /* steps (SDL2, XInput): a pad that connects nearly empty is very low at once, and no "low" after it */
        PadBatteryWatch w;
        memset(&w, 0, sizeof w);
        CHECK(pad_battery_tell(&w, pad_battery_sdl2(0), XBOX) == CRITICAL);
        CHECK(pad_battery_tell(&w, pad_battery_sdl2(1), XBOX) == 0);
        CHECK(pad_battery_tell(&w, pad_battery_sdl2(0), XBOX) == 0);       /* flickering between the two: once */
        CHECK(pad_battery_tell(&w, pad_battery_sdl2(2), XBOX) == 0);       /* new batteries */
        CHECK(pad_battery_tell(&w, pad_battery_sdl2(1), XBOX) == LOW);
        CHECK(pad_battery_tell(&w, pad_battery_xinput(3, 0), XBOX) == CRITICAL);
    }
    {   /* a wired pad, and one never read: nothing to tell, and not gone for its battery */
        PadBatteryWatch w;
        memset(&w, 0, sizeof w);
        CHECK(!pad_battery_gone_low(&w, SONY));
        CHECK(pad_battery_tell(&w, pad_battery_xinput(1, 0), XBOX) == 0);
        CHECK(!pad_battery_gone_low(&w, XBOX));
    }
    puts("ok: the families, the readings, where low and very low lie for each, and when the player is told");
    return 0;
}
'''

# (pad_battery.c as it is, with the three host functions it calls: a clock the fixture sets, the log kept, and whether
# the player can be looking)
NOTICE = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pad_battery.h"
#include "vk_api.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n  log: %s\n", __LINE__, #x, logged); return 1; } } while (0)
int hos_pad_notice(MkwVkPadNotice *out);
int hos_pad_status(MkwVkPadStatus *out);
static char logged[4096];
static int64_t clock_ns = 1000000000;
static int attended = 1;
#define MS 1000000LL
enum { SDL = PAD_READER_SDL, XINPUT = PAD_READER_XINPUT };
enum { OTHER = PAD_FAMILY_OTHER, SONY = PAD_FAMILY_SONY, XBOX = PAD_FAMILY_XBOX, SWITCH = PAD_FAMILY_SWITCH };
void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    snprintf(logged + strlen(logged), sizeof logged - strlen(logged), "%s\n", line);
}
int64_t hos_now_ns(void) { return clock_ns; }
int hos_window_attended(void) { return attended; }
/* (the game's pause menu, game/game.h's game_controller_page: how long its System page has been in front, -1 not or its
   controller picture's place not known: game/oot_menu.c, game/hos_wide_ui.c) */
static int page_ms = 300, picture = 1;
int game_controller_page(float *x, float *y, float *unit) {
    if (page_ms < 0 || !picture) return -1;
    *x = 0.64f, *y = 0.385f, *unit = 1.0f / 2160;
    return page_ms;
}
static PadBattery on(int percent) { return pad_battery_sdl3(1, percent); }
static PadBattery nothing(void) { return pad_battery_sdl3(0, -1); }
/* the notice a frame would draw now: 1 when it is this one (kind 0: none) */
static int shown(int kind, int percent, const char *name) {
    MkwVkPadNotice n;
    memset(&n, 0, sizeof n);
    if (!hos_pad_notice(&n)) return kind == 0;
    return n.kind == kind && n.percent == percent && !strcmp(n.name, name);
}
/* frames drawn for a while, one now and then one each 50 ms */
static void draw(int ms) {
    MkwVkPadNotice n;
    hos_pad_notice(&n);
    for (int t = 0; t < ms; t += 50) {
        clock_ns += 50 * MS;
        hos_pad_notice(&n);
    }
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    const char *ds = "DualSense Wireless Controller";
    MkwVkPadNotice n;
    MkwVkPadStatus st;
    if (!strcmp(mode, "off")) {   /* HOS_PAD_NOTICE=off */
        CHECK(!hos_pad_notice_on());
        hos_pad_opened(SDL, 0, "Pad", SONY, 0, 0);
        hos_pad_power(SDL, 0, on(5));
        hos_pad_closed(SDL, 0);
        CHECK(shown(0, 0, "") && !logged[0] && !hos_pad_status(&st));
        puts("ok: off: nothing shown, nothing logged");
        return 0;
    }
    if (!strcmp(mode, "test")) {   /* HOS_PAD_BATTERY_TEST=8 */
        hos_pad_opened(SDL, 0, "Wired pad", SONY, 1, 0);
        hos_pad_power(SDL, 0, pad_battery_sdl2(4));        /* a wired pad reads as 8% all the same */
        CHECK(shown(HOS_PAD_NOTICE_CRITICAL, 8, "Wired pad"));
        hos_pad_opened(SDL, 1, "Silent pad", OTHER, 1, 0);
        hos_pad_power(SDL, 1, nothing());                  /* and one that says nothing */
        draw(10000);
        CHECK(shown(HOS_PAD_NOTICE_CRITICAL, 8, "Silent pad"));
        draw(10000);
        hos_pad_opened(SDL, 2, "Charging pad", SONY, 1, 0);
        hos_pad_power(SDL, 2, pad_battery_sdl3(3, 60));    /* and one on a charger: on its battery at 8% for the test */
        CHECK(shown(HOS_PAD_NOTICE_CRITICAL, 8, "Charging pad"));
        puts("ok: test level: every pad reads as on its battery at it");
        return 0;
    }
    if (!strcmp(mode, "testxbox")) {   /* HOS_PAD_BATTERY_TEST=40,xbox: a DualSense standing in for an Xbox pad */
        hos_pad_opened(SDL, 0, "DualSense Wireless Controller", SONY, 0, 0);
        hos_pad_power(SDL, 0, pad_battery_sdl3(3, 95));
        CHECK(shown(HOS_PAD_NOTICE_LOW, -1, "DualSense Wireless Controller"));   /* (40 is an Xbox pad's low; no number) */
        CHECK(strstr(logged, "on its battery, its battery at about 40%, low\n"));
        CHECK(hos_pad_status(&st) && st.percent == -1 && !st.charging);
        puts("ok: test level with a family: the pad reads as that family's");
        return 0;
    }
    if (!strcmp(mode, "testplugged")) {   /* HOS_PAD_BATTERY_TEST=5,plugged: plugged in at 5% */
        hos_pad_opened(SDL, 0, "Pad", SONY, 0, 0);
        hos_pad_power(SDL, 0, on(80));
        CHECK(shown(HOS_PAD_NOTICE_BACK, 5, "Pad") && strstr(logged, "plugged in, its battery at 5%\n"));
        CHECK(hos_pad_status(&st) && st.percent == 5 && st.charging);
        puts("ok: test level, plugged: no warning, and it reads as plugged in");
        return 0;
    }
    if (!strcmp(mode, "nottest")) {   /* HOS_PAD_BATTERY_TEST=off: no number, so no test level (not 0%) */
        hos_pad_opened(SDL, 0, "Pad", SONY, 1, 0);
        hos_pad_power(SDL, 0, on(65));
        CHECK(shown(0, 0, "") && strstr(logged, "its battery at 65%"));
        puts("ok: a test level that is no number is none");
        return 0;
    }
    CHECK(hos_pad_notice_on());
    CHECK(shown(0, 0, "") && !hos_pad_status(&st));
    /* a pad there at the start: not said connected; nothing known, then a healthy battery: logged once, nothing shown */
    hos_pad_opened(SDL, 0, ds, SONY, 1, 0);
    hos_pad_power(SDL, 0, nothing());
    hos_pad_power(SDL, 0, nothing());
    CHECK(!logged[0] && shown(0, 0, ""));
    hos_pad_power(SDL, 0, on(65));
    CHECK(strstr(logged, "hid: \"DualSense Wireless Controller\": on its battery, its battery at 65%\n"));
    logged[0] = 0;
    hos_pad_power(SDL, 0, on(55));
    CHECK(!logged[0] && shown(0, 0, ""));   /* (a falling level alone is no log line) */
    CHECK(hos_pad_status(&st) && !strcmp(st.name, ds) && st.percent == 55 && !st.charging);
    /* low: the notice, with the pad's own percentage, for 8 s of being drawn */
    hos_pad_power(SDL, 0, on(15));
    CHECK(strstr(logged, "its battery at 15%, low\n"));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_LOW && n.percent == 15 && n.age_ms == 0 && n.left_ms == 8000);
    CHECK(!strcmp(n.name, ds));
    draw(2500);
    CHECK(hos_pad_notice(&n) && n.age_ms == 2500 && n.left_ms == 5500);
    hos_pad_power(SDL, 0, on(15));
    CHECK(hos_pad_notice(&n) && n.age_ms == 2500);   /* (the same reading again does not start it over) */
    /* the game behind another window: still there, its time standing still; back in front it goes on */
    attended = 0;
    draw(20000);
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_LOW && n.age_ms == 2500);
    attended = 1;
    draw(1000);
    CHECK(hos_pad_notice(&n) && n.age_ms == 3500);
    /* nothing drawn for a while (a loading screen with no overlay): a quarter second of it counts, no more */
    clock_ns += 30000 * MS;
    CHECK(hos_pad_notice(&n) && n.age_ms == 3750);
    draw(4200);
    CHECK(hos_pad_notice(&n) && n.left_ms == 50);
    draw(50);
    n.kind = 77;
    CHECK(!hos_pad_notice(&n) && n.kind == 77);      /* (over: out is left as it was) */
    CHECK(hos_pad_status(&st) && st.percent == 15);
    /* very low, for 10 s; it goes with the notice up: gone, its battery low, in its place, for 12 s */
    logged[0] = 0;
    hos_pad_power(SDL, 0, on(5));
    CHECK(strstr(logged, "its battery at 5%, very low\n"));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_CRITICAL && n.percent == 5 && n.left_ms == 10000);
    draw(1000);
    logged[0] = 0;
    hos_pad_closed(SDL, 0);
    CHECK(strstr(logged, "was on its battery, and that was low when it went"));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_GONE_LOW && n.percent == -1 && n.age_ms == 0 && n.left_ms == 12000);
    CHECK(!hos_pad_status(&st));
    hos_pad_closed(SDL, 0);                          /* (said once) */
    draw(3000);
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_GONE_LOW && n.age_ms == 3000);
    /* it comes back, the game running (on a charger now): "connected", with its percentage, in the gone notice's place */
    hos_pad_opened(SDL, 3, ds, SONY, 0, 0);
    CHECK(shown(0, 0, ""));                          /* (its "disconnected" is over; nothing new before its first reading) */
    logged[0] = 0;
    hos_pad_power(SDL, 3, pad_battery_sdl3(3, 5));
    CHECK(strstr(logged, "plugged in, its battery at 5%\n"));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_BACK && n.percent == 5 && n.left_ms == 6000 && !strcmp(n.name, ds));
    CHECK(hos_pad_status(&st) && st.percent == 5 && st.charging);
    draw(6000);
    CHECK(shown(0, 0, ""));
    hos_pad_closed(SDL, 3);                          /* (pulled off its cable: gone, and not for its battery) */
    CHECK(shown(HOS_PAD_NOTICE_GONE, -1, ds));
    draw(10000);
    CHECK(shown(0, 0, ""));
    /* SDL's pad that says nothing at first: a second reading is waited for, then "connected" goes out with no number */
    hos_pad_opened(SDL, 0, "Quiet starter", OTHER, 0, 0);
    hos_pad_power(SDL, 0, nothing());
    CHECK(shown(0, 0, ""));
    hos_pad_power(SDL, 0, nothing());
    CHECK(shown(HOS_PAD_NOTICE_BACK, -1, "Quiet starter"));
    draw(1000);
    hos_pad_power(SDL, 0, on(70));                   /* (its number, a second late: it joins the notice, which goes on) */
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_BACK && n.percent == 70 && n.age_ms == 1000);
    hos_pad_closed(SDL, 0);
    CHECK(shown(HOS_PAD_NOTICE_GONE, -1, "Quiet starter"));
    /* another pad takes its slot while its "disconnected" shows: that notice is the old pad's and stays; the new pad's
       own comes after it */
    hos_pad_opened(SDL, 0, "Newcomer", OTHER, 0, 0);
    hos_pad_power(SDL, 0, nothing());
    hos_pad_power(SDL, 0, nothing());
    CHECK(shown(HOS_PAD_NOTICE_GONE, -1, "Quiet starter"));
    draw(10000);
    CHECK(shown(HOS_PAD_NOTICE_BACK, -1, "Newcomer"));
    /* ... and no battery reading from it at all: said once in the log, at its fifth */
    logged[0] = 0;
    hos_pad_power(SDL, 0, nothing());
    hos_pad_power(SDL, 0, nothing());
    CHECK(!logged[0]);
    hos_pad_power(SDL, 0, nothing());
    CHECK(strstr(logged, "hid: \"Newcomer\": no battery reading from it so far"));
    logged[0] = 0;
    hos_pad_power(SDL, 0, nothing());
    CHECK(!logged[0]);
    hos_pad_closed(SDL, 0);
    draw(10000);
    CHECK(shown(0, 0, ""));
    /* XInput's pad (read every 5 s): said connected at its first reading, and its step has no number */
    hos_pad_opened(XINPUT, 0, "XInput controller 1", XBOX, 0, 0);
    logged[0] = 0;
    hos_pad_power(XINPUT, 0, pad_battery_xinput(0xFF, 0));
    CHECK(shown(HOS_PAD_NOTICE_BACK, -1, "XInput controller 1") && !logged[0]);
    hos_pad_power(XINPUT, 0, pad_battery_xinput(2, 1));
    CHECK(strstr(logged, "on its battery, its level \"low\" (one of four steps)\n"));
    CHECK(shown(HOS_PAD_NOTICE_LOW, -1, "XInput controller 1"));   /* (its own newer notice takes "connected"'s place) */
    hos_pad_closed(XINPUT, 0);
    draw(12000);
    CHECK(shown(0, 0, ""));
    /* a pad that connects with a low battery: that is what is told, not "connected". An Xbox pad through SDL3: 40 is
       its low, and no number is shown for it */
    hos_pad_opened(SDL, 1, "Xbox Wireless Controller", XBOX, 0, 0);
    logged[0] = 0;
    hos_pad_power(SDL, 1, on(40));
    CHECK(strstr(logged, "its battery at about 40%, low\n"));
    CHECK(shown(HOS_PAD_NOTICE_LOW, -1, "Xbox Wireless Controller"));
    hos_pad_power(SDL, 1, on(40));
    CHECK(shown(HOS_PAD_NOTICE_LOW, -1, "Xbox Wireless Controller"));   /* (and no "connected" after it) */
    /* a cable knocked while its warning shows: the warning stays. Plugged in for five readings: it fades out now */
    draw(1000);
    hos_pad_power(SDL, 1, pad_battery_sdl3(3, 40));
    hos_pad_power(SDL, 1, on(40));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_LOW && n.age_ms == 1000 && n.left_ms == 7000);
    for (int i = 0; i < PAD_BATTERY_PLUGGED_READS - 1; i++) hos_pad_power(SDL, 1, pad_battery_sdl3(3, 40));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_LOW && n.left_ms == 7000);
    hos_pad_power(SDL, 1, pad_battery_sdl3(3, 40));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_LOW && n.left_ms == 400);
    draw(400);
    CHECK(shown(0, 0, ""));
    CHECK(hos_pad_status(&st) && !strcmp(st.name, "Xbox Wireless Controller") && st.percent == -1 && st.charging);
    hos_pad_closed(SDL, 1);
    draw(10000);
    CHECK(shown(0, 0, ""));
    /* two pads low in the same scan: one after the other, each for its whole time */
    hos_pad_opened(SDL, 4, "Pad A", SONY, 1, 0);
    hos_pad_opened(SDL, 5, "Pad B", SONY, 1, 0);
    hos_pad_power(SDL, 4, on(5));
    hos_pad_power(SDL, 5, on(15));
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_CRITICAL && !strcmp(n.name, "Pad A"));
    draw(9950);
    CHECK(hos_pad_notice(&n) && !strcmp(n.name, "Pad A") && n.left_ms == 50);
    draw(50);
    CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_LOW && !strcmp(n.name, "Pad B") && n.age_ms == 0 && n.left_ms == 8000);
    /* a pad's newer notice takes its older one's place, the one on screen too; and very low goes ahead of a waiting low */
    hos_pad_power(SDL, 4, on(35));
    hos_pad_power(SDL, 4, on(15));                   /* (A armed again and low again: waits behind B's low) */
    hos_pad_power(SDL, 5, on(5));                    /* (B very low: in its own "low"'s place, and ahead of A's) */
    CHECK(shown(HOS_PAD_NOTICE_CRITICAL, 5, "Pad B"));
    /* ... but never ahead of the one on screen: C's very low waits for B's to end, then goes before A's low */
    hos_pad_opened(SDL, 6, "Pad C", SONY, 1, 0);
    hos_pad_power(SDL, 6, on(5));
    CHECK(hos_pad_notice(&n) && !strcmp(n.name, "Pad B") && n.age_ms == 0);
    draw(10000);
    CHECK(shown(HOS_PAD_NOTICE_CRITICAL, 5, "Pad C"));
    draw(10000);
    CHECK(shown(HOS_PAD_NOTICE_LOW, 15, "Pad A"));
    draw(8000);
    CHECK(shown(0, 0, ""));
    /* a pad that goes: what waited to be said of it is dropped, and its going is said in its rank */
    hos_pad_power(SDL, 4, on(5));                    /* (A very low: on screen) */
    CHECK(shown(HOS_PAD_NOTICE_CRITICAL, 5, "Pad A"));
    hos_pad_closed(SDL, 5);                          /* (B gone, low: waits behind A's very low) */
    hos_pad_closed(SDL, 4);                          /* (A gone too: its very low is over, its going is said after B's) */
    CHECK(shown(HOS_PAD_NOTICE_GONE_LOW, -1, "Pad B"));
    draw(12000);
    CHECK(shown(HOS_PAD_NOTICE_GONE_LOW, -1, "Pad A"));
    hos_pad_closed(SDL, 6);
    draw(12000);
    CHECK(shown(HOS_PAD_NOTICE_GONE_LOW, -1, "Pad C"));
    draw(12000);
    CHECK(shown(0, 0, ""));
    /* a pad whose coming and going is not said (another's second face): its battery still is, and the status skips it */
    hos_pad_opened(SDL, 2, "Second face", SONY, 0, 1);
    hos_pad_power(SDL, 2, on(65));
    CHECK(shown(0, 0, "") && !hos_pad_status(&st));
    hos_pad_power(SDL, 2, on(15));
    CHECK(shown(HOS_PAD_NOTICE_LOW, 15, "Second face"));
    hos_pad_closed(SDL, 2);
    CHECK(shown(0, 0, ""));                          /* (gone: its warning with it, and its going is not said) */
    /* which face opens first is chance: one opened as a pad of its own and found to be a second face before or after
       its "connected" went out is not said connected, nor gone; found to be a pad of its own again, its going is said */
    hos_pad_opened(SDL, 2, "Second face", SONY, 0, 0);
    hos_pad_quiet(SDL, 2, 1);
    hos_pad_power(SDL, 2, on(65));
    CHECK(shown(0, 0, ""));
    hos_pad_closed(SDL, 2);
    hos_pad_opened(SDL, 2, "Second face", SONY, 0, 0);
    hos_pad_power(SDL, 2, on(65));
    CHECK(shown(HOS_PAD_NOTICE_BACK, 65, "Second face"));
    hos_pad_quiet(SDL, 2, 1);
    CHECK(shown(0, 0, ""));
    hos_pad_quiet(SDL, 2, 0);
    hos_pad_closed(SDL, 2);
    CHECK(shown(HOS_PAD_NOTICE_GONE, -1, "Second face"));
    draw(10000);
    CHECK(shown(0, 0, ""));
    /* more pads at once than the queue holds (eight): a low battery finds room, the oldest waiting "connected" making
       it and going behind it; one more "connected" than fits is the one let go */
    {
        char name[16];
        for (int i = 0; i < 8; i++) {
            snprintf(name, sizeof name, "Pad %d", i);
            hos_pad_opened(SDL, i, name, SONY, 0, 0);
            hos_pad_power(SDL, i, on(80));
        }
        hos_pad_opened(XINPUT, 0, "XInput controller 1", XBOX, 0, 0);
        hos_pad_power(XINPUT, 0, pad_battery_xinput(2, 1));   /* (low: Pad 0's "connected" makes room) */
        hos_pad_opened(XINPUT, 1, "XInput controller 2", XBOX, 0, 0);
        hos_pad_power(XINPUT, 1, pad_battery_xinput(2, 3));   /* (full: one "connected" too many) */
        CHECK(shown(HOS_PAD_NOTICE_LOW, -1, "XInput controller 1"));
        draw(8000);
        for (int i = 1; i < 8; i++) {
            snprintf(name, sizeof name, "Pad %d", i);
            CHECK(shown(HOS_PAD_NOTICE_BACK, 80, name));
            draw(6000);
        }
        CHECK(shown(0, 0, ""));
        CHECK(hos_pad_status(&st) && !strcmp(st.name, "Pad 0") && st.percent == 80);   /* (the first pad, by slot) */
        /* (named on the game's System page alone: where its controller picture is, and for how long the page has shown) */
        CHECK(st.age_ms == 300 && st.x == 0.64f && st.y == 0.385f && st.unit == 1.0f / 2160);
        page_ms = -1;
        CHECK(!hos_pad_status(&st));                /* (another page, or the menu closed) */
        page_ms = 0, picture = 0;
        CHECK(!hos_pad_status(&st));                /* (the page in front, its picture's pane not made yet) */
        picture = 1;
        CHECK(hos_pad_status(&st) && st.age_ms == 0);
        page_ms = 300;
        for (int i = 0; i < 8; i++) hos_pad_closed(SDL, i);
        hos_pad_closed(XINPUT, 0);
        hos_pad_closed(XINPUT, 1);
        for (int i = 0; i < 8; i++) draw(12000);     /* (eight of the ten goings fit; all shown out) */
        CHECK(shown(0, 0, ""));
    }
    /* a name longer than the notice's room is cut at a whole character (here: two-byte ones, the cut would fall inside one) */
    {
        char longname[300];
        for (int i = 0; i < 149; i++) longname[2 * i] = (char)0xC3, longname[2 * i + 1] = (char)0xA9;   /* (e acute) */
        longname[298] = 0;
        hos_pad_opened(SDL, 0, longname, SONY, 0, 0);
        hos_pad_power(SDL, 0, on(80));
        CHECK(hos_pad_notice(&n) && n.kind == HOS_PAD_NOTICE_BACK && strlen(n.name) == sizeof n.name - 2);
        CHECK(!strncmp(n.name, longname, sizeof n.name - 2) && (unsigned char)n.name[strlen(n.name) - 1] == 0xA9);
        /* slots a reader does not have are nobody's */
        hos_pad_opened(SDL, 99, "x", SONY, 0, 0);
        hos_pad_power(7, 0, on(5));
        hos_pad_closed(SDL, -1);
    }
    puts("ok: the notices: connected, low, very low, gone, one after another, their time on screen, the status");
    return 0;
}
'''

# (hos_sdl.c's own loader and call over a stand-in SDL, as tests/test_sdl_pad_diagnostics.py runs them)
SDL_PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef void *HMODULE;
typedef void (*FARPROC)(void);
static FARPROC GetProcAddress(HMODULE module, const char *name);
static void hos_log(const char *format, ...) { (void)format; }
static int version;
#define CALL(type, fn) ((type)f.fn)
'''
SDL_FIXTURE = r'''
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL SDL%d:%d %s\n", version, __LINE__, #x); return 1; } } while (0)
static int no_power, power3_calls, power2_calls, other_calls, wrong_symbols;
static void *asked;
static int pad_thing, joystick_thing;
static void other(void) { other_calls++; }
static void *joystick_of(void *pad) { return pad == &pad_thing ? &joystick_thing : NULL; }
static int power3(void *gamepad, int *percent) { power3_calls++, asked = gamepad; *percent = 35; return 1; }
static int power2(void *joystick) { power2_calls++, asked = joystick; return 1; }
static FARPROC GetProcAddress(HMODULE module, const char *name) {
    (void)module;
    if (!strcmp(name, "SDL_GetGamepadPowerInfo") || !strcmp(name, "SDL_JoystickCurrentPowerLevel")) {
        if ((version == 3) != !strcmp(name, "SDL_GetGamepadPowerInfo")) wrong_symbols++;
        return no_power ? NULL : version == 3 ? (FARPROC)power3 : (FARPROC)power2;
    }
    if (!strcmp(name, "SDL_GameControllerGetJoystick") || !strcmp(name, "SDL_GetGamepadJoystick")) return (FARPROC)joystick_of;
    return other;   /* (the rest resolve, and are never called here) */
}
int main(void) {
    for (version = 2; version <= 3; version++) {
        int state = -7, percent = -7;
        memset(&f, 0, sizeof f);
        no_power = 0;
        CHECK(get_all((HMODULE)(uintptr_t)1, version == 3));
        CHECK(hos_sdl_pad_power(&pad_thing, &state, &percent) == version);
        if (version == 3) CHECK(power3_calls == 1 && asked == &pad_thing && state == 1 && percent == 35);
        else CHECK(power2_calls == 1 && asked == &joystick_thing && state == 1 && percent == -1);
        /* an SDL without the call: 0, nothing called, nothing written */
        memset(&f, 0, sizeof f);
        no_power = 1, state = percent = -7;
        CHECK(get_all((HMODULE)(uintptr_t)1, version == 3));
        CHECK(hos_sdl_pad_power(&pad_thing, &state, &percent) == 0 && state == -7 && percent == -7);
    }
    CHECK(power3_calls == 1 && power2_calls == 1 && !other_calls && !wrong_symbols);
    puts("ok: SDL3's battery call by the gamepad, SDL2's by its joystick, none without the call");
    return 0;
}
'''

# (nn_hid.c's pads_read and its XInput thread as they are, with what they read stood in for: SDL's state and its count of
# pads, XInput's two calls, the clock; what is reported to the notices is kept as text. The thread is not started: its
# function runs a turn at a time, up to its Sleep, after each of the game's reads)
XINPUT_PRELUDE = r"""#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pad_battery.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n  events: %s\n", __LINE__, #x, events); exit(1); } } while (0)
typedef long LONG;
typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef void *HMODULE;
typedef void *HANDLE;
#define WINAPI
#define ERROR_SUCCESS 0
#define XUSER_MAX_COUNT 4
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x800
enum { XINPUT_GAMEPAD_DPAD_UP = 1, XINPUT_GAMEPAD_DPAD_DOWN = 2, XINPUT_GAMEPAD_DPAD_LEFT = 4, XINPUT_GAMEPAD_DPAD_RIGHT = 8,
       XINPUT_GAMEPAD_START = 16, XINPUT_GAMEPAD_BACK = 32, XINPUT_GAMEPAD_LEFT_THUMB = 64, XINPUT_GAMEPAD_RIGHT_THUMB = 128,
       XINPUT_GAMEPAD_LEFT_SHOULDER = 256, XINPUT_GAMEPAD_RIGHT_SHOULDER = 512, XINPUT_GAMEPAD_A = 4096,
       XINPUT_GAMEPAD_B = 8192, XINPUT_GAMEPAD_X = 16384, XINPUT_GAMEPAD_Y = 32768 };
typedef struct { WORD wButtons; uint8_t bLeftTrigger, bRightTrigger; int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XINPUT_GAMEPAD;
typedef struct { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; } XINPUT_STATE;
typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);
static XInputGetStateFn xinput_get;
/* XInput's thread (xinput_main), kept and not started: thread_turn runs it up to its Sleep */
typedef DWORD(WINAPI *LPTHREAD_START_ROUTINE)(void *);
static LPTHREAD_START_ROUTINE thread_fn;
static jmp_buf thread_slept;
static int threads_made;
static HANDLE CreateThread(void *attr, size_t stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id) {
    (void)attr, (void)stack, (void)arg, (void)flags, (void)id;
    thread_fn = fn, threads_made++;
    return (HANDLE)&thread_fn;
}
static int CloseHandle(HANDLE h) { (void)h; return 1; }
static void Sleep(DWORD ms) { (void)ms; longjmp(thread_slept, 1); }
static void thread_turn(void) {
    if (thread_fn && !setjmp(thread_slept)) thread_fn(NULL);
}
void hos_host_thread_register_self(const char *name) { (void)name; }
static char events[1024];
static int there[XUSER_MAX_COUNT], asked[XUSER_MAX_COUNT], no_battery_call, sdl_state = -1, sdl_has;
static BYTE battery_type = 3, battery_level = 3;   /* (NiMH, full) */
static DWORD fake_state(DWORD p, XINPUT_STATE *s) {
    memset(s, 0, sizeof *s);
    return there[p] ? ERROR_SUCCESS : 1167;   /* (ERROR_DEVICE_NOT_CONNECTED) */
}
static DWORD fake_battery(DWORD p, BYTE device, BYTE *info) {
    CHECK(device == 0 && there[p]);   /* (BATTERY_DEVTYPE_GAMEPAD, and only of a pad that answers) */
    asked[p]++;
    info[0] = battery_type, info[1] = battery_level;
    return ERROR_SUCCESS;
}
static HMODULE LoadLibraryA(const char *name) { return !strcmp(name, "xinput1_4.dll") ? (HMODULE)events : NULL; }
static HMODULE LoadLibraryExA(const char *name, void *file, DWORD flags) { (void)file, (void)flags; return LoadLibraryA(name); }
static void *GetProcAddress(HMODULE m, const char *name) {
    (void)m;
    if (!strcmp(name, "XInputGetState")) return (void *)fake_state;
    if (!strcmp(name, "XInputGetBatteryInformation")) return no_battery_call ? NULL : (void *)fake_battery;
    return NULL;
}
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static void AcquireSRWLockShared(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockShared(SRWLOCK *p) { (void)p; }
static void AcquireSRWLockExclusive(SRWLOCK *p) { (void)p; }
static void ReleaseSRWLockExclusive(SRWLOCK *p) { (void)p; }
static void hos_log(const char *format, ...) { (void)format; }
static int64_t now_ns = 1000000000LL;
static int64_t hos_now_ns(void) { return now_ns; }
int rx_option(int id, int otherwise) { return id == 11 || id == 16 || id == 17 ? 0 : otherwise; }
int hos_sdl_pads(uint64_t *buttons, int32_t stick[4], int *deck_builtin_input) {
    (void)buttons, (void)stick, (void)deck_builtin_input;
    return sdl_has;
}
int hos_sdl_pads_state(void) { return sdl_state; }
static void player_used(void) {}
static void binds_load(void) {}
static SRWLOCK pad_bind_lock = SRWLOCK_INIT;
static int pad_bind[HOS_KEY_N][2] = {[HOS_KEY_TOGGLE_HUD] = {-1, -1}};
static int sampled_pad(int i, int k) { return pad_bind[i][k]; }
static LONG hud_bind_generation;
static uint64_t oc_consumed_pads;
static int sprint_now;   /* (Sprint's gamepad input, read with the pads: tests/test_sprint.py) */
enum { SPRINT_KEY = 1, SPRINT_PAD = 2, SPRINT_L3 = 4 };   /* (nn_hid.c's) */
static int sprint_read(void) { return sprint_now; }
static void say(const char *what, int slot, int value) {
    snprintf(events + strlen(events), sizeof events - strlen(events), "%s %d %d;", what, slot + 1, value);
}
int hos_pad_notice_on(void) { return 1; }
void hos_pad_opened(int reader, int slot, const char *name, int family, int at_start, int quiet) {
    char want[32];
    snprintf(want, sizeof want, "XInput controller %d", slot + 1);
    CHECK(reader == PAD_READER_XINPUT && !strcmp(name, want) && family == PAD_FAMILY_XBOX && !quiet);
    say("opened", slot, at_start);
}
void hos_pad_power(int reader, int slot, PadBattery b) {
    CHECK(reader == PAD_READER_XINPUT);
    say("power", slot, b.power == PAD_POWER_BATTERY ? b.step : -b.power - 10);
}
void hos_pad_closed(int reader, int slot) {
    CHECK(reader == PAD_READER_XINPUT);
    say("closed", slot, 0);
}
"""
XINPUT_MAIN = r"""
/* the game reads its pads for a while, every 16 ms (past pads_read's 2 ms cache), and XInput's thread has a turn after
   each read (it reads only while pads_read wanted XInput's pads in the last 100 ms) */
static void play(int ms) {
    for (int t = 0; t < ms; t += 16) {
        uint64_t buttons = 0;
        int32_t stick[4] = {0};
        now_ns += 16000000;
        pads_read(&buttons, stick, NULL);
        thread_turn();
    }
}
/* ... until something is said, ms at most (a pad that did not answer is asked again only after a second) */
static void play_until_said(int ms) {
    for (int t = 0; t < ms && !events[0]; t += 16) play(16);
}
#define SAID(text) (!strcmp(events, text))
int main(int argc, char **argv) {
    for (int i = 0; i < HOS_SW_N; i++) pad_bind[i][0] = pad_default[i], pad_bind[i][1] = -1;
    if (argc > 1 && !strcmp(argv[1], "sdl")) {   /* SDL's controller support starting, then running: XInput's pads are SDL's to report */
        sdl_state = 0;
        there[0] = 1;
        play(3000);
        sdl_state = 1;
        play(3000);
        sdl_has = 1;
        play(3000);
        sdl_has = 0, there[0] = 0;
        play(3000);
        CHECK(!events[0] && !asked[0]);
        CHECK(threads_made == 1);   /* (XInput's thread, made once: at the first read that wanted its pads) */
        puts("ok: XInput: nothing reported while SDL's controller support starts or runs");
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "9.1.0")) {   /* an XInput without the battery call: its pad reads as unknown, and is still opened and closed */
        no_battery_call = 1;
        there[0] = 1;
        play(7000);
        CHECK(SAID("opened 1 1;power 1 -10;power 1 -10;") && !asked[0]);   /* (-PAD_POWER_UNKNOWN - 10) */
        there[0] = 0;
        play(2000);
        CHECK(SAID("opened 1 1;power 1 -10;power 1 -10;closed 1 0;"));
        puts("ok: XInput without the battery call: opened, read as unknown, closed");
        return 0;
    }
    /* SDL's controller support is not there. The pad of the first pass was there at the start: opened so, and its
       battery read at once, then every 5 s */
    there[0] = 1;
    play(100);
    CHECK(SAID("opened 1 1;power 1 3;") && asked[0] == 1);
    play(4800);
    CHECK(asked[0] == 1);            /* (not with every read) */
    play(300);
    CHECK(SAID("opened 1 1;power 1 3;power 1 3;") && asked[0] == 2);
    /* it runs low, and then it goes: closed, once */
    events[0] = 0;
    battery_level = 1;
    play(5100);
    CHECK(SAID("power 1 1;"));
    there[0] = 0;
    play(4000);
    CHECK(SAID("power 1 1;closed 1 0;"));
    /* it comes back on a cable, the game running: opened as not there at the start, read at once */
    events[0] = 0;
    battery_type = 1;
    there[0] = 1;
    play_until_said(1100);
    CHECK(SAID("opened 1 0;power 1 -13;"));   /* (-PAD_POWER_WIRED - 10) */
    /* a second pad: its own slot */
    events[0] = 0;
    battery_type = 2, battery_level = 0;
    there[1] = 1;
    play_until_said(1100);
    CHECK(SAID("opened 2 0;power 2 0;") && asked[1] == 1);
    CHECK(threads_made == 1);
    puts("ok: XInput's pads when SDL is not there: opened, their battery every 5 s, closed once");
    return 0;
}
"""

# (where windows.h is not the system's: what pad_battery.c takes from it, for a fixture with one thread)
WINDOWS_STUB = """typedef int SRWLOCK;
typedef long LONG;
#define SRWLOCK_INIT 0
#define AcquireSRWLockExclusive(l) ((void)(l))
#define ReleaseSRWLockExclusive(l) ((void)(l))
#define AcquireSRWLockShared(l) ((void)(l))
#define ReleaseSRWLockShared(l) ((void)(l))
static inline LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static inline LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { LONG o = *p; if (o == c) *p = v; return o; }
"""

TEXTS = ("Controller battery low", "Controller battery very low", "Controller disconnected", "Controller connected",
         "%s: its battery was low")


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120, **kw)
    if r.returncode:
        raise SystemExit("FAIL: %s\n%s%s" % (" ".join(map(str, cmd)), r.stdout, r.stderr))
    return r.stdout


def code(text):
    """C without its comments (they hold ; and ,)"""
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def need(ok, what):
    if not ok:
        raise SystemExit("FAIL: " + what)


def wiring():
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    need(int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 46,
         "vk_api.h: MkwVkHost has pad_notice without MKWVK_API_VERSION 46 or later (45 was the Windows Vulkan loader's)")
    # (host/rx_backend.c fills MkwVkHost by position: a member's place in the struct is its function's in vk_host)
    decls = [d.strip() for d in code(between(api, "typedef struct MkwVkHost {", "} MkwVkHost;")).split("{", 1)[1].split(";")]
    fields = [re.search(r"\(\*(\w+)\)", d).group(1) if "(*" in d else d.split()[-1] for d in decls if d]
    # (an entry that is a function on one system and NULL on the others is one entry: its #if's first branch)
    entries = re.sub(r"(?m)^#else\n(?:.*\n)*?#endif\n", "", code(between(backend, "static const MkwVkHost vk_host = {", "};")))
    table = [v.strip() for v in re.sub(r"(?m)^#.*$", "", entries).split("{", 1)[1].split(",")]
    table = [v for v in table if v]
    need(len(table) == len(fields), "rx_backend.c: vk_host has %d entries for MkwVkHost's %d" % (len(table), len(fields)))
    for member, function in (("pad_notice", "hos_pad_notice"), ("pad_status", "hos_pad_status")):
        need(member in fields, "vk_api.h: MkwVkHost has no %s" % member)
        need(table[fields.index(member)] == function, "rx_backend.c: %s is not at %s's place" % (function, member))
    need(fields[-2:] == ["pad_notice", "pad_status"], "vk_api.h: pad_notice and pad_status are not MkwVkHost's last members")

    pad = (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
    poll = block(pad, "static void pads_poll(void) {")
    scan = block(poll, "if (now >= next_scan) {")
    # (in the block that says it gone, before the pad is closed for SDL; other parts' own lines may come between)
    need(re.search(r'disconnected \(SDL\)"[^\n]*\n(?:[^\n{}]*\n){0,3}?\s*hos_pad_closed\(PAD_READER_SDL, i\);', scan),
         "pad_sdl.c: a pad that disconnects is not reported closed")
    need(re.search(r"hos_pad_opened\(PAD_READER_SDL, slot, hos_sdl_pad_name\(gc\),\s*pad_battery_family\(hos_sdl_load\(\), "
                   r"hos_sdl_pad_type\(gc\)\), start_scans > 0,", scan),
         "pad_sdl.c: a pad opened is not reported, with its family and whether the first scans found it")
    need("hos_sdl_pad_power(pads[i].gc, &state, &percent)" in scan and
         "hos_pad_power(PAD_READER_SDL, i, by == 3 ? pad_battery_sdl3(state, percent) : pad_battery_sdl2(state));" in scan,
         "pad_sdl.c: the scan does not report each open pad's battery")
    need(scan.rstrip("} \n").endswith("if (start_scans > 0) start_scans--;"), "pad_sdl.c: the first scans are not counted down with the scan")
    need(re.search(r"pads\[i\]\.motion_only = motion_only;\s*hos_pad_quiet\(PAD_READER_SDL, i, motion_only\);", poll),
         "pad_sdl.c: a pad found to be another's second face (or one of its own again) is not reported")
    # (whether SDL's controller support runs, kept for nn_hid.c: set as it starts, on whichever thread owns SDL (pads_step),
    # and not when the pads are stopped at the exit; -1 where the library is missing or too old)
    step = block(pad, "static int pads_step(int state) {")
    need(len(re.findall(r"InterlockedExchange\(&pads_state, -1\)", pad)) >= 2 and
         re.search(r"if \(InterlockedCompareExchange\(&pads_stopped, 0, 0\)\) state = -1;\s*if \(!state\) \{\s*"
                   r"state = pads_start\(\) \? 1 : -1;\s*(?:/\*.*?\*/\s*)?InterlockedExchange\(&pads_state, state\);", step, re.S) and
         "pads_step(" in block(pad, "static DWORD WINAPI pad_main(void *arg) {") and "pads_step(" in block(pad, "void hos_sdl_pads_pump(void) {"),
         "pad_sdl.c: whether SDL's controller support runs is not kept for nn_hid.c (hos_sdl_pads_state)")

    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    record = block(menu, "void menu_record(VkCommandBuffer cmd, uint32_t index, uint32_t w, uint32_t h, int colour_vision) {")
    need("host->pad_notice(&pad_notice)" in record, "vk_menu.cpp: menu_record does not ask for the notice")
    need(re.search(r"if \(!start && !fps && !open && !notice && !status\) \{", record),
         "vk_menu.cpp: with nothing else showing, a notice or the controller's line is not drawn (the early return does not "
         "know of it)")
    need("if (notice) draw_pad_notice(c, pad_notice, open);" in record, "vk_menu.cpp: the notice is not drawn")
    image = block(menu, "void menu_record_image(VkCommandBuffer cmd, VkImage image, VkImageView view, uint32_t w, uint32_t h) {")
    need("host->pad_notice(&pad_notice)" in image and "if (notice) draw_pad_notice(c, pad_notice, open);" in image,
         "vk_menu.cpp: the headless shots do not draw the notice")
    draw = block(menu, "void draw_pad_notice(ui::Ctx& c, const MkwVkPadNotice& n, bool under_banner) {")
    for text in TEXTS:
        need('"%s"' % text in draw, "vk_menu.cpp: draw_pad_notice has no %r" % text)
    need("utf8_drop_last(name)" in draw, "vk_menu.cpp: a long name is not cut a whole character at a time")
    # (the box as ui::box: the Menu theme's colours, and its corners, round in Modern dark)
    need("ui::kRound * 1.5f * s" in draw and "ui::alpha(ui::kBox, fade), round)" in draw and
         "ui::alpha(ui::kBoxEdge, fade), round, 1.5f * s)" in draw,
         "vk_menu.cpp: the notice's box does not take the Menu theme's corners (ui::box's)")
    # (the controller's name and battery: on the game's own pause menu, so asked for while the Insert menu is not over it, and
    # by no screen of the Insert menu)
    need("const bool status = !open && !start && host && host->pad_status && host->pad_status(&pad_status);" in record and
         "if (status) draw_pad_status(c, pad_status);" in record,
         "vk_menu.cpp: menu_record does not draw the controller's name and battery on the game's menu")
    need("const bool status = !open && host && host->pad_status && host->pad_status(&pad_status);" in image and
         "if (!open && !fps && !notice && !status) return;" in image and "if (status) draw_pad_status(c, pad_status);" in image,
         "vk_menu.cpp: the headless shots do not draw the controller's name and battery")
    need(menu.count("host->pad_status(") == 2, "vk_menu.cpp: the controller's status is asked for somewhere else too")
    status = block(menu, "void draw_pad_status(ui::Ctx& c, const MkwVkPadStatus& st) {")
    need("st.unit * c.h" in status and "st.x * c.w" in status and "st.y * c.h" in status and "utf8_drop_last(name)" in status,
         "vk_menu.cpp: the controller's line is not drawn where and as large as the host says, or cuts a name inside a character")
    i18n = (ROOT / "gpu/vk/menu_i18n.h").read_text(encoding="utf-8")
    tables = re.findall(r"inline constexpr Entry (k\w+)\[\] = \{\n(.*?)\n\};", i18n, re.S)
    need(len(tables) >= 13, "menu_i18n.h: its tables were not found")
    for name, body in tables:
        for text in TEXTS:
            need('    {"%s", "' % text in body, "menu_i18n.h: %s has no %r" % (name, text))
    print("ok: the wiring: the interface, the host's table, SDL's scan, the drawing, the game's menu's line and the texts")


def utf8_cut(cc, flags, tmp, exe):
    """vk_menu.cpp's utf8_drop_last, as it is: a whole character each time"""
    menu = (ROOT / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    src = r'''#include <cstdio>
#include <string>
''' + block(menu, "void utf8_drop_last(std::string& t) {") + r'''
int main() {
    std::string t = "a\xC3\xA9\xE3\x81\x82\xF0\x9F\x8E\xAE";   // (a, e acute, hiragana a, a game pad: 1, 2, 3 and 4 bytes)
    const char* const want[] = {"a\xC3\xA9\xE3\x81\x82", "a\xC3\xA9", "a", "", ""};
    for (const char* w : want) {
        utf8_drop_last(t);
        if (t != w) { std::fprintf(stderr, "FAIL: left %zu bytes, wanted %zu\n", t.size(), std::string(w).size()); return 1; }
    }
    std::puts("ok: a long name loses a whole character at a time");
}
'''
    (tmp / "utf8.cpp").write_text(src, encoding="utf-8")
    cxx = {"gcc": "g++", "cc": "c++", "clang": "clang++"}.get(Path(cc).name, cc)
    run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(tmp / "utf8.cpp"), "-o", str(tmp / ("utf8" + exe))])
    print(run([str(tmp / ("utf8" + exe))]).strip())


def xinput(cc, flags, tmp, exe):
    hid = (ROOT / "host/nn_hid.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    state = between(hid, "static volatile LONG pad_raw_now;", "uint32_t hos_pad_raw(")
    source = "\n".join((
        block(api, "enum { HOS_SW_A") + ";", block(api, "enum { HOS_PAD_SOUTH") + ";",
        block(api, "enum { HOS_KEY_MOVE_UP") + ";",
        re.search(r"^enum \{ HOS_PAD_TOUCHPAD = \d+ \};", api, re.M).group(0),
        XINPUT_PRELUDE,
        re.search(r"^typedef DWORD\(WINAPI \*XInputGetBatteryFn\)\(DWORD, BYTE, BYTE \*\);\nstatic XInputGetBatteryFn xinput_battery;$",
                  hid, re.M).group(0),
        block(hid, "static const signed char pad_default[HOS_SW_N] =") + ";",
        block(hid, "static void stick_max("), block(hid, "static uint64_t hud_pad_mask("),
        block(hid, "static uint64_t bound_pad_buttons("),
        "static volatile LONG pad_raw_now;" + state, block(hid, "static int pad_sprint_down("),
        block(hid, "void hos_filter_stick("),
        # (the XInput code before pads_read: its reading, its thread's function and what pads_read takes from it)
        hid[hid.index("static volatile int xinput_pads_now;"):hid.index("static void pads_read(")],
        block(hid, "static void pads_read("), XINPUT_MAIN))
    (tmp / "xinput.c").write_text(source, encoding="utf-8")
    env_on = str(ROOT / "gpu/vk/compat/longshot_env.h")
    # (the state cut with pads_read holds what read_input uses too: unused here)
    run([cc, *flags, "-Wno-unused-function", "-Wno-unused-variable", "-include", env_on, "-I", str(ROOT / "host"),
         str(tmp / "xinput.c"), "-o", str(tmp / ("xinput" + exe))])
    env = {k: v for k, v in os.environ.items() if k != "HOS_XINPUT"}
    for mode in ((), ("sdl",), ("9.1.0",)):
        print(run([str(tmp / ("xinput" + exe)), *mode], env=env).strip())


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror"]
    exe = ".exe" if os.name == "nt" else ""
    with tempfile.TemporaryDirectory(prefix="longshot-pad-battery-") as d:
        tmp = Path(d)
        (tmp / "rules.c").write_text(RULES, encoding="utf-8")
        run([a.cc, *flags, "-I", str(ROOT / "host"), str(tmp / "rules.c"), "-o", str(tmp / ("rules" + exe))])
        print(run([str(tmp / ("rules" + exe))]).strip())

        (tmp / "notice.c").write_text(NOTICE, encoding="utf-8")
        stub = []
        if os.name != "nt":
            (tmp / "stub").mkdir()
            (tmp / "stub" / "windows.h").write_text(WINDOWS_STUB, encoding="utf-8")
            stub = ["-I", str(tmp / "stub")]
        run([a.cc, *flags, *stub, "-I", str(ROOT / "host"), "-I", str(ROOT / "gpu/vk"), str(ROOT / "host/pad_battery.c"),
             str(tmp / "notice.c"), "-o", str(tmp / ("notice" + exe))])
        env = {k: v for k, v in os.environ.items() if k not in ("HOS_PAD_NOTICE", "HOS_PAD_BATTERY_TEST")}
        notice = str(tmp / ("notice" + exe))
        print(run([notice], env=env).strip())
        print(run([notice, "off"], env=dict(env, HOS_PAD_NOTICE="off")).strip())
        run([notice, "off"], env=dict(env, HOS_PAD_NOTICE=""))   # (set and empty is off too, as for every switch)
        print(run([notice, "test"], env=dict(env, HOS_PAD_BATTERY_TEST="8")).strip())
        print(run([notice, "testxbox"], env=dict(env, HOS_PAD_BATTERY_TEST="40,xbox")).strip())
        print(run([notice, "testplugged"], env=dict(env, HOS_PAD_BATTERY_TEST="5,plugged")).strip())
        print(run([notice, "nottest"], env=dict(env, HOS_PAD_BATTERY_TEST="off")).strip())

        sdl = (ROOT / "host/hos_sdl.c").read_text(encoding="utf-8")
        state = sdl[sdl.index("static struct {"):sdl.index("} f;") + len("} f;")]
        (tmp / "sdl.c").write_text(SDL_PRELUDE + state + "\n" + block(sdl, "static int get_all(") + "\n" +
                                   block(sdl, "int hos_sdl_pad_power(") + "\n" + SDL_FIXTURE, encoding="utf-8")
        run([a.cc, *flags, str(tmp / "sdl.c"), "-o", str(tmp / ("sdl" + exe))])
        print(run([str(tmp / ("sdl" + exe))]).strip())
        xinput(a.cc, flags, tmp, exe)
        utf8_cut(a.cc, flags, tmp, exe)
    wiring()


if __name__ == "__main__":
    main()
