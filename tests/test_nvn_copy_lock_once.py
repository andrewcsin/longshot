"""AddControlMemory's release of the recordings made in that control memory put off to the command buffer's next
EndRecording, in the copy_lock section that EndRecording takes anyway (HOS_NVN_COPY_LOCK_ONCE, host/nvn_native.c),
releases what the release at AddControlMemory released (HOS_NVN_COPY_LOCK_ONCE=0), never earlier and never later than
that command buffer's next EndRecording, AddControlMemory or Finalize.

The real code cut out of the source with tests/srccut.py: AddControlMemory, BeginRecording, EndRecording, the command
buffers' slot table (cmd_adopt, cmd_host, cmd_release), the recording segment (cmd_reserve_rec, cmd_alloc), flatten,
the copies' buckets (copy_track, copy_retire, rec_keep, release_range, release_copies) and the dead copies' list, with
stand-ins for the handle set (logging what leaves it), the pool, the guest window and the replay's counts. Six command
buffers add control memory (ranges that other command buffers' ranges overlap, so that what one records lands in
another's memory), record, and are finalized and initialized again, the same deterministic run with the switch on and
off. Checks:

- every copy the release at AddControlMemory lets go is let go with the switch on at that call or later, and at the
  latest at that command buffer's next EndRecording, AddControlMemory or Finalize; a copy it keeps is kept (copies other
  command buffers record in that memory after it was added included);
- copy_lock is taken once a recording with the switch on, and by AddControlMemory or Finalize only when a release was
  still waiting; with it off, once a recording and once at each AddControlMemory, as before.

The switch is the real one (gpu/vk/compat/longshot_env.h's env_on_or), set in each run's own process: unset, 0, off,
No, 1, yes, 2 (not one of the off words: on) and 0 again, the runs of one answer the same; each run checks the answer
at its first read, then sets the variable the other way and checks copy_lock_once still answers the same (read once).

python -I -B tests/test_nvn_copy_lock_once.py [--cc <C compiler>]   (default: $CC, else on Windows LONGSHOT_MINGW's
clang, else clang, gcc or cc)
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

SWITCH = "HOS_NVN_COPY_LOCK_ONCE"
# (the switch in each run's environment, None: unset; and the answer it gives)
CASES = ((None, 1), ("0", 0), ("off", 0), ("No", 0), ("1", 1), ("yes", 1), ("2", 1), ("0", 0))

ROOT = Path(__file__).resolve().parents[1]

PRELUDE = r"""
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx_nvn.h"
typedef int SRWLOCK;
typedef long LONG;
typedef long long LONG64;
#define SRWLOCK_INIT 0
@COPY_LOCK@
static long long copy_sections;
static void AcquireSRWLockExclusive(SRWLOCK *l) { if ((*l)++) exit(30); if (l == &copy_lock) copy_sections++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { if (--*l) exit(31); }
static LONG InterlockedIncrement(volatile LONG *v) { return ++*v; }
static LONG64 InterlockedAdd64(volatile LONG64 *v, LONG64 d) { return *v += d; }
static LONG64 InterlockedIncrement64(volatile LONG64 *v) { return ++*v; }
static LONG64 InterlockedDecrement64(volatile LONG64 *v) { return --*v; }
static void die(const char *fmt, ...) { fprintf(stderr, "die: %s\n", fmt); exit(3); }
static void *hos_xcalloc(size_t n, size_t s, const char *what) { void *p = calloc(n, s); if (!p) die(what); return p; }
static void *hos_xrealloc(void *o, size_t s, const char *what) { void *p = realloc(o, s); if (!p) die(what); return p; }
static void hos_log(const char *fmt, ...) { (void)fmt; }
#define HOS_LOG_DEBUG 0
static void hos_log_at(int level, const char *fmt, ...) { (void)level, (void)fmt; }
static int hos_vcore_away(void) { return 0; }
static void hos_vcore_back(void) {}
static int test_once;
#include "longshot_env.h"
static void set_env(const char *name, const char *v) {
#ifdef _WIN32
    static char kv[128];
    snprintf(kv, sizeof kv, "%s=%s", name, v);
    _putenv(kv);
#else
    setenv(name, v, 1);
#endif
}
/* (the switch read once: its first answer the one expected, and the same after the variable is set the other way) */
static void read_once(int (*reader)(void), const char *name, int want) {
    if (reader() != want) { fprintf(stderr, "FAIL: %s answers %d at its first read, %d expected\n", name, !want, want); exit(5); }
    set_env(name, want ? "0" : "1");
    if (reader() != want) { fprintf(stderr, "FAIL: %s read again after the variable changed\n", name); exit(6); }
}
typedef struct { uint64_t x[32]; } Ctx;
#define NV(name) static void n_##name(Ctx *c, void *u_)
#define P(i) ((void *)(uintptr_t)c->x[i])
#define U64(i) (c->x[i])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define CB(p) ((nvn_cmd *)(p))
#define OP_RESERVE 24
#define WINDOW (1u << 22)
static uint8_t *A64_MEM;
static uint64_t h2g(const void *p) { return (uint64_t)((const uint8_t *)p - A64_MEM); }
static void *gw(uint64_t a, uint64_t n) { if (a >= WINDOW || n > WINDOW - a) die("gw"); return A64_MEM + a; }
static void *hos_guest_range(uint64_t a, uint64_t n) { return a < WINDOW && n <= WINDOW - a ? A64_MEM + a : NULL; }
/* (the replay: what was pushed and replayed; held submits) */
static uint64_t pushed, replayed;
uint64_t rx_nvn_pushed(void) { return pushed; }
uint64_t rx_nvn_replayed(void) { return replayed; }
static uint64_t held_count(void) { return 0; }
/* (the pool: the copies in an arena, numbered in the order they are made; segments from the heap) */
#define POOL_MAX 26
#define NCOPY 20000
static uint8_t arena[NCOPY][64];
static int next_copy;
static int pool_off(void) { return 1; }
static unsigned pool_class(size_t n) { (void)n; return POOL_MAX + 1; }
static void *pool_get(size_t n, unsigned *cls, const char *what) {
    *cls = POOL_MAX + 1;
    if (!strcmp(what, "native NVN: recording copy")) {
        if (n > sizeof arena[0] || next_copy == NCOPY) die("arena");
        return arena[next_copy++];
    }
    void *p = malloc(n);
    if (!p) die(what);
    return p;
}
static void pool_put(void *b, unsigned cls) {
    (void)cls;
    if ((uint8_t *)b >= &arena[0][0] && (uint8_t *)b < &arena[NCOPY][0]) return;
    free(b);
}
static int copy_id(uint64_t h) { return (int)(((const uint8_t *)(uintptr_t)h - 24 - &arena[0][0]) / 64); }
static int op_now;
static void live_handle_add(uint64_t h) { (void)h; }
static void live_handle_remove(uint64_t h) { printf("R %d %d\n", copy_id(h), op_now); }
static size_t npins;
static void *watch_draw_cmd;
static uint64_t watch_handles[16];
static int nwatch_handles;
static size_t sweep_overwritten_copies(void) { return 0; }
"""

DRIVER = r"""
static uint64_t rs = 0x243F6A8885A308D3ull;
static uint64_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return rs; }
#define NCB 6
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    test_once = atoi(argv[1]);
    read_once(copy_lock_once, "HOS_NVN_COPY_LOCK_ONCE", test_once);
    A64_MEM = (uint8_t *)calloc(1, WINDOW);
    if (!A64_MEM) die("window");
    nvn_cmd *cbs = (nvn_cmd *)(A64_MEM + 4096);   /* (the objects; control memory from 64 KiB on) */
    Ctx c;
    for (op_now = 0; op_now < 12000; op_now++) {
        const int x = (int)(rnd() % NCB);
        nvn_cmd *o = &cbs[x];
        const uint64_t r = rnd() % 100;
        const long long before = copy_sections;
        char kind;
        memset(&c, 0, sizeof c);
        c.x[0] = (uint64_t)(uintptr_t)o;
        if (r < 30) {   /* (control memory: one of 16 chunks of 4 KiB, 1 to 4 KiB of it; others' chunks overlap) */
            kind = 'A';
            c.x[1] = 0x10000 + (rnd() % 16) * 0x1000 + (rnd() % 4) * 0x400;
            c.x[2] = 0x400 * (1 + rnd() % 4);
            n_nvnCommandBufferAddControlMemory(&c, NULL);
        } else if (r < 97) {
            kind = 'E';
            n_nvnCommandBufferBeginRecording(&c, NULL);
            c.x[0] = (uint64_t)(uintptr_t)o;
            n_nvnCommandBufferEndRecording(&c, NULL);
        } else {   /* (Finalize, then Initialize again: no control memory until it is added) */
            kind = 'F';
            cmd_release(o);
            memset(o, 0, sizeof *o);
        }
        if (rnd() % 8 == 0) pushed += 1 + rnd() % 3;
        if (rnd() % 8 == 0) replayed = pushed;
        printf("= %d %c %d %lld\n", op_now, kind, x, copy_sections - before);
    }
    return 0;
}
"""


def line(text, marker):
    """The source line starting with marker (once in the source)"""
    return between(text, marker, "\n")


def fixture():
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    table = nvn.rindex("typedef struct {", 0, nvn.index("} cmd_rec;"))   # (the slot table: cmd_rec to cmd_slot)
    pieces = [
        line(nvn, "typedef struct { uint64_t magic, bytes, cls; } copy_prefix;"),
        line(nvn, "#define COPY_MAGIC "),
        line(nvn, "#define COPY_MARK "),
        line(nvn, "#define SWEEP_EVERY "),
        line(nvn, "static volatile LONG64 copy_bytes;"),
        between(nvn, "typedef struct { uint64_t ctl;", "static size_t npins;"),   # (the buckets, ncopies)
        line(nvn, "static unsigned rec_shift = 16;"),
        block(nvn, "static unsigned rec_bucket("),
        line(nvn, "static uint64_t rec_born;"),
        line(nvn, "typedef struct { copy_prefix *p; uint64_t after; } dead_copy;"),
        line(nvn, "static dead_copy *dead;"),
        line(nvn, "static size_t ndead, cap_dead;"),
        line(nvn, "static uint64_t dead_first = UINT64_MAX;"),
        block(nvn, "static void free_dead_copies("),
        block(nvn, "static void dead_copy_add("),
        block(nvn, "static void copy_retire("),
        block(nvn, "static void copy_track("),
        block(nvn, "static void rec_keep("),
        block(nvn, "static void rec_buckets_make("),
        block(nvn, "static void release_range("),
        block(nvn, "static void release_copies(uint64_t lo, uint64_t hi, uint64_t born) {"),
        nvn[table:nvn.index("static cmd_rec *cmd_slot(", table)],
        block(nvn, "static cmd_rec *cmd_slot("),
        block(nvn, "static cmd_rec *cmd_adopt("),
        block(nvn, "static cmd_rec *cmd_host("),
        line(nvn, "static volatile LONG64 seg_bytes, seg_count;"),
        block(nvn, "static void cmd_release("),
        block(nvn, "static void put_hdr("),
        block(nvn, "static void cmd_reserve_rec("),
        block(nvn, "static uint8_t *cmd_alloc("),
        block(nvn, "static uint8_t *flatten("),
        block(nvn, "static int copy_lock_once("),
        block(nvn, "NV(nvnCommandBufferAddControlMemory)"),
        block(nvn, "NV(nvnCommandBufferBeginRecording)"),
        block(nvn, "NV(nvnCommandBufferEndRecording)"),
    ]
    prelude = PRELUDE.replace("@COPY_LOCK@", line(nvn, "static SRWLOCK copy_lock = SRWLOCK_INIT;"))
    return prelude + "\n".join(pieces) + DRIVER


def run(exe, value, once):
    env = {k: v for k, v in os.environ.items() if k != SWITCH}
    if value is not None:
        env[SWITCH] = value
    r = subprocess.run([str(exe), str(once)], env=env, capture_output=True, text=True, timeout=300)
    if r.returncode:
        sys.stdout.write(r.stderr)
        raise SystemExit("FAIL: %s=%r: exit %d" % (SWITCH, value, r.returncode))
    ops, released = [], {}
    for text in r.stdout.splitlines():
        f = text.split()
        if f[0] == "=":
            ops.append((f[2], int(f[3]), int(f[4])))
        elif f[0] == "R":
            if int(f[1]) in released:
                raise SystemExit("FAIL: copy %s let go twice (%s=%r)" % (f[1], SWITCH, value))
            released[int(f[1])] = int(f[2])
    return ops, released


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
    raise SystemExit("test_nvn_copy_lock_once: no C compiler (pass --cc or set CC)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", help="C compiler (default: $CC, else LONGSHOT_MINGW's clang on Windows, else clang, gcc or cc)")
    args = parser.parse_args()
    cc = compiler(args.cc)
    with tempfile.TemporaryDirectory(prefix="nvn-once-") as tmp:
        src, exe = Path(tmp) / "once.c", Path(tmp) / "once.exe"
        src.write_text(fixture(), encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-Wno-unused-parameter", "-Wno-unused-variable", "-I" + str(ROOT / "gpu" / "render"),
                        "-I" + str(ROOT / "gpu" / "vk" / "compat"), str(src), "-o", str(exe)], check=True, timeout=180)
        runs = {}
        for value, once in CASES:
            got = run(exe, value, once)
            if once in runs and runs[once] != got:
                raise SystemExit("FAIL: %s=%r: not the run the other %s cases made" % (SWITCH, value, "on" if once else "off"))
            runs[once] = got
        print("%s unset, 0, off, No, 1, yes, 2 and 0 again: the answers expected, read once" % SWITCH)
        (ops_off, rel_off), (ops_on, rel_on) = runs[0], runs[1]
    if [o[:2] for o in ops_off] != [o[:2] for o in ops_on]:
        raise SystemExit("FAIL: the two runs made different operations")
    bad = []
    # (the releases: at the op off let it go or later, and by that command buffer's next op at the latest)
    nxt = {}   # (op index -> the index of the same command buffer's next op)
    last = {}
    for i, (kind, x, _) in enumerate(ops_off):
        if x in last:
            nxt[last[x]] = i
        last[x] = i
    for copy, at in sorted(rel_off.items()):
        if ops_off[at][0] != "A":
            bad.append("copy %d let go at a %s with the switch off" % (copy, ops_off[at][0]))
            continue
        on = rel_on.get(copy)
        latest = nxt.get(at)
        if (on is None and latest is not None) or (on is not None and (on < at or (latest is not None and on > latest))):
            bad.append("copy %d: let go at op %d with the switch off, at %s with it on (latest %s)" % (copy, at, on, latest))
    for copy, at in sorted(rel_on.items()):
        if copy not in rel_off:
            bad.append("copy %d let go at op %d with the switch on, kept with it off" % (copy, at))
    # (copy_lock: once a recording, twice at the first (rec_buckets_make publishes the buckets' table under it); by
    # AddControlMemory and Finalize only when a release waits, with the switch on)
    recorded, waiting = False, set()
    for i, ((kind, x, s_off), (_, _, s_on)) in enumerate(zip(ops_off, ops_on)):
        once_more = 0 if recorded else 1
        want_off = 1 + once_more if kind == "E" else int(recorded) if kind == "A" else 0
        want_on = 1 + once_more if kind == "E" else int(recorded and x in waiting) if kind in "AF" else 0
        if s_off != want_off or s_on != want_on:
            bad.append("op %d (%s of %d): copy_lock taken %d times off (want %d), %d on (want %d)" % (
                i, kind, x, s_off, want_off, s_on, want_on))
        if kind == "E":
            recorded = True
        waiting.discard(x)
        if kind == "A":
            waiting.add(x)
    if bad:
        print("\n".join(bad[:20]))
        raise SystemExit("FAIL: %d problems" % len(bad))
    adds = sum(o[0] == "A" for o in ops_off)
    late = sum(c in rel_on and rel_on[c] > rel_off[c] for c in rel_off)   # (none on: its command buffer had no op after)
    if len(rel_off) < 1000 or not late:
        raise SystemExit("FAIL: too few copies let go (%d), or none of them later (%d)" % (len(rel_off), late))
    print("%d ops (%d AddControlMemory): %d copies let go either way, %d of them at the next op of their command buffer; "
          "copy_lock %d times off, %d on" % (len(ops_off), adds, len(rel_off), late, sum(o[2] for o in ops_off),
                                            sum(o[2] for o in ops_on)))
    print("PASS: AddControlMemory's release put off to the next EndRecording lets the same copies go, no earlier and no "
          "later than that")


if __name__ == "__main__":
    main()
