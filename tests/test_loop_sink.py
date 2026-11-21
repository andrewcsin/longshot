"""RX_LOOP_SINK (nx2/build.py loop_sink_flags, native_flags): the interrupt poll's call is willreturn, so a polled loop
keeps its guest registers out of memory until it exits, its page marks still release stores. Game-free
(docs/dev/reference/loop-stores.md).

nx2/build.py is imported as a build of fixed settings: the build's own variables (RX_*, LONGSHOT_*, OOT_*) cleared,
RX_MARCH=x86-64 (a level every x86-64 CPU runs, so the programs below run here, and nothing asks clang what -march=native
is) and no process started while it loads (Linux's pkg-config). The compiler is --cc, else $CC, clang on PATH or
LONGSHOT_MINGW's clang, with its own target (build.target() is left out: the programs run on this PC); the GPU pages'
bitmap (RX_MARK_BITMAP) is set by each check, both ways.

Flag checks: the switch unset, empty, 0, off, false and no leaves the lifted code's flags as main has them; 1, on, yes
and true add the attribute; the switch read again at each build (flipped in one process); the emulator-hosted DLL (its
poll takes the context) never gets it; the generated a64.h is the same either way; it is compile-only (make_game and
dev.py keep the lift); and a development pack with it on builds the game even when nothing changed.

Compiled checks (Clang: -force-attribute is an LLVM option), -O1 and -O2. IR: a lifted-shaped copy loop (guest load,
guest store with its marks, three guest registers stepped, the back-edge poll) and a loop that only loads guest memory
store their registers every iteration with the switch off and keep no context store with it on; the copy loop's marks
are release stores either way, each guest store followed by its two marks before the next. Program: both loops run from the same random
states, with the switch off and on and the bitmap off and on. The copy loop's destinations are unaligned (stores cross
pages) and the loop raises the poll request itself, through its context, every eighth iteration; the poll stand-in takes
every mark as the renderer's collector does (an acquire exchange) and touches no context. Each run checks the marks left
are exactly the pages stored to after the last poll (where the bitmap says so) and the polls taken; the registers,
memory, marks and polls are the same with the switch off and on.

    python -I -B tests/test_loop_sink.py [--cc CLANG] [--cflags FLAGS]   (a --target in FLAGS: IR checks only)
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
SWITCH = "RX_LOOP_SINK"
WILLRETURN = ["-mllvm", "-force-attribute=a64_poll_cur:willreturn"]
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


def env(value):
    """the test's fixed settings, RX_LOOP_SINK as given (None: unset)"""
    return mock.patch.dict(os.environ, dict(FIXED, **({} if value is None else {"RX_LOOP_SINK": value})), clear=True)


def lifted(d, rt, opt, value, bitmap, dll=False):
    """build.native_flags in the fixed settings, with the compiler's own target and the bitmap as asked"""
    with env(value):
        fl = build.native_flags(d, rt, dll, opt)
    fl = [f for f in fl if not f.startswith(("--target=", "--sysroot=")) and f != "-DA64_MARK_BITMAP"]
    return fl + (["-DA64_MARK_BITMAP"] if bitmap else [])


def flag_checks(d):
    with env(None):
        rt = rtgen.write(os.path.join(d, "rt64"))
        base = build.native_flags(d, rt, False)
    header = open(os.path.join(rt, "a64.h"), "rb").read()
    check(not any(f in base for f in WILLRETURN[1:]), "unset: no attribute")
    for value in OFF:
        with env(value):
            check(build.native_flags(d, rt, False) == base and build.loop_sink_flags() == [],
                  "RX_LOOP_SINK=%r: the lifted code's flags as main has them" % value)
    for value in ON:
        with env(value):
            fl = build.native_flags(d, rt, False)
            check(fl == base + WILLRETURN, "RX_LOOP_SINK=%r: the poll is willreturn: %s" % (value, fl[len(base):]))
            dll = build.native_flags(d, rt, True)
            check(dll[-1] == "-DA64_POLL_CTX" and not any(f in dll for f in WILLRETURN[1:]),
                  "RX_LOOP_SINK=%r: the emulator-hosted DLL's flags as before" % value)
            other = os.path.join(d, "rt64-on")
            check(open(os.path.join(rtgen.write(other), "a64.h"), "rb").read() == header,
                  "RX_LOOP_SINK=%r: the generated a64.h is the same (no lifted object's key changes)" % value)
    with env("1"):   # (read at each build: flipped in one process)
        first = build.native_flags(d, rt, False)
        os.environ["RX_LOOP_SINK"] = "0"
        second = build.native_flags(d, rt, False)
        os.environ["RX_LOOP_SINK"] = "1"
        third = build.native_flags(d, rt, False)
    check(first == third == base + WILLRETURN and second == base, "the switch is read at each build, not kept")
    src = open(os.path.join(ROOT, "nx2", "build.py"), encoding="utf-8").read()
    check("    fl = native_flags(gen, rt64, a.dll)\n" in src, "build.py main: the lifted chunks take native_flags")
    for path in (("nx2", "make_game.py"), ("scripts", "devtools", "build.py")):
        text = open(os.path.join(ROOT, *path), encoding="utf-8").read()
        only = re.search(r"COMPILE_ONLY_ENV = \(([^)]*)\)", text)
        check(only is not None and '"RX_LOOP_SINK"' in only.group(1), "RX_LOOP_SINK is compile-only in %s" % "/".join(path))
    for how, environ, want in ((None, {}, None), (None, {"RX_LOOP_SINK": "1"}, "game"),
                               ("renderer", {"RX_LOOP_SINK": "on"}, "game"), (None, {"RX_LOOP_SINK": "0"}, None),
                               ("renderer", {"RX_LOOP_SINK": "off"}, "renderer"), ("game", {"RX_LOOP_SINK": ""}, "game")):
        got = packs.pack_route(how, environ)
        check(got == want, "dev.py pack, changed %r, %r: builds %r (got %r)" % (how, environ, want, got))
    return rt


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


def ir_checks(cc, cflags, rt, d):
    src = os.path.join(d, "loops.c")
    open(src, "w", newline="\n").write(LOOPS)
    for h in ("a64_suyu.h", "a64_fpx.h"):   # (the lift's generated headers: nothing the loops need)
        open(os.path.join(d, h), "w").write("")
    for opt in ("O1", "O2"):
        for bitmap in (False, True):
            for value in ("", "1"):
                what = "%s, bitmap %s, RX_LOOP_SINK=%r" % (opt, "on" if bitmap else "off", value)
                ll = os.path.join(d, "loops_%s_%d_%s.ll" % (opt, bitmap, value or "off"))
                r = subprocess.run([cc] + lifted(d, rt, opt, value, bitmap) + cflags +
                                   ["-DA64_HOST_BASE=0x100000000000ULL", "-S", "-emit-llvm", src, "-o", ll],
                                   capture_output=True, text=True)
                check(r.returncode == 0, "the loops compile (%s): %s" % (what, r.stderr[-1500:]))
                if r.returncode == 0:
                    ir_loops(open(ll, encoding="utf-8").read(), what, value == "1", bitmap)


def ir_loops(ir, what, on, bitmap):
    decl = re.search(r"declare [^\n]*@a64_poll_cur\(\)[^\n]*#(\d+)", ir)
    attrs = re.search(r"^attributes #%s = \{([^}]*)\}" % decl.group(1), ir, re.M) if decl else None
    attrs = attrs.group(1) if attrs else ""
    check(decl is not None and ("willreturn" in attrs) == on, "%s: a64_poll_cur's attributes: %s" % (what, attrs.strip()))
    copy_loop = loop_blocks(ir, "f_80000000", what)
    copy, scan = stores(copy_loop), stores(loop_blocks(ir, "f_80000100", what))
    check(marks_follow_store(copy_loop), "%s: the copy loop's marks run after its guest store (in its block, or in a block the "
          "store's block dominates)" % what)
    print("%s: the loops' stores in order: copy %s, load-only %s (G guest, M release mark, C context)" % (what, copy, scan))
    if bitmap:   # (a mark only where the bitmap says: in a block of its own, which the guest store's block dominates)
        check(re.fullmatch(r"(?:GMM)+", copy.replace("C", "")) is not None,
              "%s: the copy loop's guest store, then its two release marks, in block order (%s)" % (what, copy))
    else:
        check(re.fullmatch(r"(?:GMM)+", copy.replace("C", "")) is not None,
              "%s: the copy loop: each guest store, then its two release marks, before the next (%s)" % (what, copy))
    if on:
        check(scan.count("C") == 0, "%s: the load-only loop keeps no context store (%s)" % (what, scan))
        check(copy.count("C") == 0, "%s: the copy loop keeps no context store, its release marks notwithstanding (%s)"
              % (what, copy))
    else:
        check(scan.count("C") >= 1 and copy.count("C") >= 2, "%s: the loops store their registers (%s, %s)" % (what, copy, scan))


# (the loops run: guest memory of its own, the marks' table and the GPU pages' bitmap defined here; the poll stand-in counts
# and takes the marks as the collector does, and touches no context. Each round: a random source, unaligned destination and
# count, a random bitmap; after the copy loop, the marks left must be exactly the pages stored to after the last poll)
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
    srand(%d);
    for (int i = 0; i < (int)sizeof guest_mem; i++) guest_mem[i] = (uint8_t)rand();
    for (int round = 0; round < 400; round++) {
        const uint64_t n = 1 + rand() %% 300, src = rand() %% 20000, dst = 24000 + rand() %% 20000;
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
            printf("round %%d (n %%llu, dst %%llu): marks or polls wrong (%%llu polls)\n", round, (unsigned long long)n,
                   (unsigned long long)dst, (unsigned long long)(polls_ - before));
            return 2;
        }
        for (int i = 0; i < 31; i++) digest = mix(digest, c.x[i]);
        c.x[11] = rand() %% 40000, c.x[13] = n, c.poll = 1;
        f_80000100(&c);
        if (polls_ - before != (n - 1) / 8 + (n > 1)) {
            printf("round %%d: the load-only loop's poll was not taken once\n", round);
            return 2;
        }
        for (int i = 0; i < 31; i++) digest = mix(digest, c.x[i]);
        for (int i = 0; i < 16; i++) digest = mix(digest, a64_dirty[i]);
    }
    for (int i = 0; i < (int)sizeof guest_mem; i += 8) { uint64_t v; memcpy(&v, guest_mem + i, 8); digest = mix(digest, v); }
    printf("%%016llx %%llu %%llu\n", (unsigned long long)digest, (unsigned long long)polls_, (unsigned long long)taken_);
    return 0;
}
"""


def program_checks(cc, cflags, rt, d):
    open(os.path.join(d, "pre.h"), "w").write("#include <stdint.h>\nextern uint8_t guest_mem[];\n")
    for seed in (1, 2, 3):
        open(os.path.join(d, "driver.c"), "w", newline="\n").write(DRIVER % seed)
        for opt in ("O1", "O2"):
            for bitmap in (False, True):
                got = {}
                for value in ("", "1"):
                    what = "seed %d %s bitmap %s RX_LOOP_SINK=%r" % (seed, opt, "on" if bitmap else "off", value)
                    exe = os.path.join(d, "p_%d_%s_%d_%s.exe" % (seed, opt, bitmap, value or "off"))
                    fl = lifted(d, rt, opt, value, bitmap) + ["-DA64_HOST_BASE=((uintptr_t)guest_mem)", "-include",
                                                              os.path.join(d, "pre.h")]
                    r = subprocess.run([cc] + fl + cflags + [os.path.join(d, "loops.c"), os.path.join(d, "driver.c"),
                                                             "-o", exe], capture_output=True, text=True)
                    check(r.returncode == 0, "%s compiles: %s" % (what, r.stderr[-1500:]))
                    if r.returncode:
                        continue
                    r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
                    check(r.returncode == 0, "%s runs: exit %d %s" % (what, r.returncode, r.stdout.strip()))
                    got[value] = r.stdout.strip() if r.returncode == 0 else None
                print("seed %d, %s, bitmap %s: off %s, on %s (digest, polls taken, marks taken)"
                      % (seed, opt, "on" if bitmap else "off", got.get(""), got.get("1")))
                check(got.get("") is not None and got.get("1") == got.get(""),
                      "seed %d, %s, bitmap %s: the same run either way" % (seed, opt, bitmap))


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
    p.add_argument("--cflags", default="", help="more flags for the compiler (a --target: the IR checks only)")
    a = p.parse_args()
    d = tempfile.mkdtemp(prefix="loop-sink-")
    try:
        rt = flag_checks(d)
        order_self_check()
        base_checks(d)
        cc = find_cc(a.cc)
        check(cc is not None, "a Clang compiler (--cc, $CC, clang on PATH or LONGSHOT_MINGW)")
        if cc:
            cflags = shlex.split(a.cflags)
            ir_checks(cc, cflags, rt, d)
            if any(f.startswith("--target") or f == "-target" for f in cflags):
                print("the programs are not run: --cflags names a --target, which may not run here")
            else:
                program_checks(cc, cflags, rt, d)
    finally:
        shutil.rmtree(d, ignore_errors=True)
    print("%d failed" % len(FAILS) if FAILS else "all passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
