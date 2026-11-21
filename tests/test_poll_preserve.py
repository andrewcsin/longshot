"""RX_POLL_PRESERVE (nx2/build.py poll_preserve, rt_header; nx2/rtgen.py POLL_PRESERVE): the interrupt poll's call keeps
its caller's integer registers (clang's preserve_most), game-free (docs/dev/reference/poll-convention.md).

nx2/build.py is imported as a build of fixed settings: the build's own variables (RX_*, LONGSHOT_*, OOT_*) cleared,
RX_MARCH=x86-64 (a level every x86-64 CPU runs, so the programs below run here, and nothing asks clang what -march=native
is) and no process started while it loads (Linux's pkg-config). The compiler is --cc, else $CC, clang on PATH or
LONGSHOT_MINGW's clang, with its own target (build.target() is left out: the programs run on this PC); the GPU pages'
bitmap (RX_MARK_BITMAP) is set by each check, both ways.

Header checks: with the switch unset, empty, 0, off, false or no the generated a64.h is main's, byte for byte (the
lifted objects' keys do not change); with 1, on, yes or true it declares the poll preserve_most and differs from main's in
that declaration alone; the switch read again at each build (flipped in one process); the emulator-hosted DLL (its poll
takes the context) never gets it; it is compile-only (make_game and dev.py keep the lift); and a development pack with
it on builds the game even when nothing changed.

Compiled checks (Clang), -O1 and -O2. IR: the poll's declaration and its calls are preserve_mostcc with the switch on and
the C convention off. Program: a lifted-shaped copy loop (guest load, guest store with its marks, three guest registers
stepped, the back-edge poll) and a loop that only loads, built with the lifted code's flags, linked with the real
a64_poll_cur cut out of host/mkw_glue.c (tests/srccut.py) and compiled on its own with the host's files' flags
(build.host_flags) and the same generated header; the checkpoint it calls is a stand-in with the C convention that
overwrites every caller-saved integer register, takes every mark as the renderer's collector does (an acquire exchange)
and touches no context. The copy loop's destinations are unaligned (stores cross pages) and the loop raises the poll
request itself, through its context, every eighth iteration. Each run checks the marks left are exactly the pages stored
to after the last poll (where the bitmap says so) and the polls taken; the registers, memory, marks and polls are the
same with the switch off and on. Then the poll's definition is built with main's header while the loops are built with
the switch on: that program must go wrong (the check shows it catches a definition that does not keep the registers).

    python -I -B tests/test_poll_preserve.py [--cc CLANG] [--cflags FLAGS]   (a --target in FLAGS: IR checks only)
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
SWITCH = "RX_POLL_PRESERVE"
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


from srccut import block  # noqa: E402

PRESERVE = "__attribute__((preserve_most)) void a64_poll_cur(void);"


def env(value):
    """the test's fixed settings, RX_POLL_PRESERVE as given (None: unset)"""
    return mock.patch.dict(os.environ, dict(FIXED, **({} if value is None else {"RX_POLL_PRESERVE": value})), clear=True)


def native(fl, bitmap):
    """flags in the fixed settings, with the compiler's own target and the bitmap as asked"""
    fl = [f for f in fl if not f.startswith(("--target=", "--sysroot=")) and f != "-DA64_MARK_BITMAP"]
    return fl + (["-DA64_MARK_BITMAP"] if bitmap else [])


def header(d, name, value, dll=False):
    with env(value):
        rt = build.rt_header(os.path.join(d, name), dll)
    return rt, open(os.path.join(rt, "a64.h"), "rb").read()


def flag_checks(d):
    main_rt = rtgen.write(os.path.join(d, "main", "rt64"))
    main_h = open(os.path.join(main_rt, "a64.h"), "rb").read()
    check(b"preserve_most" not in main_h, "rtgen.write's default header: no preserve_most")
    with env(None):
        lifted, host = build.flags(d, main_rt, "O1", True), build.host_flags(d, main_rt)
    for i, value in enumerate(OFF):
        rt, h = header(d, "off%d" % i, value)
        check(h == main_h, "RX_POLL_PRESERVE=%r: a64.h is main's, byte for byte" % value)
        with env(value):
            check(build.flags(d, main_rt, "O1", True) == lifted and build.host_flags(d, main_rt) == host,
                  "RX_POLL_PRESERVE=%r: the lifted code's and the host's flags as main has them" % value)
    on_h = None
    for i, value in enumerate(ON):
        rt, h = header(d, "on%d" % i, value)
        check(PRESERVE.encode() in h, "RX_POLL_PRESERVE=%r: a64.h declares the poll preserve_most" % value)
        before, sep, after = h.partition(b"\n/* (nx2/rtgen.py, nx2/build.py RX_POLL_PRESERVE=1)")
        check(sep and before + b"\nvoid a64_poll_cur(void);\n" + after[after.index(b"#endif\n") + 7:] == main_h,
              "RX_POLL_PRESERVE=%r: a64.h differs from main's in the poll's declaration alone" % value)
        on_h = h
        rt, h = header(d, "dll%d" % i, value, dll=True)
        check(h == main_h, "RX_POLL_PRESERVE=%r: the emulator-hosted DLL's a64.h is main's" % value)
        with env(value):
            check(build.flags(d, main_rt, "O1", True) == lifted, "RX_POLL_PRESERVE=%r: no flag of its own" % value)
    with env("1"):   # (read at each build: flipped in one process)
        first = build.rt_header(os.path.join(d, "flip1"), False)
        os.environ["RX_POLL_PRESERVE"] = "0"
        second = build.rt_header(os.path.join(d, "flip2"), False)
        os.environ["RX_POLL_PRESERVE"] = "1"
        third = build.rt_header(os.path.join(d, "flip3"), False)
    got = [open(os.path.join(r, "a64.h"), "rb").read() for r in (first, second, third)]
    check(got[0] == got[2] == on_h and got[1] == main_h, "the switch is read at each build, not kept")
    src = open(os.path.join(ROOT, "nx2", "build.py"), encoding="utf-8").read()
    check("    rt64 = rt_header(out, a.dll)\n" in src and "    host_fl = host_flags(gen, rt64) + " in src,
          "build.py main: its header from rt_header, the host's files' flags from host_flags")
    for path in (("nx2", "make_game.py"), ("scripts", "devtools", "build.py")):
        text = open(os.path.join(ROOT, *path), encoding="utf-8").read()
        only = re.search(r"COMPILE_ONLY_ENV = \(([^)]*)\)", text)
        check(only is not None and '"RX_POLL_PRESERVE"' in only.group(1), "RX_POLL_PRESERVE is compile-only in %s" % "/".join(path))
    for how, environ, want in ((None, {}, None), (None, {"RX_POLL_PRESERVE": "1"}, "game"),
                               ("renderer", {"RX_POLL_PRESERVE": "on"}, "game"), (None, {"RX_POLL_PRESERVE": "0"}, None),
                               ("renderer", {"RX_POLL_PRESERVE": "off"}, "renderer"), ("game", {"RX_POLL_PRESERVE": ""}, "game")):
        got = packs.pack_route(how, environ)
        check(got == want, "dev.py pack, changed %r, %r: builds %r (got %r)" % (how, environ, want, got))
    with env(None):
        off_rt = build.rt_header(os.path.join(d, "off"), False)
    with env("1"):
        on_rt = build.rt_header(os.path.join(d, "on"), False)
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


def lift_headers(d):
    for h in ("a64_suyu.h", "a64_fpx.h"):   # (the lift's generated headers: nothing the loops need)
        open(os.path.join(d, h), "w").write("")


def ir_checks(cc, cflags, rts, d):
    src = os.path.join(d, "loops.c")
    open(src, "w", newline="\n").write(LOOPS)
    lift_headers(d)
    for opt in ("O1", "O2"):
        for value, rt in zip(("", "1"), rts):
            what = "%s, RX_POLL_PRESERVE=%r" % (opt, value)
            ll = os.path.join(d, "loops_%s_%s.ll" % (opt, value or "off"))
            with env(value):
                fl = native(build.flags(d, rt, opt, True), False)
            r = subprocess.run([cc] + fl + cflags + ["-DA64_HOST_BASE=0x100000000000ULL", "-S", "-emit-llvm", src, "-o", ll],
                               capture_output=True, text=True)
            check(r.returncode == 0, "the loops compile (%s): %s" % (what, r.stderr[-1500:]))
            if r.returncode:
                continue
            ir = open(ll, encoding="utf-8").read()
            decl = re.search(r"^declare [^\n]*@a64_poll_cur\(\)[^\n]*", ir, re.M)
            calls = re.findall(r"call [^\n]*@a64_poll_cur\(\)", ir)
            check(decl is not None and ("preserve_mostcc" in decl.group(0)) == (value == "1"),
                  "%s: the poll's declaration: %s" % (what, decl.group(0) if decl else None))
            check(len(calls) >= 2 and all(("preserve_mostcc" in c) == (value == "1") for c in calls),
                  "%s: the poll's calls in both loops: %s" % (what, calls))


# (the checkpoint stand-in: the C convention, every caller-saved integer register overwritten, the marks taken as the
# collector takes them, no context touched. Each round: a random source, unaligned destination and count, a random bitmap;
# after the copy loop, the marks left must be exactly the pages stored to after the last poll)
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
void hos_vcore_checkpoint(void) {
    polls_++;
    for (int i = 0; i < 16; i++) taken_ += __atomic_exchange_n(&a64_dirty[i], 0, __ATOMIC_ACQUIRE);
    (void)rand();   /* (a C library call) */
    __asm__ volatile("movabsq $0x5bd1e9955bd1e995, %%rax\n\tmovq %%rax, %%rcx\n\tmovq %%rax, %%rdx\n\t"
                     "movq %%rax, %%rsi\n\tmovq %%rax, %%rdi\n\tmovq %%rax, %%r8\n\tmovq %%rax, %%r9\n\t"
                     "movq %%rax, %%r10\n\tmovq %%rax, %%r11"
                     ::: "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory");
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
        if (c.x[13] != 0 || c.x[14] != dst + 8 * n || memcmp(want, a64_dirty, 16) || polls_ - before != (n - 1) / 8) {
            printf("round %d (n %llu, dst %llu): registers, marks or polls wrong (%llu polls)\n", round, (unsigned long long)n,
                   (unsigned long long)dst, (unsigned long long)(polls_ - before));
            return 2;
        }
        for (int i = 0; i < 31; i++) digest = mix(digest, c.x[i]);
        c.x[11] = rand() % 40000, c.x[13] = n, c.poll = 1;
        f_80000100(&c);
        if (c.x[13] != 0 || polls_ - before != (n - 1) / 8 + (n > 1)) {
            printf("round %d: the load-only loop's registers or poll wrong\n", round);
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


def poll_object(cc, cflags, rt, d, name):
    """the real a64_poll_cur (host/mkw_glue.c, cut out with srccut) compiled alone with the host's files' flags and rt's
    a64.h; the object's path, or None"""
    glue = open(os.path.join(ROOT, "host", "mkw_glue.c"), encoding="utf-8").read()
    src, obj = os.path.join(d, name + ".c"), os.path.join(d, name + ".o")
    open(src, "w", newline="\n").write('#include "a64.h"\n' + block(glue, "void a64_poll_cur(void) {") + "\n")
    with env(None):
        fl = native(build.host_flags(d, rt), False)
    r = subprocess.run([cc] + fl + cflags + ["-c", src, "-o", obj], capture_output=True, text=True)
    check(r.returncode == 0, "the poll (%s) compiles with the host's flags: %s" % (name, r.stderr[-1500:]))
    return obj if r.returncode == 0 else None


def run(cc, cflags, d, rt, poll, opt, bitmap, value, tag):
    """the loops built with the lifted code's flags and rt's header, linked with poll; (exit status, output) or None"""
    exe = os.path.join(d, "p_%s.exe" % tag)
    with env(value):
        fl = native(build.flags(d, rt, opt, True), bitmap)
    fl += ["-DA64_HOST_BASE=((uintptr_t)guest_mem)", "-include", os.path.join(d, "pre.h")]
    r = subprocess.run([cc] + fl + cflags + [os.path.join(d, "loops.c"), os.path.join(d, "driver.c"), poll, "-o", exe],
                       capture_output=True, text=True)
    check(r.returncode == 0, "%s compiles: %s" % (tag, r.stderr[-1500:]))
    if r.returncode:
        return None
    try:
        r = subprocess.run([exe], capture_output=True, text=True, timeout=300)
    except subprocess.TimeoutExpired:
        return (-1, "timed out")
    return (r.returncode, r.stdout.strip())


def program_checks(cc, cflags, rts, d):
    open(os.path.join(d, "pre.h"), "w").write("#include <stdint.h>\nextern uint8_t guest_mem[];\n")
    lift_headers(d)
    polls = [poll_object(cc, cflags, rt, d, "poll_" + n) for rt, n in zip(rts, ("off", "on"))]
    if None in polls:
        return
    caught = []
    for seed in (1, 2, 3):
        open(os.path.join(d, "driver.c"), "w", newline="\n").write(DRIVER.replace("SEED", str(seed)))
        for opt in ("O1", "O2"):
            for bitmap in (False, True):
                where = "seed %d, %s, bitmap %s" % (seed, opt, "on" if bitmap else "off")
                got = {}
                for value, rt, poll in zip(("", "1"), rts, polls):
                    tag = "%d_%s_%d_%s" % (seed, opt, bitmap, value or "off")
                    r = run(cc, cflags, d, rt, poll, opt, bitmap, value, tag)
                    check(r is not None and r[0] == 0, "%s, RX_POLL_PRESERVE=%r runs: %s" % (where, value, r))
                    got[value] = r[1] if r and r[0] == 0 else None
                print("%s: off %s, on %s (digest, polls taken, marks taken)" % (where, got.get(""), got.get("1")))
                check(got.get("") is not None and got.get("1") == got.get(""), "%s: the same run either way" % where)
                # (the poll's definition built with main's header, the loops with the switch on)
                r = run(cc, cflags, d, rts[1], polls[0], opt, bitmap, "1", "%d_%s_%d_mismatch" % (seed, opt, bitmap))
                caught.append(r is not None and (r[0] != 0 or r[1] != got.get("")))
    print("a definition without preserve_most under callers with it: caught in %d of %d programs" % (sum(caught), len(caught)))
    check(any(caught), "a poll defined without the switch, called by loops built with it, goes wrong (the check can see it)")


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
    d = tempfile.mkdtemp(prefix="poll-preserve-")
    try:
        rts = flag_checks(d)
        base_checks(d)
        cc = find_cc(a.cc)
        check(cc is not None, "a Clang compiler (--cc, $CC, clang on PATH or LONGSHOT_MINGW)")
        if cc:
            cflags = shlex.split(a.cflags)
            ir_checks(cc, cflags, rts, d)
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
