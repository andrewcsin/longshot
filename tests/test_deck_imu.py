"""The Steam Deck's motion sensors, turned on when Steam left them off (host/pad_sdl.c deck_imu_poll, in motion_poll).

Started from Steam in Game Mode, with no gyro binding in the game's Steam Input layout, Steam keeps the Deck's motion
sensors (its IMU) off, and turns them off again whenever its overlay closes; SDL's Steam Deck driver never turns them
on. The Deck's built-in controls, opened for their motion beside Steam Input's pad, then read the very same
accelerometer and gyroscope values for good, and the frozen-gyroscope rule turned SDL's sensors off and on every few
seconds, which does not reach the Deck (dozens of `stopped changing` lines in a few minutes, and no aiming).

host/pad_sdl.c's motion_poll, from the sensors' read to the end of the frozen-gyroscope rule, and deck_imu_poll are cut
from the source and compiled with stand-ins for SDL, its HID calls and the log, then driven with a pad every 4 ms:

- the Deck's built-in controls, motion only, both sensors frozen: the IMU-mode feature report (report 0, SET_SETTINGS
  0x87, length 3, IMU_MODE 0x30 = 0x0018: raw accelerometer and gyroscope), padded to the 65 bytes SDL's driver sends,
  is written to the pad's own HID device within about a second, again at most once a second while they stay frozen,
  and the log says so once; no off/on re-arm of SDL's sensors meanwhile;
- once the sensors move again: no more writes, and one line saying they were off and are on; frozen again (the
  overlay closed): written again, and the second recovery is a debug line;
- the sensors moving from the start (a Deck at rest: the gyroscope at exactly 0, the accelerometer by its last bit):
  nothing written, and no re-arm either (turning SDL's sensors off and on cannot reach the Deck's);
- another maker's pad, the Deck's controls with no Steam Input pad open, and HOS_DECK_IMU=0: nothing written, the
  frozen-gyroscope rule as before;
- the HID device not opening, or the write failing: one warning with the reason, still at most one try a second;
- ten writes and still frozen: one warning that they stay off;
- host/steam_pads.h's steam_pads_is_deck tells the Deck's built-in controls (0x28de/0x1205) from Valve's other pads.

python -I -B tests/test_deck_imu.py [--cc clang]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "steam_pads.h"
#include "../gpu/vk/compat/longshot_env.h"
enum { HOS_SDL_SENSOR_ACCEL = 1, HOS_SDL_SENSOR_GYRO = 2 };
enum { HOS_LOG_ERROR, HOS_LOG_WARN, HOS_LOG_INFO, HOS_LOG_DEBUG, HOS_LOG_TRACE };
static struct {
    void *gc;
    int motion_on, deck, motion_only;
    struct { float a[3], g[3]; int64_t same_ns, next_ns; int tries, ons; unsigned char said, warned; } imu;
} pads[2];
static float cur_a[3], cur_g[3];
static int offs, open_ok = 1, write_ok = 1;
static int writes, opens, closes, bad_bytes, bad_path;
static int64_t write_at[64];
static int64_t now_ns;
static char logged[16384];
static const unsigned char want[65] = {0x00, 0x87, 0x03, 0x30, 0x18, 0x00};
static void log_line(int level, const char *fmt, va_list ap) {
    size_t n = strlen(logged);
    snprintf(logged + n, sizeof logged - n, "%s", level == HOS_LOG_WARN ? "[warn] " : level == HOS_LOG_DEBUG ? "[debug] " : "");
    n = strlen(logged);
    vsnprintf(logged + n, sizeof logged - n, fmt, ap);
    strncat(logged, "\n", sizeof logged - strlen(logged) - 1);
}
static void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_line(HOS_LOG_INFO, fmt, ap); va_end(ap); }
static void hos_log_at(int level, const char *fmt, ...) { va_list ap; va_start(ap, fmt); log_line(level, fmt, ap); va_end(ap); }
static const char *hos_sdl_pad_name(void *gc) { return gc == &pads[0] ? "Steam Deck Controller" : "DualSense Wireless Controller"; }
static const char *hos_sdl_error(void) { return "Permission denied"; }
static int hos_sdl_pad_sensor(void *gc, int type, float *data, int n) {
    (void)gc;
    memcpy(data, type == HOS_SDL_SENSOR_ACCEL ? cur_a : cur_g, sizeof(float) * (size_t)n);
    return 1;
}
static int hos_sdl_pad_sensor_enable(void *gc, int type, int on) { (void)gc, (void)type; if (!on) offs++; return 1; }
static const char *hos_sdl_pad_path(void *gc) { return gc == &pads[0] ? "/dev/hidraw3" : "/dev/hidraw7"; }
static int hid_handle;
static void *hos_sdl_hid_open(const char *path) {
    opens++;
    if (!path || strcmp(path, "/dev/hidraw3")) bad_path++;
    return open_ok ? &hid_handle : NULL;
}
static int hos_sdl_hid_feature(void *hid, const void *data, int size) {
    if (hid != &hid_handle) return -1;
    if (size != (int)sizeof want || memcmp(data, want, sizeof want)) bad_bytes++;
    if (writes < 64) write_at[writes] = now_ns;
    writes++;
    return write_ok ? size : -1;
}
static void hos_sdl_hid_close(void *hid) { if (hid == &hid_handle) closes++; }
DECK_IMU_POLL
static void poll_once(int64_t now, int pick) {
    now_ns = now;
MOTION_SEGMENT
}
#define MS 1000000LL
static int failed;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); failed = 1; } } while (0)
static int count(const char *needle) {
    int n = 0;
    for (const char *p = logged; (p = strstr(p, needle)); p++) n++;
    return n;
}
static int64_t t = 1000 * MS;
/* ms of polls every 4 ms; frozen: both sensors the same each poll (an IMU that is off reads zeros); else the
   accelerometer moves by its last bit and the gyroscope reads exactly 0, as a Deck at rest */
static void run(int pick, int ms, int frozen) {
    static int k;
    for (int64_t end = t + ms * MS; t < end; t += 4 * MS) {
        if (frozen) memset(cur_a, 0, sizeof cur_a), memset(cur_g, 0, sizeof cur_g);
        else {
            cur_a[0] = 0.01f, cur_a[1] = -8.63f + (float)(++k % 3) * 0.00048f, cur_a[2] = -3.53f;
            memset(cur_g, 0, sizeof cur_g);
        }
        poll_once(t, pick);
    }
}
static int min_gap_ms(void) {
    int64_t gap = 1000000 * MS;
    for (int i = 1; i < writes && i < 64; i++)
        if (write_at[i] - write_at[i - 1] < gap) gap = write_at[i] - write_at[i - 1];
    return (int)(gap / MS);
}
#define SAID_ON "turning them on"
#define SAID_BACK "the Steam Deck's motion sensors were off (Steam turns them off without a gyro binding): turned on"
#define REARM "turned off and on again"
int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "frozen";
    pads[0].gc = &pads[0], pads[0].motion_on = 1, pads[0].deck = 1, pads[0].motion_only = 1;
    pads[1].gc = &pads[1], pads[1].motion_on = 1;
    if (!strcmp(what, "frozen")) {
        /* frozen from the start, 10 s: the first write within about a second, then at most one a second */
        const int64_t from = t;
        run(0, 10000, 1);
        printf("frozen 10 s: %d writes (the first after %d ms, the closest two %d ms apart), %d re-arms; log:\n%s",
               writes, writes ? (int)((write_at[0] - from) / MS) : -1, writes > 1 ? min_gap_ms() : -1, count(REARM),
               logged);
        CHECK(writes >= 8 && writes <= 10);
        CHECK(writes && write_at[0] - from <= 1300 * MS);
        CHECK(min_gap_ms() >= 1000);
        CHECK(!bad_bytes && !bad_path && opens == closes);
        CHECK(count(SAID_ON) == 1 && count(SAID_BACK) == 0 && count("[warn]") == 0);
        CHECK(offs == 0 && count(REARM) == 0);
        /* they move again: no more writes, said once */
        const int w = writes;
        run(0, 5000, 0);
        printf("then moving 5 s: %d more writes\n", writes - w);
        CHECK(writes == w && count(SAID_BACK) == 1);
        /* frozen again (Steam's overlay closed), then moving: written again; this recovery is a debug line */
        run(0, 3000, 1);
        CHECK(writes > w);
        const int w2 = writes;
        run(0, 3000, 0);
        printf("frozen 3 s again, then moving 3 s: %d more writes; log:\n%s", writes - w, logged);
        CHECK(writes == w2 && count(SAID_BACK) == 1 && count("[debug]") == 1 && count(SAID_ON) == 1);
        CHECK(offs == 0 && count(REARM) == 0 && count("[warn]") == 0);
    } else if (!strcmp(what, "rest")) {
        /* a Deck at rest, its IMU on: nothing written, nothing re-armed */
        run(0, 20000, 0);
        printf("at rest 20 s: %d writes, %d re-arms\n", writes, count(REARM));
        CHECK(writes == 0 && opens == 0 && offs == 0 && count(REARM) == 0 && !logged[0]);
    } else if (!strcmp(what, "other") || !strcmp(what, "nostandin") || !strcmp(what, "off")) {
        /* another maker's pad; the Deck's with no Steam Input pad open; HOS_DECK_IMU=0: the rule as before */
        int pick = 0;
        if (!strcmp(what, "other")) pick = 1;
        if (!strcmp(what, "nostandin")) pads[0].motion_only = 0;
        run(pick, 10000, 1);
        printf("%s, frozen 10 s: %d writes, %d re-arms\n", what, writes, count(REARM));
        CHECK(writes == 0 && opens == 0);
        CHECK(offs > 0 && count(REARM) > 0 && count(SAID_ON) == 0);
    } else if (!strcmp(what, "noopen") || !strcmp(what, "nowrite")) {
        if (!strcmp(what, "noopen")) open_ok = 0;
        else write_ok = 0;
        run(0, 10000, 1);
        printf("%s, frozen 10 s: %d tries to open, %d writes; log:\n%s", what, opens, writes, logged);
        CHECK(opens >= 8 && opens <= 10);
        CHECK(open_ok ? closes == opens : closes == 0);
        CHECK(count("[warn]") == 1 && count("Permission denied") == 1 && count(SAID_ON) == 0);
        CHECK(offs == 0 && count(REARM) == 0);
    } else if (!strcmp(what, "stays")) {
        run(0, 15000, 1);
        printf("frozen 15 s, every write taken: %d writes; log:\n%s", writes, logged);
        CHECK(writes >= 10 && count("[warn]") == 1 && count("stay off") == 1);
        CHECK(offs == 0 && count(REARM) == 0);
    }
    CHECK(steam_pads_is_deck(0x28de, 0x1205) && !steam_pads_is_deck(0x28de, 0x1142) && !steam_pads_is_deck(0x054c, 0x1205));
    if (!failed) printf("ok: %s\n", what);
    return failed;
}
'''

CASES = [("frozen", None), ("rest", None), ("other", None), ("nostandin", None), ("off", "0"), ("noopen", None),
         ("nowrite", None), ("stays", None)]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host/pad_sdl.c").read_text(encoding="utf-8")
    segment = between(src, "    float a[3], g[3];\n", "    /* (the pad that had motion keeps")
    missing = []
    if "static int deck_imu_poll(" in src:
        fn = block(src, "static int deck_imu_poll(")
    else:
        fn = ""
        missing.append("host/pad_sdl.c has no deck_imu_poll: nothing turns the Steam Deck's motion sensors on")
    fixture = FIXTURE.replace("DECK_IMU_POLL", fn).replace("MOTION_SEGMENT", segment)
    if "steam_pads_is_deck(" not in (ROOT / "host/steam_pads.h").read_text(encoding="utf-8"):
        missing.append("host/steam_pads.h has no steam_pads_is_deck")
        fixture = fixture.replace('#include "steam_pads.h"', '#include "steam_pads.h"\n#define steam_pads_is_deck(v, p) 0')
        fixture = fixture.replace("    CHECK(steam_pads_is_deck", "    if (0) CHECK(steam_pads_is_deck")
    bad = []
    with tempfile.TemporaryDirectory() as d:
        c, exe = Path(d) / "deck_imu.c", Path(d) / "deck_imu.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Werror", "-Wno-unused-function", "-I", str(ROOT / "host"), "-o",
                        str(exe), str(c)], check=True)
        for name, imu in CASES:
            env = {k: v for k, v in os.environ.items() if k != "HOS_DECK_IMU"}
            if imu is not None:
                env["HOS_DECK_IMU"] = imu
            r = subprocess.run([str(exe), name], capture_output=True, text=True, env=env)
            print(r.stdout, end="")
            if r.returncode:
                print(r.stderr, end="")
                bad.append(name)
    for m in missing:
        print("FAIL:", m)
    if bad or missing:
        print("FAILED:", ", ".join(bad + ["source"] * bool(missing)))
        raise SystemExit(1)
    print("PASS: the Steam Deck's frozen motion sensors get the IMU-mode report, at most once a second, and only them")


if __name__ == "__main__":
    main()
