"""HOS_WORKERS_SPREAD=1: the game's job workers (BaseProcExecutor*) on one logical processor of each whole core the game may
use (host/hos_thread.c pick_worker_cpus, workers_spread_cpus, hos_thread_pin).

The real choice, cut from the source and compiled as C, over CPU topologies: the cores inside the process's affinity mask
(a core it cuts in half is not used), inside the cache cores where they narrow the game, the reserved core (the render
thread's) left out; it declines without SMT, on a CPU of more than one kind of core (EfficiencyClass or the logical
processors a core has differ), and with no more such cores than the six workers. Then hos_thread_pin itself, cut whole
with the switch's reader, over stubbed affinity calls: unset and 0 make the calls main makes, 1 gives the workers the set
and every other thread what it had, HOS_PIN still wins, and the choice is logged once. Broken variants of the cut code
(both processors of a core, the reserved core included, a processor outside the process's mask, a hybrid CPU accepted, a
core of another size accepted, as many cores as workers accepted, the switch not read, every thread taken for a worker)
must fail. Where the compiler has windows.h, worker_cores' Windows branch is run too, over a fake
GetLogicalProcessorInformationEx that writes core records as Windows does (48 bytes on x64): the cores, masks above bit 31
and classes it hands the choice, and more than one processor group declined (broken variants: the group not compared, the
class not passed or made 0/1, the calling thread's group not read, a walk by the struct's size, masks cut to 32 bits).

python -I -B tests/test_workers_spread.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    if marker not in text:
        raise SystemExit('FAIL: %s not found in host/hos_thread.c' % marker)
    start = text.index(marker)
    end = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def cut(source):
    """The pieces of host/hos_thread.c the fixture compiles, by name"""
    pick = block(source, 'static uint64_t pick_worker_cpus(')
    spec =re.search(r'typedef struct \{ char pat\[40\]; long long value; \} NameSpec;', source)
    if not spec:
        raise SystemExit('FAIL: the NameSpec typedef is not found in host/hos_thread.c')
    define = re.search(r'#define HOS_JOB_WORKERS \d+[^\n]*', source)
    if not define:
        raise SystemExit('FAIL: #define HOS_JOB_WORKERS is not found in host/hos_thread.c')
    return {
        'pick': pick,
        'spread': define.group(0) + '\n' + block(source, 'static uint64_t workers_spread_cpus('),
        'specs': spec.group(0) + '\n' + block(source, 'static int parse_name_specs(') + '\n' +
                 block(source, 'static const NameSpec *match_name_spec('),
        'pin': block(source, 'void hos_thread_pin(void *h, const char *name)'),
    }


PRELUDE = r'''
#include "longshot_env.h"   /* (first: it brings stdlib.h in with getenv's deprecation off, for MSVC-target clang) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdbool.h>
#define CHECK(ok) do { if (!(ok)) { fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
typedef uintptr_t DWORD_PTR;
typedef int BOOL;
typedef struct { int unused; } SRWLOCK;
#define SRWLOCK_INIT {0}
static void AcquireSRWLockExclusive(SRWLOCK *l) { (void)l; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { (void)l; }
#define THREAD_PRIORITY_LOWEST (-2)
#define THREAD_PRIORITY_BELOW_NORMAL (-1)
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
static BOOL SetThreadPriority(void *h, int p) { (void)h, (void)p; return 1; }
static void *GetCurrentProcess(void) { return NULL; }
/* (the machine the stubs describe) */
static uint64_t g_proc = 0xFFFF, g_reserved = 0xC000, g_cache = 0;
static uint64_t t_masks[64];
static unsigned char t_classes[64];
static int t_n;
static uint64_t calls[64];   /* (SetThreadAffinityMask's masks, in order) */
static int ncalls, spread_logs;
static DWORD_PTR SetThreadAffinityMask(void *h, DWORD_PTR m) { (void)h; if (ncalls < 64) calls[ncalls++] = m; return 1; }
static BOOL GetProcessAffinityMask(void *p, DWORD_PTR *proc, DWORD_PTR *sys) { (void)p; *proc = g_proc; *sys = g_proc; return 1; }
static uint64_t process_cpus(void) { return g_proc; }
uint64_t hos_reserved_cpus(void) { return g_reserved; }
uint64_t hos_cache_cpus(void) { return g_cache; }
static void hos_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (strstr(line, "HOS_WORKERS_SPREAD")) spread_logs++;
    fprintf(stderr, "log: %s\n", line);
}
static int worker_cores(uint64_t *masks, unsigned char *classes, int max, const char **why) {
    *why = "the cores could not be read";
    for (int i = 0; i < t_n && i < max; i++) masks[i] = t_masks[i], classes[i] = t_classes[i];
    return t_n;
}
'''

FIXTURE = r'''
/* (n cores of per logical processors each from processor first, of class cls, appended to the stubs' table) */
static void add(int n, int per, int first, unsigned char cls) {
    for (int i = 0; i < n; i++, t_n++) t_masks[t_n] = ((1ull << per) - 1) << (first + i * per), t_classes[t_n] = cls;
}
static uint64_t pick(uint64_t proc, uint64_t cache, uint64_t reserved, int *cores, const char **why) {
    const uint64_t set = pick_worker_cpus(t_masks, t_classes, t_n, proc, cache, reserved, 6, cores, why);
    if (set) {   /* (what every set must be) */
        uint64_t may = proc;
        if (cache && (may & cache)) may &= cache;
        CHECK(!*why);
        CHECK(!(set & ~may));                       /* inside the process's mask (and the cache cores) */
        CHECK(!(set & reserved));                   /* never the reserved core */
        CHECK(__builtin_popcountll(set) == *cores); /* one a core */
        for (int i = 0; i < t_n; i++) CHECK(__builtin_popcountll(set & t_masks[i]) <= 1);
    } else {
        CHECK(*why);
    }
    return set;
}
static void choice(void) {
    int cores;
    const char *why;
    t_n = 0; add(8, 2, 0, 0);                                    /* this PC: 8 cores, SMT, the last reserved */
    CHECK(pick(0xFFFF, 0, 0xC000, &cores, &why) == 0x1555 && cores == 7);
    CHECK(pick(0x5555, 0, 0, &cores, &why) == 0 && cores == 0);  /* one processor a core by the mask: no whole core */
    CHECK(pick(0x00FF, 0, 0xC0, &cores, &why) == 0 && cores == 3);   /* 4 cores, one reserved: 3 for 6 workers */
    CHECK(pick(0x3FFE, 0, 0xC000, &cores, &why) == 0 && cores == 6); /* core 0 cut in half: 6 left */
    CHECK(pick(0xFFFF, 0, 0, &cores, &why) == 0x5555 && cores == 8); /* HOS_RESERVE_CORE=0: all 8 */
    t_n = 0; add(6, 2, 0, 0);                                    /* 6 cores, SMT */
    CHECK(pick(0xFFF, 0, 0xC00, &cores, &why) == 0 && cores == 5);
    CHECK(pick(0xFFF, 0, 0, &cores, &why) == 0 && cores == 6);   /* (none reserved: 6 for 6, no spare) */
    t_n = 0; add(7, 2, 0, 0);                                    /* 7 cores, none reserved: 7 for 6 */
    CHECK(pick(0x3FFF, 0, 0, &cores, &why) == 0x1555 && cores == 7);
    t_n = 0; add(16, 2, 0, 0);                                   /* 16 cores, SMT, the last reserved: 15 */
    CHECK(pick(0xFFFFFFFF, 0, 0xC0000000, &cores, &why) == 0x15555555 && cores == 15);
    CHECK(pick(0xFFFFFFFE, 0, 0xC0000000, &cores, &why) == 0x15555554 && cores == 14);   /* core 0 cut in half */
    CHECK(pick(0xFFFFFFFF, 0xFFFF, 0, &cores, &why) == 0x5555 && cores == 8);           /* X3D: the cache CCD first */
    CHECK(pick(0xFFFFFFFF, 0xFFFF0000, 0, &cores, &why) == 0x55550000 && cores == 8);   /* (the cache on the second) */
    CHECK(pick(0xFFFF0000, 0xFFFF, 0, &cores, &why) == 0x55550000 && cores == 8);  /* a mask outside the cache cores */
    CHECK(pick(0x0FFFFFFF, 0xFFFF0000, 0, &cores, &why) == 0 && cores == 6);       /* inside both: 6 cores */
    t_n = 0; add(8, 1, 0, 0);                                    /* 8 cores without SMT */
    CHECK(pick(0xFF, 0, 0x80, &cores, &why) == 0);
    CHECK(pick(0xFF, 0, 0, &cores, &why) == 0);
    t_n = 0; add(8, 2, 0, 1); add(4, 1, 16, 0);                  /* i7-12700K (EfficiencyClass) */
    CHECK(pick(0xFFFFF, 0, 0xC000, &cores, &why) == 0);
    CHECK(pick(0xFFFF, 0, 0, &cores, &why) == 0);                /* (kept to its performance cores: still declined) */
    t_n = 0; add(8, 2, 0, 0); add(8, 1, 16, 0);                  /* the same kinds with one class (Linux, no cpu_core) */
    CHECK(pick(0xFFFFFF, 0, 0xC000, &cores, &why) == 0);
    t_n = 0; add(4, 2, 0, 1); add(8, 2, 8, 0);                   /* Ryzen AI 9 HX 370: 4 Zen 5, 8 Zen 5c, all SMT */
    CHECK(pick(0xFFFFFF, 0, 0xC0, &cores, &why) == 0);
    t_n = 0; add(8, 2, 0, 0); t_masks[t_n] = 0; t_classes[t_n++] = 3;   /* (an empty entry is no core) */
    CHECK(pick(0xFFFF, 0, 0xC000, &cores, &why) == 0x1555);
    t_n = 0;
    CHECK(pick(~0ull, 0, 0, &cores, &why) == 0 && cores == 0);   /* nothing read */
}
static int calls_with(uint64_t m) { int k = 0; for (int i = 0; i < ncalls; i++) k += calls[i] == m; return k; }
/* (hos_thread_pin as the game calls it: the main thread, six workers, two module workers, a worker renamed away) */
static void run_threads(void) {
    static const char *const names[] = {"MainThread", "BaseProcExecutor0", "BaseProcExecutor1", "BaseProcExecutor2",
                                        "BaseProcExecutor3", "BaseProcExecutor4", "BaseProcExecutor5",
                                        "ModuleSystemWorker0", "ModuleSystemWorker1", "MyBaseProcExecutor"};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) hos_thread_pin(NULL, names[i]);
}
int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (!strcmp(mode, "choice")) {
        choice();
    } else if (!strcmp(mode, "off")) {          /* HOS_WORKERS_SPREAD unset or 0: main's calls */
        t_n = 0; add(8, 2, 0, 0);
        run_threads();
        CHECK(ncalls == 10 && calls_with(0x3FFF) == 10 && spread_logs == 0);
    } else if (!strcmp(mode, "off-free")) {     /* (no core reserved, no cache cores: no affinity call at all, as main) */
        g_reserved = 0;
        t_n = 0; add(8, 2, 0, 0);
        run_threads();
        CHECK(ncalls == 0 && spread_logs == 0);
    } else if (!strcmp(mode, "on")) {           /* =1: the workers on the set, the rest as before, logged once */
        t_n = 0; add(8, 2, 0, 0);
        run_threads();
        CHECK(ncalls == 10 && calls_with(0x1555) == 6 && calls_with(0x3FFF) == 4 && spread_logs == 1);
        for (int i = 1; i <= 6; i++) CHECK(calls[i] == 0x1555);
        CHECK(calls[0] == 0x3FFF && calls[9] == 0x3FFF);
        hos_thread_pin(NULL, "MainThread");     /* (a rename back: the others' mask, not the set) */
        CHECK(calls[ncalls - 1] == 0x3FFF && spread_logs == 1);
    } else if (!strcmp(mode, "on-free")) {      /* =1 with no core reserved: the others get the process's mask */
        g_reserved = 0;
        t_n = 0; add(8, 2, 0, 0);
        run_threads();
        CHECK(ncalls == 10 && calls_with(0x5555) == 6 && calls_with(0xFFFF) == 4 && spread_logs == 1);
    } else if (!strcmp(mode, "on-declined")) {  /* =1 without SMT: nothing changes, and the log says so */
        g_proc = 0xFF, g_reserved = 0x80;
        t_n = 0; add(8, 1, 0, 0);
        run_threads();
        CHECK(ncalls == 10 && calls_with(0x7F) == 10 && spread_logs == 1);
    } else if (!strcmp(mode, "on-pin")) {       /* =1 and HOS_PIN=BaseProcExecutor=ff: HOS_PIN wins, after */
        t_n = 0; add(8, 2, 0, 0);
        hos_thread_pin(NULL, "BaseProcExecutor3");
        CHECK(ncalls == 2 && calls[0] == 0x1555 && calls[1] == 0xFF);
    } else {
        fprintf(stderr, "unknown mode %s\n", mode);
        return 2;
    }
    printf("PASS %s\n", mode);
    return 0;
}
'''

# (mode, the environment it runs with)
RUNS = [
    ('choice', {}),
    ('off', {}),
    ('off', {'HOS_WORKERS_SPREAD': '0'}),
    ('off', {'HOS_WORKERS_SPREAD': 'off'}),
    ('off-free', {}),
    ('off-free', {'HOS_WORKERS_SPREAD': '0'}),
    ('on', {'HOS_WORKERS_SPREAD': '1'}),
    ('on-free', {'HOS_WORKERS_SPREAD': '1'}),
    ('on-declined', {'HOS_WORKERS_SPREAD': '1'}),
    ('on-pin', {'HOS_WORKERS_SPREAD': '1', 'HOS_PIN': 'BaseProcExecutor=ff'}),
]

# (what is broken, the piece, the exact text, what replaces it): each must make some run fail
BROKEN = [
    ('both processors of a core', 'pick', 'set |= masks[i] & (~masks[i] + 1);', 'set |= masks[i];'),
    ('the reserved core included', 'pick', 'may &= ~reserved;', '(void)reserved;'),
    ('a processor outside the process\'s mask', 'pick', 'if (masks[i] & ~may) continue;',
     'if (!(masks[i] & may)) continue;'),
    ('the cache cores not followed', 'pick', 'if (cache && (may & cache)) may &= cache;', '(void)cache;'),
    ('a hybrid CPU accepted', 'pick', 'classes[i] != kind || ', ''),
    ('a core of another size accepted', 'pick', ' || __builtin_popcountll(masks[i]) != width', ''),
    ('as many cores as workers accepted', 'pick', '*cores <= workers', '*cores < workers'),
    ('without SMT accepted', 'pick', 'if (width < 2) *why = "no core has two logical processors (SMT off)";\n    else ', ''),
    ('the switch not read', 'spread', 'if (!env_on("HOS_WORKERS_SPREAD")) return 0;', ''),
    ('every thread taken for a worker', 'pin', 'spread && !strncmp(name, "BaseProcExecutor", 16)', 'spread'),
    ('HOS_PIN before the set', 'pin', 'if (p && p->value) SetThreadAffinityMask(h, (DWORD_PTR)p->value);', ''),
]


def build(cc, tmp, pieces, tag):
    src = Path(tmp) / ('fixture-%s.c' % tag)
    exe = Path(tmp) / ('fixture-%s.exe' % tag)
    src.write_text(PRELUDE + pieces['pick'] + '\n' + pieces['spread'] + '\n' + pieces['specs'] + '\n' + pieces['pin'] +
                   '\n' + FIXTURE, encoding='utf-8')
    subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-I', str(ROOT / 'gpu/vk/compat'), str(src), '-o', str(exe)], check=True)
    return exe


def run_all(exe, quiet):
    failed = []
    for mode, env in RUNS:
        e = {k: v for k, v in os.environ.items() if k not in ('HOS_WORKERS_SPREAD', 'HOS_PIN', 'HOS_PRIO')}
        e.update(env)
        r = subprocess.run([str(exe), mode], env=e, capture_output=True, text=True)
        if r.returncode:
            failed.append('%s %s: %s' % (mode, env, (r.stderr.strip().splitlines() or ['exit %d' % r.returncode])[-1]))
        elif not quiet:
            print(r.stdout.strip(), env)
    return failed


# (the checker, 2026-11-23: worker_cores' Windows branch run, not only read. Where the compiler has windows.h, the real
# function is cut and compiled over a fake GetLogicalProcessorInformationEx and GetThreadGroupAffinity, with pick_worker_cpus
# and workers_spread_cpus, so the topology it hands the choice and the "more than one processor group" decline are behaviour)
WIN_PRELUDE = r'''
#define _CRT_SECURE_NO_WARNINGS 1   /* (MSVC-target clang: getenv's deprecation, before any CRT header) */
#include <windows.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "longshot_env.h"
#define CHECK(ok) do { if (!(ok)) { fprintf(stderr, "failed line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
static WORD t_group;                  /* (the calling thread's group) */
static int t_n;
static WORD t_groups[96];
static KAFFINITY t_kmasks[96];
static BYTE t_kclasses[96];
static int spread_logs;
static char last_log[512];
static BOOL fake_GetThreadGroupAffinity(HANDLE h, PGROUP_AFFINITY ga) {
    (void)h;
    memset(ga, 0, sizeof *ga);
    ga->Group = t_group;
    ga->Mask = 1;
    return TRUE;
}
static BOOL fake_GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP rel, PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX buf,
                                                  PDWORD len) {
    CHECK(rel == RelationProcessorCore);
    /* (a core's record as Windows writes it: one GROUP_AFFINITY, 48 bytes on x64, shorter than the struct's 80, so a walk
       by sizeof instead of Size lands inside the next record) */
    const DWORD one = (DWORD)(offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor) +
                              offsetof(PROCESSOR_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY));
    const DWORD need = (DWORD)t_n * one;
    if (!buf || *len < need) { *len = need; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memset(buf, 0, need);
    for (int i = 0; i < t_n; i++) {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)((char *)buf + i * one);
        e->Relationship = RelationProcessorCore;
        e->Size = one;
        e->Processor.Flags = t_kmasks[i] & (t_kmasks[i] - 1) ? LTP_PC_SMT : 0;
        e->Processor.EfficiencyClass = t_kclasses[i];
        e->Processor.GroupCount = 1;
        e->Processor.GroupMask[0].Group = t_groups[i];
        e->Processor.GroupMask[0].Mask = t_kmasks[i];
    }
    *len = need;
    return TRUE;
}
#define GetThreadGroupAffinity fake_GetThreadGroupAffinity
#define GetLogicalProcessorInformationEx fake_GetLogicalProcessorInformationEx
static uint64_t g_proc = 0xFFFF;
static uint64_t process_cpus(void) { return g_proc; }
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(last_log, sizeof last_log, fmt, ap);
    va_end(ap);
    if (strstr(last_log, "HOS_WORKERS_SPREAD")) spread_logs++;
    fprintf(stderr, "log: %s\n", last_log);
}
'''

WIN_FIXTURE = r'''
/* (n cores of per logical processors each from processor first of group g, class cls) */
static void add(int n, int per, int first, WORD g, BYTE cls) {
    for (int i = 0; i < n; i++, t_n++)
        t_kmasks[t_n] = (KAFFINITY)(((1ull << per) - 1) << (first + i * per)), t_groups[t_n] = g, t_kclasses[t_n] = cls;
}
int main(void) {
    uint64_t masks[64];
    unsigned char classes[64];
    const char *why = NULL;
    /* this PC: 8 cores of 2 in group 0: every core, its mask and class, in order */
    t_group = 0; t_n = 0; add(8, 2, 0, 0, 0);
    CHECK(worker_cores(masks, classes, 64, &why) == 8);
    for (int i = 0; i < 8; i++) CHECK(masks[i] == 3ull << (2 * i) && classes[i] == 0);
    CHECK(sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) != offsetof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor) +
          offsetof(PROCESSOR_RELATIONSHIP, GroupMask) + sizeof(GROUP_AFFINITY));   /* (the stride check above means something) */
    /* the classes are passed as they are (an i7-12700K: 8 P-cores of class 1, 4 E-cores of class 0; then a third class) */
    t_n = 0; add(8, 2, 0, 0, 1); add(4, 1, 16, 0, 0);
    CHECK(worker_cores(masks, classes, 64, &why) == 12 && classes[0] == 1 && classes[11] == 0 && masks[11] == 1ull << 19);
    t_n = 0; add(2, 2, 0, 0, 2); add(2, 2, 4, 0, 1); add(2, 2, 8, 0, 0);
    CHECK(worker_cores(masks, classes, 64, &why) == 6 && classes[0] == 2 && classes[2] == 1 && classes[4] == 0);
    /* one group of 48 logical processors (a 24-core with SMT): the masks above bit 31 kept */
    t_n = 0; add(24, 2, 0, 0, 0);
    CHECK(worker_cores(masks, classes, 64, &why) == 24 && masks[16] == 3ull << 32 && masks[23] == 3ull << 46);
    /* more than one processor group (a 64-core Threadripper with SMT: two groups of 64): none, and why */
    t_n = 0; add(32, 2, 0, 0, 0); add(32, 2, 0, 1, 0);
    CHECK(worker_cores(masks, classes, 64, &why) == 0 && strstr(why, "processor group"));
    t_group = 1;   /* (the same from a thread of the second group) */
    CHECK(worker_cores(masks, classes, 64, &why) == 0 && strstr(why, "processor group"));
    /* a thread in group 1 of a machine whose cores the call lists all in group 1 (one group to it): those */
    t_n = 0; add(8, 2, 0, 1, 0);
    CHECK(worker_cores(masks, classes, 64, &why) == 8);
    /* no more than max cores are written */
    t_group = 0; t_n = 0; add(40, 1, 0, 0, 0);
    masks[32] = 0xABCD, classes[32] = 0xAB;
    CHECK(worker_cores(masks, classes, 32, &why) == 32 && masks[32] == 0xABCD && classes[32] == 0xAB);
    /* the switch through the real reader: this PC's set, logged; two groups: declined with the reason in the log */
    t_n = 0; add(8, 2, 0, 0, 0);
    g_proc = 0xFFFF;
    CHECK(workers_spread_cpus(0xC000, 0) == 0x1555 && spread_logs == 1 && strstr(last_log, "0x1555"));
    t_n = 0; add(32, 2, 0, 0, 0); add(32, 2, 0, 1, 0);
    g_proc = ~0ull;
    CHECK(workers_spread_cpus(0xC000000000000000ull, 0) == 0 && spread_logs == 2 && strstr(last_log, "processor group"));
    t_n = 0; add(8, 2, 0, 0, 1); add(4, 1, 16, 0, 0);   /* (hybrid: declined) */
    g_proc = 0xFFFFF;
    CHECK(workers_spread_cpus(0xC000, 0) == 0 && spread_logs == 3 && strstr(last_log, "more than one kind"));
    printf("PASS windows cores\n");
    return 0;
}
'''

WIN_BROKEN = [
    ('the processor group not compared', 'e->Processor.GroupMask[0].Group != group', '((void)group, 0)'),
    ('the class not passed', 'classes[n] = e->Processor.EfficiencyClass;', 'classes[n] = 0;'),
    ('the class made 0 or 1', 'classes[n] = e->Processor.EfficiencyClass;', 'classes[n] = !!e->Processor.EfficiencyClass;'),
    ('a walk by the struct\'s size', 'at += e->Size;', 'at += sizeof *e;'),
    ('the masks cut to 32 bits', 'masks[n] = (uint64_t)e->Processor.GroupMask[0].Mask;',
     'masks[n] = (uint32_t)e->Processor.GroupMask[0].Mask;'),
    ('the calling thread\'s group not read', 'GetThreadGroupAffinity(GetCurrentThread(), &ga) ? ga.Group : 0',
     '((void)&ga, 0)'),
]


def windows_cores(cc, tmp, source, pieces):
    """worker_cores' Windows branch, run; None when this compiler has no windows.h (the Linux runner), else failures"""
    probe = Path(tmp) / 'probe.c'
    probe.write_text('#include <windows.h>\nint main(void) { return 0; }\n', encoding='utf-8')
    p = subprocess.run([cc, '-c', str(probe), '-o', str(Path(tmp) / 'probe.o')], capture_output=True, text=True)
    if p.returncode:   # (skipped only when the probe's own line 1, <windows.h>, is not found; any other error is a failure)
        plain = re.sub(r'\x1b\[[0-9;]*[A-Za-z]', '', p.stderr)   # (a wrapper's -fdiagnostics-color=always)
        first = (plain.strip().splitlines() or [''])[0]
        if re.search(r"probe\.c:1:\d+: (fatal )?error: ['\"]?windows\.h['\"]?(: No such file| file not found)", first, re.I):
            return None
        return ['windows cores: the windows.h probe failed: ' + (p.stderr.strip().splitlines() or ['?'])[0]]
    workers = block(source, 'static int worker_cores(')
    define = re.search(r'#define HOS_JOB_WORKERS \d+[^\n]*', source).group(0)
    spread = block(source, 'static uint64_t workers_spread_cpus(')

    def one(text, tag):
        src = Path(tmp) / ('wincores-%s.c' % tag)
        exe = Path(tmp) / ('wincores-%s.exe' % tag)
        src.write_text(WIN_PRELUDE + pieces['pick'] + '\n' + text + '\n' + define + '\n' + spread + '\n' + WIN_FIXTURE,
                       encoding='utf-8')
        b = subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-I', str(ROOT / 'gpu/vk/compat'), str(src), '-o', str(exe)], capture_output=True, text=True)
        if b.returncode:
            return 'build: ' + (b.stderr.strip().splitlines() or ['?'])[0]
        e = dict(os.environ, HOS_WORKERS_SPREAD='1')
        r = subprocess.run([str(exe)], env=e, capture_output=True, text=True)
        return None if r.returncode == 0 else (r.stderr.strip().splitlines() or ['exit %d' % r.returncode])[-1]

    failed = one(workers, 'real')
    if failed:
        return ['windows cores: ' + failed]
    print('PASS windows cores (worker_cores over a fake GetLogicalProcessorInformationEx)')
    for what, old, new in WIN_BROKEN:
        if workers.count(old) != 1:
            return ['windows cores: broken variant "%s": its text is not once in worker_cores: %s' % (what, old)]
        bad = one(workers.replace(old, new), 'broken')
        if bad and bad.startswith('build: '):   # (a variant must build and fail when run)
            return ['windows cores: broken variant "%s" does not build: %s' % (what, bad)]
        if not bad:
            return ['windows cores: broken variant "%s" passes' % what]
        print('broken variant fails as it should: %s (%s)' % (what, bad))
    return []


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='gcc')
    parser.add_argument('--source', type=Path, default=ROOT / 'host/hos_thread.c')
    args = parser.parse_args()
    source = args.source.read_text(encoding='utf-8')
    pieces = cut(source)
    # (where the source is not compiled here: Linux reads the same cores and cpu_core's classes; the set only with the switch)
    workers = block(source, 'static int worker_cores(')
    assert '#elif !defined(__EMSCRIPTEN__)' in workers and 'GetLogicalProcessorInformation(info, &len)' in workers and \
        '/sys/devices/cpu_core/cpus' in workers, "worker_cores no longer reads Linux's cores and cpu_core's classes"
    assert 'e->Processor.GroupMask[0].Group != group' in workers and 'if (!~(uint64_t)sys)' in workers, \
        'worker_cores no longer declines more than one processor group or 64 logical processors'
    with tempfile.TemporaryDirectory(prefix='workers-spread-') as tmp:
        exe = build(args.cc, tmp, pieces, 'real')
        failed = run_all(exe, quiet=False)
        if failed:
            print('FAIL:\n  ' + '\n  '.join(failed))
            return 1
        for i, (what, piece, old, new) in enumerate(BROKEN):
            if pieces[piece].count(old) != 1:
                print('FAIL: broken variant "%s": its text is not once in %s: %s' % (what, piece, old))
                return 1
            broken = dict(pieces)
            broken[piece] = pieces[piece].replace(old, new)
            failed = run_all(build(args.cc, tmp, broken, 'broken%d' % i), quiet=True)
            if not failed:
                print('FAIL: broken variant "%s" passes' % what)
                return 1
            print('broken variant fails as it should: %s (%s)' % (what, failed[0]))
        failed = windows_cores(args.cc, tmp, source, pieces)
        if failed is None:
            print('windows cores: not run (this compiler has no windows.h)')
        elif failed:
            print('FAIL:\n  ' + '\n  '.join(failed))
            return 1
    print('PASS: the job workers on one logical processor of each whole core the game may use, with HOS_WORKERS_SPREAD=1 '
          'only; %d broken variants fail' % len(BROKEN))
    return 0


if __name__ == '__main__':
    sys.exit(main())
