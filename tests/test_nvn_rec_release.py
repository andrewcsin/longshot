"""The recordings' copies kept by control memory block in flat arrays (host/nvn_native.c) are released as the linked
lists they replaced released them.

copy_track, release_copies, sweep_overwritten_copies, copy_retire and rec_keep as host/nvn_native.c has them (cut out of
the source with tests/srccut.py), with the dead copies' list, free_dead_copies and dead_copy_add cut from it too, against
the linked-list versions as they were (copied below: the buckets' nodes, release_copies, the sweep's walk and
EndRecording's insertion), both driven by the same deterministic run of operations: copies tracked in a few blocks (up
to hundreds a bucket), in many, and with no control memory; releases of a chunk, of a block, of ranges across blocks,
unaligned, empty and over 4 GiB (every bucket); sweeps with marks kept, overwritten and outside the guest window; dead
copies freed as the replay moves on. The same handles leave the set in the same order, the same blocks go back to the
pool in the same order, and the counts of live and dead copies and their bytes agree at every step; at the end every copy
with control memory is released in the same order.

python -I -B tests/test_nvn_rec_release.py [--cc <C compiler>]   (default: $CC, else on Windows LONGSHOT_MINGW's clang,
else clang, gcc or cc)
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402


ROOT = Path(__file__).resolve().parents[1]

# (the original: host/nvn_native.c's buckets as linked lists of malloc'd nodes, released and swept by walking the lists,
# and EndRecording's insertion at a list's head, as they were before the flat arrays)
REFERENCE = r"""
typedef struct rec_node { uint64_t ctl; uint8_t *copy; struct rec_node *next; int marked; } rec_node;
static rec_node **rec_buckets;
static void release_copies(uint64_t lo, uint64_t hi) {
    if (hi <= lo || !rec_buckets) return;
    const uint64_t after = rx_nvn_pushed() + held_count();   /* (held submits name them too) */
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies();
    /* (a range over 4 GiB: every bucket once instead of every block) */
    const uint64_t pages = ((hi - 1) >> rec_shift) - (lo >> rec_shift) + 1;
    const uint64_t steps = pages > REC_BUCKETS ? REC_BUCKETS : pages;
    for (uint64_t k = 0; k < steps; k++) {
        const unsigned b = pages > REC_BUCKETS ? (unsigned)k : rec_bucket(((lo >> rec_shift) + k) << rec_shift);
        for (rec_node **pn = &rec_buckets[b]; *pn;) {
            rec_node *n = *pn;
            if (n->ctl < lo || n->ctl >= hi) {
                pn = &n->next;
                continue;
            }
            copy_prefix *p = (copy_prefix *)n->copy - 1;
            p->magic = 0;   /* (no submit names it any more) */
            live_handle_remove((uint64_t)(uintptr_t)n->copy);
            dead_copy_add(p, after);
            *pn = n->next;
            free(n);
            ncopies--;
        }
    }
    ReleaseSRWLockExclusive(&copy_lock);
}
static size_t sweep_overwritten_copies(void) {   /* (copy_lock held) */
    static int off = -1;
    if (off < 0) off = env_on("HOS_NVN_NO_SWEEP");
    if (off || !rec_buckets) return 0;
    free_dead_copies();
    const uint64_t after = rx_nvn_pushed() + held_count();
    size_t swept = 0;
    static unsigned next_slice;   /* (the next slice's first bucket) */
    const unsigned from = next_slice;
    next_slice = (next_slice + SWEEP_SLICE) % REC_BUCKETS;
    for (unsigned s = 0; s < SWEEP_SLICE; s++) {
        const unsigned b = (from + s) % REC_BUCKETS;
        for (rec_node **pn = &rec_buckets[b]; *pn;) {
            rec_node *n = *pn;
            uint64_t mark[2];
            if (!n->marked) {
                pn = &n->next;
                continue;
            }
            void *at = hos_guest_range(n->ctl, sizeof mark);
            if (!at) {
                pn = &n->next;
                continue;
            }
            memcpy(mark, at, sizeof mark);
            if (mark[0] == COPY_MARK && mark[1] == (uint64_t)(uintptr_t)n->copy) {
                pn = &n->next;
                continue;
            }
            copy_prefix *pre = (copy_prefix *)n->copy - 1;
            pre->magic = 0;
            live_handle_remove((uint64_t)(uintptr_t)n->copy);
            dead_copy_add(pre, after);
            *pn = n->next;
            free(n);
            ncopies--;
            swept++;
        }
    }
    static int logged;
    if (!swept || logged == 12) return 0;
    logged++;
    return swept;
}
/* (EndRecording's node and its insertion at its bucket's head, copy_lock held) */
static void copy_track(uint64_t ctl, uint8_t *copy, int marked) {
    rec_node *n = (rec_node *)malloc(sizeof *n);
    if (!n) die("recording node");
    n->ctl = ctl;
    n->copy = copy;
    n->marked = marked;
    const unsigned b = rec_bucket(n->ctl);
    n->next = rec_buckets[b];
    rec_buckets[b] = n;
    ncopies++;
}
static void buckets_make(void) { rec_buckets = (rec_node **)calloc(REC_BUCKETS, sizeof *rec_buckets); }
"""

# (what the run needs of the flat version beside the cut functions)
NEW_GLUE = r"""
static void buckets_make(void) { rec_buckets = (rec_list *)calloc(REC_BUCKETS, sizeof *rec_buckets); }
"""

# (the run both versions make; the stand-ins log what leaves the handle set and what goes back to the pool)
FIXTURE = r"""
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef long long LONG64;
typedef int SRWLOCK;
static SRWLOCK copy_lock;
static void AcquireSRWLockExclusive(SRWLOCK *l) { if ((*l)++) abort(); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { if (--*l) abort(); }
static LONG64 InterlockedAdd64(volatile LONG64 *v, LONG64 d) { return *v += d; }
static void die(const char *fmt, ...) { fprintf(stderr, "die: %s\n", fmt); exit(3); }
static void *hos_xrealloc(void *o, size_t s, const char *what) { void *p = realloc(o, s); if (!p) die(what); return p; }
static int env_on(const char *name) { (void)name; return 0; }
#define WINDOW (1u << 28)
static uint8_t *guest;
static void *hos_guest_range(uint64_t a, uint64_t n) { return a < WINDOW && n <= WINDOW - a ? guest + a : NULL; }
static uint64_t pushed, replayed, held;
static uint64_t rx_nvn_pushed(void) { return pushed; }
static uint64_t rx_nvn_replayed(void) { return replayed; }
static uint64_t held_count(void) { return held; }
#define NCOPY 40000
@SHARED@
static uint8_t arena[NCOPY][64];   /* (the copies: a prefix, then the handle) */
static int copy_id(const void *p) { return (int)(((const uint8_t *)p - &arena[0][0]) / 64); }
static FILE *out;
static void live_handle_remove(uint64_t h) { fprintf(out, "R %d\n", copy_id((const uint8_t *)(uintptr_t)h - sizeof(copy_prefix))); }
static void pool_put(void *b, unsigned cls) { fprintf(out, "P %d %u\n", copy_id(b), cls); }
static volatile LONG64 copy_bytes;
static size_t ncopies;
static unsigned rec_shift = 16;
@DEAD@
@CODE@

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static int next_copy;
static uint8_t *new_copy(void) {
    copy_prefix *p = (copy_prefix *)arena[next_copy % NCOPY];
    p->magic = 1, p->bytes = 64 + (uint64_t)(next_copy % 7), p->cls = (uint64_t)(next_copy % 5);
    next_copy++;
    return (uint8_t *)(p + 1);
}
static uint64_t blocks_of(int shape) { return shape == 0 ? 4 : shape == 1 ? 200 : 4000; }
/* (a copy's control memory position: one of a few blocks (hundreds a bucket), one of many, past the window, or none) */
static uint64_t pick_ctl(int shape) {
    uint64_t at = (rnd() % blocks_of(shape)) << 16 | (rnd() % 1024) * 64;
    if (rnd() % 40 == 0) at = ~0ull;
    else if (rnd() % 60 == 0) at = WINDOW + (rnd() % 64) * 64;
    return at;
}
static void track(int shape) {   /* (EndRecording: the mark in the descriptor's place, then the copy tracked) */
    const uint64_t ctl = pick_ctl(shape);
    uint8_t *copy = new_copy();
    int marked = 0;
    if (ctl < WINDOW - 16 && rnd() % 8) {
        const uint64_t mark[2] = {COPY_MARK, (uint64_t)(uintptr_t)copy};
        memcpy(guest + ctl, mark, sizeof mark);
        marked = 1;
    }
    AcquireSRWLockExclusive(&copy_lock);
    copy_track(ctl, copy, marked);
    ReleaseSRWLockExclusive(&copy_lock);
}
static void release(int shape) {
    uint64_t lo, hi;
    const int k = (int)(rnd() % 200);   /* (rare wide releases: the buckets fill to hundreds) */
    const uint64_t blocks = blocks_of(shape);
    if (k < 2) lo = (rnd() % blocks) << 16, hi = lo + 65536;                                         /* (a block) */
    else if (k < 12) lo = (rnd() % blocks) << 16 | (rnd() % 65536), hi = lo + (rnd() % 0x20000);   /* (across, unaligned) */
    else if (k == 12) lo = rnd() % 0x10000, hi = lo + 0x200000000ull + (rnd() % 0x200000000ull);  /* (over 4 GiB) */
    else if (k == 13) lo = WINDOW, hi = ~0ull - 1;                                    /* (past the window, every bucket) */
    else if (k < 24) lo = hi = (rnd() % blocks) << 16;                                               /* (empty) */
    else lo = (rnd() % blocks) << 16 | (rnd() % 1024) * 64, hi = lo + 64 * (1 + rnd() % 16);       /* (a chunk) */
    release_copies(lo, hi);
}
int main(int argc, char **argv) {
    if (argc != 2) return 1;
    const int shape = atoi(argv[1]);
    out = stdout;
    guest = (uint8_t *)calloc(1, WINDOW);
    if (!guest) die("guest window");
    buckets_make();
    for (int step = 0; step < 60000; step++) {
        const uint64_t r = rnd() % 100;
        if (r < 45) track(shape);
        else if (r < 85) release(shape);
        else if (r < 87) {   /* (marks overwritten: some copies' control memory reused) */
            for (int i = 0; i < 40; i++) guest[(rnd() % blocks_of(shape)) << 16 | (rnd() % 1024) * 64] ^= 1;
        } else if (r < 88) {
            AcquireSRWLockExclusive(&copy_lock);
            fprintf(out, "S %zu\n", sweep_overwritten_copies());
            ReleaseSRWLockExclusive(&copy_lock);
        } else if (r < 96) {
            pushed += rnd() % 4, held = rnd() % 3;
        } else {
            replayed = pushed - (pushed ? rnd() % (pushed < 6 ? pushed : 6) : 0);
            AcquireSRWLockExclusive(&copy_lock);
            free_dead_copies();
            ReleaseSRWLockExclusive(&copy_lock);
        }
        fprintf(out, "= %zu %zu %lld\n", ncopies, ndead, (long long)copy_bytes);
    }
    release_copies(0, ~0ull);   /* (every copy with control memory, in the buckets' order) */
    replayed = pushed + held;
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies();
    ReleaseSRWLockExclusive(&copy_lock);
    fprintf(out, "= %zu %zu %lld end\n", ncopies, ndead, (long long)copy_bytes);
    return 0;
}
"""


def line(text, marker):
    """The source line starting with marker (once in the source)"""
    return between(text, marker, "\n")


def sources():
    """The reference and the flat version as fixture sources"""
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    shared = "\n".join([
        line(nvn, "typedef struct { uint64_t magic, bytes, cls; } copy_prefix;"),
        line(nvn, "#define REC_BUCKETS "),
        line(nvn, "#define COPY_MARK "),
        line(nvn, "#define SWEEP_EVERY "),
        line(nvn, "#define SWEEP_SLICE "),
    ])
    dead = "\n".join([
        block(nvn, "static unsigned rec_bucket("),
        line(nvn, "typedef struct { copy_prefix *p; uint64_t after; } dead_copy;"),
        line(nvn, "static dead_copy *dead;"),
        line(nvn, "static size_t ndead, cap_dead;"),
        line(nvn, "static uint64_t dead_first = UINT64_MAX;"),
        block(nvn, "static void free_dead_copies("),
        block(nvn, "static void dead_copy_add("),
    ])
    new = "\n".join([
        line(nvn, "typedef struct { uint64_t ctl; uint8_t *copy; int marked; } rec_ent;"),
        line(nvn, "typedef struct { rec_ent *e; uint32_t n, cap; } rec_list;"),
        line(nvn, "static rec_list *rec_buckets;"),
        block(nvn, "static void copy_retire("),
        block(nvn, "static void copy_track("),
        block(nvn, "static void rec_keep("),
        block(nvn, "static void release_copies("),
        block(nvn, "static size_t sweep_overwritten_copies("),
        NEW_GLUE,
    ])
    base = FIXTURE.replace("@SHARED@", shared).replace("@DEAD@", dead)
    return base.replace("@CODE@", REFERENCE), base.replace("@CODE@", new)


def compiler(given):
    """--cc, else $CC, else the configured llvm-mingw's clang (LONGSHOT_MINGW, Windows: run_all.py sets it to the
    clone's folder), else clang, gcc or cc on PATH"""
    for c in (given, os.environ.get("CC")):
        if c:
            return shutil.which(c) or c
    mingw = os.environ.get("LONGSHOT_MINGW", "") if os.name == "nt" else ""
    if mingw and os.path.isfile(os.path.join(mingw, "bin", "clang.exe")):
        return os.path.join(mingw, "bin", "clang.exe")
    for n in ("clang", "gcc", "cc"):
        if shutil.which(n):
            return shutil.which(n)
    raise SystemExit("test_nvn_rec_release: no C compiler (pass --cc or set CC)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", help="C compiler (default: $CC, else LONGSHOT_MINGW's clang on Windows, else clang, gcc or cc)")
    args = parser.parse_args()
    cc = compiler(args.cc)
    ref, new = sources()
    with tempfile.TemporaryDirectory(prefix="nvn-rec-") as tmp:
        exes = []
        for name, text in (("ref", ref), ("flat", new)):
            src = Path(tmp) / (name + ".c")
            src.write_text(text, encoding="utf-8")
            exe = Path(tmp) / (name + ".exe")
            subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                            str(src), "-o", str(exe)], check=True, timeout=180)
            exes.append(exe)
        fails, swept_all = 0, 0
        for shape in (0, 1, 2):
            logs = [subprocess.run([str(e), str(shape)], check=True, capture_output=True, text=True, timeout=300).stdout
                    for e in exes]
            a, b = (s.splitlines() for s in logs)
            if a != b:
                at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                print("FAIL: shape %d: line %d: %r (lists) vs %r (flat)" % (
                    shape, at, a[at] if at < len(a) else None, b[at] if at < len(b) else None))
                fails += 1
                continue
            removed, puts = sum(x.startswith("R ") for x in a), sum(x.startswith("P ") for x in a)
            swept = sum(int(x.split()[1]) for x in a if x.startswith("S "))
            swept_all += swept
            if removed < 10000 or puts < 10000:
                print("FAIL: shape %d: too few releases (%d) or frees (%d)" % (shape, removed, puts))
                fails += 1
                continue
            busiest = max(int(x.split()[1]) for x in a if x.startswith("= "))
            print("shape %d: %d handles removed (%d by sweeps), %d blocks freed, in the same order (up to %d live)"
                  % (shape, removed, swept, puts, busiest))
        if not swept_all:
            print("FAIL: no sweep let a copy go")
            fails += 1
        if fails:
            sys.exit(1)
        print("PASS: the flat buckets release, sweep and free as the linked lists did")


if __name__ == "__main__":
    main()
