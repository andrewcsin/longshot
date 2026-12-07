"""A detached window's picture changes hands by swapping two buffers (pix, which the present fills, and spare, which the
window's thread shows), and the swap must show the newest picture: three pictures in a row show the last, with nothing
waiting nothing is shown, and on Linux an uncovered or restored window shows the picture it had (the spare, swapped back),
not the one before it nor none, and one still waiting is left alone; each buffer keeps the capacity that is its own.

pop_take (host/display.c for Windows, host/posix/display_sdl.c for Linux) and pop_expose (Linux) are cut from the real
sources and compiled with a Pop holding only the fields they use. What it does not run: the window's thread, the lock,
PostMessageW and the premultiply (pop_take's `return p->spare` -> `return p->pix`, or its swap of pcap and scap undone,
is caught here; the thread's timing is not).

python -I -B tests/test_popout_handoff.py [--cc gcc]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
TAKE = "static const uint8_t *pop_take(Pop *p, uint32_t *pw, uint32_t *ph) {"
EXPOSE = "static void pop_expose(Pop *p) {"

FIXTURE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef struct Pop { uint8_t *pix, *spare; uint32_t pw, ph, pcap, scap; int fresh; } Pop;
@CUT@
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
/* (each buffer's real size, so a swap that leaves a capacity with the wrong buffer shows: present grows pix only while
   pcap < need, and a pcap larger than pix's real size is a write past its end) */
static struct { uint8_t *at; uint32_t size; } made[16];
static int n_made;
static uint32_t real_size(const uint8_t *b) {
    for (int i = n_made - 1; i >= 0; i--) if (made[i].at == b) return made[i].size;
    return 0;
}
/* (the present: fills pix, growing it as the host does, its size following the number so a swap that returns the wrong
   buffer shows in the size too) */
static void present(Pop *p, uint8_t n) {
    const uint32_t need = 16u * n;
    if (p->pcap < need) {
        p->pix = (uint8_t *)realloc(p->pix, need), p->pcap = need;
        made[n_made].at = p->pix, made[n_made].size = need, n_made++;
    }
    p->pix[0] = n, p->pw = n, p->ph = n + 1u, p->fresh = 1;
}
#define CAPS_HELD(p) ((!(p).pix || real_size((p).pix) == (p).pcap) && (!(p).spare || real_size((p).spare) == (p).scap))
int main(void) {
    Pop p = {0};
    uint32_t w = 0, h = 0;
    const uint8_t *pic;
    CHECK(pop_take(&p, &w, &h) == NULL);   /* nothing waiting */
    for (uint8_t n = 1; n <= 3; n++) {     /* three pictures in a row: each taken is the one just presented */
        present(&p, n);
        pic = pop_take(&p, &w, &h);
        CHECK(pic && pic[0] == n && w == n && h == n + 1u && !p.fresh);
        CHECK(CAPS_HELD(p));               /* each capacity goes with its buffer */
    }
    CHECK(pop_take(&p, &w, &h) == NULL && !p.fresh);   /* taken once only */
    present(&p, 4), present(&p, 5);        /* two before a take: the newest */
    pic = pop_take(&p, &w, &h);
    CHECK(pic && pic[0] == 5 && w == 5 && CAPS_HELD(p));
#ifdef LINUX
    /* uncovered with nothing newer waiting: the picture shown (5) comes back, whole */
    pop_expose(&p);
    CHECK(p.fresh);
    pic = pop_take(&p, &w, &h);
    CHECK(pic && pic[0] == 5 && w == 5 && h == 6 && !p.fresh);
    pop_expose(&p), pop_expose(&p);        /* twice before it is shown: still that picture */
    pic = pop_take(&p, &w, &h);
    CHECK(pic && pic[0] == 5 && w == 5);
    /* uncovered with a newer one waiting: nothing moves, and the newer is what is shown */
    present(&p, 6);
    pop_expose(&p);
    pic = pop_take(&p, &w, &h);
    CHECK(pic && pic[0] == 6 && w == 6);
    /* uncovered before anything was ever shown: nothing to show */
    Pop q = {0};
    pop_expose(&q);
    CHECK(!q.fresh && pop_take(&q, &w, &h) == NULL);
#endif
    puts("ok");
    return 0;
}
'''


def run(cc, name, source, extra):
    text = (ROOT / source).read_text(encoding="utf-8")
    cut = block(text, TAKE)
    if extra:
        cut += "\n" + block(text, EXPOSE)
    with tempfile.TemporaryDirectory(prefix="popout-handoff-") as tmp:
        c, exe = Path(tmp) / "fixture.c", Path(tmp) / "fixture"
        c.write_text(("#define LINUX 1\n" if extra else "") + FIXTURE.replace("@CUT@", cut), encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-o", str(exe), str(c)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        if r.returncode or r.stdout.strip() != "ok":
            print(f"FAIL {name}: {r.stdout.strip()}")
            return 1
    print(f"ok   {name}")
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    return run(a.cc, "host/display.c: a pop-out's picture is taken by swapping buffers", "host/display.c", False) \
        | run(a.cc, "host/posix/display_sdl.c: taken by swapping, and an exposed window shows its newest again",
              "host/posix/display_sdl.c", True)


if __name__ == "__main__":
    sys.exit(main())
