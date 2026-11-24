"""Game-free: the texts already on screen follow a change of Button prompts while the game runs (host/prompts.c). The game
lays many text boxes out once and never draws them through f_8152b670 again (the HUD's item button and the R above it), so
the hooks that rewrite a box's button codes never saw them after a change: they kept the face the game started with. Each box
laid out with a button's code is now kept (remember_box, from the layout hook), and a change rewrites the ones still there
and marks them to be laid out and drawn anew (boxes_follow, from live_font). The sticks' codes stay as they are (rewritten,
the game draws the hints at the bottom of the screen empty), and a box with them alone is not kept, nor one in a bar of hints (its parent's word at +0x10 set: laid out
again on its own, the game draws it empty), nor one with no button code; one laid out again with none is let go. A box whose class (+0), status (+8), text (+0xf0), length or text bytes are no
longer the same is let go, never written; a full list replaces the box seen longest ago.

python -I -B tests/test_prompt_boxes_follow.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402
from compiler_command import compiler_command, parse_compiler   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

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
typedef long LONG;
#define SRWLOCK_INIT 0
static int locked;
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; locked++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; locked--; }
static char said[256];
static void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vsnprintf(said, sizeof said, fmt, ap); va_end(ap); }
enum { WINDOW = 1 << 20, BINDS = 36, HOS_PROMPT_SWITCH = 0, HOS_PROMPT_N = 6 };
static uint8_t window[WINDOW];   /* (guest addresses: offsets into it, from 0x1000) */
static void *hos_guest_range(uint64_t a, uint64_t n) {
    return a >= 0x1000 && a < WINDOW && n <= WINDOW - a ? window + a : NULL;
}
static volatile LONG font_changes = 1;
static volatile int live_face_now = 1;
static int live_bind_now[BINDS];
/* (stand-ins: U+E040 a button's code, shown now as U+E140; U+E05E a stick's, shown as U+F8D6) */
static int stick_of(unsigned c) { return c == 0xE05E || c == 0xF8D6 ? 6 : -1; }
static int text_code(unsigned c, int face, const int *bind) {
    (void)face, (void)bind;
    return c == 0xE040 || c == 0xE140 ? 0xE140 : c == 0xE05E || c == 0xF8D6 ? 0xF8D6 : -1;
}
%(cut)s
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%%d %%s\n", __LINE__, #x); return 1; } } while (0)
/* a box at a: class cls, its status word at a + 0x200 (bits, allows), its text at a + 0x100 */
static void box_at(uint64_t a, uint64_t cls, const char *text) {
    memset(window + a, 0, 0x280);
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
static int kept(uint64_t a) { for (int i = 0; i < nboxes; i++) if (boxes[i].box == a) return 1; return 0; }
#define A "\xEE\x81\x80"    /* (U+E040) */
#define A2 "\xEE\x85\x80"   /* (U+E140) */
#define L "\xEE\x81\x9E"    /* (U+E05E) */
int main(void) {
    box_at(0x2000, 0x777, A " R");   /* (the HUD's button) */
    box_at(0x3000, 0x777, "Move");   /* (no button code) */
    box_at(0x4000, 0x777, A);        /* (another object there later) */
    box_at(0x5000, 0x777, A);        /* (its text moved later) */
    box_at(0x6000, 0x777, L);        /* (a stick's icon alone) */
    box_at(0x7000, 0x777, A L);      /* (a button's and a stick's) */
    box_at(0x8000, 0x777, A "ab");   /* (its text changed later: freed, the bytes another's) */
    box_at(0x9000, 0x777, A);        /* (laid out again with no button code) */
    box_at(0xa000, 0x777, A);        /* (in a bar of hints: its parent's word at +0x10 set) */
    const uint64_t bar = 0xa280, bar_word = 0x1;
    memcpy(window + 0xa0e0, &bar, 8);
    memcpy(window + bar + 0x10, &bar_word, 8);
    for (uint64_t a = 0x2000; a <= 0xa000; a += 0x1000) remember_box(a);
    remember_box(0x2000);
    CHECK(nboxes == 6 && !kept(0x3000) && !kept(0x6000) && !kept(0xa000));   /* (no button code, a stick's alone, in a bar) */
    box_at(0x9000, 0x777, "Move");
    remember_box(0x9000);
    CHECK(nboxes == 5 && !kept(0x9000));
    const uint64_t other = 0x999, moved = 0x5180;
    memcpy(window + 0x4000, &other, 8);
    memcpy(window + 0x50f0, &moved, 8);
    memcpy(window + 0x5180, A, 3);
    window[0x8104] = 'z';
    boxes_follow();
    CHECK(locked == 0);
    CHECK(!memcmp(window + 0x2100, A2 " R", 5));         /* (rewritten) */
    CHECK(status_of(0x2000) == (0x3e0 | 0x120000));    /* (0x20000 and 0x100000, as its word allows) */
    CHECK(!memcmp(window + 0x7100, A2 L, 6));          /* (the button's rewritten, the stick's as it was) */
    CHECK(!memcmp(window + 0x4100, A, 3) && status_of(0x4000) == 0x3e0);   /* (gone: untouched) */
    CHECK(!memcmp(window + 0x5180, A, 3) && status_of(0x5000) == 0x3e0);
    CHECK(!memcmp(window + 0x8100, A "az", 5) && status_of(0x8000) == 0x3e0);
    CHECK(nboxes == 2 && kept(0x2000) && kept(0x7000));
    CHECK(strstr(said, "2 texts on screen") != NULL);
    /* the same again: still there, as rewritten (its hash too), nothing left to change */
    said[0] = 0;
    boxes_follow();
    CHECK(nboxes == 2 && said[0] == 0);
    /* laid out again by the game for the change: the stick's code still as it was; at a later layout, its own */
    hos_prompts_text_layout(0x7000);
    CHECK(!memcmp(window + 0x7100, A2 L, 6) && kept(0x7000));
    hos_prompts_text_layout(0x7000);
    CHECK(!memcmp(window + 0x7100, A2 "\xEF\xA3\x96", 6));
    CHECK(locked == 0);
    /* full, with one no longer there: that one let go, the one seen longest ago (the HUD's button, laid out once) kept */
    nboxes = 0, box_pruned = box_seen = 0;
    memset(box_buckets, 0, sizeof box_buckets);
    const uint64_t hud = 0x10000;
    for (uint64_t a = hud; nboxes < BOXES && a + 0x300 <= WINDOW; a += 0x300) {
        box_at(a, 0x777, A);
        remember_box(a);
    }
    for (int i = 0; i < 300; i++) remember_box(hud + 0x300 * (uint64_t)(1 + i %% 5));   /* (seen again, often) */
    const uint64_t gone = hud + 0x300 * 7;
    memcpy(window + gone, &other, 8);   /* (another object there now) */
    const uint64_t extra2 = 0x3000;
    box_at(extra2, 0x777, A);
    remember_box(extra2);
    CHECK(nboxes == BOXES && kept(hud) && !kept(gone) && kept(extra2));
    /* full: the one seen longest ago replaced */
    box_pruned = box_seen;
    nboxes = 0;
    memset(box_buckets, 0, sizeof box_buckets);
    const uint64_t first = 0x10000, second = 0x10300;
    int made = 0;
    for (uint64_t a = first; made < BOXES && a + 0x300 <= WINDOW; a += 0x300, made++) {
        box_at(a, 0x777, A);
        remember_box(a);
    }
    CHECK(made == BOXES && nboxes == BOXES);
    remember_box(first);   /* (seen again) */
    box_pruned = box_seen;   /* (all there: let go at a prune or not, the one seen longest ago goes) */
    const uint64_t extra = 0x3000;
    box_at(extra, 0x777, A);
    remember_box(extra);
    CHECK(nboxes == BOXES && kept(first) && !kept(second) && kept(extra));
    printf("ok\n");
    return 0;
}
'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc")
    a = p.parse_args()
    cc = parse_compiler(a.cc) if a.cc else compiler_command("CC", "gcc", "clang")
    src = (ROOT / "host" / "prompts.c").read_text(encoding="utf-8")
    check("enum { BOXES = " in src, "host/prompts.c keeps no text boxes for a change to rewrite (remember_box, boxes_follow)")
    start = src.index("enum { BOXES = ")
    cut = "\n".join([
        block(src, "static uint64_t fnv("), block(src, "static uint8_t *box_text("), block(src, "static int code_at("), block(src, "static int text_rewrite("),
        block(src, "static void mark_box("),
        src[start:src.index("static uint64_t text_hash(", start)],
        block(src, "static uint64_t text_hash("), block(src, "static unsigned box_bucket("), block(src, "static int box_find("),
        block(src, "static void box_link("), block(src, "static void box_unlink("), block(src, "static void box_remove("),
        block(src, "static int box_same("), block(src, "static void boxes_prune("),
        block(src, "static int in_bar("), block(src, "static int has_button_code("),
        block(src, "static void remember_box("), block(src, "static int box_relaid("), block(src, "static void boxes_follow("),
        block(src, "void hos_prompts_text_layout("),
    ])
    check("remember_box(box);" in block(src, "void hos_prompts_text_layout("), "the layout hook does not keep its box")
    check("remember_box(" not in block(src, "void hos_prompts_text_draw("),
          "the draw hook keeps its box: each frame's draw would scan its text (a box drawn so follows a change already)")
    check("boxes_follow();" in block(src, "static int live_font("), "a change does not rewrite the boxes kept")
    text = HARNESS % {"cut": cut}
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / "boxes.c", Path(tmp) / "boxes"
        c.write_text(text, encoding="utf-8")
        subprocess.run(cc + ["-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                       check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True)
    check(out.returncode == 0 and out.stdout.strip() == "ok", (out.stderr or out.stdout).strip())
    print("ok: the boxes laid out with a button's code are kept and rewritten at a change, laid out and drawn anew, the "
          "sticks' codes as they were; one with no button code, a stick's alone or in a bar of hints is not kept, one laid out again with none "
          "is let go, one gone, moved or with another text is let go untouched; the game's layout for the change keeps the sticks' "
          "codes; a full list lets go the ones no longer there before it replaces the one seen longest ago")


if __name__ == "__main__":
    main()
