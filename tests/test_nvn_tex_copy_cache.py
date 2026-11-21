"""A recording thread's texture copies come from its own small cache when the object at an address still holds what the
copy holds (HOS_NVN_TEX_COPY_CACHE, host/nvn_native.c tex_copy), and are the same copies the table gives.

The real tex_copy, its switch's reader, the copies' table (pins, pin_slots, pin_lock, pin_hash, pin_same, pins_grow) and
the check that the serial is nvn_tex's last member are cut out of the source with tests/srccut.py and compiled with
stand-ins: guest addresses are host addresses, the lock counts how often it is taken. Texture objects at 300 addresses
(some sharing one of the cache's 64 slots) are rewritten between 20,000 lookups: initialized again with a new serial and
the same content (TOTK's transient targets), or with another content, or another texture's content. Checks, with the
switch on (unset) and off (=0):

- every copy returned holds the object's content (the serial left out), and there is one copy per content: the copy a
  lookup returns is the one the first lookup of that content made, whichever address and thread asked;
- the number of copies made is the number of distinct contents seen;
- on, a lookup of an object unchanged since this thread's last lookup at its address, or initialized again with the
  same content, takes no lock; off, every lookup takes the lock, as before;
- a second thread gets the same copies, its cache its own.

The switch is the real one (gpu/vk/compat/longshot_env.h's env_on_or), set in each run's own process: unset, 0, off,
No, 1, yes, 2 (not one of the off words: on) and 0 again; each run checks the answer at its first read, then sets the
variable the other way and checks tex_copy_cache_on still answers the same (read once).

python -I -B tests/test_nvn_tex_copy_cache.py [--cc <C compiler>]   (default: $CC, else on Windows LONGSHOT_MINGW's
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

SWITCH = "HOS_NVN_TEX_COPY_CACHE"
# (the switch in each run's environment, None: unset; and the answer it gives)
CASES = ((None, 1), ("0", 0), ("off", 0), ("No", 0), ("1", 1), ("yes", 1), ("2", 1), ("0", 0))

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rx_nvn.h"
static int test_on;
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
static void die(const char *fmt, ...) { (void)fmt; exit(21); }
static void *gw(uint64_t a, uint64_t n) { (void)n; return (void *)(uintptr_t)a; }
static void *hos_xcalloc(size_t n, size_t size, const char *what) { (void)what; return calloc(n, size); }
typedef struct { pthread_mutex_t m; } SRWLOCK;
#define SRWLOCK_INIT {PTHREAD_MUTEX_INITIALIZER}
static volatile long locks;
static void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_mutex_lock(&l->m); locks++; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_mutex_unlock(&l->m); }
static size_t npins;
@KERNEL@
@CODE@

#define NOBJ 300
#define NCONTENT 40
static nvn_tex *objs;        /* (the guest's texture objects) */
static nvn_tex content[NCONTENT];
static const nvn_tex *first[NCONTENT];   /* (the copy the first lookup of each content made) */
static int seen;
static uint64_t serial = 1;
static uint32_t rng = 12345;
static uint32_t next(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }
static void put(int i, int which) { objs[i] = content[which]; objs[i].serial = serial++; }
static int which_of(const nvn_tex *o) {
    for (int w = 0; w < NCONTENT; w++)
        if (!memcmp(&content[w], o, offsetof(nvn_tex, serial))) return w;
    exit(30);
}
static int check(int i, const nvn_tex *pin) {
    if (!pin || memcmp(pin, &objs[i], offsetof(nvn_tex, serial))) { printf("FAIL: object %d: a copy of other content\n", i); exit(31); }
    const int w = which_of(&objs[i]);
    pthread_mutex_lock(&pin_lock.m);
    if (!first[w]) first[w] = pin, seen++;
    const int same = first[w] == pin;
    pthread_mutex_unlock(&pin_lock.m);
    if (!same) { printf("FAIL: object %d: a second copy of one content\n", i); exit(32); }
    return w;
}
static void *other(void *arg) {   /* (another recording thread: the same copies, a cache of its own) */
    (void)arg;
    for (int i = 0; i < NOBJ; i++) { const nvn_tex *pin; tex_copy(&pin, (uint64_t)(uintptr_t)&objs[i]); check(i, pin); }
    return NULL;
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    test_on = atoi(argv[1]);
    read_once(tex_copy_cache_on, "HOS_NVN_TEX_COPY_CACHE", test_on);
    for (int w = 0; w < NCONTENT; w++) {
        memset(&content[w], 0, sizeof content[w]);
        content[w].magic = 0x584554;
        content[w].gpu = 0x100000000ull + (uint64_t)w * 0x10000;
        content[w].off = w * 256;
        content[w].layout[w % 8] = (uint8_t)w;
    }
    /* (300 objects in one array over the cache's 64 slots ((t >> 4) ^ (t >> 10)) & 63: addresses share a slot) */
    objs = (nvn_tex *)calloc(NOBJ, sizeof *objs);
    for (int i = 0; i < NOBJ; i++) put(i, i % NCONTENT);
    const nvn_tex *none = (const nvn_tex *)1;
    tex_copy(&none, 0);
    if (none) { printf("FAIL: no texture is not NULL\n"); return 33; }
    long calls = 0, quiet = 0, quiet_locks = 0;
    for (int n = 0; n < 20000; n++) {
        const int i = (int)(next() % NOBJ);
        const uint32_t r = next() % 16;
        int changed = 1;
        if (r == 0) put(i, (int)(next() % NCONTENT));                       /* another content */
        else if (r == 1) put(i, which_of(&objs[i]));                        /* initialized again, the same content */
        else if (r == 2) put(i, (i + 1) % NCONTENT);                        /* another texture's content */
        else changed = 0;
        const nvn_tex *pin;
        tex_copy(&pin, (uint64_t)(uintptr_t)&objs[i]);
        check(i, pin);
        calls++;
        if (!changed) {   /* (the same lookup again at once: on, this thread's cache has it whatever came before) */
            const long again = locks;
            const nvn_tex *pin2;
            tex_copy(&pin2, (uint64_t)(uintptr_t)&objs[i]);
            if (pin2 != pin) { printf("FAIL: object %d: another copy on a second look\n", i); return 34; }
            quiet++, quiet_locks += locks - again;
        }
    }
    pthread_t t;
    if (pthread_create(&t, NULL, other, NULL) || pthread_join(t, NULL)) return 35;
    if ((size_t)seen != npins) { printf("FAIL: %zu copies made for %d contents\n", npins, seen); return 36; }
    printf("%s: %ld lookups, %ld repeated looks took the lock %ld times, %zu copies for %d contents, %ld locks in all\n",
           test_on ? "on" : "off", calls, quiet, quiet_locks, npins, seen, locks);
    if (test_on && quiet_locks) { printf("FAIL: on, a repeated look took the lock\n"); return 37; }
    if (!test_on && quiet_locks != quiet) { printf("FAIL: off, a look went round the table\n"); return 38; }
    if (test_on && locks >= calls) { printf("FAIL: on, the lock was taken for every lookup\n"); return 39; }
    return 0;
}
"""

# (pin_hash may call the FNV-1a kernel: gpu/asm/fnv.S's lsasm_fnv1a64, here in C)
KERNEL = r"""
#define LSASM_FNV1A64_BASIS 0xcbf29ce484222325ull
static uint64_t lsasm_fnv1a64(const void *p, size_t n, uint64_t h) {
    for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)p)[i]) * 0x100000001b3ull;
    return h;
}
"""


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
    raise SystemExit("test_nvn_tex_copy_cache: no C compiler (pass --cc or set CC)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", help="C compiler (default: $CC, else LONGSHOT_MINGW's clang on Windows, else clang, gcc or cc)")
    args = parser.parse_args()
    cc = compiler(args.cc)
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    code = "\n".join([between(nvn, "static nvn_tex **pins;", "static uint64_t pin_hash("),
                      block(nvn, "static uint64_t pin_hash("), block(nvn, "static int pin_same("),
                      block(nvn, "static void pins_grow("),
                      between(nvn, "_Static_assert(offsetof(nvn_tex, serial)", "\n"),
                      block(nvn, "static int tex_copy_cache_on("),
                      block(nvn, "static void tex_copy(const nvn_tex **dst, uint64_t t) {")])
    fixture = FIXTURE.replace("@KERNEL@", KERNEL if "lsasm_fnv1a64" in code else "").replace("@CODE@", code)
    with tempfile.TemporaryDirectory(prefix="nvn-tex-copy-") as tmp:
        src, exe = Path(tmp) / "texcopy.c", Path(tmp) / "texcopy.exe"
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-I" + str(ROOT / "gpu" / "render"), "-I" + str(ROOT / "gpu" / "vk" / "compat"), str(src),
                        "-o", str(exe), "-pthread"],
                       check=True, timeout=180)
        for value, on in CASES:
            env = {k: v for k, v in os.environ.items() if k != SWITCH}
            if value is not None:
                env[SWITCH] = value
            r = subprocess.run([str(exe), str(on)], env=env, capture_output=True, text=True, timeout=120)
            sys.stdout.write(r.stdout)
            if r.returncode:
                sys.stdout.write(r.stderr)
                raise SystemExit("FAIL: %s=%r: exit %d" % (SWITCH, value, r.returncode))
    print("PASS: texture copies come from the thread's cache while the object holds the same, the same copies as the table")


if __name__ == "__main__":
    main()
