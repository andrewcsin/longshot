"""Navi's turn above 60 fps (the hook site navi.turnHeading, game/oot_sites.c, game/oot_high_fps.h oot_navi_heading,
game/oot_high_fps.c hos_oot_navi_turn_heading; #2561).

Each frame f_808b5ff0 (the work of Navi's rotation module) turns her level heading toward its target by the frame's step,
then makes her rotation from it and her up vector, banked while she turns: right = up x heading, forward = right x up. The
second cross projects the heading onto up's plane, which swings it to the side a fixed angle a frame, whatever the step.
At 60 fps the turn outweighs the swing; above it the turn, scaled by the step, no longer does, so she hangs banked short of
her target, and an event that waits for her to face it runs to its own limit: reading a signpost's front (Kakariko's gate:
"Hyrule Field") right after its back showed the text box about 6 s late at 180 fps on main, and a small chest's award waits
the same way (dyst's finding, PR #2809, for mod-api). The site, after the turn and before the crosses, hands the host the
heading (s0-s2) and up (s8-s10); above a cap of 60 the host gives back a heading already in up's plane that has swung by the
step's part only, so the crosses keep it.

An authored f_808b5ff0 (a stand-in for the turn that leaves the turned level heading in s0-s2 and her up vector in s8-s10, the
site's hook as the lift lowers it (tests/sitehooks.py), then the two crosses) is compiled with the site's callback
(game/oot_sites.c) and the host's function cut from game/oot_high_fps.c; guest memory, the time object, the switches and the
log are stand-ins. Her bank is held as she was seen stuck (dyst's numbers: the heading 111.94 degrees, the target 34 degrees
off, pitch -9.76 and roll -14.54 degrees):
- at 90, 120, 144, 180 and 240 fps her heading after a second is within 1 degree of 60 fps's (9.5 to 30 degrees off before
  the fix);
- one frame at 120 fps gives a heading in up's plane, s0-s2's upper halves kept;
- at a cap of 60, on a frame of 1 step or longer, with no time object, a heading or up that is not finite, an up vector on its
  side, no level heading and HOS_FPS_NAVI=0, s0-s2 are the game's;
- the function without the hook, or with the site's flag off, compiled the same way fails the 144 fps check (the bug);
- the site is after f_808b5ff0+0x9f8 (ldurb w8, [x29, #-0x6c]), the words before the crosses' first multiply.
No game files or lifted function body are used.

python -I -B tests/test_navi_turn_step.py [--cc clang] [--cargo cargo]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{clang}", "--cargo", "{cargo}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402
from sitecheck import callback, site, slot  # noqa: E402
import sitehooks  # noqa: E402

TURN = "    test_turn(c);\n"


def turn_function(hook=""):
    """(an authored f_808b5ff0: the turn's stand-in, the site's hook after it, then the crosses)"""
    return ("void f_808b5ff0(Ctx *__restrict A64_NOESC c) {\n" + TURN + hook
            + "    test_crosses(c);\n}\n")


FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS   /* (getenv, with the Windows C runtime) */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "oot_high_fps.h"
#define A64_NOESC
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; uint8_t n, z, c, v; } Ctx;
static const uint64_t g_module_base = 0;
/* (guest memory: the game's time object's pointer at 0x84c9e890 -> 0x1800 -> 0x1900, its +0x10 the frame's step) */
static uint8_t mem[0x2000];
static uint8_t *guest(uint64_t a) {
    if (a == 0x84c9e890ULL) return mem + 0x200;
    return a < sizeof mem ? mem + a : mem;
}
#define GP(a) ((void *)guest(a))
#define G64(a) (*(uint64_t *)GP(a))
static void *hos_guest_range(uint64_t a, uint64_t n) { return a == 0x84c9e890ULL || a + n <= sizeof mem ? GP(a) : NULL; }
typedef long long LONG64;
#define InterlockedIncrement64(p) (++*(p))
static void hos_log(const char *f, ...) { (void)f; }
static int env_value_off(const char *v) { return !strcmp(v, "0") || !strcmp(v, "off") || !strcmp(v, "false") || !strcmp(v, "no"); }
static int fps_log(void) { return 1; }
static int is_timed = 1;   /* (a cap above 60) */
static int timed(void) { return is_timed; }
/* (the turn's stand-in: this frame's level heading and up vector into s0-s2 and s8-s10, each upper half marked) */
static float test_heading[3], test_up[3], test_forward[3];
static void test_turn(Ctx *c) {
    for (int i = 0; i < 3; i++) {
        c->vreg[i][0] = oot_float_bits(test_heading[i]), c->vreg[i][1] = 0x5a5a5a5a00000000ULL + (uint64_t)i;
        c->vreg[8 + i][0] = oot_float_bits(test_up[i]), c->vreg[8 + i][1] = 0;
    }
}
/* (the game's crosses: right = up x heading, forward = right x up, from s0-s2 and s8-s10 as they are now) */
static void test_crosses(Ctx *c) {
    float h[3], u[3];
    for (int i = 0; i < 3; i++) h[i] = oot_bits_float((uint32_t)c->vreg[i][0]), u[i] = oot_bits_float((uint32_t)c->vreg[8 + i][0]);
    const float r[3] = {u[1] * h[2] - u[2] * h[1], u[2] * h[0] - u[0] * h[2], u[0] * h[1] - u[1] * h[0]};
    test_forward[0] = r[1] * u[2] - r[2] * u[1];
    test_forward[1] = r[2] * u[0] - r[0] * u[2];
    test_forward[2] = r[0] * u[1] - r[1] * u[0];
}
@HOST@
@LIFTED@
static int failures, checks;
static const float rad = 3.14159265358979f / 180.0f;
/* (the frame's step at fps in the time object; fps 0: no time object) */
static void set_step(float fps) {
    G64(0x84c9e890ULL) = fps > 0.0f ? 0x1800 : 0;
    G64(0x1800) = 0x1900;
    const float step = fps > 0.0f ? 60.0f / fps : 0.0f;
    memcpy(mem + 0x1900 + 0x10, &step, 4);
}
/* (Navi's up vector banked as she was seen stuck, about the heading at yaw) */
static void bank(float yaw, float up[3]) {
    const float pitch = -9.76f * rad, roll = -14.54f * rad;
    const float x = -sinf(roll), y = cosf(pitch) * cosf(roll), z = sinf(pitch) * cosf(roll);
    up[0] = x * cosf(yaw) + z * sinf(yaw), up[1] = y, up[2] = z * cosf(yaw) - x * sinf(yaw);
}
/* (a second of frames at fps: each turns her level heading by the game's rate, 0.14 of the angle left a 60 fps frame, toward a
   target 34 degrees off, then f_808b5ff0 runs; her heading after it, in degrees) */
static float second(float fps) {
    const float start = 111.94f * rad, target = start - 0.6f, step = 60.0f / fps;
    float yaw = start;
    set_step(fps);
    bank(start, test_up);
    for (int i = 0; i < (int)(fps + 0.5f); i++) {
        const float turned = yaw + 0.14f * step * (target - yaw);
        test_heading[0] = sinf(turned), test_heading[1] = 0.0f, test_heading[2] = cosf(turned);
        Ctx c;
        memset(&c, 0, sizeof c);
        f_808b5ff0(&c);
        yaw = atan2f(test_forward[0], test_forward[2]);
    }
    return yaw / rad;
}
/* (one frame of f_808b5ff0 over this heading and up: whether s0-s2 came out as the turn left them) */
static int untouched(const float h[3], const float up[3], Ctx *c) {
    memcpy(test_heading, h, sizeof test_heading);
    memcpy(test_up, up, sizeof test_up);
    memset(c, 0, sizeof *c);
    f_808b5ff0(c);
    for (int i = 0; i < 3; i++)
        if (c->vreg[i][0] != (uint64_t)oot_float_bits(h[i]) || c->vreg[i][1] != 0x5a5a5a5a00000000ULL + (uint64_t)i) return 0;
    return 1;
}
static void expect_game(const char *what, const float h[3], const float up[3]) {
    Ctx c;
    checks++;
    if (!untouched(h, up, &c)) {
        printf("FAIL: %s: the heading is not the game's (%.4f %.4f %.4f)\n", what, oot_bits_float((uint32_t)c.vreg[0][0]),
               oot_bits_float((uint32_t)c.vreg[1][0]), oot_bits_float((uint32_t)c.vreg[2][0]));
        failures++;
    }
}
int main(int argc, char **argv) {
    const float h[3] = {0.6f, 0.0f, 0.8f}, up[3] = {0.2f, 0.96f, 0.196f};
    if (argc > 1 && !strcmp(argv[1], "off")) {   /* (HOS_FPS_NAVI=0: the game's heading) */
        set_step(120.0f);
        expect_game("HOS_FPS_NAVI=0 at 120 fps", h, up);
        if (!failures) printf("PASS: HOS_FPS_NAVI=0 keeps the game's heading (%d checks)\n", checks);
        return failures != 0;
    }
    is_timed = 0;
    const float at_60 = second(60.0f);
    is_timed = 1;
    static const float rates[] = {144.0f, 90.0f, 120.0f, 180.0f, 240.0f};
    for (unsigned k = 0; k < sizeof rates / sizeof rates[0]; k++) {
        const float got = second(rates[k]);
        checks++;
        if (!(fabsf(got - at_60) < 1.0f)) {
            printf("FAIL: %.0f fps: her heading after a second is %.2f degrees, 60 fps's %.2f\n", rates[k], got, at_60);
            failures++;
        }
    }
    {   /* (one short frame: a heading in up's plane, the registers' upper halves kept) */
        Ctx c;
        set_step(120.0f);
        checks++;
        if (untouched(h, up, &c)) {
            printf("FAIL: 120 fps, one frame: the heading is the game's\n");
            failures++;
        } else {
            float o[3];
            for (int i = 0; i < 3; i++) o[i] = oot_bits_float((uint32_t)c.vreg[i][0]);
            const float dot = o[0] * up[0] + o[1] * up[1] + o[2] * up[2], len = sqrtf(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
            int kept = 1;
            for (int i = 0; i < 3; i++) kept &= c.vreg[i][1] == 0x5a5a5a5a00000000ULL + (uint64_t)i && (c.vreg[i][0] >> 32) == 0;
            if (fabsf(dot) > 1e-5f || fabsf(len - 1.0f) > 1e-5f || !kept) {
                printf("FAIL: 120 fps, one frame: the heading (%.5f %.5f %.5f) is not a unit one in up's plane (dot %.6f), or "
                       "the registers' upper halves changed\n", o[0], o[1], o[2], dot);
                failures++;
            }
        }
    }
    /* (the game's heading) */
    is_timed = 0;
    set_step(60.0f);
    expect_game("a cap of 60", h, up);
    set_step(120.0f);
    expect_game("a cap of 60, its time object at 0.5", h, up);
    is_timed = 1;
    set_step(60.0f);
    expect_game("a 60 fps frame", h, up);
    set_step(48.0f);
    expect_game("a frame slower than 60 fps", h, up);
    set_step(0.0f);
    expect_game("no time object", h, up);
    set_step(120.0f);
    const float nan_h[3] = {NAN, 0.0f, 1.0f}, nan_up[3] = {0.2f, NAN, 0.196f}, side[3] = {1.0f, 0.0f, 0.0f}, none[3] = {0};
    expect_game("a heading that is not finite", nan_h, up);
    expect_game("an up vector that is not finite", h, nan_up);
    expect_game("an up vector on its side", h, side);
    expect_game("no heading", none, up);
    if (!failures) printf("PASS: Navi's turn above 60 fps (%d checks)\n", checks);
    return failures != 0;
}
'''


def build(cc, lifted_text, host, directory, tag):
    source, binary = Path(directory) / ("fixture-%s.c" % tag), Path(directory) / ("fixture-%s.exe" % tag)
    text = FIXTURE.replace("@HOST@", host).replace("@LIFTED@", lifted_text)
    source.write_text(text, encoding="utf-8")
    subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-const-variable",
                    "-I", str(ROOT / "host"), "-I", str(ROOT / "game"), str(source), *sitehooks.objects(directory, text), "-o", str(binary)]
                   + ([] if os.name == "nt" else ["-lm"]), check=True)   # (Windows: no separate maths library)
    return binary


def run(binary, *args, env=None):
    return subprocess.run([str(binary), *args], text=True, capture_output=True, timeout=30, env=env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--cargo")
    args = parser.parse_args()
    sitehooks.use(args.cc, args.cargo)
    text = (ROOT / "game" / "oot_high_fps.c").read_text(encoding="utf-8")
    if "hos_oot_navi_turn_heading(" not in text:   # (main before the fix: the function as the game has it, no site)
        with tempfile.TemporaryDirectory(prefix="navi-turn-") as directory:
            result = run(build(args.cc, turn_function(), "", directory, "game"))
        print(result.stdout, end="")
        raise SystemExit("FAIL: Navi's turn above 60 fps (no navi.turnHeading site: the game's own turn)")
    x = site("navi.turnHeading", "f_808b5ff0", "after", 0x9f8)
    # (after ldurb w8, [x29, #-0x6c], before the crosses' first multiply, fmul s3, s1, s10: the heading turned, not yet crossed)
    assert x.signature_offset == x.offset and x.signature[0] == (0x385943a8, 0xffffffff) and \
        x.signature[-1] == (0x1e2a0823, 0xffffffff), "navi.turnHeading is not after ldurb w8, [x29, #-0x6c] (f_808b5ff0+0x9f8)"
    host = block(text, "int hos_oot_navi_turn_heading(")
    callbacks = "\n" + callback("int hos_site_navi_turn_heading(") + "\n"
    off_env = dict(os.environ, HOS_FPS_NAVI="0")
    hook = sitehooks.line(x) + "\n"
    with tempfile.TemporaryDirectory(prefix="navi-turn-") as directory:
        binary = build(args.cc, callbacks + slot(x) + turn_function(hook), host, directory, "hooked")
        result = run(binary)
        print(result.stdout, end="")
        if result.returncode != 0:
            raise SystemExit("FAIL: Navi's turn above 60 fps")
        result = run(binary, "off", env=off_env)
        print(result.stdout, end="")
        if result.returncode != 0:
            raise SystemExit("FAIL: HOS_FPS_NAVI=0")
        for tag, code in (("without the hook", turn_function()), ("with the site's flag off", callbacks + slot(x, 0) + turn_function(hook))):
            native = run(build(args.cc, code, host if "flag" in tag else "", directory, str(abs(hash(tag)))))
            if native.returncode == 0 or "FAIL: 144 fps:" not in native.stdout:
                raise SystemExit("FAIL: the build %s did not fail the 144 fps check" % tag)
            print("PASS: the build %s compiles and fails the 144 fps check (%s)"
                  % (tag, native.stdout.split("FAIL: 144 fps: ")[1].split("\n")[0]))
    print("PASS: navi.turnHeading is after f_808b5ff0+0x9f8, before the crosses")


if __name__ == "__main__":
    main()
