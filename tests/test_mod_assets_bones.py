"""host/mod_assets.c's list of a model's bone names (bone_add), game-free: the function cut out of the real source and
compiled with a realloc that always moves the block and remembers what it freed. A pack naming more than 65,536 bones
stops at 65,536: the list must still be the block realloc gave it (before, realloc moved it and the cap check then
returned without keeping the new one: the list pointed at freed memory, and was freed a second time at the end).

    python -I tests/test_mod_assets_bones.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import between  # noqa: E402

HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *freed[64];
static int nfreed;
static size_t sizes[64];
static void *blocks[64];
static int nblocks;
/* (moves every block it grows, and remembers the old one: a pointer kept after its realloc is then one of these. A block
   already freed is not read again: the bug's next realloc of it is reported, not made) */
static void *moving_realloc(void *p, size_t n) {
    size_t old = 0;
    for (int i = 0; i < nfreed; i++)
        if (freed[i] == p) {
            printf("realloc of a freed block\n");
            exit(1);
        }
    for (int i = 0; i < nblocks; i++)
        if (blocks[i] == p) old = sizes[i];
    void *q = malloc(n);
    if (!q) return NULL;
    if (p) {
        memcpy(q, p, old < n ? old : n);
        free(p);
        if (nfreed < 64) freed[nfreed++] = p;
    }
    if (nblocks < 64) blocks[nblocks] = q, sizes[nblocks++] = n;
    return q;
}
#define realloc moving_realloc
#include "cut.c"
#undef realloc

int main(void) {
    Bones b;
    memset(&b, 0, sizeof b);
    char name[32];
    for (int i = 0; i < 70000; i++) {
        snprintf(name, sizeof name, "Bone_%d", i);
        bone_add(&b, name);
    }
    int dangling = 0;
    for (int i = 0; i < nfreed; i++) dangling |= freed[i] == (void *)b.v;
    printf("%d bones kept, cap %d, %d blocks moved, the list %s\n", b.n, b.cap, nfreed,
           dangling ? "points at a freed block" : "is its live block");
    if (dangling || b.n != 65536 || b.cap != 65536) return 1;
    free(b.v);
    return 0;
}
"""


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    a = p.parse_args()
    if not shutil.which(a.cc):
        print("not run: no C compiler %s" % a.cc)
        return 2
    src = (ROOT / "host/mod_assets.c").read_text(encoding="utf-8")
    cut = between(src, "typedef struct { char (*v)[128]; int n, cap, stopped;", "static void bones_walk(")
    with tempfile.TemporaryDirectory(prefix="longshot-bones-") as t:
        t = Path(t)
        (t / "cut.c").write_text(cut, encoding="utf-8")
        (t / "main.c").write_text(HARNESS, encoding="utf-8")
        exe = t / ("bones" + (".exe" if os.name == "nt" else ""))
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-Wno-use-after-free", "-I", str(t), str(t / "main.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout + r.stderr, end="")
    if r.returncode:
        print("FAIL: a model naming more than 65,536 bones leaves the list pointing at a freed block (exit %d%s)"
              % (r.returncode, ": the freed block read again" if r.returncode < 0 else ""))
        return 1
    print("PASS: a model's bone names stop at 65,536, the list kept whole")
    return 0


if __name__ == "__main__":
    sys.exit(main())
