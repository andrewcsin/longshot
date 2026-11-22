"""The switches that change during a run (host/switch_store.c, gpu/vk/switches_live.def), game-free.

The list: sorted, one line a name, each a row of gpu/vk/switches.def. Every read of a listed switch in the game's code goes
through the store (hos_sw_env, hos_sw_on, hos_sw_on_or, hos_sw_int, or a helper named *_sw_*): a getenv or env_on of one left
in place would read the environment's value for the whole run while switch_set said it changed. None is wired to
hos_ab_value: HOS_AB sets and applies a store switch itself.

Then host/switch_store.c, compiled with a fixture:
- the environment's text taken at the first read; a value set is not the game's until an apply, which moves the generation and
  says what changed (a path said as <a path>); the same text again changes nothing and leaves the generation; unset;
- refused with why: a name that is no switch, a switch read once at the start, a value an int switch does not take (a number
  in any base is taken);
- hos_sw_each walks every row, live or not, with what is pending;
- a reader keeping its value with hos_sw_due/hos_sw_seen works it out once per generation;
- four threads reading through that pattern while another sets and applies 2000 times: no crash, and after the last apply
  every thread reads its value.
Then broken copies of the store must fail the fixture: an apply that leaves the generation, a set the game reads at once, a
value of the wrong type taken.

    python -I -B tests/test_switch_store.py [--cc cc]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
LIVE = re.compile(r"^LIVE\(([A-Z0-9_]+)\)$")
STORE_READ = re.compile(r"\bhos_sw_(?:env|on|on_or|int)\(|\b\w*_sw_\w*\(")

FIXTURE = r"""#define _CRT_SECURE_NO_WARNINGS
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "switch_store.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static char logged[4096];
void hos_log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vsnprintf(logged, sizeof logged, fmt, a);
    va_end(a);
}
static void put(const char *kv) {
#ifdef _WIN32
    _putenv(kv);
#else
    putenv((char *)kv);
#endif
}

/* (a reader as the host's: its value kept, worked out again when the generation moves; parses counted) */
static int parses;
static int spin_us(void) {
    static int v;
    static unsigned seen;
    unsigned g;
    if ((g = hos_sw_due(&seen))) {
        __atomic_add_fetch(&parses, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&v, hos_sw_int("HOS_SPIN_US", 20), __ATOMIC_RELAXED);
        hos_sw_seen(&seen, g);
    }
    return __atomic_load_n(&v, __ATOMIC_RELAXED);
}
static volatile int stop, last_read[4];
#ifdef _WIN32
static DWORD WINAPI reader(void *arg) {
#else
static void *reader(void *arg) {
#endif
    const int k = (int)(size_t)arg;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        const int v = spin_us();
        CHECK(v == 1 || v == 2 || v == 7 || v == 9);
    }
    last_read[k] = spin_us();
    return 0;
}

int main(void) {
    char why[256], names[512];
    put("HOS_SPIN_US=7");
    /* the environment's text, then a set that waits for the apply */
    CHECK(hos_sw_live("HOS_SPIN_US") && !hos_sw_live("HOS_AUDIO") && !hos_sw_live("HOS_NO_SUCH"));
    const unsigned g0 = hos_sw_generation();
    CHECK(hos_sw_env("HOS_SPIN_US") && !strcmp(hos_sw_env("HOS_SPIN_US"), "7") && spin_us() == 7 && parses == 1);
    CHECK(spin_us() == 7 && parses == 1);
    CHECK(hos_sw_set("HOS_SPIN_US", "3", why, sizeof why) == HOS_SW_OK && strstr(why, "at the next apply"));
    CHECK(hos_sw_pending() == 1 && !strcmp(hos_sw_env("HOS_SPIN_US"), "7") && hos_sw_generation() == g0 && spin_us() == 7);
    CHECK(hos_sw_apply(names, sizeof names) == 1 && !strcmp(names, "HOS_SPIN_US=3") && hos_sw_generation() == g0 + 1);
    CHECK(strstr(logged, "switches: applied") && strstr(logged, "HOS_SPIN_US=3"));
    CHECK(!strcmp(hos_sw_env("HOS_SPIN_US"), "3") && spin_us() == 3 && parses == 2 && hos_sw_pending() == 0);
    CHECK(spin_us() == 3 && parses == 2);
    /* the same text again: nothing changes */
    CHECK(hos_sw_set("HOS_SPIN_US", "3", why, sizeof why) == HOS_SW_OK);
    CHECK(hos_sw_apply(names, sizeof names) == 0 && !names[0] && hos_sw_generation() == g0 + 1 && spin_us() == 3 && parses == 2);
    /* unset, and a number in another base */
    CHECK(hos_sw_set("HOS_SPIN_US", NULL, why, sizeof why) == HOS_SW_OK && strstr(why, "unset"));
    CHECK(hos_sw_apply(names, sizeof names) == 1 && !strcmp(names, "HOS_SPIN_US unset") && !hos_sw_env("HOS_SPIN_US"));
    CHECK(spin_us() == 20 && parses == 3);
    CHECK(hos_sw_set("HOS_SPIN_US", "0x10", why, sizeof why) == HOS_SW_OK && hos_sw_apply(NULL, 0) == 1 && spin_us() == 16);
    /* refused, with why */
    CHECK(hos_sw_set("HOS_NO_SUCH_SWITCH", "1", why, sizeof why) == HOS_SW_UNKNOWN && strstr(why, "not a switch of this build"));
    CHECK(hos_sw_set("HOS_AUDIO", "0", why, sizeof why) == HOS_SW_AT_START && strstr(why, "read once, as the game starts"));
    CHECK(hos_sw_set("HOS_SPIN_US", "abc", why, sizeof why) == HOS_SW_BAD_VALUE && strstr(why, "no number"));
    CHECK(hos_sw_set("HOS_SPIN_US", "12 ", why, sizeof why) == HOS_SW_BAD_VALUE);
    CHECK(hos_sw_pending() == 0);
    /* a path is not said in the log */
    CHECK(hos_sw_set("HOS_VI_DOUBLE", "C:/folder/x", why, sizeof why) == HOS_SW_OK && hos_sw_apply(names, sizeof names) == 1);
    CHECK(strstr(logged, "HOS_VI_DOUBLE=<a path>") && !strstr(logged, "folder"));
    /* every row, live or not, with what is pending */
    CHECK(hos_sw_set("HOS_VI_DOUBLE", "1", why, sizeof why) == HOS_SW_OK);
    const char *name, *type, *kind, *now, *pending;
    int live, pending_set, rows = 0, lives = 0, saw_pending = 0, saw_audio = 0;
    for (int i = 0; hos_sw_each(i, &name, &type, &kind, &live, &now, &pending, &pending_set); i++) {
        rows++, lives += live;
        if (!strcmp(name, "HOS_VI_DOUBLE")) saw_pending = pending_set && pending && !strcmp(pending, "1") && !strcmp(type, "bool");
        if (!strcmp(name, "HOS_AUDIO")) saw_audio = !live && !pending_set && !strcmp(kind, "kill");
    }
    CHECK(rows == ROWS && lives == LIVES && saw_pending && saw_audio);
    CHECK(hos_sw_apply(NULL, 0) == 1);
    /* readers on four threads while another sets and applies */
    CHECK(hos_sw_set("HOS_SPIN_US", "1", why, sizeof why) == HOS_SW_OK && hos_sw_apply(NULL, 0) == 1);
#ifdef _WIN32
    HANDLE t[4];
    for (int k = 0; k < 4; k++) t[k] = CreateThread(NULL, 0, reader, (void *)(size_t)k, 0, NULL);
#else
    pthread_t t[4];
    for (int k = 0; k < 4; k++) pthread_create(&t[k], NULL, reader, (void *)(size_t)k);
#endif
    for (int i = 0; i < 2000; i++) {
        CHECK(hos_sw_set("HOS_SPIN_US", i & 1 ? "1" : "2", why, sizeof why) == HOS_SW_OK);
        CHECK(hos_sw_apply(NULL, 0) == 1);
    }
    CHECK(hos_sw_set("HOS_SPIN_US", "9", why, sizeof why) == HOS_SW_OK && hos_sw_apply(NULL, 0) == 1);
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    WaitForMultipleObjects(4, t, TRUE, INFINITE);
#else
    for (int k = 0; k < 4; k++) pthread_join(t[k], NULL);
#endif
    for (int k = 0; k < 4; k++) CHECK(last_read[k] == 9);
    printf("switch store: all passed (%d rows, %d live)\n", rows, lives);
    return 0;
}
"""

# (each must make the fixture fail)
BROKEN = [
    ("an apply that leaves the generation", "const unsigned g = changed ? __atomic_add_fetch(&hos_sw_gen, 1, __ATOMIC_RELEASE) : hos_sw_generation();",
     "const unsigned g = hos_sw_generation();"),
    ("a set the game reads at once", "    pend_v[i] = v;   /*", "    __atomic_store_n(&now_v[i], v, __ATOMIC_RELEASE);\n    pend_v[i] = v;   /*"),
    ("a value of the wrong type taken", "    if (!value_fits(r->type, value))", "    if (0)"),
]


def fail(msg):
    raise SystemExit("FAIL: " + msg)


def code_of(line):
    """The line up to a // comment that is not inside a string"""
    quoted, i = False, 0
    while i < len(line):
        c = line[i]
        if c == '"' and (i == 0 or line[i - 1] != "\\"):
            quoted = not quoted
        elif not quoted and line.startswith("//", i):
            return line[:i]
        i += 1
    return line


def table():
    names = []
    for n, line in enumerate((VK / "switches_live.def").read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("//"):
            continue
        m = LIVE.match(line)
        if not m:
            fail("switches_live.def:%d is not LIVE(name)" % n)
        names.append(m.group(1))
    if names != sorted(names) or len(set(names)) != len(names):
        fail("switches_live.def is not sorted by name, one line a switch")
    rows = re.findall(r"^SW\(([A-Z0-9_]+), ", (VK / "switches.def").read_text(encoding="utf-8"), re.M)
    missing = [n for n in names if n not in rows]
    if missing:
        fail("switches_live.def names switches with no row in switches.def: " + ", ".join(missing))
    return names, len(rows)


def reads(names):
    """Every literal read of a listed switch in the game's code: through the store, and at least one each"""
    bad, through = [], {n: 0 for n in names}
    lit = re.compile(r'"(' + "|".join(names) + r')"')
    for base in ("gpu", "host", "nx2"):
        for path in sorted((ROOT / base).rglob("*")):
            parts = set(path.relative_to(ROOT).parts)
            if path.suffix not in (".c", ".cpp", ".h", ".inc") or parts & {"third_party", "tests", "build-linux", "build-windows"}:
                continue
            for n, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                if line.lstrip().startswith(("//", "*", "/*")):
                    continue
                code = code_of(line)
                for m in lit.finditer(code):
                    at = "%s:%d" % (path.relative_to(ROOT).as_posix(), n)
                    if "hos_ab_value(" in code:
                        bad.append("%s: %s is wired to hos_ab_value; HOS_AB sets a store switch itself" % (at, m.group(1)))
                    elif STORE_READ.search(code):
                        through[m.group(1)] += 1
                    else:
                        bad.append("%s: %s is read outside the store (its value would not change at an apply)" % (at, m.group(1)))
    for name, count in through.items():
        if not count:
            bad.append("%s is listed in switches_live.def and nothing reads it through the store" % name)
    if bad:
        fail("the store's switches and their reads:\n  " + "\n  ".join(bad))
    return sum(through.values())


def build(cc, source, tmp, n_rows, n_live, tag):
    exe = tmp / (("fixture-%s.exe" if os.name == "nt" else "fixture-%s") % tag)
    fixture = tmp / "fixture.c"
    fixture.write_text(FIXTURE.replace("ROWS", str(n_rows)).replace("LIVES", str(n_live)), encoding="utf-8")
    incs = ["-I", str(ROOT / "host")] + ([] if os.name == "nt" else ["-I", str(ROOT / "host" / "posix")])
    libs = [] if os.name == "nt" else ["-lpthread"]
    r = subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function"] + incs +
                       [str(fixture), str(source), "-o", str(exe)] + libs, capture_output=True, text=True)
    if r.returncode:
        fail("the fixture (%s) does not compile:\n%s%s" % (tag, r.stdout, r.stderr))
    env = dict(os.environ)
    for name in ("HOS_SPIN_US", "HOS_VI_DOUBLE"):
        env.pop(name, None)
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=120, env=env)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cc", default=os.environ.get("CC") or "cc")
    a = ap.parse_args()
    names, n_rows = table()
    n_reads = reads(names)
    store = (ROOT / "host" / "switch_store.c").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="switch-store-") as tmp:
        tmp = Path(tmp)
        r = build(a.cc, ROOT / "host" / "switch_store.c", tmp, n_rows, len(names), "store")
        print(r.stdout, end="")
        if r.returncode:
            fail("the store:\n" + r.stdout + r.stderr)
        for what, old, new in BROKEN:
            if store.count(old) != 1:
                fail("broken variant '%s': its text is not in host/switch_store.c once: update the check" % what)
            copy = tmp / "broken_store.c"   # (its includes are found through -I host: switch_store.h, ../gpu/vk/*.def)
            copy.write_text(store.replace(old, new), encoding="utf-8")
            r = build(a.cc, copy, tmp, n_rows, len(names), "broken")
            if r.returncode == 0:
                fail("the fixture passed with %s" % what)
    print("PASS: %d switches change during a run, %d reads of them through the store; the store's set, apply and refusals; "
          "%d broken variants caught" % (len(names), n_reads, len(BROKEN)))


if __name__ == "__main__":
    sys.exit(main())
