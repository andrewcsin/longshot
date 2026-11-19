"""The Insert menu's Text speed scales the letters' clock of a text pane, and only when the player asks for it.

The hook site textStep (nx2/sites/, OoT 1.1.1's table) is the letters' block of f_80b1e140, a LetterAnimControl's step, past
its letter-count check; host/oot_text_step.c's handler multiplies the step's time argument (s0) by hos_text_scale there,
then calls the Text size hook with the control (x19). At Normal the register is left as it is. Here: the site is in the
table where the patch was, the handler is attached to it, and the handler, compiled with stubs, scales only when asked.

python -I -B tests/test_text_speed.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from menu_model_fixture import menu_text  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import hooks  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

OOT = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   # (OoT 1.1.1's main module)


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()

    with open(hooks.table_path(OOT), "rb") as f:
        sites = {s.name: s for s in hooks.parse(tomllib.load(f), "OoT's table")}
    s = sites.get("textStep")
    check(s is not None and s.when == "after", "OoT's table has no after site textStep")
    check(s.address == 0x80b1e1b8, "textStep is not after the letter count's cbz (0x80b1e1b8)")
    check((0x7940de69, 0xffffffff) in s.words, "textStep's signature does not hold the letter count's load (ldrh w9, [x19, #0x6e])")

    step = (ROOT / "host" / "oot_text_step.c").read_text(encoding="utf-8")
    vi = (ROOT / "host" / "nn_vi.c").read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    menu = menu_text()   # (vk_menu.cpp and its modules' rows, #1633)
    check('HOS_SITE("textStep", text_step)' in step, "host/oot_text_step.c does not attach its handler to textStep")
    option = replay[replay.index("t.option = "):]
    option = option[:option.index("};") + 2]
    check("id == 5 ? opts.text_speed" in option, "the host cannot see the menu's row (option 5)")
    check('"Text speed", &opts.text_speed, 0, 3, 1' in menu, "the Insert menu has no row for it")
    check("hos_text_scale = text_scale(" in block(vi, "static void realtime_step("), "the scale is not set each present")

    fixture = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; } Ctx;
static uint64_t pane_seen;   /* (the text size hook: host/oot_text_size.c, given the LetterAnimControl) */
static void hos_oot_text_pane(Ctx *c, uint64_t anim) { (void)c; pane_seen = anim; }
volatile float hos_text_scale = 1.0f;
''' + block(vi, "static float text_scale(") + "\n" + block(step, "static int text_step(") + r'''
static float step(Ctx *c, float dt) {
    uint32_t u;
    memcpy(&u, &dt, 4);
    c->vreg[0][0] = 0xabcd000000000000ull | u, c->vreg[0][1] = 7;
    c->x[19] = 0x1234;
    CHECK(text_step(c, NULL) == 0);   /* (an after site: the function goes on) */
    float r;
    memcpy(&r, c->vreg[0], 4);
    return r;
}
int main(void) {
    Ctx c;
    CHECK(text_scale(NULL, 0) == 1.0f && text_scale(NULL, 1) == 2.0f && text_scale(NULL, 2) == 4.0f);
    CHECK(text_scale(NULL, 3) >= 1e5f);           /* Instant: a page in one step */
    CHECK(text_scale("0", 3) == 1.0f);            /* HOS_TEXT_SPEED wins over the menu */
    CHECK(text_scale("", 1) == 2.0f);
    hos_text_scale = text_scale(NULL, 0);
    CHECK(step(&c, 0.5f) == 0.5f && c.vreg[0][1] == 7 && c.vreg[0][0] >> 48 == 0xabcd);   /* Normal: the register untouched */
    hos_text_scale = text_scale(NULL, 2);
    CHECK(step(&c, 0.5f) == 2.0f && c.vreg[0][1] == 0 && c.vreg[0][0] >> 32 == 0);   /* a scalar write: the rest zeroed */
    CHECK(pane_seen == 0x1234);   /* the text size hook gets x19 */
    printf("PASS: text speed only scales the letters' clock when asked\n");
    return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix="text-speed-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
