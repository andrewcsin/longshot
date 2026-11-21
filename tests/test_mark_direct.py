"""RX_MARK_DIRECT (nx2/build.py mark_direct, rt_header; nx2/rtgen.py MARK_DIRECT): the page marks' table declared hidden,
so code reaches it directly, not through MinGW's .refptr slot; the index keeps its mask. Game-free
(docs/dev/reference/page-marks.md).

nx2/build.py is imported as a build of fixed settings: the build's own variables (RX_*, LONGSHOT_*, OOT_*) cleared,
RX_MARCH=x86-64 (a level every x86-64 CPU runs, so the programs below run here, and nothing asks clang what -march=native
is) and no process started while it loads (Linux's pkg-config). The compiler is --cc, else $CC, clang on PATH or
LONGSHOT_MINGW's clang, with its own target (build.target() is left out: the programs run on this PC); the GPU pages'
bitmap (RX_MARK_BITMAP) is set by each check, both ways.

Header checks: with the switch unset, empty, 0, off, false or no the generated a64.h is main's, byte for byte (the
lifted objects' keys do not change); with 1, on, yes or true it declares the table hidden and differs from main's in that
declaration alone; the switch read again at each build (flipped in one process); it is compile-only (make_game and
dev.py keep the lift); and a development pack with it on builds the game even when nothing changed.

Compiled checks (Clang), -O1 and -O2. IR: a lifted-shaped copy loop (guest load, guest store with its marks, three guest
registers stepped, the back-edge poll) marks with release stores either way, each guest store followed by its two marks
before the next, and the table is hidden with the switch on alone. Assembly, by the compiler's target: with the switch on
the code names a64_dirty itself, never a .refptr slot or a GOT entry; off, a MinGW target loads .refptr.a64_dirty.
Program: the loop and one that only loads run from the same random states, with the switch off and on and the bitmap off
and on. The copy loop's destinations are unaligned (stores cross pages) and the loop raises the poll request itself,
through its context, every eighth iteration; the poll stand-in takes every mark as the renderer's collector does (an
acquire exchange) and touches no context. Each run checks the marks left are exactly the pages stored to after the last
poll (where the bitmap says so), the polls taken, and that the index keeps the table's bounds at the guest window's
edge; the registers, memory, marks and polls are the same with the switch off and on.

    python -I -B tests/test_mark_direct.py [--cc CLANG] [--cflags FLAGS]   (a --target in FLAGS: IR and assembly only)
"""
import argparse
import contextlib
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "nx2"))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
sys.path.insert(0, HERE)

# (the build's settings are the test's own: read what compiler discovery needs first)
MINGW, CC_ENV = os.environ.get("LONGSHOT_MINGW"), os.environ.get("CC")
FIXED = {k: v for k, v in os.environ.items() if not k.upper().startswith(("RX_", "LONGSHOT_", "OOT_"))}
FIXED["RX_MARCH"] = "x86-64"


def no_process(*args, **kwargs):
    raise OSError("no process while nx2/build.py loads (the test's fixed settings): %r" % (args[:1],))


with mock.patch.dict(os.environ, FIXED, clear=True), mock.patch("subprocess.run", no_process), \
        mock.patch("subprocess.Popen", no_process), mock.patch("os.system", no_process):
    import kit  # noqa: E402,F401  (a64-kit on the path)
    import build  # noqa: E402
    import rtgen  # noqa: E402
from devtools import packs  # noqa: E402

FAILS = []
SWITCH = "RX_MARK_DIRECT"
OFF = (None, "", "0", "off", "false", "no", " OFF ")
ON = ("1", "on", "yes", "true")


def find_cc(asked):
    """A Clang: --cc, $CC, clang on PATH, or the Builder's llvm-mingw (LONGSHOT_MINGW)"""
    cands = [asked] if asked else [CC_ENV, "clang"]
    if MINGW and not asked:
        cands += [os.path.join(MINGW, "bin", n) for n in ("x86_64-w64-mingw32-clang.exe", "clang.exe", "clang")]
    for c in cands:
        if not c:
            continue
        exe = shutil.which(c) or (c if os.path.isfile(c) else None)
        if not exe:
            continue
        r = subprocess.run([exe, "--version"], capture_output=True, text=True)
        if r.returncode == 0 and "clang" in r.stdout.lower():
            return exe
        if asked:
            return None
    return None


def check(ok, what):
    if not ok:
        FAILS.append(what)
        print("FAIL: " + what)



DIRECT = 'extern __attribute__((visibility("hidden"))) uint8_t a64_dirty[A64_DIRTY_PAGES];'


def env(value):
    """the test's fixed settings, RX_MARK_DIRECT as given (None: unset)"""
    return mock.patch.dict(os.environ, dict(FIXED, **({} if value is None else {"RX_MARK_DIRECT": value})), clear=True)


def native(fl, bitmap):
    """flags in the fixed settings, with the compiler's own target and the bitmap as asked"""
    fl = [f for f in fl if not f.startswith(("--target=", "--sysroot=")) and f != "-DA64_MARK_BITMAP"]
    return fl + (["-DA64_MARK_BITMAP"] if bitmap else [])


def header(d, name, value):
    with env(value):
        rt = build.rt_header(os.path.join(d, name))
    return rt, open(os.path.join(rt, "a64.h"), "rb").read()


def flag_checks(d):
    main_rt = rtgen.write(os.path.join(d, "main", "rt64"))
    main_h = open(os.path.join(main_rt, "a64.h"), "rb").read()
    check(b"hidden" not in main_h, "rtgen.write's default header: the table's declaration as main has it")
    with env(None):
        lifted = build.flags(d, main_rt, "O1", True)
    for i, value in enumerate(OFF):
        rt, h = header(d, "off%d" % i, value)
        check(h == main_h, "RX_MARK_DIRECT=%r: a64.h is main's, byte for byte" % value)
        with env(value):
            check(build.flags(d, main_rt, "O1", True) == lifted, "RX_MARK_DIRECT=%r: the flags as main has them" % value)
    on_h = None
    for i, value in enumerate(ON):
        rt, h = header(d, "on%d" % i, value)
        check(DIRECT.encode() in h, "RX_MARK_DIRECT=%r: a64.h declares the table hidden" % value)
        before, sep, after = h.partition(b"/* (nx2/rtgen.py, nx2/build.py RX_MARK_DIRECT=1)")
        check(sep and before + b"extern uint8_t a64_dirty[A64_DIRTY_PAGES];\n" + after[after.index(b"#endif\n") + 7:] == main_h,
              "RX_MARK_DIRECT=%r: a64.h differs from main's in the table's declaration alone" % value)
        on_h = h
        with env(value):
            check(build.flags(d, main_rt, "O1", True) == lifted, "RX_MARK_DIRECT=%r: no flag of its own" % value)
    with env("1"):   # (read at each build: flipped in one process)
        first = build.rt_header(os.path.join(d, "flip1"))
        os.environ["RX_MARK_DIRECT"] = "0"
        second = build.rt_header(os.path.join(d, "flip2"))
        os.environ["RX_MARK_DIRECT"] = "1"
        third = build.rt_header(os.path.join(d, "flip3"))
    got = [open(os.path.join(r, "a64.h"), "rb").read() for r in (first, second, third)]
    check(got[0] == got[2] == on_h and got[1] == main_h, "the switch is read at each build, not kept")
    src = open(os.path.join(ROOT, "nx2", "build.py"), encoding="utf-8").read()
    check("    rt64 = rt_header(out)\n" in src, "build.py main: its header from rt_header")
    for path in (("nx2", "make_game.py"), ("scripts", "devtools", "build.py")):
        text = open(os.path.join(ROOT, *path), encoding="utf-8").read()
        only = re.search(r"COMPILE_ONLY_ENV = \(([^)]*)\)", text)
        check(only is not None and '"RX_MARK_DIRECT"' in only.group(1), "RX_MARK_DIRECT is compile-only in %s" % "/".join(path))
    for how, environ, want in ((None, {}, None), (None, {"RX_MARK_DIRECT": "1"}, "game"),
                               ("renderer", {"RX_MARK_DIRECT": "on"}, "game"), (None, {"RX_MARK_DIRECT": "0"}, None),
                               ("renderer", {"RX_MARK_DIRECT": "off"}, "renderer"), ("game", {"RX_MARK_DIRECT": ""}, "game")):
        got = packs.pack_route(how, environ)
        check(got == want, "dev.py pack, changed %r, %r: builds %r (got %r)" % (how, environ, want, got))
    with env(None):
        off_rt = build.rt_header(os.path.join(d, "off"))
    with env("1"):
        on_rt = build.rt_header(os.path.join(d, "on"))
    return off_rt, on_rt


LOOPS = r"""#include "a64.h"
void f_80000000(Ctx *__restrict A64_NOESC c) {
L_80000000:;
    { uint64_t _b=c->x[11]; int64_t _o=8; uint64_t _v=recomp_load64(c,_b); c->x[11]=_b+_o; c->x[12]=_v; }
    { uint64_t _b=c->x[14]; int64_t _o=8; recomp_store64(c,_b,c->x[12]); c->x[14]=_b+_o; }
    { uint64_t _a=c->x[13], _b=1ULL; uint64_t _r=_a-_b; c->x[13]=_r; }
    if ((c->x[13] & 7) == 0) c->poll = 1;   /* (the fixture's own request, through the context) */
if (c->x[13] != 0) { { A64_POLL(c); goto L_80000000; } }
return;
}
void f_80000100(Ctx *__restrict A64_NOESC c) {
L_80000100:;
    { uint64_t _b=c->x[11]; int64_t _o=8; uint64_t _v=recomp_load64(c,_b); c->x[11]=_b+_o; c->x[12]=c->x[12]+_v; }
    { uint64_t _a=c->x[13], _b=1ULL; uint64_t _r=_a-_b; c->x[13]=_r; }
if (c->x[13] != 0) { { A64_POLL(c); goto L_80000100; } }
return;
}
"""


def loop_blocks(ir, name, what):
    """the IR of a function's loop: its blocks from the first one a branch goes back to, to the last such branch"""
    m = re.search(r"^define [^\n]*@%s\(" % name, ir, re.M)
    check(m is not None, "%s: %s is in the IR" % (what, name))
    if not m:
        return ""
    body = ir[m.start():]
    body = body[:body.index("\n}\n")]
    blocks = re.split(r"\n(?=[\w.]+:)", body)
    names = [b.split(":", 1)[0] for b in blocks]
    back = [(i, names.index(t)) for i, b in enumerate(blocks) for t in re.findall(r"label %([\w.]+)", b)
            if t in names and names.index(t) <= i]
    check(bool(back), "%s: %s has a loop" % (what, name))
    if not back:
        return ""
    return "\n".join(blocks[min(j for _, j in back):max(i for i, _ in back) + 1])


def marks_follow_store(loop):
    """every block of the loop with a mark runs after the guest store: the store is earlier in that block, or in a block
    every path from the loop's header to the mark's block goes through (the bitmap's conditional mark block)"""
    blocks = re.split(r"\n(?=[\w.]+:)", loop)
    names = [b.split(":", 1)[0] for b in blocks]
    succ = {n: [t for t in re.findall(r"label %([\w.]+)", b) if t in names] for n, b in zip(names, blocks)}
    kinds = {n: stores(b) for n, b in zip(names, blocks)}
    stored = [n for n in names if "G" in kinds[n]]
    for n in names:
        k = kinds[n].replace("C", "")
        if "M" not in k and "m" not in k:
            continue
        if "G" in k and k.index("G") < k.replace("m", "M").index("M"):
            continue
        for g in stored:   # (g dominates n: n is out of reach from the header once g is taken away)
            seen, todo = set(), [names[0]] if names[0] != g else []
            while todo:
                b = todo.pop()
                if b in seen or b == g:
                    continue
                seen.add(b)
                todo += succ[b]
            if n not in seen:
                break
        else:
            return False
    return bool(stored)



def order_self_check():
    """marks_follow_store on two hand-written loops: a conditional mark block the guest store's block dominates passes,
    one reached before the store fails"""
    after = ("h:\n  store i64 %v, ptr %p, align 1\n  br i1 %c, label %m, label %s\nm:\n  store atomic i8 1, ptr %a release, "
             "align 1\n  br label %s\ns:\n  br label %h")
    before = ("h:\n  br i1 %c, label %m, label %s\nm:\n  store atomic i8 1, ptr %a release, align 1\n  br label %s\ns:\n"
              "  store i64 %v, ptr %p, align 1\n  br label %h")
    check(marks_follow_store(after) and not marks_follow_store(before), "the order check tells a mark after its store from one before")


def stores(loop):
    """the loop's stores in order: G a guest store (align 1, 8 bytes), M a release mark, m any other mark, C a context store"""
    out = ""
    for m in re.finditer(r"store (atomic )?(\w+) ([^,]+), ptr [^\n]*", loop):
        atomic, ty, line = m.group(1), m.group(2), m.group(0)
        if ty == "i8" and m.group(3) == "1":
            out += "M" if atomic and " release," in line else "m"
        elif ty == "i64" and line.endswith("align 1"):
            out += "G"
        elif ty == "i64":
            out += "C"
    return out


def lift_headers(d):
    for h in ("a64_suyu.h", "a64_fpx.h"):   # (the lift's generated headers: nothing the loops need)
        open(os.path.join(d, h), "w").write("")


def target(cc, cflags):
    r = subprocess.run([cc] + cflags + ["-dumpmachine"], capture_output=True, text=True)
    return r.stdout.strip() if r.returncode == 0 else ""


def code_checks(cc, cflags, rts, d):
    src = os.path.join(d, "loops.c")
    open(src, "w", newline="\n").write(LOOPS)
    lift_headers(d)
    triple = target(cc, cflags)
    mingw = "mingw" in triple or "windows-gnu" in triple
    for opt in ("O1", "O2"):
        for value, rt in zip(("", "1"), rts):
            what = "%s, RX_MARK_DIRECT=%r" % (opt, value)
            with env(value):
                fl = native(build.flags(d, rt, opt, True), False) + cflags + ["-DA64_HOST_BASE=0x100000000000ULL"]
            ll, asm = (os.path.join(d, "loops_%s_%s.%s" % (opt, value or "off", x)) for x in ("ll", "s"))
            r = subprocess.run([cc] + fl + ["-S", "-emit-llvm", src, "-o", ll], capture_output=True, text=True)
            check(r.returncode == 0, "the loops compile to IR (%s): %s" % (what, r.stderr[-1500:]))
            if r.returncode == 0:
                ir = open(ll, encoding="utf-8").read()
                glob = re.search(r"^@a64_dirty = [^\n]*", ir, re.M)
                check(glob is not None and (" hidden " in glob.group(0)) == (value == "1"),
                      "%s: the table's declaration: %s" % (what, glob.group(0) if glob else None))
                copy_loop = loop_blocks(ir, "f_80000000", what)
                copy = stores(copy_loop)
                check(marks_follow_store(copy_loop), "%s: the marks run after the guest store" % what)
                check(re.fullmatch(r"(?:GMM)+", copy.replace("C", "")) is not None,
                      "%s: each guest store, then its two release marks, before the next (%s)" % (what, copy))
            r = subprocess.run([cc] + fl + ["-S", src, "-o", asm], capture_output=True, text=True)
            check(r.returncode == 0, "the loops compile to assembly (%s): %s" % (what, r.stderr[-1500:]))
            if r.returncode:
                continue
            text = open(asm, encoding="utf-8").read()
            slot = ".refptr.a64_dirty" in text or "a64_dirty@GOTPCREL" in text
            if value == "1":
                check(not slot and re.search(r"[^.\w]a64_dirty\b", text) is not None,
                      "%s (%s): the code names a64_dirty itself, never a slot" % (what, triple))
            elif mingw:
                check(".refptr.a64_dirty" in text, "%s (%s): main's code loads .refptr.a64_dirty" % (what, triple))


# (the loops run: guest memory of its own, the marks' table and the GPU pages' bitmap defined here; the poll stand-in counts
# and takes the marks as the collector does, and touches no context. First the index at the guest window's edge; then each
# round: a random source, unaligned destination and count, a random bitmap; after the copy loop, the marks left must be
# exactly the pages stored to after the last poll)
DRIVER = r"""#include "a64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint8_t guest_mem[1 << 16];
uint8_t a64_dirty[A64_DIRTY_PAGES];
#ifdef A64_MARK_BITMAP
uint8_t a64_gpu_pages[A64_DIRTY_PAGES / 8];
#endif
static uint64_t polls_, taken_;
void a64_poll_cur(void) {
    polls_++;
    for (int i = 0; i < 16; i++) taken_ += __atomic_exchange_n(&a64_dirty[i], 0, __ATOMIC_ACQUIRE);
    (void)rand();   /* (a C library call) */
}
void f_80000000(Ctx *__restrict A64_NOESC c);
void f_80000100(Ctx *__restrict A64_NOESC c);
static uint64_t mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001b3ULL; }
static int gpu(uint64_t a) {
#ifdef A64_MARK_BITMAP
    return (a64_gpu_pages[(a >> 12) >> 3] >> ((a >> 12) & 7)) & 1;
#else
    (void)a;
    return 1;
#endif
}
int main(void) {
    static Ctx c;
    uint64_t digest = 0xcbf29ce484222325ULL;
    volatile uint64_t edge = (1ull << 39) - 1;   /* (the window's last byte, and past it) */
    if (A64_DIRTY_AT(edge) != A64_DIRTY_PAGES - 1 || A64_DIRTY_AT(edge + 1) != 0 || A64_DIRTY_AT(edge + 0x1001) != 1 ||
        A64_DIRTY_AT(~0ull) != A64_DIRTY_PAGES - 1) {
        printf("the index leaves the table at the window's edge\n");
        return 2;
    }
    srand(SEED);
    for (int i = 0; i < (int)sizeof guest_mem; i++) guest_mem[i] = (uint8_t)rand();
    for (int round = 0; round < 400; round++) {
        const uint64_t n = 1 + rand() % 300, src = rand() % 20000, dst = 24000 + rand() % 20000;
#ifdef A64_MARK_BITMAP
        for (int i = 0; i < 4; i++) a64_gpu_pages[i] = (uint8_t)rand();
#endif
        for (int i = 0; i < 31; i++) c.x[i] = ((uint64_t)rand() << 32) | (uint64_t)rand();
        c.x[11] = src, c.x[14] = dst, c.x[13] = n, c.poll = 0;
        memset(a64_dirty, 0, 16);
        const uint64_t before = polls_;
        f_80000000(&c);
        uint8_t want[16] = {0};
        for (uint64_t i = n >= 9 ? n - 8 : 0; i < n; i++) {
            const uint64_t a = dst + 8 * i;
            if (gpu(a)) want[a >> 12] = want[(a + 7) >> 12] = 1;
        }
        if (memcmp(want, a64_dirty, 16) || polls_ - before != (n - 1) / 8) {
            printf("round %d (n %llu, dst %llu): marks or polls wrong (%llu polls)\n", round, (unsigned long long)n,
                   (unsigned long long)dst, (unsigned long long)(polls_ - before));
            return 2;
        }
        for (int i = 0; i < 31; i++) digest = mix(digest, c.x[i]);
        c.x[11] = rand() % 40000, c.x[13] = n, c.poll = 1;
        f_80000100(&c);
        if (polls_ - before != (n - 1) / 8 + (n > 1)) {
            printf("round %d: the load-only loop's poll was not taken once\n", round);
            return 2;
        }
        for (int i = 0; i < 31; i++) digest = mix(digest, c.x[i]);
        for (int i = 0; i < 16; i++) digest = mix(digest, a64_dirty[i]);
    }
    for (int i = 0; i < (int)sizeof guest_mem; i += 8) { uint64_t v; memcpy(&v, guest_mem + i, 8); digest = mix(digest, v); }
    printf("%016llx %llu %llu\n", (unsigned long long)digest, (unsigned long long)polls_, (unsigned long long)taken_);
    return 0;
}
"""


def program_checks(cc, cflags, rts, d):
    open(os.path.join(d, "pre.h"), "w").write("#include <stdint.h>\nextern uint8_t guest_mem[];\n")
    lift_headers(d)
    for seed in (1, 2, 3):
        open(os.path.join(d, "driver.c"), "w", newline="\n").write(DRIVER.replace("SEED", str(seed)))
        for opt in ("O1", "O2"):
            for bitmap in (False, True):
                where = "seed %d, %s, bitmap %s" % (seed, opt, "on" if bitmap else "off")
                got = {}
                for value, rt in zip(("", "1"), rts):
                    exe = os.path.join(d, "p_%d_%s_%d_%s.exe" % (seed, opt, bitmap, value or "off"))
                    with env(value):
                        fl = native(build.flags(d, rt, opt, True), bitmap)
                    fl += ["-DA64_HOST_BASE=((uintptr_t)guest_mem)", "-include", os.path.join(d, "pre.h")]
                    r = subprocess.run([cc] + fl + cflags + [os.path.join(d, "loops.c"), os.path.join(d, "driver.c"),
                                                             "-o", exe], capture_output=True, text=True)
                    check(r.returncode == 0, "%s, RX_MARK_DIRECT=%r compiles: %s" % (where, value, r.stderr[-1500:]))
                    if r.returncode:
                        continue
                    r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
                    check(r.returncode == 0, "%s, RX_MARK_DIRECT=%r runs: exit %d %s" % (where, value, r.returncode,
                                                                                          r.stdout.strip()))
                    got[value] = r.stdout.strip() if r.returncode == 0 else None
                print("%s: off %s, on %s (digest, polls taken, marks taken)" % (where, got.get(""), got.get("1")))
                check(got.get("") is not None and got.get("1") == got.get(""), "%s: the same run either way" % where)


def base_checks(d):
    """A base is the off side of every A/B on it. dev.py packs base (packs.cmd_base: the documented named base, and the
    Test Farm's) and dev.py base (scripts/devtools/build.py cmd_base: the shared base, keyed by its commit alone, which queues
    dev.py packs base), each at one revision with the switch on first and unset second, then the other way round, followed by
    dev.py packs rt with no pack (unset) and dev.py packs pack and rt (with the switch on). The build (make_game.py), the
    shader preparation and the checkout's commit and changes are stand-ins: the build records the environment it gets (the
    caller's, merged by packs.run) and writes executables saying the mode they were built in. The base's build never has the
    switch, so the runtime with no pack runs main's mode, and the pack with the switch on builds its own game in that mode"""
    import dev
    from devtools import build as db
    tree, commit, made = os.path.join(d, "tree"), "ab" * 20, []
    os.makedirs(tree, exist_ok=True)

    def mode(environ):
        return "off" if (environ.get(SWITCH) or "").strip().lower() in ("", "0", "off", "false", "no") else "on"

    def fake_run(cmd, *args, **kwargs):
        if "nx2/make_game.py" in cmd:   # (a build: its work folder's modules and maps, and the game folder's modules)
            environ = kwargs.get("env") or {}
            made.append(dict(environ))
            out, game = os.path.join(cmd[cmd.index("--work") + 1], "sa", "build"), cmd[cmd.index("--out") + 1]
            for folder in (out, game):
                os.makedirs(folder, exist_ok=True)
                for mod, mp, _, _ in packs.MODULES:
                    open(os.path.join(folder, mod), "w").write(mode(environ))
                    if mp and folder == out:
                        open(os.path.join(folder, mp), "w").write("map")
        return subprocess.CompletedProcess(cmd, 0, "", "")

    def dev_py(value, *argv):
        with env(value):
            dev.main(list(argv))

    def queued(name, how, cmd, environ, cwd=None):   # (the queue runs the job in the environment it was given)
        with mock.patch.dict(os.environ, environ, clear=True):
            dev.main(cmd[cmd.index("packs"):])

    def runtimes(what, base, top, order, builds):
        check(len(builds) == 1, "%s: the base is built once (%d builds)" % (what, len(builds)))
        check(all(SWITCH not in e for e in builds), "%s: the base's build (make_game.py's environment) has no %s, as main "
              "builds it" % (what, SWITCH))
        for value in order:
            rt = os.path.join(top, "rt-" + mode({SWITCH: value}))
            if value:
                dev_py(value, "packs", "pack", base, "on", "--tree", tree)
                dev_py(value, "packs", "rt", base, rt, "on")
            else:
                dev_py(value, "packs", "rt", base, rt)
            got = open(os.path.join(rt, packs.GAME)).read()
            check(got == mode({SWITCH: value}), "%s: dev.py packs rt with %s runs a game built %s (got %s)" % (
                what, "%s=%s and its pack" % (SWITCH, value) if value else "the switch unset and no pack",
                mode({SWITCH: value}), got))

    stand_ins = ((packs.subprocess, "run", fake_run), (packs, "head", lambda t: commit),
                 (packs, "changed_files", lambda t, c: []), (packs, "prepare", lambda *a, **k: None),
                 (packs.vcs, "is_ancestor", lambda t, c: True),
                 (packs, "load_make_game", lambda root=None: argparse.Namespace(lift_sources=lambda: [])),
                 (packs, "build_scripts", lambda root: set()), (packs, "translator_changed", lambda t, c: False),
                 (packs, "cache_format_changed", lambda t, b, c: False), (db, "resolve", lambda rev: commit),
                 (db, "not_on_ram", lambda *args: None),
                 (db, "environment", lambda quiet=False: (sys.executable, dict(os.environ))),
                 (db, "game_files", lambda c: ("romfs", "exefs")), (db, "config", lambda: {}),
                 (db, "out", lambda *a, **k: ""), (db, "windows_prebuilt", lambda src: None), (db, "bases", lambda: []),
                 (db, "jj_repo", lambda: False), (db, "queued", queued))
    with contextlib.ExitStack() as stack:   # (one block: a with of them all nests past Python's limit)
        for target, name, value in stand_ins:
            stack.enter_context(mock.patch.object(target, name, value))
        for order in (("1", None), (None, "1")):
            tag = "-".join(mode({SWITCH: v}) for v in order)
            first = "%s=%s first, unset second" % (SWITCH, order[0]) if order[0] else "unset first, %s=1 second" % SWITCH
            top = os.path.join(d, "named-" + tag)
            base, start = os.path.join(top, "base"), len(made)
            dev_py(order[0], "packs", "base", base, "--romfs", "romfs", "--exefs", "exefs", "--tree", tree)
            runtimes("dev.py packs base, " + first, base, top, order, made[start:])
            top, start = os.path.join(d, "shared-" + tag), len(made)
            with mock.patch.object(db, "base_dir", lambda c: os.path.join(top, c[:8])):
                for value in order:
                    with env(value):
                        db.cmd_base(argparse.Namespace(rev="x", romfs_in_place=False))
            runtimes("dev.py base, " + first, os.path.join(top, commit[:8]), top, order, made[start:])
    check(packs.pack_route(None, {}) is None and packs.pack_route(None, {SWITCH: "1"}) == "game",
          "an unchanged tree's pack: the base's game unset, its own game with %s=1" % SWITCH)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--cc", help="Clang (default: $CC, clang on PATH, or LONGSHOT_MINGW's)")
    p.add_argument("--cflags", default="", help="more flags for the compiler (a --target: IR and assembly only)")
    a = p.parse_args()
    d = tempfile.mkdtemp(prefix="mark-direct-")
    try:
        rts = flag_checks(d)
        order_self_check()
        base_checks(d)
        cc = find_cc(a.cc)
        check(cc is not None, "a Clang compiler (--cc, $CC, clang on PATH or LONGSHOT_MINGW)")
        if cc:
            cflags = shlex.split(a.cflags)
            code_checks(cc, cflags, rts, d)
            if any(f.startswith("--target") or f == "-target" for f in cflags):
                print("the programs are not run: --cflags names a --target, which may not run here")
            else:
                program_checks(cc, cflags, rts, d)
    finally:
        shutil.rmtree(d, ignore_errors=True)
    print("%d failed" % len(FAILS) if FAILS else "all passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
