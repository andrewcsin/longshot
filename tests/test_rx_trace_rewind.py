# SPDX-License-Identifier: GPL-3.0-or-later
"""The trace player starts every round from the snapshot's guest memory (host/rx_trace_play.c rewind_take, rewind_all).

What the playing renderer writes into guest memory outside the frame's memory records (its write-backs, the words the GPU
fills in imported pools) used to stay as the round before left it, so rounds converged over several and were never equal.
The player now keeps a copy of every page it holds when the snapshot is in place and, before a later round, puts back and
marks each page that differs. This compiles those two functions and mark_pages from the player's source over a fake guest
window and checks: a page changed after the snapshot comes back and is marked written; a page that did not change is
neither touched nor marked; a page first held after the snapshot (written by the renderer) goes back to zeros; a page
never held is not read; and a second call finds nothing to put back.

No game or GPU is needed.

python -I -B tests/test_rx_trace_rewind.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

FIXTURE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
enum { PAGES = 16 };
static uint8_t window[PAGES * 0x1000];
static uint64_t n_pages = PAGES;
static uint8_t marks[PAGES], have[PAGES];
static uint64_t hos_guest_size(void) { return sizeof window; }
#define GP(g) (window + (g))
static void *hos_xmalloc(size_t n, const char *why) { (void)why; void *p = malloc(n); CHECK(p); return p; }
/* PLAYER */
static void fill(int page, uint8_t v) { memset(window + page * 0x1000, v, 0x1000); }
int main(void) {
    for (int p = 0; p < 6; p++) have[p] = 1, fill(p, (uint8_t)(0x10 + p));   /* held at the snapshot: pages 0 to 5 */
    rewind_take();
    CHECK(rewind_n == 6);
    memset(marks, 0, sizeof marks);
    fill(1, 0xEE);                      /* the renderer wrote a held page */
    window[3 * 0x1000 + 17] ^= 1;       /* one byte of another */
    have[9] = 1, fill(9, 0x77);         /* a page first held after the snapshot, written */
    fill(12, 0x55);                     /* a page never held: not looked at, not touched */
    CHECK(rewind_all() == 3);
    CHECK(window[1 * 0x1000] == 0x11 && window[1 * 0x1000 + 0xFFF] == 0x11);
    CHECK(window[3 * 0x1000 + 17] == 0x13);
    for (int i = 0; i < 0x1000; i++) CHECK(window[9 * 0x1000 + i] == 0);
    CHECK(window[12 * 0x1000] == 0x55);
    CHECK(marks[1] && marks[3] && marks[9]);               /* put back means marked written */
    CHECK(!marks[0] && !marks[2] && !marks[4] && !marks[5] && !marks[12]);   /* untouched pages are not */
    CHECK(rewind_all() == 0);                              /* nothing differs now */
    puts("PASS: a round starts from the snapshot's guest memory");
    return 0;
}
"""


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--cc", default="gcc")
    a = cli.parse_args()
    play = (ROOT / "host/rx_trace_play.c").read_text(encoding="utf-8")
    mark = block(play, "static void mark_pages(uint64_t guest, uint64_t n, int written) {")
    rew = between(play, "static uint8_t *rewind_copy;", "/* where n bytes of a MEM record go")
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "rewind.c"
        src.write_text(FIXTURE.replace("/* PLAYER */", mark + "\n" + rew), encoding="utf-8")
        exe = Path(tmp) / "rewind"
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
