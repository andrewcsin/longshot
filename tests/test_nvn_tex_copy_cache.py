"""A recording thread's texture copies come from its own small cache when the object at an address still holds what the
copy holds (HOS_NVN_TEX_COPY_CACHE, on unless 0; host/nvn_native.c tex_copy), and are the same copies the table gives.

The real tex_copy, its switch's reader, the copies' table (pins, pin_slots, pin_lock, pin_hash, pin_same, pins_grow) and
the check that the serial is nvn_tex's last member are cut out of the source with tests/srccut.py and compiled with
stand-ins: guest addresses are host addresses, the lock counts how often each thread takes it, threads are Windows threads
on Windows and pthreads elsewhere. Checks, with the switch off (0, ...) and on (unset, 1, ...), each in a process of its
own with the variable set (or removed) in the child's environment:

- the switch's first read is a lookup's; afterwards the variable is set the other way and the answer stays (read once):
  removed, 0, off, No, false, empty, 1, yes, 2 (not an off word: on) and 0 again;
- 20,000 lookups of texture objects at 300 addresses (some sharing one of the cache's 64 slots), rewritten between them:
  initialized again with a new serial and the same content (TOTK's transient targets), or another content, or another
  texture's content. Every copy returned holds the object's content (the serial left out), and there is one copy per
  content: the copy a lookup returns is the one the first lookup of that content made, whichever address and thread
  asked. On, a lookup of an object unchanged since this thread's last lookup at its address takes no lock; off, every
  lookup takes the lock, as before;
- serial: an object looked up, initialized again with only its serial new, looked up again: the same copy, no lock (on)
  or the lock (off); then another content: the lock and that content's copy;
- threads: the main thread looks an object up; a second thread's first lookup of it takes the lock and its second does
  not (on); that thread then looks up every other object, one of which shares the slot; the main thread's next lookup of
  its object still takes no lock (on): each thread's cache is its own;
- growth: the main thread looks an object up; another thread makes 33,000 more copies, so the table grows while full of
  copies; the main thread's next lookup gives the copy it had, without the lock (on) or through the grown table (off);
- counts: a new thread's 2,048 lookups of one unchanged object add 2,048 lookups to the recordings' log line's count, and
  2,047 answered by its kept copy (on) or none (off);
- race: eight threads read the switch for the first time together, the variable reader answering each differently: every
  thread gets one answer (a separate build of tex_copy_cache_on with its reader replaced).

python -I -B tests/test_nvn_tex_copy_cache.py [--cc <C compiler>]   (default: $CC, a command with its arguments too; else
on Windows LONGSHOT_MINGW's clang or the clone's llvm-mingw; else clang, gcc or cc)
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from compiler_command import parse_compiler   # noqa: E402
from srccut import block, between   # noqa: E402

SWITCH = "HOS_NVN_TEX_COPY_CACHE"
# (the switch in each run's environment, None: removed; and the answer it gives: on unless an off word)
CASES = ((None, 1), ("0", 0), ("off", 0), ("No", 0), ("false", 0), ("", 0), ("1", 1), ("yes", 1), ("2", 1), ("0", 0))

ROOT = Path(__file__).resolve().parents[1]

# (threads: Windows threads on Windows, pthreads elsewhere; fx_run_n starts n threads of f(i) and waits for them)
THREADS = r"""
#ifdef _WIN32
#include <windows.h>
static void fx_yield(void) { SwitchToThread(); }
#else
#include <pthread.h>
#include <sched.h>
static void fx_yield(void) { sched_yield(); }
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef void (*fx_fn)(int);
static fx_fn fx_f;
#ifdef _WIN32
static DWORD WINAPI fx_entry(LPVOID a) { fx_f((int)(intptr_t)a); return 0; }
static void fx_run_n(fx_fn f, int n) {
    HANDLE t[16];
    fx_f = f;
    for (int i = 0; i < n; i++) if (!(t[i] = CreateThread(NULL, 0, fx_entry, (LPVOID)(intptr_t)i, 0, NULL))) exit(35);
    for (int i = 0; i < n; i++) WaitForSingleObject(t[i], INFINITE), CloseHandle(t[i]);
}
#else
static void *fx_entry(void *a) { fx_f((int)(intptr_t)a); return NULL; }
static void fx_run_n(fx_fn f, int n) {
    pthread_t t[16];
    fx_f = f;
    for (int i = 0; i < n; i++) if (pthread_create(&t[i], NULL, fx_entry, (void *)(intptr_t)i)) exit(35);
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
}
#endif
"""

FIXTURE = THREADS + r"""
#include <stddef.h>
#include <string.h>
#include "rx_nvn.h"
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
static void *hos_xcalloc(size_t n, size_t size, const char *what) { (void)what; void *p = calloc(n, size); if (!p) exit(22); return p; }
static void *hos_xmalloc(size_t n, const char *what) { (void)what; void *p = malloc(n); if (!p) exit(22); return p; }
/* (the lock: a spin lock that counts, per thread and in all, how often it is taken) */
typedef struct { int v; } fx_lock;
#undef SRWLOCK_INIT
#define SRWLOCK fx_lock
#define SRWLOCK_INIT {0}
#define AcquireSRWLockExclusive fx_acquire
#define ReleaseSRWLockExclusive fx_release
static _Thread_local long locks;
static void fx_acquire(fx_lock *l) { while (__atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE)) fx_yield(); locks++; }
static void fx_release(fx_lock *l) { __atomic_store_n(&l->v, 0, __ATOMIC_RELEASE); }
static size_t npins;
static int64_t tex_looked, tex_kept;
@KERNEL@
@CODE@

#define NOBJ 300
#define NCONTENT 40
static nvn_tex *objs;        /* (the guest's texture objects) */
static nvn_tex content[NCONTENT];
static const nvn_tex *first[NCONTENT];   /* (the copy the first lookup of each content made) */
static int seen;
static fx_lock check_lock;
static uint64_t serial = 1;
static uint32_t rng = 12345;
static uint32_t next(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }
static void put(int i, int which) { objs[i] = content[which]; objs[i].serial = __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED); }
static int which_of(const nvn_tex *o) {
    for (int w = 0; w < NCONTENT; w++)
        if (!memcmp(&content[w], o, offsetof(nvn_tex, serial))) return w;
    exit(30);
}
static void fail(const char *what, int i) { printf("FAIL: object %d: %s\n", i, what); exit(31); }
static const nvn_tex *look(int i) {
    const nvn_tex *pin;
    tex_copy(&pin, (uint64_t)(uintptr_t)&objs[i]);
    return pin;
}
/* the copy holds the object's content and is the one copy of it */
static int check(int i, const nvn_tex *pin) {
    if (!pin || memcmp(pin, &objs[i], offsetof(nvn_tex, serial))) fail("a copy of other content", i);
    const int w = which_of(&objs[i]);
    fx_acquire(&check_lock);
    locks--;
    if (!first[w]) first[w] = pin, seen++;
    const int same = first[w] == pin;
    fx_release(&check_lock);
    if (!same) fail("a second copy of one content", i);
    return w;
}
/* a lookup of object i taking the lock `want` times (0 or 1), giving `expect` (or any checked copy for NULL) */
static const nvn_tex *look_locks(int i, long want, const nvn_tex *expect, const char *what) {
    const long l0 = locks;
    const nvn_tex *pin = look(i);
    check(i, pin);
    if (locks - l0 != want) {
        printf("FAIL: object %d: %s: the lock taken %ld times, %ld expected\n", i, what, locks - l0, want);
        exit(40);
    }
    if (expect && pin != expect) fail(what, i);
    return pin;
}
static int on;
#define A_THREAD 7
#define A_GROW 11
static const nvn_tex *thread_pin;
static void other(int k) {   /* (another recording thread: its first look takes the lock, then every other object) */
    (void)k;
    look_locks(A_THREAD, 1, thread_pin, "another thread's first look");
    look_locks(A_THREAD, !on, thread_pin, "another thread's second look");
    for (int i = 0; i < NOBJ; i++)
        if (i != A_THREAD) check(i, look(i));
}
static void counter(int k) {   /* (a new thread's 2,048 lookups of one unchanged object) */
    (void)k;
    for (int n = 0; n < 2048; n++) check(A_GROW, look(A_GROW));
}
#define NGROW 33000
static void grower(int k) {   /* (another thread makes NGROW copies of new contents at one address) */
    (void)k;
    nvn_tex *s = (nvn_tex *)calloc(1, sizeof *s);
    for (int g = 0; g < NGROW; g++) {
        *s = content[g % NCONTENT];
        s->gpu = 0x900000000ull + (uint64_t)g * 0x1000;
        s->serial = __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED);
        const nvn_tex *pin;
        tex_copy(&pin, (uint64_t)(uintptr_t)s);
        if (!pin || memcmp(pin, s, offsetof(nvn_tex, serial))) fail("a grown copy of other content", -1);
    }
    free(s);
}
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    on = atoi(argv[1]);
    for (int w = 0; w < NCONTENT; w++) {
        memset(&content[w], 0, sizeof content[w]);
        content[w].magic = 0x584554;
        content[w].gpu = 0x100000000ull + (uint64_t)w * 0x10000;
        content[w].off = w * 256;
        content[w].layout[w % 8] = (uint8_t)w;
    }
    /* (300 objects in one array over the cache's 64 slots: addresses share a slot) */
    objs = (nvn_tex *)calloc(NOBJ, sizeof *objs);
    for (int i = 0; i < NOBJ; i++) put(i, i % NCONTENT);
    const nvn_tex *none = (const nvn_tex *)1;
    tex_copy(&none, 0);
    if (none) { printf("FAIL: no texture is not NULL\n"); return 33; }
    check(0, look(0));   /* (the switch's first read) */
    read_once(tex_copy_cache_on, "HOS_NVN_TEX_COPY_CACHE", on);
    long calls = 0, quiet = 0, quiet_locks = 0;
    const long locks0 = locks;
    for (int n = 0; n < 20000; n++) {
        const int i = (int)(next() % NOBJ);
        const uint32_t r = next() % 16;
        int changed = 1;
        if (r == 0) put(i, (int)(next() % NCONTENT));                       /* another content */
        else if (r == 1) put(i, which_of(&objs[i]));                        /* initialized again, the same content */
        else if (r == 2) put(i, (i + 1) % NCONTENT);                        /* another texture's content */
        else changed = 0;
        const nvn_tex *pin = look(i);
        check(i, pin);
        calls++;
        if (!changed) {   /* (the same lookup again at once: on, this thread's cache has it whatever came before) */
            const long again = locks;
            if (look(i) != pin) fail("another copy on a second look", i);
            quiet++, quiet_locks += locks - again;
        }
    }
    if (on && quiet_locks) { printf("FAIL: on, a repeated look took the lock\n"); return 37; }
    if (!on && quiet_locks != quiet) { printf("FAIL: off, a look went round the table\n"); return 38; }
    if (on && locks - locks0 >= calls) { printf("FAIL: on, the lock was taken for every lookup\n"); return 39; }
    /* (serial: initialized again with only its serial new, then another content) */
    const int s = 5;
    const nvn_tex *p1 = look(s);
    check(s, p1);
    put(s, which_of(&objs[s]));
    look_locks(s, !on, p1, "initialized again, the same content");
    put(s, (which_of(&objs[s]) + 1) % NCONTENT);
    look_locks(s, 1, NULL, "another content");
    /* (threads: the main thread's object, another thread's first and second looks, then every other object) */
    thread_pin = look(A_THREAD);
    check(A_THREAD, thread_pin);
    look_locks(A_THREAD, !on, thread_pin, "the main thread's second look");
    fx_run_n(other, 1);
    look_locks(A_THREAD, !on, thread_pin, "the main thread's look after another thread's");
    /* (growth: the table grows while full of copies; the main thread's copy kept) */
    const nvn_tex *pg = look(A_GROW);
    check(A_GROW, pg);
    const size_t slots = pin_slots;
    fx_run_n(grower, 1);
    if (pin_slots <= slots) { printf("FAIL: the table did not grow (%zu slots)\n", pin_slots); return 41; }
    look_locks(A_GROW, !on, pg, "after the table grew");
    if ((size_t)seen + NGROW != npins) { printf("FAIL: %zu copies made for %d contents\n", npins, seen + NGROW); return 36; }
    const int64_t looked0 = tex_looked, kept0 = tex_kept;
    fx_run_n(counter, 1);
    if (tex_looked - looked0 != 2048 || tex_kept - kept0 != (on ? 2047 : 0)) {
        printf("FAIL: %lld lookups and %lld answered by the kept copy counted, 2048 and %d expected\n",
               (long long)(tex_looked - looked0), (long long)(tex_kept - kept0), on ? 2047 : 0);
        return 42;
    }
    printf("%s: %ld lookups, %ld repeated looks took the lock %ld times, %zu copies for %d contents, the table %zu slots; "
           "serial, threads, growth\n", on ? "on" : "off", calls, quiet, quiet_locks, npins, seen + NGROW, pin_slots);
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

# (tex_copy_cache_on alone, its variable reader replaced: each caller gets a different answer once all have come in)
RACE = THREADS + r"""
#define NRACE 8
static int arrived;
static int race_reader(const char *name) {
    (void)name;
    const int k = __atomic_fetch_add(&arrived, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&arrived, __ATOMIC_ACQUIRE) < NRACE) fx_yield();
    return k & 1;
}
#define env_on(name) race_reader(name)
#define env_on_or(name, def) race_reader(name)
@CODE@
static int got[NRACE];
static void racer(int i) { got[i] = tex_copy_cache_on(); }
int main(void) {
    fx_run_n(racer, NRACE);
    for (int i = 0; i < NRACE; i++)
        if (got[i] != got[0]) { fprintf(stderr, "FAIL: thread %d got %d, thread 0 got %d\n", i, got[i], got[0]); return 4; }
    if (arrived != NRACE) { fprintf(stderr, "FAIL: the variable read %d times\n", arrived); return 4; }
    printf("%d threads, one answer: %d\n", NRACE, got[0]);
    return 0;
}
"""


def compiler(given):
    """--cc, else $CC (a command with its arguments too), else on Windows the configured llvm-mingw's clang
    (LONGSHOT_MINGW) or the clone's llvm-mingw folder, as run_all.py finds it, else clang, gcc or cc on PATH"""
    for c in (given, os.environ.get("CC")):
        if c:
            return parse_compiler(c)
    if os.name == "nt":
        for folder in (os.environ.get("LONGSHOT_MINGW", ""), str(ROOT / "llvm-mingw")):
            if folder and os.path.isfile(os.path.join(folder, "bin", "clang.exe")):
                return [os.path.join(folder, "bin", "clang.exe")]
    for n in ("clang", "gcc", "cc"):
        if shutil.which(n):
            return [shutil.which(n)]
    raise SystemExit("test_nvn_tex_copy_cache: no C compiler (pass --cc or set CC)")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", help="C compiler command (default: $CC, else LONGSHOT_MINGW's or the clone's clang on "
                                     "Windows, else clang, gcc or cc)")
    args = parser.parse_args()
    cc = compiler(args.cc)
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    code = "\n".join([between(nvn, "static nvn_tex **pins;", "static uint64_t pin_hash("),
                      block(nvn, "static uint64_t pin_hash("), block(nvn, "static int pin_same("),
                      block(nvn, "static void pins_grow("),
                      between(nvn, "_Static_assert(offsetof(nvn_tex, serial)", "\n"),
                      between(nvn, "static int tex_copy_cache_on(", "static void tex_copy(const nvn_tex **dst"),
                      block(nvn, "static void tex_copy(const nvn_tex **dst, uint64_t t) {")])
    fixture = FIXTURE.replace("@KERNEL@", KERNEL if "lsasm_fnv1a64" in code else "").replace("@CODE@", code)
    race_c = RACE.replace("@CODE@", block(nvn, "static int tex_copy_cache_on("))
    threads = [] if os.name == "nt" else ["-pthread"]
    with tempfile.TemporaryDirectory(prefix="nvn-tex-copy-") as tmp:
        exe, race = Path(tmp) / "texcopy.exe", Path(tmp) / "race.exe"
        for name, text, out in (("texcopy.c", fixture, exe), ("race.c", race_c, race)):
            src = Path(tmp) / name
            src.write_text(text, encoding="utf-8")
            subprocess.run(cc + ["-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                                 "-I" + str(ROOT / "gpu" / "render"), "-I" + str(ROOT / "gpu" / "vk" / "compat"), str(src),
                                 "-o", str(out)] + threads,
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
        print("%s removed, 0, off, No, false, empty, 1, yes, 2 and 0 again: the answers expected at the first lookup, "
              "read once" % SWITCH)
        for _ in range(5):
            r = subprocess.run([str(race)], capture_output=True, text=True, timeout=60)
            if r.returncode:
                sys.stdout.write(r.stdout + r.stderr)
                raise SystemExit("FAIL: threads reading the switch first together: exit %d" % r.returncode)
        print("five times: " + r.stdout.strip())
    print("PASS: texture copies come from the thread's cache while the object holds the same, the same copies as the table")


if __name__ == "__main__":
    main()
