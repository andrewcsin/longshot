"""The recordings' copies kept by control memory block in flat arrays (host/nvn_native.c) are released as the linked
lists they replaced released them, and the bucket code's own checks hold.

copy_track, release_range, release_copies (of every recording made so far), sweep_overwritten_copies, copy_retire and
rec_keep as host/nvn_native.c has them (cut out of the source with tests/srccut.py), with the dead copies' list,
free_dead_copies and dead_copy_add cut from it too, against the linked-list versions as they were (copied below: the
buckets' nodes, release_copies, the sweep's walk and EndRecording's insertion), both driven by the same deterministic
run of operations (each random draw a statement of its own, so both programs draw the same): copies tracked in a few
blocks (up to hundreds a bucket), in many, and with no control memory; marked copies whose mark lies past the guest
window or across its end; releases of a chunk, of a block, of ranges across blocks, unaligned, empty and over 4 GiB
(every bucket); sweeps with marks kept, overwritten and out of the window's reach; dead copies freed as the replay moves
on. The same handles leave the set in the same order, the same blocks go back to the pool in the same order, and the
counts of live and dead copies and their bytes agree at every step; at the end every copy with control memory is
released in the same order. The stand-ins check each copy on its way: a handle leaves the set only once, only while it
is in it, and only with its prefix's magic cleared; a copy goes back to the pool once, and never while it is still a
handle. The copies are an array of copy_prefix rows.

The flat version alone also checks: rec_buckets is never read without copy_lock (release_copies before the first
recording included); its counters (rec_room: every bucket's room, rec_grown, rec_moved) match the buckets; a release's
and a sweep's ticket counts held submits a flush pushes between its two reads (HOS_NVN_HOLD); marked copies whose mark is
out of the window's reach are kept by every sweep, unread; AddControlMemory takes a range in the guest window, releases
its copies and installs it, and stops the game on a range past the window or one whose end wraps around; a bucket full
at 2^31 entries stops the game rather than grow to nothing. And rec_buckets_make (the buckets' table at the first
recording): allocated by the host's checked allocation with copy_lock not held, published once (a table another thread
published first wins, the other is freed), HOS_NVN_REC_SHIFT read once, in a fresh process for each value: unset, 0, 12,
24, 25, 99999999999999999999 and x, and 12 again.

python -I -B tests/test_nvn_rec_release.py [--cc <C compiler>]   (default: tests/compiler_command.py's fixture_compiler:
$CC, else on Windows LONGSHOT_MINGW's clang, else clang, gcc or cc)
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from compiler_command import fixture_compiler   # noqa: E402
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
#define RELEASE(lo, hi) release_copies(lo, hi)
"""

# (the reference's own glue: no directed checks)
REF_GLUE = r"""
static int directed(const char *mode) { (void)mode; return 1; }
static void flat_checks(int full) { (void)full; }
"""

# (before the flat code: rec_buckets is a stand-in that counts every read made without copy_lock; the counters)
NEW_PRE = r"""
static rec_list *rec_buckets_v;
static long unlocked_reads;
static rec_list **buckets_at(void) { if (!copy_lock) unlocked_reads++; return &rec_buckets_v; }
#define rec_buckets (*buckets_at())
static size_t rec_room, rec_grown, rec_moved;
#define RELEASE(lo, hi) release_copies(lo, hi, ~0ull)   /* (every recording made so far: the release at the call) */
"""

# (after it: the directed checks, the flat version's only)
NEW_POST = r"""
static void buckets_make(void) {
    AcquireSRWLockExclusive(&copy_lock);
    rec_buckets = (rec_list *)calloc(REC_BUCKETS, sizeof(rec_list));
    ReleaseSRWLockExclusive(&copy_lock);
    if (!rec_buckets_v) die("buckets");
}
static void flat_checks(int full) {
    size_t room = 0;
    for (unsigned b = 0; b < REC_BUCKETS; b++) room += rec_buckets_v[b].cap;
    if (unlocked_reads) { fprintf(stderr, "FAIL: rec_buckets read %ld times without copy_lock\n", unlocked_reads); exit(6); }
    if (rec_room != room) { fprintf(stderr, "FAIL: rec_room %zu, the buckets' room %zu\n", rec_room, room); exit(6); }
    if (full && (!rec_grown || !rec_moved)) { fprintf(stderr, "FAIL: %zu growths, %zu moved\n", rec_grown, rec_moved); exit(6); }
}
typedef struct { uint64_t x[32]; } Ctx;
typedef struct { uint64_t ctl, ctl_size, ctl_used; } nvn_cmd;
#define NV(name) static void n_##name(Ctx *c)
#define CB(p) ((nvn_cmd *)(p))
#define P(i) ((void *)(uintptr_t)c->x[i])
#define U64(i) (c->x[i])
/* (HOS_NVN_COPY_LOCK_ONCE off: the release at the call, which this checks; tests/test_nvn_copy_lock_once.py the other) */
static int copy_lock_once(void) { return 0; }
typedef struct { uint64_t rel_lo, rel_hi, rel_born; } cmd_rec;
static cmd_rec *cmd_host(nvn_cmd *o) { (void)o; abort(); }
@ADD_CONTROL@
static void check(int ok, const char *what) { if (!ok) { fprintf(stderr, "FAIL: %s\n", what); exit(5); } }
static uint8_t *track_at(uint64_t ctl, int mark) {
    uint8_t *copy = new_copy();
    if (mark) {
        const uint64_t m[2] = {COPY_MARK, (uint64_t)(uintptr_t)copy};
        memcpy(guest + ctl, m, sizeof m);
    }
    AcquireSRWLockExclusive(&copy_lock);
    copy_track(ctl, copy, mark != 0);
    ReleaseSRWLockExclusive(&copy_lock);
    return copy;
}
static int copy_of(const uint8_t *copy) { return copy_id((const copy_prefix *)copy - 1); }
static const dead_copy *dead_of(const uint8_t *copy) {
    for (size_t i = 0; i < ndead; i++)
        if (dead[i].p == (const copy_prefix *)copy - 1) return &dead[i];
    return NULL;
}
static void sweep_once(void) {
    AcquireSRWLockExclusive(&copy_lock);
    sweep_overwritten_copies();
    ReleaseSRWLockExclusive(&copy_lock);
}
static int directed(const char *mode) {
    if (!strcmp(mode, "full")) {   /* (a bucket at 2^31 entries: no growth to try) */
        static rec_ent one[1];
        rec_list *l = &rec_buckets_v[rec_bucket(0x10000)];
        l->e = one, l->n = l->cap = 0x80000000u;
        rec_room = l->cap;
        full_mode = 1;
        track_at(0x10000, 0);
        return 0;
    }
    if (!strcmp(mode, "wrap") || !strcmp(mode, "past")) {   /* (a range whose end wraps around; one past the window) */
        nvn_cmd o = {0, 0, 0};
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[0] = (uint64_t)(uintptr_t)&o;
        c.x[1] = mode[0] == 'w' ? ~0ull - 63 : WINDOW - 64;
        c.x[2] = 128;
        n_nvnCommandBufferAddControlMemory(&c);
        return 0;
    }
    if (strcmp(mode, "checks")) return 1;
    /* AddControlMemory in the window: its copies let go, the range installed */
    uint8_t *a = track_at(0x30040, 1);
    {
        nvn_cmd o = {0, 0, 64};
        Ctx c;
        memset(&c, 0, sizeof c);
        c.x[0] = (uint64_t)(uintptr_t)&o, c.x[1] = 0x30000, c.x[2] = 0x10000;
        n_nvnCommandBufferAddControlMemory(&c);
        check(!member[copy_of(a)] && o.ctl == 0x30000 && o.ctl_size == 0x10000 && !o.ctl_used,
              "AddControlMemory in the window: its copy let go and the range installed");
    }
    /* marked copies whose mark is out of the window's reach: kept by every sweep, unread */
    uint8_t *x = new_copy(), *y = new_copy();
    AcquireSRWLockExclusive(&copy_lock);
    copy_track(WINDOW + 64, x, 1);
    copy_track(WINDOW - 8, y, 1);
    ReleaseSRWLockExclusive(&copy_lock);
    const size_t before = ncopies;
    for (unsigned i = 0; i < REC_BUCKETS / SWEEP_SLICE + 2; i++) sweep_once();
    check(ncopies == before && member[copy_of(x)] && member[copy_of(y)], "marked copies out of the window's reach kept by the sweeps");
    /* a release's ticket: held submits pushed by a flush between its two reads still counted */
    uint8_t *z = track_at(0x50000, 0);
    pushed = 10, held = 3, replayed = 0, flush_armed = 1;
    RELEASE(0x50000, 0x50040);
    const dead_copy *dz = dead_of(z);
    check(dz && dz->after >= 13, "a release's ticket counts the held submits a flush pushed between its reads");
    /* a sweep's ticket, the same */
    uint8_t *w = track_at(0x60000, 1);
    guest[0x60000] ^= 1;
    for (unsigned i = 0; i < REC_BUCKETS / SWEEP_SLICE + 2 && member[copy_of(w)]; i++) {
        held = 2, flush_armed = 1;
        const uint64_t want = pushed + held;
        sweep_once();
        if (!member[copy_of(w)]) {
            const dead_copy *dw = dead_of(w);
            check(dw && dw->after >= want, "a sweep's ticket counts the held submits a flush pushed between its reads");
        }
    }
    check(!member[copy_of(w)], "the sweeps let go of a copy whose mark was overwritten");
    return 0;
}
"""

# (the run both versions make; the stand-ins log what leaves the handle set and what goes back to the pool, and check it)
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
static int full_mode;   /* (the full bucket's check: no growth may be tried) */
static void *hos_xrealloc(void *o, size_t s, const char *what) {
    if (full_mode) { fprintf(stderr, "realloc of %zu bytes\n", s); exit(4); }
    void *p = realloc(o, s);
    if (!p) die(what);
    return p;
}
static int env_on(const char *name) { (void)name; return 0; }
#define WINDOW (1u << 28)
static uint8_t *guest;
static void *hos_guest_range(uint64_t a, uint64_t n) { return a < WINDOW && n <= WINDOW - a ? guest + a : NULL; }
/* (the replay's counts; flush_armed: the held submits pushed right after the next read of the pushed count) */
static uint64_t pushed, replayed, held;
static int flush_armed;
static uint64_t rx_nvn_pushed(void) {
    const uint64_t v = pushed;
    if (flush_armed) flush_armed = 0, pushed += held, held = 0;
    return v;
}
static uint64_t rx_nvn_replayed(void) { return replayed; }
static uint64_t held_count(void) { return held; }
#define NCOPY 40000
@SHARED@
#define ROW 3   /* (a copy: its prefix, then its handle) */
static copy_prefix arena[NCOPY][ROW];
static unsigned char member[NCOPY], pooled[NCOPY];   /* (in the handle set; back in the pool) */
static int copy_id(const copy_prefix *p) { return (int)((const copy_prefix (*)[ROW])p - arena); }
static void fail(const char *what, int id) { fprintf(stderr, "FAIL: %s (copy %d)\n", what, id); exit(5); }
static FILE *out;
static void live_handle_remove(uint64_t h) {
    const copy_prefix *p = (const copy_prefix *)(uintptr_t)h - 1;
    const int id = copy_id(p);
    if (!member[id]) fail("a handle left the set that is not in it", id);
    if (p->magic) fail("a handle left the set with its prefix's magic still set", id);
    member[id] = 0;
    fprintf(out, "R %d\n", id);
}
static void pool_put(void *b, unsigned cls) {
    const int id = copy_id((const copy_prefix *)b);
    if (member[id]) fail("a copy went back to the pool while still a handle", id);
    if (pooled[id]) fail("a copy went back to the pool twice", id);
    pooled[id] = 1;
    fprintf(out, "P %d %u\n", id, cls);
}
static int next_copy;
static uint8_t *new_copy(void) {
    const int id = next_copy++;
    if (id >= NCOPY) die("fixture: out of copies");
    copy_prefix *p = arena[id];
    p->magic = 1, p->bytes = 64 + (uint64_t)(id % 7), p->cls = (uint64_t)(id % 5);
    member[id] = 1;
    return (uint8_t *)(p + 1);
}
static volatile LONG64 copy_bytes;
static size_t ncopies;
static unsigned rec_shift = 16;
@DEAD@
@CODE@

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
static uint64_t blocks_of(int shape) { return shape == 0 ? 4 : shape == 1 ? 200 : 4000; }
static uint64_t at_in(uint64_t blocks) {   /* (a 64-byte chunk in one of the blocks) */
    const uint64_t block = rnd() % blocks;
    const uint64_t chunk = rnd() % 1024;
    return block << 16 | chunk * 64;
}
/* (a copy's control memory position: one of a few blocks (hundreds a bucket), one of many, past the window, across its
   end, or none) */
static uint64_t pick_ctl(int shape) {
    const uint64_t at = at_in(blocks_of(shape));
    const uint64_t r = rnd() % 240;
    if (r < 6) return ~0ull;
    if (r < 10) {
        const uint64_t k = rnd() % 64;
        return WINDOW + k * 64;
    }
    if (r == 10) return WINDOW - 8;
    return at;
}
static void track(int shape) {   /* (EndRecording: the mark in the descriptor's place, then the copy tracked) */
    const uint64_t ctl = pick_ctl(shape);
    uint8_t *copy = new_copy();
    const uint64_t r = rnd() % 8;
    int marked = 0;
    if (ctl <= WINDOW - 16) {
        if (r) {
            const uint64_t mark[2] = {COPY_MARK, (uint64_t)(uintptr_t)copy};
            memcpy(guest + ctl, mark, sizeof mark);
            marked = 1;
        }
    } else if (ctl != ~0ull && r < 4) {
        marked = 1;   /* (marked, its mark out of the window's reach: a sweep keeps it unread) */
    }
    AcquireSRWLockExclusive(&copy_lock);
    copy_track(ctl, copy, marked);
    ReleaseSRWLockExclusive(&copy_lock);
}
static void release(int shape) {
    uint64_t lo, hi;
    const uint64_t k = rnd() % 200;   /* (rare wide releases: the buckets fill to hundreds) */
    const uint64_t blocks = blocks_of(shape);
    if (k < 2) {                                                   /* (a block) */
        lo = (rnd() % blocks) << 16;
        hi = lo + 65536;
    } else if (k < 12) {                                           /* (across, unaligned) */
        const uint64_t block = rnd() % blocks;
        const uint64_t off = rnd() % 65536;
        lo = block << 16 | off;
        hi = lo + rnd() % 0x20000;
    } else if (k == 12) {                                          /* (over 4 GiB) */
        lo = rnd() % 0x10000;
        hi = lo + 0x200000000ull + rnd() % 0x200000000ull;
    } else if (k == 13) {                                          /* (the window's end and past it, every bucket) */
        lo = WINDOW - 64;
        hi = ~0ull - 1;
    } else if (k < 24) {                                           /* (empty) */
        lo = hi = (rnd() % blocks) << 16;
    } else {                                                       /* (a chunk) */
        lo = at_in(blocks);
        const uint64_t n = 1 + rnd() % 16;
        hi = lo + 64 * n;
    }
    RELEASE(lo, hi);
}
int main(int argc, char **argv) {
    if (argc != 2) return 1;
    out = stdout;
    guest = (uint8_t *)calloc(1, WINDOW);
    if (!guest) die("guest window");
    if (argv[1][0] < '0' || argv[1][0] > '9') {   /* (a directed check, the flat version's) */
        if (!strcmp(argv[1], "checks")) RELEASE(0, 64);   /* (before the first recording) */
        buckets_make();
        const int r = directed(argv[1]);
        flat_checks(0);
        return r;
    }
    const int shape = atoi(argv[1]);
    buckets_make();
    for (int step = 0; step < 60000; step++) {
        const uint64_t r = rnd() % 100;
        if (r < 45) track(shape);
        else if (r < 85) release(shape);
        else if (r < 87) {   /* (marks overwritten: some copies' control memory reused) */
            for (int i = 0; i < 40; i++) {
                const uint64_t at = at_in(blocks_of(shape));
                guest[at] ^= 1;
            }
        } else if (r < 88) {
            AcquireSRWLockExclusive(&copy_lock);
            fprintf(out, "S %zu\n", sweep_overwritten_copies());
            ReleaseSRWLockExclusive(&copy_lock);
        } else if (r < 96) {
            pushed += rnd() % 4;
            held = rnd() % 3;
        } else {
            const uint64_t back = pushed ? rnd() % (pushed < 6 ? pushed : 6) : 0;
            replayed = pushed - back;
            AcquireSRWLockExclusive(&copy_lock);
            free_dead_copies();
            ReleaseSRWLockExclusive(&copy_lock);
        }
        fprintf(out, "= %zu %zu %lld\n", ncopies, ndead, (long long)copy_bytes);
    }
    RELEASE(0, ~0ull);   /* (every copy with control memory, in the buckets' order) */
    replayed = pushed + held;
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies();
    ReleaseSRWLockExclusive(&copy_lock);
    fprintf(out, "= %zu %zu %lld end\n", ncopies, ndead, (long long)copy_bytes);
    flat_checks(1);
    return 0;
}
"""

# (rec_buckets_make alone: its allocation, its publication and the switch it reads)
MAKE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int SRWLOCK;
static SRWLOCK copy_lock;
static void AcquireSRWLockExclusive(SRWLOCK *l) { if ((*l)++) abort(); }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { if (--*l) abort(); }
@MAKE_SHARED@
static int race, allocs;
static rec_list theirs[1];
static void *hos_xcalloc(size_t n, size_t s, const char *what) {
    if (copy_lock) { fprintf(stderr, "FAIL: the table allocated with copy_lock held\n"); exit(5); }
    if (strcmp(what, "native NVN: recording buckets")) { fprintf(stderr, "FAIL: allocated as %s\n", what); exit(5); }
    allocs++;
    if (race) rec_buckets = theirs;   /* (another thread's first recording published its table meanwhile) */
    return calloc(n, s);
}
static void set_env(const char *name, const char *v) {
#ifdef _WIN32
    static char kv[128];
    snprintf(kv, sizeof kv, "%s=%s", name, v);
    _putenv(kv);
#else
    setenv(name, v, 1);
#endif
}
@MAKE_CODE@
int main(int argc, char **argv) {
    race = argc > 1 && !strcmp(argv[1], "race");
    rec_buckets_make();
    if (copy_lock || allocs != 1 || !rec_buckets) { fprintf(stderr, "FAIL: the first make\n"); return 5; }
    if (race) {
        if (rec_buckets != theirs) { fprintf(stderr, "FAIL: the table published first was replaced\n"); return 5; }
        printf("%u\n", rec_shift);
        return 0;
    }
    const unsigned first = rec_shift;
    set_env("HOS_NVN_REC_SHIFT", first == 12 ? "13" : "12");   /* (read once: changed after the first make, not read again) */
    rec_buckets_make();
    if (allocs != 1 || rec_shift != first) { fprintf(stderr, "FAIL: made or read again\n"); return 6; }
    printf("%u\n", rec_shift);
    return 0;
}
"""
# (HOS_NVN_REC_SHIFT in each make run's own process, None: unset; and the shift it gives)
SHIFTS = ((None, 16), ("0", 16), ("12", 12), ("24", 24), ("25", 16), ("99999999999999999999", 16), ("x", 16),
          ("12", 12))


def line(text, marker):
    """The source line starting with marker (once in the source)"""
    return between(text, marker, "\n")


def sources(nvn):
    """The reference and the flat version as fixture sources"""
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
    types = "\n".join([
        line(nvn, "typedef struct { uint64_t ctl; uint8_t *copy; uint64_t born; int marked; } rec_ent;"),
        line(nvn, "typedef struct { rec_ent *e; uint32_t n, cap; } rec_list;"),
        line(nvn, "static uint64_t rec_born;"),
    ])
    new = "\n".join([
        types,
        NEW_PRE,
        block(nvn, "static void copy_retire("),
        block(nvn, "static void copy_track("),
        block(nvn, "static void rec_keep("),
        block(nvn, "static void release_range("),
        block(nvn, "static void release_copies(uint64_t lo, uint64_t hi, uint64_t born) {"),
        block(nvn, "static size_t sweep_overwritten_copies("),
        NEW_POST.replace("@ADD_CONTROL@", block(nvn, "NV(nvnCommandBufferAddControlMemory)")),
    ])
    base = FIXTURE.replace("@SHARED@", shared).replace("@DEAD@", dead)
    return base.replace("@CODE@", REFERENCE + REF_GLUE), base.replace("@CODE@", new)


def make_source(nvn):
    """rec_buckets_make's run as a fixture source"""
    return MAKE.replace("@MAKE_SHARED@", "\n".join([
        line(nvn, "typedef struct { uint64_t ctl; uint8_t *copy; uint64_t born; int marked; } rec_ent;"),
        line(nvn, "typedef struct { rec_ent *e; uint32_t n, cap; } rec_list;"),
        line(nvn, "#define REC_BUCKETS "),
        line(nvn, "static rec_list *rec_buckets;"),
        line(nvn, "static unsigned rec_shift = "),
    ])).replace("@MAKE_CODE@", block(nvn, "static void rec_buckets_make("))


def build(cc, tmp, name, text):
    """The fixture compiled: its program's path"""
    src, exe = Path(tmp) / (name + ".c"), Path(tmp) / (name + ".exe")
    src.write_text(text, encoding="utf-8")
    subprocess.run(cc + ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(src), "-o",
                         str(exe)], check=True, timeout=180)
    return exe


def compare(exes, shape):
    """Both versions' runs of one shape: (problems, the reference's log lines)"""
    runs = [subprocess.run([str(e), str(shape)], capture_output=True, text=True, timeout=300) for e in exes]
    bad = ["%s: exit %d: %s" % (name, r.returncode, r.stderr.strip()) for name, r in zip(("lists", "flat"), runs)
           if r.returncode]
    a, b = (r.stdout.splitlines() for r in runs)
    if a != b:
        at = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
        bad.append("line %d: %r (lists) vs %r (flat)" % (at, a[at] if at < len(a) else None, b[at] if at < len(b) else None))
    return bad, a


def directed(exe, mode, want_exit, want_text):
    """One of the flat version's directed checks: a problem, or None"""
    r = subprocess.run([str(exe), mode], capture_output=True, text=True, timeout=120)
    if r.returncode != want_exit or want_text not in r.stderr:
        return "%s: exit %d (want %d), stderr %r (want %r in it)" % (mode, r.returncode, want_exit, r.stderr.strip(), want_text)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", help="C compiler command (default: $CC, else LONGSHOT_MINGW's clang on Windows, else clang, "
                                     "gcc or cc)")
    args = parser.parse_args()
    cc = fixture_compiler(args.cc, "test_nvn_rec_release")
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    ref, new = sources(nvn)
    fails = 0
    with tempfile.TemporaryDirectory(prefix="nvn-rec-") as tmp:
        exes = [build(cc, tmp, "ref", ref), build(cc, tmp, "flat", new)]
        swept_all = 0
        for shape in (0, 1, 2):
            bad, a = compare(exes, shape)
            if bad:
                print("FAIL: shape %d: %s" % (shape, "; ".join(bad)))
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
        directed_fails = 0
        for mode, want_exit, want_text in (("checks", 0, ""), ("full", 3, "recording bucket"),
                                           ("wrap", 3, "AddControlMemory"), ("past", 3, "AddControlMemory")):
            problem = directed(exes[1], mode, want_exit, want_text)
            if problem:
                print("FAIL: " + problem)
                directed_fails += 1
        if not directed_fails:
            print("flat: rec_buckets under copy_lock, its counters, the tickets, marks out of reach, AddControlMemory's "
                  "range and the full bucket checked")
        fails += directed_fails
        make = build(cc, tmp, "make", make_source(nvn))
        shifts = []
        for value, want in SHIFTS:
            env = {k: v for k, v in os.environ.items() if k != "HOS_NVN_REC_SHIFT"}
            if value is not None:
                env["HOS_NVN_REC_SHIFT"] = value
            r = subprocess.run([str(make)], env=env, capture_output=True, text=True, timeout=60)
            got = r.stdout.strip()
            shifts.append("%s: %s" % ("unset" if value is None else value, got))
            if r.returncode or got != str(want):
                print("FAIL: rec_buckets_make with HOS_NVN_REC_SHIFT=%r: exit %d, shift %r (want %d) %s"
                      % (value, r.returncode, got, want, r.stderr.strip()))
                fails += 1
        r = subprocess.run([str(make), "race"], capture_output=True, text=True, timeout=60)
        if r.returncode:
            print("FAIL: rec_buckets_make after another thread published first: exit %d %s" % (r.returncode, r.stderr.strip()))
            fails += 1
        print("rec_buckets_make: allocated without copy_lock, published once; HOS_NVN_REC_SHIFT read once: " + ", ".join(shifts))
    if fails:
        sys.exit(1)
    print("PASS: the flat buckets release, sweep and free as the linked lists did, and their own checks hold")


if __name__ == "__main__":
    main()
