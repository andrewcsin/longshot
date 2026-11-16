"""Game-free: the texts already on screen follow a change of Button prompts while the game runs (host/prompts.c). The game
lays many text boxes out once and never draws them through f_8152b670 again (the HUD's item button and the R above it, the
stick hints at the bottom), so the hooks that rewrite a box's button codes never saw them after a change: they kept the face
the game started with. Each box laid out or drawn with a button's code is now kept (remember_box), and a change rewrites the
ones still there and marks them to be laid out and drawn anew (boxes_follow, from live_font). A box with no button code is not
kept, nor one with a stick's icon alone (the hints at the bottom of the screen: rewritten so, the game draws them empty); one whose class (+0) or text (+0xf0) is no longer the same is let go, never written; a full list replaces its oldest.

python -I -B tests/test_prompt_boxes_follow.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


HARNESS = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
static int locked;
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; locked++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; locked--; }
static char said[256];
static void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf(said, sizeof said, fmt, ap); va_end(ap); }
enum { WINDOW = 1 << 20, BINDS = 32, HOS_PROMPT_SWITCH = 0 };
static uint8_t window[WINDOW];   /* (guest addresses: offsets into it, from 0x1000) */
static void *hos_guest_range(uint64_t a, uint64_t n) {
    return a >= 0x1000 && a < WINDOW && n <= WINDOW - a ? window + a : NULL;
}
/* (stand-ins: U+E040 is a button's code, shown now as U+E140, U+E05E a stick's; text_rewrite rewrites a button's) */
static int stick_of(unsigned c) { return c == 0xE05E ? 6 : -1; }
static int text_code(unsigned c, int face, const int *bind) {
    (void)face, (void)bind;
    return c == 0xE040 || c == 0xE140 ? 0xE140 : c == 0xE05E ? 0xF8D6 : -1;
}
static int text_rewrite(uint64_t box) {
    uint8_t *s = (uint8_t *)hos_guest_range(*(uint64_t *)hos_guest_range(box + 0xf0, 8), 3);
    if (s[0] != 0xEE || s[1] != 0x81 || s[2] != 0x80) return 0;   /* (U+E040) */
    s[1] = 0x85;   /* (U+E140) */
    return 1;
}
%(mark)s
%(boxes)s
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%%d %%s\n", __LINE__, #x); return 1; } } while (0)
/* a box at a: class cls, its status word at a + 0x200 (bits, allows), its text at a + 0x100 */
static void box_at(uint64_t a, uint64_t cls, const char *text) {
    memset(window + a, 0, 0x300);
    memcpy(window + a, &cls, 8);
    const uint64_t status = a + 0x200, at = a + 0x100;
    memcpy(window + a + 8, &status, 8);
    const uint32_t word[2] = {0x3e0, 0x1203ef};
    memcpy(window + status, word, 8);
    memcpy(window + a + 0xf0, &at, 8);
    const uint32_t len = (uint32_t)strlen(text);
    memcpy(window + a + 0x124, &len, 4);
    memcpy(window + at, text, len);
}
static uint32_t status_of(uint64_t a) { uint32_t w; memcpy(&w, window + a + 0x200, 4); return w; }
int main(void) {
    box_at(0x2000, 0x777, "\xEE\x81\x80 R");   /* (the HUD's button: U+E040) */
    box_at(0x3000, 0x777, "Move");             /* (no button code) */
    box_at(0x4000, 0x777, "\xEE\x81\x80");      /* (to be freed) */
    box_at(0x5000, 0x777, "\xEE\x81\x80");      /* (its text moved) */
    box_at(0x6000, 0x777, "\xEE\x81\x9E");      /* (a stick's icon alone: U+E05E) */
    remember_box(0x2000), remember_box(0x3000), remember_box(0x4000), remember_box(0x5000), remember_box(0x6000);
    remember_box(0x2000);
    CHECK(nboxes == 3);   /* (no button code, or a stick's icon alone: not kept; the same box once) */
    const uint64_t other = 0x999, moved = 0x5180;
    memcpy(window + 0x4000, &other, 8);
    memcpy(window + 0x50f0, &moved, 8);
    memcpy(window + 0x5180, "\xEE\x81\x80", 3);
    boxes_follow();
    CHECK(locked == 0);
    CHECK(!memcmp(window + 0x2100, "\xEE\x85\x80", 3));   /* (rewritten: U+E140) */
    CHECK(status_of(0x2000) == (0x3e0 | 0x120000));      /* (0x20000 and 0x100000, as its word allows) */
    CHECK(!memcmp(window + 0x4100, "\xEE\x81\x80", 3) && status_of(0x4000) == 0x3e0);   /* (another object: untouched) */
    CHECK(!memcmp(window + 0x5180, "\xEE\x81\x80", 3) && status_of(0x5000) == 0x3e0);
    CHECK(nboxes == 1 && boxes[0].box == 0x2000);
    CHECK(strstr(said, "1 texts on screen") != NULL);
    /* full: the oldest replaced */
    nboxes = 0, next_box = 0;
    for (int i = 0; i < BOXES + 2; i++) {
        const uint64_t a = 0x10000 + (uint64_t)i * 0x300;
        if (a + 0x300 > WINDOW) break;
        box_at(a, 0x777, "\xEE\x81\x80");
        remember_box(a);
    }
    CHECK(nboxes == BOXES && next_box == 2 && boxes[0].box == 0x10000 + (uint64_t)BOXES * 0x300);
    printf("ok\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    src = (ROOT / "host" / "prompts.c").read_text(encoding="utf-8")
    check("enum { BOXES = " in src, "host/prompts.c keeps no text boxes for a change to rewrite (remember_box, boxes_follow)")
    start = src.index("enum { BOXES = ")
    boxes = src[start:src.index("static int has_button_code(", start)] + block(src, "static int has_button_code(") + "\n" + \
        block(src, "static void remember_box(") + "\n" + block(src, "static void boxes_follow(")
    check("remember_box(box);" in block(src, "void hos_prompts_text_layout("), "the layout hook does not keep its box")
    check("remember_box(box);" in block(src, "void hos_prompts_text_draw("), "the draw hook does not keep its box")
    check("boxes_follow();" in block(src, "static int live_font("), "a change does not rewrite the boxes kept")
    text = HARNESS % {"mark": block(src, "static void mark_box("), "boxes": boxes}
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / "boxes.c", Path(tmp) / "boxes"
        c.write_text(text, encoding="utf-8")
        subprocess.run([a.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                       check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True)
    check(out.returncode == 0 and out.stdout.strip() == "ok", (out.stderr or out.stdout).strip())
    print("ok: the boxes with a button's code are kept and rewritten at a change, laid out and drawn anew; one with no button code or "
          "a stick's icon alone is not kept, one gone or moved is let go untouched; a full list replaces its oldest")


if __name__ == "__main__":
    main()
