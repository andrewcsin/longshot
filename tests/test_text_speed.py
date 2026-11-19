"""The Insert menu's Text speed scales the letters' clock of a text pane, and only when the player asks for it.

A feature module, host/features/text-speed/ (nx2/features.py): its handler, text_speed_step, is on the hook site textStep
(nx2/sites/textStep.toml), the letters' block of f_80b1e140, a LetterAnimControl's step, past its letter-count check. It
multiplies the step's time argument (s0) by the menu's choice (option 5, HOS_TEXT_SPEED over it); at Normal the register is
left as it is. Here: the site is where the patch was, the feature hooks it, the menu's row reaches the host, and the handler,
compiled with stubs, scales only when asked (and HOS_TEXT_SPEED stands over the menu; set empty, it does not).

python -I -B tests/test_text_speed.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import features  # noqa: E402
import hooks  # noqa: E402
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from menu_model_fixture import menu_text  # noqa: E402

OOT = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"   # (OoT 1.1.1's main module)
SOURCE = ROOT / "host" / "features" / "text-speed" / "text_speed.c"


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


FIXTURE = r'''#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32]; uint64_t vreg[32][2]; } Ctx;
static int menu;   /* (the menu's Text speed row: rx_option 5) */
static int rx_option(int id, int otherwise) { return id == 5 ? menu : otherwise; }
#define getenv(name) (ENV)
enum { OPTION_TEXT_SPEED = 5 };
BODY
''' + r'''
static float step(Ctx *c, float dt) {
    uint32_t u;
    memcpy(&u, &dt, 4);
    c->vreg[0][0] = 0xabcd000000000000ull | u, c->vreg[0][1] = 7;
    CHECK(text_speed_step(c, NULL) == 0);   /* (an after site: the function goes on) */
    float r;
    memcpy(&r, c->vreg[0], 4);
    return r;
}
int main(void) {
    Ctx c;
    CHECK(text_speed_scale(0) == 1.0f && text_speed_scale(1) == 2.0f && text_speed_scale(2) == 4.0f);
    CHECK(text_speed_scale(3) >= 1e5f && text_speed_scale(-1) == 1.0f);   /* Instant: a page in one step */
#ifdef ENV_ZERO
    menu = 2;
    CHECK(step(&c, 0.5f) == 0.5f);   /* HOS_TEXT_SPEED=0 stands over the menu's 4x */
#else
    menu = 0;
    CHECK(step(&c, 0.5f) == 0.5f && c.vreg[0][1] == 7 && c.vreg[0][0] >> 48 == 0xabcd);   /* Normal: the register untouched */
    menu = 2;
    CHECK(step(&c, 0.5f) == 2.0f && c.vreg[0][1] == 0 && c.vreg[0][0] >> 32 == 0);   /* a scalar write: the rest zeroed */
#endif
    printf("PASS\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()

    s = hooks.catalogue().get("textStep")
    check(s is not None and s.when == "after", "nx2/sites/ has no after site textStep")
    check(s.builds.get(OOT) == (0x80b1e1b8, 0x80b1e140), "textStep is not after the letter count's cbz (0x80b1e1b8, in f_80b1e140)")
    check((0x7940de69, 0xffffffff) in s.words, "textStep's signature does not hold the letter count's load (ldrh w9, [x19, #0x6e])")
    feat = features.load().get("text-speed")
    check(feat is not None and [(h.site, h.handler) for h in feat.hooks] == [("textStep", "text_speed_step")],
          "host/features/text-speed does not hook textStep with text_speed_step")

    src = SOURCE.read_text(encoding="utf-8")
    replay = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    menu = menu_text()   # (vk_menu.cpp and its modules' rows, #1633)
    option = replay[replay.index("t.option = "):]
    option = option[:option.index("};") + 2]
    check("id == 5 ? opts.text_speed" in option, "the host cannot see the menu's row (option 5)")
    check('"Text speed", &opts.text_speed, 0, 3, 1' in menu, "the Insert menu has no row for it")
    check("OPTION_TEXT_SPEED = 5" in src and 'getenv("HOS_TEXT_SPEED")' in src,
          "the handler does not read the menu's row (option 5) and HOS_TEXT_SPEED")

    fixture = FIXTURE.replace("BODY\n", block(src, "static float text_speed_scale(") + "\n" +
                              block(src, "int text_speed_step(") + "\n", 1)
    with tempfile.TemporaryDirectory(prefix="text-speed-") as tmp:
        c = Path(tmp) / "fixture.c"
        c.write_text(fixture, encoding="utf-8")
        for name, defs in (("menu", ["-DENV=NULL"]), ("empty", ['-DENV=""']), ("env", ['-DENV="0"', "-DENV_ZERO"])):
            exe = Path(tmp) / ("fixture-" + name)
            subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function"] + defs +
                           [str(c), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, capture_output=True)
    print("PASS: text speed only scales the letters' clock when asked")


if __name__ == "__main__":
    main()
