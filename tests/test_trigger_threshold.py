"""Where the triggers press is the player's: the Insert menu's "Trigger threshold" row (trigger_threshold in
longshot_options.ini), issue 3290.

An analog L2/R2 (ZL/ZR) presses the game's button at a fixed point of its travel: past 8000 of SDL's 32767, past 64 of
XInput's 255. A pad whose triggers read a little high, or a player who rests a finger on one, presses with barely a
touch; another player wants a long squeeze before the game sees ZL. The row says how far a trigger must be pulled, in
percent of its travel. The default, 25%, is the press point the game has always used. 0% presses at the slightest pull;
90%, the most, needs nearly a full one: its press point of 28800 of 32767 is about 878 of R2's 0 to 1000 pull, below
the Hookshot's squeeze to fire's deep point of 950 (PULL_DEEP in game-core's triggers.rs). The #2327 "has let go" rule
keeps its own bound, 8000: what counts as let go does not move with the press point.

The helpers are cut out of host/nn_hid.c, and trigger_pull with the poll's lines that turn a trigger's reading into
HOS_PAD_LTRIGGER and HOS_PAD_RTRIGGER out of host/pad_sdl.c; the XInput branch (xinput_poll) is cut out too, over a
stand-in XInput. Each is compiled and run, so the checks are the sources' own arithmetic:

- 25%: SDL 8000 does not press and 8001 does; XInput 64 does not and 65 does (the game's own press point, unchanged);
- 0%: 1 presses and 0 does not (both scales);
- 90%: SDL 28800 does not press and 28801 does; XInput 230 does not and 231 does;
- 10%: an SDL trigger reading 5000 presses, and the #2327 rest rule still lets it count: a pad whose trigger reads 5000
  for over a second has let go, so it presses after that second;
- -5, 91, 95, 100 and 150 clamp to 0% and 90%'s points (every one but -5 is past the row now: a clamp written only at
  100 would let 91 and 95 through);
- the row's cap is tied to the Hookshot: the top press point on R2's pull scale stays below PULL_DEEP, so squeeze to
  fire always crosses the press point before it fires;
- the row unset: the XInput path's own default (25%) presses LT at 65 with RT at 0, and RT at 65 with LT at 0, each
  alone, and a touch of 1 presses neither (a wrong default or the right trigger read from the left's byte shows here).

python -I -B tests/test_trigger_threshold.py [--cc gcc]   (CC, else gcc or clang)
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402
from compiler_command import compiler_command, parse_compiler  # noqa: E402
from area_settings import setting, abi_field  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
TOUCHPAD = "if (hos_sdl_pad_button(gc, BTN_TOUCHPAD)) b |= 1ULL << HOS_PAD_TOUCHPAD;"
XINPUT_STUBS = r'''#define WINAPI
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef long LONG;
typedef void *HMODULE;
typedef uint8_t BYTE;
#define ERROR_SUCCESS 0
#define XUSER_MAX_COUNT 4
enum { XINPUT_GAMEPAD_DPAD_UP = 1, XINPUT_GAMEPAD_DPAD_DOWN = 2, XINPUT_GAMEPAD_DPAD_LEFT = 4, XINPUT_GAMEPAD_DPAD_RIGHT = 8,
       XINPUT_GAMEPAD_START = 16, XINPUT_GAMEPAD_BACK = 32, XINPUT_GAMEPAD_LEFT_THUMB = 64, XINPUT_GAMEPAD_RIGHT_THUMB = 128,
       XINPUT_GAMEPAD_LEFT_SHOULDER = 256, XINPUT_GAMEPAD_RIGHT_SHOULDER = 512, XINPUT_GAMEPAD_A = 4096,
       XINPUT_GAMEPAD_B = 8192, XINPUT_GAMEPAD_X = 16384, XINPUT_GAMEPAD_Y = 32768 };
typedef struct { WORD wButtons; uint8_t bLeftTrigger, bRightTrigger; int16_t sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XINPUT_GAMEPAD;
typedef struct { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; } XINPUT_STATE;
typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);
static XInputGetStateFn xinput_get;
static HMODULE LoadLibraryA(const char *name) { (void)name; return NULL; }
static HMODULE LoadLibraryExA(const char *name, void *file, unsigned flags) { (void)name; (void)file; (void)flags; return NULL; }
static void *GetProcAddress(HMODULE m, const char *name) { (void)m; (void)name; return NULL; }
static volatile LONG xinput_pads_now;
static void hos_log(const char *format, ...) { (void)format; }
static int trigger_threshold = 25;   /* (the Insert menu's Trigger threshold: the fixtures below set it) */
static int trigger_threshold_set = 1;   /* (0: the row is not set, so HOS_SETTING answers its `otherwise`) */
static int setting_value(const char *field, int otherwise) {
    return trigger_threshold_set && !strcmp(field, "trigger_threshold") ? trigger_threshold : otherwise;
}
#define HOS_SETTING(field, otherwise) setting_value(#field, (otherwise))
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", help="the C compiler (a command with its arguments too); default $CC, else gcc or clang")
    a = p.parse_args()
    cc = parse_compiler(a.cc) if a.cc else compiler_command("CC", "gcc", "clang", "cc")
    hid = (ROOT / "host" / "nn_hid.c").read_text(encoding="utf-8")
    src = (ROOT / "host" / "pad_sdl.c").read_text(encoding="utf-8")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    settings = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")

    # (the game owns the setting: system/controls declares it, the host reads the game's snapshot)
    decl = setting("trigger_threshold")
    check(decl is not None and decl.get("type") == "slider" and decl.get("store") == "options",
          "system/controls (game/mods/controls/mod.toml) declares no trigger_threshold slider kept in the options file")
    check((decl.get("min"), decl.get("max"), decl.get("step"), decl.get("default"), decl.get("unit")) ==
          (0, 90, 5, 25, "%"), "the Trigger threshold row is not 0% to 90% in steps of 5, 25% by default")
    check(decl.get("presetExempt") is True and decl.get("stopsAtEnds") is True,
          "the row is not presetExempt and stopsAtEnds, as the Stick range row is")
    check("host" in decl.get("abi", []) and abi_field("trigger_threshold"),
          "the host cannot read trigger_threshold from the game's snapshot (abi host, game/settings_abi.h)")
    c_max = re.search(r"#define TRIGGER_THRESHOLD_MAX (\d+)", hid)
    check(c_max is not None and int(c_max.group(1)) == decl["max"],
          "host/nn_hid.c's TRIGGER_THRESHOLD_MAX and the Trigger threshold row's max differ")
    check("| | Trigger threshold | 0% to 90%, in steps of 5 | 25% |" in settings and "**Trigger threshold:**" in settings,
          "docs/user/graphics-and-controls.md has no Trigger threshold row and note")

    # (the cap stays below the Hookshot's squeeze to fire: the top press point, on R2's 0 to 1000 pull scale, is below
    #  PULL_DEEP, so a squeeze crosses the press point before it reaches the deep point)
    triggers = (ROOT / "game" / "crates" / "game-core" / "src" / "triggers.rs").read_text(encoding="utf-8")
    deep = re.search(r"const PULL_DEEP: u32 = (\d+);", triggers)
    check(deep is not None, "game-core's triggers.rs has no PULL_DEEP: the Hookshot's squeeze to fire deep point")
    top_press = int(c_max.group(1)) * 32000 // 100   # (the highest press point on SDL's 0 to 32767 axis)
    check(top_press * 1000 // 32767 < int(deep.group(1)),
          "the Trigger threshold's top press point is not below the Hookshot's squeeze to fire (PULL_DEEP)")

    # (the two scales: SDL's trigger axis 0 to 32767, XInput's 0 to 255)
    # (the define and each helper cut on their own: the define need not sit directly above the SDL helper)
    helper_sdl = between(hid, "#define TRIGGER_THRESHOLD_MAX", "\n") + "\n" + block(hid, "int hos_trigger_pressed_sdl(")
    helper_xinput = block(hid, "int hos_trigger_pressed_xinput(")
    axes = between(src, "enum { AX_LX", ";") + ";"
    # (trigger_pull, its constants first, up to the poll)
    pull = between(src, "#define TRIGGER_REST_NS", "/* one poll: controllers plugged in or gone")
    # (the poll's lines after the touchpad's, up to the sticks': the triggers' bits)
    triggers = between(src, TOUCHPAD, "const int inv_x = HOS_SETTING(invert_camera_x, 0);")[len(TOUCHPAD):]
    fixture = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
''' + block(api, "enum { HOS_PAD_SOUTH") + ";\n" + XINPUT_STUBS + axes + r'''
#define LT (1ULL << HOS_PAD_LTRIGGER)
#define RT (1ULL << HOS_PAD_RTRIGGER)
enum { HOS_LOG_ERROR, HOS_LOG_WARN, HOS_LOG_INFO, HOS_LOG_DEBUG, HOS_LOG_TRACE };
''' + helper_sdl + helper_xinput + r'''
static void stick_max(int32_t stick[4], const int32_t v[4]) {
    for (int i = 0; i < 4; i++)
        if ((v[i] < 0 ? -v[i] : v[i]) > (stick[i] < 0 ? -stick[i] : stick[i])) stick[i] = v[i];
}
void hos_filter_stick(int16_t x, int16_t y, int zone, int32_t out[2]) {
    static const int32_t cut[6] = {7849, 1638, 3277, 4915, 6553, 9830};
    const int32_t a = x < -32767 ? -32767 : x, b = y < -32767 ? -32767 : y;
    const int32_t t = cut[(unsigned)zone < 6 ? zone : 0];
    const int active = a * a + b * b > t * t;
    out[0] = active ? a : 0;
    out[1] = active ? b : 0;
}
void hos_stick_range(int percent, int32_t v[4]) {
    (void)percent, (void)v;   /* (the sticks at rest here: the trigger checks do not need the range) */
}
''' + block(hid, "static int xinput_poll(") + r'''
static BYTE fake_lt, fake_rt;
static DWORD WINAPI fake_get(DWORD slot, XINPUT_STATE *s) {
    if (slot != 0) return 1;
    memset(s, 0, sizeof *s);
    s->Gamepad.bLeftTrigger = fake_lt, s->Gamepad.bRightTrigger = fake_rt;
    return ERROR_SUCCESS;
}
static uint64_t xinput_bits(void) {
    uint64_t raw = 0;
    int32_t s[4] = {0};
    xinput_poll(1000000000LL, &raw, s);
    return raw;
}
static struct {
    void *gc;
    unsigned rested;
    signed char held[4];
    int64_t opened_ns;
    int64_t trig_held_ns[2];
    int64_t trig_rest_ns[2];
    uint8_t trig_said, trig_changes[2];
} pads[1];
static int16_t axis[AX_RT + 1];
static int16_t hos_sdl_pad_axis(void *gc, int a) { (void)gc; return axis[a]; }
static const char *hos_sdl_pad_name(void *gc) { (void)gc; return "Retro Controller"; }
static char dbg[32][256];
static int dbg_n;
static void hos_log_at(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (level == HOS_LOG_DEBUG && dbg_n < 32) vsnprintf(dbg[dbg_n], sizeof dbg[0], fmt, ap);
    dbg_n += level == HOS_LOG_DEBUG;
    va_end(ap);
}
''' + pull + r'''
static int64_t clock_ns = 1000000000LL;
/* one poll of pad 0 with its triggers at lt and rt, 4 ms after the last: the trigger bits it gives */
static uint64_t poll(int lt, int rt) {
    const int i = 0;
    void *gc = NULL;
    uint64_t b = 0;
    const int64_t now = clock_ns;
    clock_ns += 4000000;
    axis[AX_LT] = (int16_t)lt, axis[AX_RT] = (int16_t)rt;
''' + triggers + r'''
    (void)i, (void)gc, (void)now;
    return b;
}
/* polls for ms milliseconds at lt and rt: the last poll's bits */
static uint64_t hold(int lt, int rt, int ms) {
    uint64_t b = 0;
    for (int n = 0; n < ms / 4; n++) b = poll(lt, rt);
    return b;
}
static void open_pad(void) {
    memset(pads, 0, sizeof pads);
    pads[0].opened_ns = clock_ns;
    dbg_n = 0;
}
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
''' + r'''
int main(void) {
    xinput_get = fake_get;
    /* (25%, the game's own press point: unchanged) */
    CHECK(hos_trigger_pressed_sdl(25, 8000) == 0 && hos_trigger_pressed_sdl(25, 8001) == 1);
    CHECK(hos_trigger_pressed_xinput(25, 64) == 0 && hos_trigger_pressed_xinput(25, 65) == 1);
    /* 0%: the slightest pull */
    CHECK(hos_trigger_pressed_sdl(0, 0) == 0 && hos_trigger_pressed_sdl(0, 1) == 1);
    CHECK(hos_trigger_pressed_xinput(0, 0) == 0 && hos_trigger_pressed_xinput(0, 1) == 1);
    /* 90%: the most, nearly a full pull */
    CHECK(hos_trigger_pressed_sdl(90, 28800) == 0 && hos_trigger_pressed_sdl(90, 28801) == 1);
    CHECK(hos_trigger_pressed_xinput(90, 230) == 0 && hos_trigger_pressed_xinput(90, 231) == 1);
    /* 10% */
    CHECK(hos_trigger_pressed_sdl(10, 3200) == 0 && hos_trigger_pressed_sdl(10, 3201) == 1);
    CHECK(hos_trigger_pressed_xinput(10, 25) == 0 && hos_trigger_pressed_xinput(10, 26) == 1);
    /* a setting outside the row's range clamps to its ends: -5 to 0, 100 and 150 to 90 */
    CHECK(hos_trigger_pressed_sdl(-5, 0) == 0 && hos_trigger_pressed_sdl(-5, 1) == 1);
    CHECK(hos_trigger_pressed_xinput(-5, 0) == 0 && hos_trigger_pressed_xinput(-5, 1) == 1);
    CHECK(hos_trigger_pressed_sdl(100, 28800) == 0 && hos_trigger_pressed_sdl(100, 28801) == 1);
    CHECK(hos_trigger_pressed_sdl(150, 28800) == 0 && hos_trigger_pressed_sdl(150, 28801) == 1);
    CHECK(hos_trigger_pressed_xinput(100, 230) == 0 && hos_trigger_pressed_xinput(100, 231) == 1);
    CHECK(hos_trigger_pressed_xinput(150, 230) == 0 && hos_trigger_pressed_xinput(150, 231) == 1);
    /* 91 and 95 are past the row too: a clamp written only at 100 would let them through (a case at 100 cannot see it) */
    CHECK(hos_trigger_pressed_sdl(91, 28800) == 0 && hos_trigger_pressed_sdl(91, 28801) == 1);
    CHECK(hos_trigger_pressed_sdl(95, 28800) == 0 && hos_trigger_pressed_sdl(95, 28801) == 1);
    CHECK(hos_trigger_pressed_xinput(91, 230) == 0 && hos_trigger_pressed_xinput(91, 231) == 1);
    CHECK(hos_trigger_pressed_xinput(95, 230) == 0 && hos_trigger_pressed_xinput(95, 231) == 1);

    /* the SDL path: trigger_pull and the press check its poll makes, at 25% */
    trigger_threshold = 25;
    open_pad();
    CHECK(hold(8000, 8000, 1100) == 0);
    CHECK(poll(8000, 8001) == RT);
    CHECK(poll(8001, 8000) == LT);
    /* 10%: 5000 is still a let-go reading for #2327's rest rule (its bound stays 8000), so it counts after a second,
       and then presses */
    trigger_threshold = 10;
    open_pad();
    CHECK(hold(5000, 5000, 900) == 0);           /* (inside the rest second: not counted yet) */
    CHECK(hold(5000, 5000, 200) == (LT | RT));   /* (counted as let go, and past 10%) */
    /* the same pad under the default does not press: 5000 is let go and below 8000 */
    trigger_threshold = 25;
    open_pad();
    CHECK(hold(5000, 5000, 1200) == 0);
    /* 0% and 90% through the SDL path */
    trigger_threshold = 0;
    open_pad();
    CHECK(hold(1, 1, 1200) == (LT | RT));
    trigger_threshold = 90;
    open_pad();
    CHECK(hold(0, 0, 1100) == 0);                /* (let go: it counts) */
    CHECK(hold(28800, 28800, 100) == 0);
    CHECK(hold(28801, 28801, 100) == (LT | RT));

    /* the XInput path: xinput_poll's own branch */
    trigger_threshold = 25;
    fake_lt = fake_rt = 64;
    CHECK((xinput_bits() & (LT | RT)) == 0);
    fake_lt = fake_rt = 65;
    CHECK((xinput_bits() & (LT | RT)) == (LT | RT));
    trigger_threshold = 0;
    fake_lt = fake_rt = 0;
    CHECK((xinput_bits() & (LT | RT)) == 0);
    fake_lt = fake_rt = 1;
    CHECK((xinput_bits() & (LT | RT)) == (LT | RT));
    trigger_threshold = 90;
    fake_lt = fake_rt = 230;
    CHECK((xinput_bits() & (LT | RT)) == 0);
    fake_lt = fake_rt = 231;
    CHECK((xinput_bits() & (LT | RT)) == (LT | RT));
    trigger_threshold = 100;   /* (past the row: 90's points) */
    fake_lt = fake_rt = 230;
    CHECK((xinput_bits() & (LT | RT)) == 0);
    fake_lt = fake_rt = 231;
    CHECK((xinput_bits() & (LT | RT)) == (LT | RT));
    trigger_threshold = 150;
    fake_lt = fake_rt = 230;
    CHECK((xinput_bits() & (LT | RT)) == 0);
    fake_lt = fake_rt = 231;
    CHECK((xinput_bits() & (LT | RT)) == (LT | RT));
    /* the row not set: xinput_poll's own default (25%) and each trigger's own byte */
    trigger_threshold_set = 0;
    fake_lt = 65, fake_rt = 0;
    CHECK((xinput_bits() & (LT | RT)) == LT);
    fake_lt = 0, fake_rt = 65;
    CHECK((xinput_bits() & (LT | RT)) == RT);
    fake_lt = 1, fake_rt = 0;   /* (a touch: the default is 25, not 0) */
    CHECK((xinput_bits() & (LT | RT)) == 0);
    trigger_threshold_set = 1;
    printf("PASS: the triggers press at the Trigger threshold's share of their travel (0, 25, 90 and past the ends); "
           "#2327's rest bound still lets a real trigger count\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="trigger-threshold-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run(cc + ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                             str(c), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        sys.stdout.write(r.stdout)
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("test_trigger_threshold: failed")
    print("ok")


if __name__ == "__main__":
    main()
