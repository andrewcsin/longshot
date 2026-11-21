"""nn::os's field reads at their call sites (nx2/guest_os.py) do what the HLE functions they stand in for do.

- The lift's rewrite: a call, a devirtualised BLR's likely arm and a tail call of a hooked GetCurrentThread, GetTlsValue,
  SetTlsValue or GetThreadPriority become the read (a tail call the read and a return; GetThreadPriority about another
  thread still calls the hooked definition, at a tail site as a TAILCALL, which nx2/split_giants.py's pieces keep as a tail
  call of the function's dispatcher); a call of anything else, and every call with A64_OS_INLINE=0 or in a lift without
  those hooks, stays as it was. (The addresses here are made up.) nx2/chunks.py sends the table to the emit's new
  processes. The rewrite in the real emit, in one process and in spawned ones, with the PLT stubs it leaves alone and the
  functions it does not scan, and the C it writes compiled: tests/test_spawn_emit.py.
- The C: host/hos_thread.c's HosThread, whose first member is its head (HosThreadHead), and its four HLE functions as they
  are (cut out of the source with tests/srccut.py, with thread_arg and hos_thread_priority) against the inlined C, at a call
  and at a tail call, reached through Ctx.thread as nx2/rtgen.py's HosThreadHead (the generated a64.h's declaration), over
  two threads' records, every slot to 40 and slot numbers with high bits set, GetThreadPriority about the calling thread
  and about the other one: the same x0, the same other registers, the same records afterwards.

`--bench` prints a micro-benchmark (not a frame rate): ns a call of GetTlsValue and of a thread's own GetThreadPriority, called
as lifted code calls them (a call of the hooked definition, which calls the HLE function behind HOS_HLE_STATS's test, the
context in memory) and as the inlined C, in a loop; the C as the test's, best of 5.

python -I -B tests/test_guest_os.py [--cc <C compiler>] [--bench]   (default: $CC, else on Windows LONGSHOT_MINGW's clang,
                                                                    else clang, gcc or cc on PATH)
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
import kit  # noqa: E402,F401  (a64-kit's folders on the path)
import guest_os  # noqa: E402
import rtgen  # noqa: E402
import split_giants  # noqa: E402
from srccut import block  # noqa: E402

NAMES = {"ct": "_ZN2nn2os16GetCurrentThreadEv", "get": "_ZN2nn2os11GetTlsValueENS0_7TlsSlotE",
         "set": "_ZN2nn2os11SetTlsValueENS0_7TlsSlotEm", "prio": "_ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE"}
ADDR = {"ct": 0x80400010, "get": 0x80400020, "set": 0x80400030, "prio": 0x80400040}   # (made up)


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
    raise SystemExit("test_guest_os: no C compiler (pass --cc or set CC)")


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


class Img:
    def __init__(self, hooks):
        self.hooks = hooks


class L:
    pass


def rewrite():
    hooks = {ADDR[k]: "imp_" + n for k, n in NAMES.items()}
    hooks[0x80400000] = "imp__ZN2nn2os9LockMutexEPNS0_9MutexTypeE"
    lifter = L()
    os.environ.pop("A64_OS_INLINE", None)
    check(guest_os.configure(lifter, Img(hooks)) == 4, "configure takes the four hooked definitions, nothing else")
    text = ("c->x[30] = 0x80001000ULL; f_80400020(c);\n"
            "{ uint64_t _t = c->x[8]; c->x[30] = 0x80001010ULL; if (RECOMP_LIKELY(_t == 0x80400010ULL)) f_80400010(c); "
            "else A64_ICALL(c, _t); }\n"
            "c->x[30] = 0x80001020ULL; f_80400000(c);\n"
            "TAILCALL(f_80400030);\n"
            "c->x[30] = 0x80001040ULL; f_80400040(c);\n"
            "if (c->x[1] == 0) { TAILCALL(f_80400040); }\n"
            "c->x[30] = 0x80001030ULL; f_8040003(c);\n")
    out, n = guest_os.inline(text, lifter.os_inline)
    check(n == 5, "five calls inlined, got %d" % n)
    check("c->x[30] = 0x80001000ULL; " + guest_os.READS[NAMES["get"]] in out, "the call of GetTlsValue keeps x30 and reads")
    check("if (RECOMP_LIKELY(_t == 0x80400010ULL)) " + guest_os.READS[NAMES["ct"]] + " else A64_ICALL(c, _t);" in out,
          "the devirtualised call's likely arm reads; the other arm still calls through the pointer")
    check(guest_os.READS[NAMES["set"]] + " return;" in out and "TAILCALL(f_80400030)" not in out,
          "the tail call of SetTlsValue writes and returns")
    prio = guest_os.READS[NAMES["prio"]]
    check(prio.replace("@CALL@", "f_80400040(c);") in out,
          "GetThreadPriority reads its own thread's and calls the hooked definition for another's")
    check("{ " + prio.replace("@CALL@", "TAILCALL(f_80400040);") + " return; }" in out,
          "at a tail site, GetThreadPriority about another thread tail-calls the hooked definition")
    check("f_80400000(c);" in out and "f_8040003(c);" in out, "other calls stay")
    for k in ("ct", "get", "set", "prio"):
        check("HosThreadHead *)c->thread)" in guest_os.READS[NAMES[k]] and "uint64_t *)c->thread" not in guest_os.READS[NAMES[k]],
              "%s reaches the record as HosThreadHead" % k)
    for k in ("get", "set"):
        check("->tls_slots[_slot]" in guest_os.READS[NAMES[k]], "%s indexes HosThreadHead's tls_slots array" % k)
    os.environ["A64_OS_INLINE"] = "0"
    try:
        check(guest_os.configure(lifter, Img(hooks)) == 0 and guest_os.inline(text, lifter.os_inline) == (text, 0),
              "A64_OS_INLINE=0 changes nothing")
    finally:
        del os.environ["A64_OS_INLINE"]
    check(guest_os.configure(lifter, Img({0x80400000: "imp_x"})) == 0, "a lift without the hooks changes nothing")
    # a giant function cut into pieces (nx2/split_giants.py): the tail site's other-thread arm leaves the dispatcher by a
    # TAILCALL of the hooked definition, the call site's calls it in its piece
    guest_os.configure(lifter, Img(hooks))
    giant = ("void f_80001000(Ctx *__restrict A64_NOESC c) {\n"
             "L_80001000:;\n    c->x[1] = 1;\n    if (c->x[2] == 0) { goto L_80001010; }\n"
             "L_80001008:;\n    c->x[3] = 3;\n"
             "L_80001010:;\n    c->x[30] = 0x80001014ULL; f_80400040(c);\n"
             "L_80001014:;\n    c->x[0] = c->x[5];\n    TAILCALL(f_80400040);\n}\n")
    cut, stats = split_giants.split_text(guest_os.inline(giant, lifter.os_inline)[0], piece_kb=0, only={"f_80001000"})
    check(stats["functions_split"] == 1 and stats["tail_calls"] == 1, "the giant is cut, with one tail call: %s" % dict(stats))
    tail_id = re.search(r"else \{ return (\d+); \} \} return 0;", cut)
    check(tail_id is not None and "case %s: TAILCALL(f_80400040);" % tail_id.group(1) in cut,
          "the cut tail site returns the tail call's id, and the dispatcher tail-calls the hooked definition for it")
    check("else { f_80400040(c); } }" in cut, "the cut call site calls the hooked definition")
    print("PASS: the lift's rewrite inlines the hooked calls and tail calls only (another thread's priority: a call, a "
          "tail call at a tail site, kept so in a giant's pieces), and A64_OS_INLINE=0 keeps them")


def wiring():
    """nx2/lift.py installs the wrapper at its module level (the emit's new processes run it too) and configures it in the
    standalone lift after the hooks are known; nx2/chunks.py sends the table to those processes"""
    import chunks
    check("os_inline" in chunks.EMIT_TABLES, "nx2/chunks.py's EMIT_TABLES sends os_inline to the emit's new processes")
    lift = (ROOT / "nx2" / "lift.py").read_text(encoding="utf-8")
    check(re.search(r"^guest_os\.install\(\)", lift, re.M) is not None, "nx2/lift.py installs guest_os at its module level")
    configured = lift.find("guest_os.configure(L, img)")
    check(lift.find("L = a64_lift.Lifter(img)") < configured < lift.find("discover.discover("),
          "nx2/lift.py configures guest_os on the lifter, before the discovery")
    print("PASS: the lift installs and configures the rewrite, and its table reaches the emit's new processes")


FIXTURE = r'''#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
typedef void *HANDLE;
typedef struct { void *p; } CONDITION_VARIABLE;
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32]; uint64_t pc; void *thread; } Ctx;   /* (the fields the code here uses) */
@HEAD@
#define A64_NOESC
#if __has_attribute(musttail)   /* (the generated a64.h's) */
#define TAILCALL(f) __attribute__((musttail)) return f(c)
#else
#define TAILCALL(f) do { f(c); return; } while (0)
#endif
#define HOS_TLS_SLOTS @SLOTS@
@STRUCT@;
typedef struct HosThread HosThread;
_Static_assert(offsetof(HosThread, head) == 0, "the record's address is its head's");
static HosThread *cur;
#define ARG(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define HLE(sym) static void hle_##sym(Ctx *c)
static HosThread th[2];
static int fatals;
static void hos_fatal(Ctx *c, const char *f, ...) { (void)c; (void)f; fatals++; }
static HosThread *hos_thread_of(uint64_t tt) { return tt == th[0].head.guest_tt ? &th[0] : tt == th[1].head.guest_tt ? &th[1] : NULL; }
@CUT@
@HLE@
/* (the lift's inlined C, as nx2/guest_os.py writes it at a call site and at a tail call; f_prio: the hooked definition) */
static void f_prio(Ctx *A64_NOESC c) { hle__ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE(c); }
static void inl_ct(Ctx *c) { @CT@ }
static void inl_get(Ctx *c) { @GET@ }
static void inl_set(Ctx *c) { @SET@ }
static void inl_prio(Ctx *c) { @PRIO@ }
static void inl_prio_tail(Ctx *A64_NOESC c) { @PRIO_TAIL@ }

static uint64_t rng = 0x2545F4914F6CDD1Dull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

/* the HLE function on thread t (cur) and the inlined C on the same thread (Ctx.thread) from the same registers and records */
static void same(void (*hle)(Ctx *), void (*inl)(Ctx *), int t, uint64_t x0, uint64_t x1) {
    for (int i = 0; i < 2; i++) {
        th[i].head.guest_tt = 0x10000 * (uint64_t)(i + 1);
        for (int s = 0; s < HOS_TLS_SLOTS; s++) th[i].head.tls_slots[s] = rnd();
        th[i].head.priority = (int)(rnd() % 64) - (int)(rnd() % 3);
    }
    HosThread saved[2];
    memcpy(saved, th, sizeof th);
    Ctx a, b;
    for (int i = 0; i < 32; i++) a.x[i] = rnd();
    a.x[0] = x0, a.x[1] = x1, a.pc = 0, a.thread = NULL;
    b = a;
    b.thread = &th[t];
    cur = &th[t];
    hle(&a);
    HosThread after[2];
    memcpy(after, th, sizeof th);
    memcpy(th, saved, sizeof th);
    inl(&b);
    CHECK(!memcmp(a.x, b.x, sizeof a.x));
    CHECK(!memcmp(after, th, sizeof th));
}

/* (--bench: the call as lifted code makes it, f_* the hooked definition's tail call and imp_* the HLE function behind the
   HOS_HLE_STATS test (host/hos.h HLE), against the inlined C; the context's address escapes in both loops) */
static volatile int hle_stats;   /* (host/hos.h's hos_hle_stats: read at each call) */
static __attribute__((noinline)) void imp_get(Ctx *c) { if (hle_stats) exit(3); hle__ZN2nn2os11GetTlsValueENS0_7TlsSlotE(c); }
static __attribute__((noinline)) void f_get(Ctx *c) { imp_get(c); }
static __attribute__((noinline)) void imp_prio(Ctx *c) { if (hle_stats) exit(3); hle__ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE(c); }
static __attribute__((noinline)) void f_prio_call(Ctx *c) { imp_prio(c); }
static __attribute__((noinline)) void escape(Ctx *c) { __asm__ volatile("" : : "r"(c) : "memory"); }
static double now_ns(void) { struct timespec t; timespec_get(&t, TIME_UTC); return t.tv_sec * 1e9 + t.tv_nsec; }
static volatile uint64_t own_tt;
static double best_ns(int inl, int prio) {
    enum { N = 20000000 };
    Ctx c;
    memset(&c, 0, sizeof c);
    c.thread = &th[0];
    cur = &th[0];
    escape(&c);
    double best = 1e30;
    for (int rep = 0; rep < 5; rep++) {
        uint64_t acc = 0;
        const double t0 = now_ns();
        for (int i = 0; i < N; i++) {
            c.x[0] = prio ? own_tt : (uint64_t)(i & 31);
            if (prio) inl ? inl_prio(&c) : f_prio_call(&c);
            else inl ? inl_get(&c) : f_get(&c);
            acc += c.x[0];
        }
        const double ns = (now_ns() - t0) / N;
        if (acc == 1) puts("");
        if (ns < best) best = ns;
    }
    return best;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "bench")) {
        th[0].head.guest_tt = 0x10000, th[0].head.priority = 16, own_tt = 0x10000;
        for (int s = 0; s < HOS_TLS_SLOTS; s++) th[0].head.tls_slots[s] = (uint64_t)s * 3;
        printf("bench: GetTlsValue: %.2f ns a call, %.2f ns inlined; own GetThreadPriority: %.2f ns a call, %.2f ns inlined "
               "(a loop of 20,000,000, best of 5)\n", best_ns(0, 0), best_ns(1, 0), best_ns(0, 1), best_ns(1, 1));
        return 0;
    }
    long n = 0;
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < 2000; k++) {
            const uint64_t slot = k < 41 ? (uint64_t)k : (rnd() & 1) ? rnd() : (rnd() << 32) | (rnd() % 40);
            same(hle__ZN2nn2os16GetCurrentThreadEv, inl_ct, t, slot, rnd());
            same(hle__ZN2nn2os11GetTlsValueENS0_7TlsSlotE, inl_get, t, slot, rnd());
            same(hle__ZN2nn2os11SetTlsValueENS0_7TlsSlotEm, inl_set, t, slot, rnd());
            const uint64_t tts[2] = {0x10000 * (uint64_t)(t + 1), 0x10000 * (uint64_t)(2 - t)};   /* (its own, the other's) */
            same(hle__ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE, inl_prio, t, tts[k % 2], rnd());
            same(hle__ZN2nn2os17GetThreadPriorityEPKNS0_10ThreadTypeE, inl_prio_tail, t, tts[(k + 1) % 2], rnd());
            n += 5;
        }
    CHECK(fatals == 0);
    printf("PASS: %ld calls: the inlined GetCurrentThread, GetTlsValue, SetTlsValue and GetThreadPriority (at a call and at a "
           "tail call) as the HLE functions\n", n);
    return 0;
}
'''


def c_check(cc, bench=False):
    src = (ROOT / "host" / "hos_thread.c").read_text(encoding="utf-8")
    hos_h = (ROOT / "host" / "hos.h").read_text(encoding="utf-8")
    slots = re.search(r"#define HOS_TLS_SLOTS (\d+)", hos_h).group(1)
    check(int(slots) == guest_os.SLOTS, "hos.h's HOS_TLS_SLOTS (%s) is nx2/guest_os.py's SLOTS" % slots)
    struct = block(src, "struct HosThread {")
    members = re.sub(r"/\*.*?\*/", "", struct[struct.index("{") + 1:], flags=re.S).split(";")
    check(members[0].split() == ["HosThreadHead", "head"],
          "HosThread's first member is HosThreadHead (the lifted code reaches the record as that type, through Ctx.thread)")
    hle = "\n".join(block(src, "HLE(%s) {" % name) for name in NAMES.values())
    prio = guest_os.READS[NAMES["prio"]]
    fixture = (FIXTURE.replace("@HEAD@", rtgen.THREAD_HEAD).replace("@SLOTS@", slots)
               .replace("@STRUCT@", struct)
               .replace("@HLE@", hle).replace("@CT@", guest_os.READS[NAMES["ct"]])
               .replace("@GET@", guest_os.READS[NAMES["get"]]).replace("@SET@", guest_os.READS[NAMES["set"]])
               .replace("@PRIO_TAIL@", guest_os.sites(prio, "f_prio")[1]).replace("@PRIO@", guest_os.sites(prio, "f_prio")[0])
               .replace("@CUT@", block(src, "int hos_thread_priority(") + "\n" + block(src, "static HosThread *thread_arg(")))
    with tempfile.TemporaryDirectory(prefix="guest-os-") as tmp:
        c = Path(tmp) / "fixture.c"
        exe = Path(tmp) / "fixture.exe"
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)
        if bench:
            subprocess.run([str(exe), "bench"], check=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", help="C compiler (default: $CC, else LONGSHOT_MINGW's clang on Windows, else clang, gcc or cc)")
    p.add_argument("--bench", action="store_true")
    a = p.parse_args()
    cc = compiler(a.cc)
    rewrite()
    wiring()
    c_check(cc, a.bench)


if __name__ == "__main__":
    main()
