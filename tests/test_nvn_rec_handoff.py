"""A finished recording handed over as its handle instead of copied (host/nvn_native.c rec_begin / rec_end,
on unless HOS_NVN_REC_HANDOFF=0).

Compiles the real pool (pool_class, pool_get, pool_put), segment growth (cmd_reserve_rec), copy (flatten) and the two
recording functions from host/nvn_native.c with a small harness that records like cmd_alloc does: random records of 8 to
4096 bytes, recordings of 16 bytes to 1.5 MB in a few command buffers, some handles kept while later recordings are made,
and every handle freed the way free_dead_copies frees a copy (pool_put of its prefix with the prefix's class). Checks, with
the switch unset (on) and =0 (off):

- every handle holds exactly the bytes recorded, BEGIN to END, also after later recordings in the same command buffer
  (a recording that outgrew its segment and moved included), and its prefix says COPY_MAGIC, the bytes and a class
  pool_put takes the block back in;
- off: no handle is in a command buffer's segment (all are copies), as before; on: a recording that fills at least half
  of its segment is the segment itself (no copy), the command buffer then has a fresh segment of the same size, and a
  smaller one is a copy;
- copy_bytes goes back to 0 when every handle is freed, and every block the pool handed out comes back to it (the pool's
  kept bytes equal what was ever allocated from the heap: no block lost or freed twice, sizes by class);
- an EndRecording with no BeginRecording before it (a segment with fewer bytes than a prefix) does not underflow;
- the recordings' log line's counters: `rec_handed` is the recordings handed off, `pool_heap_n` / `pool_heap_bytes` the
  blocks the pool took from the heap.

`--bench` prints a micro-benchmark (not a frame rate): the time of a recording of 64 KB to 2 MB in records of 32 to 256
bytes, then its EndRecording, with the switch on and off, the segment and the copies' blocks reused as in a frame.

python -I -B tests/test_nvn_rec_handoff.py [--cc clang] [--bench]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between  # noqa: E402

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]
ENV_ON_H = ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
typedef int SRWLOCK;
typedef long long LONG64;
#define SRWLOCK_INIT 0
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
static LONG64 InterlockedAdd64(volatile LONG64 *v, LONG64 d) { return *v += d; }
static LONG64 InterlockedIncrement64(volatile LONG64 *v) { return ++*v; }
static uint64_t heap_bytes;   /* (every block the pool took from the heap) */
static void *hos_xmalloc(size_t s, const char *what) {
    void *p = malloc(s);
    if (!p) { fprintf(stderr, "%s\n", what); exit(3); }
    heap_bytes += s;
    return p;
}
'''

MAIN = r'''
static void require(int ok, const char *m) { if (!ok) { fprintf(stderr, "FAIL: %s\n", m); exit(1); } }
static uint64_t rng = 88172645463325252ull;
static uint64_t next(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
/* (cmd_alloc's way: room reserved, the record written at cur, cur moved on) */
static void put(cmd_rec *r, const uint8_t *src, uint32_t size) {
    cmd_reserve_rec(r, size);
    memcpy(r->cur, src, size);
    r->cur += size;
}
typedef struct { uint8_t *h; uint8_t *ref; size_t n; } Held;
static int in_seg(const uint8_t *h, const uint8_t *lo, const uint8_t *hi) { return h >= lo && h < hi; }
static void free_handle(Held *k) {   /* (free_dead_copies' way) */
    copy_prefix *pre = (copy_prefix *)k->h - 1;
    require(pre->magic == COPY_MAGIC, "a handle's prefix has the copy magic");
    require(pre->bytes == sizeof *pre + k->n, "a handle's prefix counts its bytes");
    InterlockedAdd64(&copy_bytes, -(LONG64)pre->bytes);
    pool_put(pre, (unsigned)pre->cls);
    free(k->ref);
    k->h = NULL;
}
static uint64_t kept(void) { uint64_t s = 0; for (int c = 0; c <= POOL_MAX; c++) s += pool_bytes[c]; return s; }
static double now_s(void) { struct timespec t; timespec_get(&t, TIME_UTC); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv) {
    const int on = rec_handoff_on();
    const int bench = argc > 1 && !strcmp(argv[1], "bench");
    if (bench) {
        /* a frame's big recordings: one command buffer, a recording of `size` bytes in records of 32 to 256 bytes, ended,
           its handle freed two recordings later (copies live until their control memory is added again) */
        static uint8_t rec[256];
        for (int i = 0; i < 256; i++) rec[i] = (uint8_t)i;
        const size_t sizes[] = {64u << 10, 256u << 10, 1u << 20, 2u << 20};
        for (int s = 0; s < 4; s++) {
            cmd_rec r = {0};
            Held ring[3] = {{0}};
            double best = 1e9;
            for (int rep = 0; rep < 7; rep++) {
                const int reps = (int)((64u << 20) / sizes[s]);
                const double t0 = now_s();
                for (int k = 0; k < reps; k++) {
                    rec_begin(&r);
                    for (size_t got = 0; got < sizes[s];) {
                        const uint32_t n = 32 + (uint32_t)(next() % 225) / 8 * 8;
                        put(&r, rec, n);
                        got += n;
                    }
                    Held *slot = &ring[k % 3];
                    if (slot->h) {
                        copy_prefix *pre = (copy_prefix *)slot->h - 1;
                        InterlockedAdd64(&copy_bytes, -(LONG64)pre->bytes);
                        pool_put(pre, (unsigned)pre->cls);
                    }
                    slot->h = rec_end(&r);
                }
                const double t = (now_s() - t0) / reps * 1e6;
                if (t < best) best = t;
            }
            printf("bench: HOS_NVN_REC_HANDOFF %s: a %5zu KB recording and its end: %8.1f us (best of 7)\n", on ? "on " : "off",
                   sizes[s] >> 10, best);
        }
        return 0;
    }
    enum { BUFS = 4, HELD = 64 };
    cmd_rec bufs[BUFS];
    memset(bufs, 0, sizeof bufs);
    Held held[HELD];
    memset(held, 0, sizeof held);
    static uint8_t src[4096];
    int handed = 0, copied = 0;
    for (int it = 0; it < 3000; it++) {
        cmd_rec *r = &bufs[next() % BUFS];
        /* a recording's size: mostly small, some large (up to 1.5 MB: segments grow to 2 MB), a few empty */
        const uint64_t pick = next() % 100;
        const size_t want = pick < 70 ? 16 + next() % 2048 : pick < 90 ? 16 + next() % (96u << 10) : 16 + next() % (1536u << 10);
        const int begun = (next() % 50) != 0;   /* (one in fifty: an EndRecording with no BeginRecording before it) */
        if (begun) rec_begin(r);
        else if (r->seg) r->cur = r->seg;   /* (not begun: what was put since the segment's start is the recording, as before) */
        uint8_t *ref = (uint8_t *)malloc(want + 4096);
        size_t n = 0;
        while (n < want) {
            uint32_t sz = 8 + (uint32_t)(next() % 4089);
            sz = (sz + 7) & ~7u;
            for (uint32_t i = 0; i < sz; i++) src[i] = (uint8_t)next();
            put(r, src, sz);
            memcpy(ref + n, src, sz);
            n += sz;
        }
        uint8_t *const lo = r->seg, *const hi = r->end;
        const size_t cap = (size_t)(r->end - r->seg);
        uint8_t *h = rec_end(r);
        const int inside = in_seg(h, lo, hi);
        if (!on) {
            require(!inside, "off: a handle is a copy, never the command buffer's segment");
            require(r->seg == lo, "off: the command buffer keeps its segment");
        } else if (begun && (sizeof(copy_prefix) + n) * 2 >= cap) {
            require(h == lo + sizeof(copy_prefix), "on: a recording filling half its segment is the segment itself");
            require(r->seg != lo && (size_t)(r->end - r->seg) == cap, "on: the command buffer gets a fresh segment of its size");
            handed++;
        } else {
            require(!inside, "on: a recording under half its segment is copied");
            copied++;
        }
        require(memcmp(h, ref, n) == 0, "a handle holds the bytes recorded");
        Held *slot = &held[next() % HELD];
        if (slot->h) {
            require(memcmp(slot->h, slot->ref, slot->n) == 0, "an older handle still holds its bytes after later recordings");
            free_handle(slot);
        }
        slot->h = h, slot->ref = ref, slot->n = n;
    }
    for (int i = 0; i < HELD; i++)
        if (held[i].h) {
            require(memcmp(held[i].h, held[i].ref, held[i].n) == 0, "a kept handle holds its bytes at the end");
            free_handle(&held[i]);
        }
    require(copy_bytes == 0, "copy_bytes back to 0 once every handle is freed");
    for (int b = 0; b < BUFS; b++)
        if (bufs[b].seg) pool_put(bufs[b].seg, pool_class((size_t)(bufs[b].end - bufs[b].seg)));   /* (cmd_release's way) */
    require(kept() == heap_bytes, "every block the pool handed out came back to it");
    if (on) require(handed > 50 && copied > 1000, "on: both ways taken");
    require(rec_handed == (LONG64)handed, "rec_handed counts the recordings handed off (0 when off)");
    require(pool_heap_n > 0 && pool_heap_bytes == (LONG64)heap_bytes, "pool_heap_n / pool_heap_bytes count the heap's blocks");
    printf("ok: HOS_NVN_REC_HANDOFF %s, %d recordings handed over, %d copied, %.1f MB from the heap\n", on ? "on" : "off",
           handed, copied, heap_bytes / 1048576.0);
    return 0;
}
'''


def source_pieces(nvn):
    return [
        between(nvn, "#define POOL_MIN 6", "/* (longshot) A command buffer's recording buffer lives in host memory"),
        between(nvn, "typedef struct { uint64_t owner; uint8_t *seg, *cur, *end; } cmd_rec;", "#define CMD_CHUNK_BITS"),
        "#define OP_RESERVE 24\nstatic volatile LONG64 seg_bytes, seg_count;",
        block(nvn, "static void cmd_reserve_rec("),
        between(nvn, "static SRWLOCK copy_lock = SRWLOCK_INIT;", "/* released copies wait until the replay"),
        between(nvn, "static int rec_handoff_on(void) {", "NV(nvnCommandBufferBeginRecording)"),
        block(nvn, "static uint8_t *flatten("),
        block(nvn, "static uint8_t *rec_end("),
    ]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default="clang")
    ap.add_argument("--bench", action="store_true")
    a = ap.parse_args()
    cc = shutil.which(a.cc)
    if not cc:
        raise SystemExit("SKIP: no %s" % a.cc)
    nvn = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")
    if "rec_begin(r);" not in block(nvn, "NV(nvnCommandBufferBeginRecording)"):
        raise SystemExit("FAIL: BeginRecording does not start its recording with rec_begin")
    if "rec_end(cmd_host(o))" not in block(nvn, "NV(nvnCommandBufferEndRecording)"):
        raise SystemExit("FAIL: EndRecording does not make its handle with rec_end")
    code = ENV_ON_H.read_text(encoding="utf-8") + HARNESS + "\n".join(source_pieces(nvn)) + MAIN
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "rec_handoff.c")
        exe = os.path.join(tmp, "rec_handoff.exe" if os.name == "nt" else "rec_handoff")
        Path(src).write_text(code, encoding="utf-8")
        flags = ["-O2", "-std=gnu11", "-w"]
        if os.name != "nt":
            flags.append("-fsanitize=address,undefined")
        r = subprocess.run([cc, *flags, src, "-o", exe], capture_output=True, text=True)
        if r.returncode:
            sys.stderr.write(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not build")
        for value in (None, "0"):
            env = dict(os.environ)
            env.pop("HOS_NVN_REC_HANDOFF", None)
            if value:
                env["HOS_NVN_REC_HANDOFF"] = value
            r = subprocess.run([exe] + (["bench"] if a.bench else []), capture_output=True, text=True, env=env, timeout=600)
            sys.stdout.write(r.stdout)
            if r.returncode:
                sys.stderr.write(r.stderr)
                raise SystemExit("FAIL: HOS_NVN_REC_HANDOFF %s" % ("=" + value if value else "unset"))
    print("ok: test_nvn_rec_handoff")


if __name__ == "__main__":
    main()
