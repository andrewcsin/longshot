"""HOS_SLEEP_LOG's census of short sleeps (#1506, step 0): the game's sleeps of under 100 us counted by thread class and run.

OoT's job threads wait by sleeping 20 us and looking again, thousands of times a second. host/hos_thread.c's census counts those
sleeps by the class of the sleeping thread's name (its name without trailing digits, spaces and underscores) and by their place
in a run: one thread's short sleeps in a row with no other nn::os call between. Any other nn::os HLE function (not SleepThread,
which is the sleep itself) and any SVC but SleepThread end a run, and so does a sleep of 0 or of 100 us or more. A sleep after the
first of its run is a repeat: the poll before it found nothing. Every 5 s a line gives the rates and one line for each class its
sleeps by place in the run (powers of two) and the calls that ended its runs, by name.

The fixture compiles the real census code, cut from the source by its text, over stubs for the thread's name and the log, and
plays threads against it (one OS thread, the thread-local state swapped in and out): idle pollers, calls between sleeps (an nn::os
function, another namespace, SleepThread, an SVC, the sleep's own SVC), sleeps of 0, of 99999, 100000 and 1.5 ms, two threads
interleaved, the class names, the place buckets from 1 to 2048, the table's end, the report (read back from its log lines) and its
reset. The wiring is read from the source: the HLE macro's one flag, hos_hle_counted's call, the SVC's, hos_main.c's start, the
call in hos_sleep_logged behind its switch. Broken variants, each one line of the census or of the wiring, must fail.

python -I -B tests/test_sleep_census.py [--cc gcc] [--root <tree>]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
START = "enum { CENSUS_SHORT_NS"
END = "/* HOS_SLEEP_LOG=1 (diagnostic)"


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


FIXTURE = r'''#define _CRT_SECURE_NO_WARNINGS
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct HosThread { const char *name; int serial; } HosThread;
static HosThread sim;   /* the thread that runs now */
static HosThread *hos_self(void) { return &sim; }
static const char *hos_thread_name(HosThread *t) { return t->name; }
static int hos_thread_serial(const HosThread *t) { return t && t->serial; }
static int hos_hle_tap;   /* (host/hos.h's) */
static int nlogs;
static void hos_log(const char *fmt, ...) {
    char buf[1024];   /* (hos_vlog's: a longer line is cut) */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    nlogs++;
    printf("LOG: %s\n", buf);
    CHECK(strlen(buf) < 1000);
}

@CENSUS@

typedef __typeof__(census_thread) ThreadState;
static struct { const char *name; int serial; ThreadState st; } T[40];
static int nt, cur;
static int64_t now_ns;
static const char GET_CORE[] = "_ZN2nn2os20GetCurrentCoreNumberEv";
static const char LOCK[] = "_ZN2nn2os9LockMutexEPNS0_9MutexTypeE";
static const char SLEEP[] = "_ZN2nn2os11SleepThreadENS_8TimeSpanE";

static void reset(void) {
    memset(census_k, 0, sizeof census_k);
    census_n = 0, census_since = 0, nlogs = 0;
    memset(T, 0, sizeof T);
    memset(&census_thread, 0, sizeof census_thread);
    nt = 0, cur = -1;
    now_ns = 100000000000LL;
}
static int thr(const char *name, int serial) {
    T[nt].name = name, T[nt].serial = serial;
    return nt++;
}
static void use(int i) {   /* (the thread that runs: its thread-local state in, the last one's out) */
    if (cur >= 0) T[cur].st = census_thread;
    census_thread = T[i].st;
    sim.name = T[i].name, sim.serial = T[i].serial;
    cur = i;
}
static void slept(int64_t ns) {   /* (a sleep of ns that took 4 us more, a microsecond after the last thing) */
    now_ns += 1000;
    sleep_census(ns, ns > 0 ? ns + 4000 : 100, now_ns);
}
static void poll(void) { slept(20000); }
static void polls(int n) { for (int i = 0; i < n; i++) poll(); }
static CensusClass *find(const char *name) {
    for (int i = 0; i < census_n; i++)
        if (!strcmp(census_k[i].name, name)) return &census_k[i];
    return NULL;
}
static int64_t ender_n(const CensusClass *k, uintptr_t what) {
    for (int i = 0; i < CENSUS_ENDERS; i++)
        if (k->end[i].what == what) return k->end[i].n;
    return 0;
}

static void idle_poller(void) {   /* one thread polling: one run, its places by power of two */
    reset();
    use(thr("BaseProcExecutor0", 0));
    polls(6);
    CensusClass *k = find("BaseProcExecutor");
    CHECK(k && census_n == 1 && k->sleeps == 6 && k->longest == 6 && k->ended == 0);
    CHECK(k->place[0] == 1 && k->place[1] == 2 && k->place[2] == 3 && k->place[3] == 0);
    CHECK(k->slept_ns == 6 * 24000 && census_thread.run == 6);
    CHECK(census_since == 100000001000LL && nlogs == 0);   /* (the first sleep starts the interval: no line) */
}

static void classes(void) {   /* a thread's class: its name without the trailing digits, spaces and underscores */
    reset();
    static const char *const names[][2] = {
        {"BaseProcExecutor0", "BaseProcExecutor"}, {"BaseProcExecutor5", "BaseProcExecutor"}, {"ARes Loading 0", "ARes Loading"},
        {"GeneralFormatAsync_", "GeneralFormatAsync"}, {"sead::MainThread", "sead::MainThread"},
        {"Presentation Thread", "Presentation Thread"}, {"ModuleSystemWorker12", "ModuleSystemWorker"},
        {"BaseProcExecutorX0", "BaseProcExecutorX"}, {"", "(no name)"}, {"123", "(a number)"}};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        use(thr(names[i][0], 0));
        poll();
    }
    CHECK(census_n == 9);   /* (ten names, two of them one class) */
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) CHECK(find(names[i][1]));
    CHECK(find("BaseProcExecutor")->sleeps == 2 && find("BaseProcExecutorX")->sleeps == 1);
}

static void calls_end_runs(void) {   /* an nn::os call between two sleeps ends the run; the first call is what is named */
    reset();
    use(thr("ModuleSystemWorker1", 0));
    polls(3);
    hos_census_hle(GET_CORE);
    hos_census_hle(LOCK);
    CensusClass *k = find("ModuleSystemWorker");
    CHECK(k->ended == 0);   /* (counted at the thread's next sleep) */
    poll();
    CHECK(k->ended == 1 && ender_n(k, (uintptr_t)GET_CORE) == 1 && ender_n(k, (uintptr_t)LOCK) == 0);
    CHECK(census_thread.run == 1 && k->sleeps == 4 && k->place[0] == 2 && k->longest == 3);
    polls(2);
    CHECK(census_thread.run == 3 && k->ended == 1);   /* (a new run, no call between: it goes on) */
    hos_census_hle(GET_CORE);
    poll();
    CHECK(k->ended == 2 && ender_n(k, (uintptr_t)GET_CORE) == 2 && census_thread.run == 1);
    polls(2);
    CHECK(census_thread.run == 3);
    census_thread.calls = census_thread.mark = 0xFFFFFFFFu;   /* (the counts wrap) */
    poll();
    CHECK(census_thread.run == 4 && k->ended == 2);
    hos_census_hle(LOCK);
    CHECK(census_thread.calls == 0);
    poll();
    CHECK(k->ended == 3 && ender_n(k, (uintptr_t)LOCK) == 1 && census_thread.run == 1);
}

static void not_calls(void) {   /* what is no call between sleeps: SleepThread itself, other namespaces, the sleep's SVC */
    reset();
    use(thr("ModuleSystemWorker1", 0));
    poll();
    hos_census_hle(SLEEP);
    hos_census_hle("_ZN2nn2fs8ReadFileEv");
    hos_census_hle("libc_memcpy");
    hos_census_hle("nvnQueueSubmit");
    hos_census_hle("_ZN2nn3os11SomethingEv");
    hos_census_svc(0x0B);
    CHECK(census_thread.calls == 0 && census_thread.first == 0);
    poll();
    CensusClass *k = find("ModuleSystemWorker");
    CHECK(k->ended == 0 && census_thread.run == 2);
}

static void svcs(void) {   /* an SVC ends a run, named by its number (the low byte: the immediate is 16 bits) */
    reset();
    use(thr("ModuleSystemWorker1", 0));
    poll();
    hos_census_svc(0x1A);
    poll();
    CensusClass *k = find("ModuleSystemWorker");
    CHECK(k->ended == 1 && ender_n(k, 0x1B) == 1 && census_thread.run == 1);
    hos_census_svc(0x1C);   /* (the first of two calls is the name: the last sleep's is not left over) */
    hos_census_hle(GET_CORE);
    poll();
    CHECK(k->ended == 2 && ender_n(k, 0x1D) == 1 && ender_n(k, (uintptr_t)GET_CORE) == 0 && ender_n(k, 0x1B) == 1);
    hos_census_svc(0x11A);
    poll();
    CHECK(k->ended == 3 && ender_n(k, 0x1B) == 2);
}

static void long_sleeps(void) {   /* a sleep of 0 or of 100 us or more is no short sleep, and it ends a run */
    reset();
    use(thr("ModuleSystemWorker1", 0));
    slept(1500000);
    CHECK(census_n == 0 && census_thread.run == 0);   /* (no run to end, nothing counted) */
    polls(2);
    CensusClass *k = find("ModuleSystemWorker");
    slept(0);
    CHECK(k->sleeps == 2 && k->ended == 1 && ender_n(k, CENSUS_LONG_SLEEP) == 1 && census_thread.run == 0);
    poll();
    CHECK(census_thread.run == 1 && k->ended == 1);
    slept(100000);   /* (100 us itself is not under 100 us) */
    CHECK(k->sleeps == 3 && k->ended == 2 && census_thread.run == 0);
    slept(99999);
    CHECK(k->sleeps == 4 && census_thread.run == 1);
    slept(-5);
    CHECK(k->sleeps == 4 && k->ended == 3 && census_thread.run == 0);
    poll();
    slept(1500000);
    CHECK(k->sleeps == 5 && k->ended == 4);
    poll();   /* (a call, then a long sleep: the call is what ended the run) */
    hos_census_hle(GET_CORE);
    slept(5000000);
    CHECK(k->ended == 5 && ender_n(k, (uintptr_t)GET_CORE) == 1 && ender_n(k, CENSUS_LONG_SLEEP) == 4 && census_thread.run == 0);
}

static void interleaved(void) {   /* a thread's run is its own: another thread's calls and sleeps do not touch it */
    reset();
    const int a = thr("BaseProcExecutor0", 0), b = thr("ModuleSystemWorker1", 0);
    use(a);
    polls(3);
    use(b);
    hos_census_hle(GET_CORE);
    polls(2);
    use(a);
    poll();
    CHECK(census_thread.run == 4);
    CensusClass *ka = find("BaseProcExecutor"), *kb = find("ModuleSystemWorker");
    CHECK(ka->ended == 0 && ka->sleeps == 4 && ka->longest == 4);
    CHECK(kb->ended == 0 && kb->sleeps == 2 && kb->place[0] == 1 && kb->place[1] == 1 && kb->longest == 2);   /* (it had no run to end) */
    use(b);
    hos_census_hle(LOCK);
    use(a);
    poll();
    CHECK(census_thread.run == 5 && ka->ended == 0);
}

static void places(void) {   /* the buckets, from the first sleep to the 2048th */
    reset();
    use(thr("BaseProcExecutor0", 0));
    polls(2048);
    CensusClass *k = find("BaseProcExecutor");
    int64_t want[CENSUS_PLACES] = {1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1025};
    for (int i = 0; i < CENSUS_PLACES; i++) CHECK(k->place[i] == want[i]);
    CHECK(k->sleeps == 2048 && k->longest == 2048);
}

static void overflow(void) {   /* more classes than the table holds: the rest in one entry */
    reset();
    static char names[30][8];
    for (int i = 0; i < 30; i++) {
        snprintf(names[i], sizeof names[i], "T%c%c", 'A' + i / 26, 'a' + i % 26);
        use(thr(names[i], 0));
        poll();
    }
    CHECK(census_n == CENSUS_CLASSES);
    CHECK(census_k[CENSUS_CLASSES].sleeps == 6 && !strcmp(census_k[CENSUS_CLASSES].name, "(other classes)"));
}

static void starts(void) {
    reset();
    hos_sleep_census = hos_hle_tap = 0;
    hos_sleep_census_start();
    CHECK(hos_sleep_census == 1 && hos_hle_tap == 1 && nlogs == 1);
}

static void report(void) {   /* the report: 200 sleeps in 5.00 s, three classes, one of them a serial thread; then a clean slate */
    puts("SCENARIO report");
    reset();
    const int a = thr("BaseProcExecutor0", 0), m = thr("sead::MainThread", 1), w = thr("ModuleSystemWorker3", 0);
    use(a);
    polls(100);
    const int64_t since = census_since;
    CHECK(since == 100000001000LL);
    hos_census_hle(GET_CORE);
    polls(20);
    hos_census_svc(0x1A);
    polls(10);
    use(w);
    polls(30);
    use(m);
    polls(39);
    CHECK(nlogs == 0);   /* (no line before the interval is over) */
    now_ns = since + 5000000000LL - 1000;
    poll();
    CHECK(nlogs == 4);   /* (the rates, then a line for each of the three classes) */
    CHECK(census_n == 0 && census_since == now_ns);
    for (int i = 0; i <= CENSUS_CLASSES; i++) CHECK(!census_k[i].sleeps && !census_k[i].ended && !census_k[i].end[0].what);
}

static void wide(void) {   /* the longest line: every bucket, more enders than the table holds, a long name */
    puts("SCENARIO wide");
    reset();
    use(thr("WideClassNameOfAVeryLongThreadName12", 0));
    polls(2048);
    const char *const names[] = {
        "_ZN2nn2os32FunctionWithAVeryLongNameNumberAEv", "_ZN2nn2os32FunctionWithAVeryLongNameNumberBEv",
        "_ZN2nn2os32FunctionWithAVeryLongNameNumberCEv", "_ZN2nn2os32FunctionWithAVeryLongNameNumberDEv",
        "_ZN2nn2os32FunctionWithAVeryLongNameNumberEEv", "_ZN2nn2os32FunctionWithAVeryLongNameNumberFEv",
        "_ZN2nn2os32FunctionWithAVeryLongNameNumberGEv", "_ZN2nn2os32FunctionWithAVeryLongNameNumberHEv",
        "_ZN2nn2os32FunctionWithAVeryLongNameNumberIEv", "_ZN2nn2os6detail8InnerOneEv"};
    for (int i = 0; i < 10; i++) {
        hos_census_hle(names[i]);
        poll();
    }
    hos_census_hle(names[1]);   /* (the second is the commonest, then the first) */
    poll();
    hos_census_hle(names[1]);
    poll();
    CensusClass *k = find("WideClassNameOfAVeryLongThreadName");
    CHECK(k && k->ended == 12 && k->end[CENSUS_ENDERS - 1].what);
    now_ns = census_since + 5000000000LL - 1000;
    poll();
    CHECK(nlogs == 2);
}

int main(void) {
    idle_poller();
    classes();
    calls_end_runs();
    not_calls();
    svcs();
    long_sleeps();
    interleaved();
    places();
    overflow();
    starts();
    report();
    wide();
    puts("PASS");
    return 0;
}
'''

# (host/hos.h, hos_hostcall.c, hos_svc.c, hos_main.c, hos_thread.c, switches.def, docs: what a source must say)
def wiring(src):
    """What the census needs from the other files; the problems found, as text"""
    bad = []
    header, hostcall, svc, main_c, thread = src["host/hos.h"], src["host/hos_hostcall.c"], src["host/hos_svc.c"], src["host/hos_main.c"], src["host/hos_thread.c"]
    macro = re.search(r"#define HLE\(sym\).*?static void hle_##sym\(Ctx \*c\)\n", header, re.S)
    macro = macro.group(0) if macro else ""
    if "if (hos_hle_tap) hos_hle_counted(&h, hle_##sym, c);" not in macro:
        bad.append("host/hos.h: the HLE macro no longer takes the counted arm on hos_hle_tap")
    if "hos_hle_stats) hos_hle_counted(&h" in macro:
        bad.append("host/hos.h: the HLE macro counts on hos_hle_stats alone: HOS_SLEEP_LOG's census is never told")
    counted = hostcall[hostcall.find("void hos_hle_counted("):] if "void hos_hle_counted(" in hostcall else ""
    counted = counted[:counted.find("\n}\n") + 3]
    if "if (hos_sleep_census) hos_census_hle(h->name);" not in counted:
        bad.append("host/hos_hostcall.c: hos_hle_counted does not tell the census of an HLE call")
    elif counted.index("hos_census_hle(h->name)") > counted.index("fn(c);"):
        bad.append("host/hos_hostcall.c: hos_hle_counted tells the census after the function ran")
    if "hos_hle_stats = hos_hle_tap = 1;" not in hostcall:
        bad.append("host/hos_hostcall.c: hos_hle_stats_start does not set the macro's flag")
    if "hos_hle_stats = 0; hos_hle_tap = hos_sleep_census;" not in hostcall:
        bad.append("host/hos_hostcall.c: a failed start of the HLE counters leaves the macro's flag set (or clears the census's)")
    body = svc[svc.find("void a64_svc(Ctx *c, uint32_t imm) {"):] if "void a64_svc(Ctx *c, uint32_t imm) {" in svc else ""
    if not body.startswith("void a64_svc(Ctx *c, uint32_t imm) {\n    if (__builtin_expect(hos_sleep_census, 0)) hos_census_svc(imm);"):
        bad.append("host/hos_svc.c: a64_svc does not begin by telling the census of an SVC")
    if not re.search(r'if \(env_on\("HOS_SLEEP_LOG"\)\) \{\s*void hos_sleep_census_start\(void\);\s*hos_sleep_census_start\(\);', main_c):
        bad.append("host/hos_main.c: HOS_SLEEP_LOG no longer starts the census")
    elif main_c.index('env_on("HOS_SLEEP_LOG")') > main_c.rindex("if (!reserve_guest())"):
        bad.append("host/hos_main.c: the census starts after the game's memory is set up")
    logged = thread[thread.find("void hos_sleep_logged("):] if "void hos_sleep_logged(" in thread else ""
    logged = logged[:logged.find("\n}\n") + 3]
    if "sleep_census(ns, took, now);" not in logged:
        bad.append("host/hos_thread.c: hos_sleep_logged does not count the sleep in the census")
    elif logged.find("sleep_census(") < logged.index("if (!on) { sleep_away(ns, 1); return; }"):
        bad.append("host/hos_thread.c: the census runs with HOS_SLEEP_LOG off")
    if "census" not in re.search(r'SW\(HOS_SLEEP_LOG,[^\n]*', src["gpu/vk/switches.def"]).group(0):
        bad.append("gpu/vk/switches.def: the HOS_SLEEP_LOG row does not mention the census")
    if "`HOS_SLEEP_LOG=1`" not in src["docs/development.md"]:
        bad.append("docs/development.md: no HOS_SLEEP_LOG row")
    return bad


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--root", default=str(ROOT), help="the tree to read (a pinned main shows the test failing)")
    p.add_argument("--show", action="store_true", help="print the first failing line of each broken variant")
    a = p.parse_args()
    root = Path(a.root)
    names = ["host/hos.h", "host/hos_hostcall.c", "host/hos_svc.c", "host/hos_main.c", "host/hos_thread.c", "gpu/vk/switches.def", "docs/development.md"]
    src = {n: (root / n).read_text(encoding="utf-8") for n in names}
    thread = src["host/hos_thread.c"]
    check(START in thread and END in thread, "host/hos_thread.c has no census of short sleeps (no '%s' before '%s')" % (START, END))
    census = thread[thread.index(START):thread.index(END)]
    bad = wiring(src)
    check(not bad, "\nFAIL: ".join(bad))

    def build_and_run(tmp, name, code):
        c, exe = Path(tmp) / (name + ".c"), Path(tmp) / (name + ".exe")
        c.write_text(FIXTURE.replace("@CENSUS@", code), encoding="utf-8")
        r = subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)], capture_output=True, text=True)
        if r.returncode:
            return None, r.stderr
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        return r, r.stderr

    def log_lines(out, scenario):
        lines, on = [], False
        for line in out.splitlines():
            if line.startswith("SCENARIO "):
                on = line == "SCENARIO " + scenario
            elif on and line.startswith("LOG: "):
                lines.append(line[5:])
        return lines

    def judge(out):
        """The report's and the widest line's text (what the player reads): the problems found"""
        bad = []
        rep = log_lines(out, "report")
        want = [
            r"^sleep: census over 5\.00 s: 40 short sleeps \(under 100 us\) a second, 39 a second of them repeats \(no nn::os call since "
            r"the thread's last sleep\); threads other than the main and Presentation threads: 32 a second, 31 repeats$",
            r"^sleep: census BaseProcExecutor: 130 short sleeps \(26 a second, 24\.0 us each\), 3 runs begun, 127 repeats, 2 runs ended, "
            r"longest run 100; sleeps by place in the run: 1: 3, 2-3: 6, 4-7: 12, 8-15: 19, 16-31: 21, 32-63: 32, 64-127: 37; "
            r"runs ended by: nn::os::GetCurrentCoreNumber: 1, svc 0x1a: 1$",
            r"^sleep: census ModuleSystemWorker: 30 short sleeps \(6 a second, 24\.0 us each\), 1 runs begun, 29 repeats, 0 runs ended, "
            r"longest run 30; sleeps by place in the run: 1: 1, 2-3: 2, 4-7: 4, 8-15: 8, 16-31: 15; runs ended by: none$",
            r"^sleep: census sead::MainThread \(serial thread\): 40 short sleeps \(8 a second, 24\.0 us each\), 1 runs begun, 39 repeats, "
            r"0 runs ended, longest run 40; sleeps by place in the run: 1: 1, 2-3: 2, 4-7: 4, 8-15: 8, 16-31: 16, 32-63: 9; "
            r"runs ended by: none$"]
        if len(rep) != 4:   # (the rates, three classes)
            bad.append("the report is %d lines, not 4" % len(rep))
        else:
            for line, pattern in zip(rep, want):
                if not re.match(pattern, line):
                    bad.append("a report line reads\n  %s\nnot as\n  %s" % (line, pattern))
        wide = log_lines(out, "wide")
        if len(wide) != 2:
            bad.append("the widest report is %d lines, not 2" % len(wide))
        else:
            line = wide[1]
            if "WideClassNameOfAVeryLongThreadName:" not in line or "1024+: 1025" not in line or "12 runs ended" not in line:
                bad.append("the widest line reads\n  " + line)
            ends = line.split("runs ended by: ")[-1].split(", ")
            if ends[0] != "nn::os::FunctionWithAVeryLongNameNumberB: 3" or ends[1] != "nn::os::FunctionWithAVeryLongNameNumberA: 1" or len(ends) != 8:
                bad.append("the enders are not the commonest first, eight of them: %s" % ends)
        return bad

    with tempfile.TemporaryDirectory(prefix="sleep-census-") as tmp:
        r, err = build_and_run(tmp, "fixture", census)
        check(r is not None, "the census does not compile with the fixture\n" + err)
        check(r.returncode == 0 and r.stdout.rstrip().endswith("PASS"), "the census fixture failed: " + err + r.stdout[-600:])
        problems = judge(r.stdout)
        check(not problems, "\n".join(problems))

        # broken variants: each is one line of the census (or of the wiring) changed, and must fail
        census_mutants = [
            ("SleepThread counts as a call", ' || !strcmp(name, "_ZN2nn2os11SleepThreadENS_8TimeSpanE")', ""),
            ("every HLE function counts as a call", 'strncmp(name, "_ZN2nn2os", 9) ||', "0 ||"),
            ("the sleep's own SVC counts as a call", "if (imm == 0x0B) return;", "if (0) return;"),
            ("100 us is short", "ns > 0 && ns < CENSUS_SHORT_NS", "ns > 0 && ns <= CENSUS_SHORT_NS"),
            ("a sleep of 0 is short", "ns > 0 && ns < CENSUS_SHORT_NS", "ns >= 0 && ns < CENSUS_SHORT_NS"),
            ("a long sleep keeps the run", "(between || !is_short)", "(between)"),
            ("a call keeps the run", "(between || !is_short)", "(!is_short)"),
            ("the mark is never taken", "    census_thread.mark = census_thread.calls;\n", ""),
            ("the first call is never forgotten", "    census_thread.first = 0;\n", ""),
            ("the run goes on after it ended", "(ends ? 0 : census_thread.run) + 1", "census_thread.run + 1"),
            ("buckets by four", "r >>= 1", "r >>= 2"),
            ("trailing digits stay in the class", "(c[n - 1] >= '0' && c[n - 1] <= '9') || ", ""),
            ("serial threads are counted as others", "if (!k->serial) others", "if (k->serial) others"),
            ("every sleep is a repeat", "all += k->sleeps, repeats += k->sleeps - k->place[0];", "all += k->sleeps, repeats += k->sleeps;"),
            ("the tables are never cleared", "    memset(census_k, 0, sizeof census_k);\n", ""),
            ("the first sleep reports", "if (!census_since) census_since = now;", "if (0) census_since = now;"),
            ("the SVC's immediate is not masked", "(uintptr_t)(imm & 0xFF) + 1", "(uintptr_t)imm + 1"),
            ("the other classes keep a thread's name", '"%s", k == &census_k[CENSUS_CLASSES] ? "(other classes)" : c);', '"%s", c);'),
            ("each ender takes a slot", "k->end[i].what && k->end[i].what != what) i++;", "k->end[i].what) i++;"),
            ("a call never names the end of a run", "between ? first : CENSUS_LONG_SLEEP", "first ? CENSUS_LONG_SLEEP : CENSUS_LONG_SLEEP"),
            ("a sleep never names the end of a run", "between ? first : CENSUS_LONG_SLEEP", "first"),
            ("the enders are the rarest first", "if (k->end[j].n > k->end[e].n) {", "if (k->end[j].n < k->end[e].n) {"),
            ("a class named by its first digits", "if (!n) snprintf(c, sizeof c", "if (0) snprintf(c, sizeof c"),
        ]
        for what, old, new in census_mutants:
            check(old in census, "the census no longer has the line the broken variant '%s' changes: update the test" % what)
            r, err = build_and_run(tmp, "mutant", census.replace(old, new, 1))
            check(r is not None, "the broken variant '%s' does not compile (a compile error kills nothing): %s" % (what, err))
            first = (err.strip().splitlines() or ["the fixture's output differs"])[0] if r.returncode else (judge(r.stdout) or ["passes"])[0].splitlines()[0]
            check(r.returncode != 0 or not r.stdout.rstrip().endswith("PASS") or judge(r.stdout), "the broken variant '%s' passes" % what)
            if a.show:
                print("  %s: %s" % (what, first))

    wiring_mutants = [
        ("the HLE macro tests hos_hle_stats", "host/hos.h", "if (hos_hle_tap) hos_hle_counted(&h, hle_##sym, c);", "if (hos_hle_stats) hos_hle_counted(&h, hle_##sym, c);"),
        ("hos_hle_counted never tells the census", "host/hos_hostcall.c", "if (hos_sleep_census) hos_census_hle(h->name);", ""),
        ("the HLE counters' start leaves the flag off", "host/hos_hostcall.c", "hos_hle_stats = hos_hle_tap = 1;", "hos_hle_stats = 1;"),
        ("a failed counter start leaves the flag set", "host/hos_hostcall.c", "hos_hle_stats = 0; hos_hle_tap = hos_sleep_census;", "hos_hle_stats = 0;"),
        ("a64_svc never tells the census", "host/hos_svc.c", "    if (__builtin_expect(hos_sleep_census, 0)) hos_census_svc(imm);", ""),
        ("hos_main never starts the census", "host/hos_main.c", "        hos_sleep_census_start();", "        (void)0;"),
        ("the sleep is never counted", "host/hos_thread.c", "    sleep_census(ns, took, now);\n", ""),
        ("the census runs with the log off", "host/hos_thread.c", "    if (!on) { sleep_away(ns, 1); return; }", "    sleep_census(ns, 0, hos_now_ns());\n    if (!on) { sleep_away(ns, 1); return; }"),
        ("the switch row is silent", "gpu/vk/switches.def", "and a census of the sleeps under 100 us by thread class and run length (slows the run)", "(slows the run)"),
        ("the docs row is gone", "docs/development.md", "| `HOS_SLEEP_LOG=1` |", "| `HOS_SLEEP_LOG` |"),
    ]
    for what, name, old, new in wiring_mutants:
        check(old in src[name], "%s no longer has the text the broken variant '%s' changes: update the test" % (name, what))
        found = wiring(dict(src, **{name: src[name].replace(old, new, 1)}))
        check(found, "the broken variant '%s' passes the wiring checks" % what)
        if a.show:
            print("  %s: %s" % (what, found[0]))
    print("ok: %d census variants and %d wiring variants fail" % (len(census_mutants), len(wiring_mutants)))


if __name__ == "__main__":
    main()
