"""A64_LOCAL_FUNCS=hot (nx2/hot_local_regs.py): guest registers as C locals only in the hot list's plain functions.

Hand-made lifter bodies, no game input: the C the lifter writes for them is compiled and run, and each fixture checks the
context at every place code outside the function can read it: a call, an SVC, a tail call, an injected helper, a
function a (made-up) patch would change and its post-emission edit, a body below its entry, a second entry, an indirect
call and jump, a missing unwind table, and a host longjmp into a setjmp continuation. The lift's modules are installed
as nx2/lift.py installs them (guest_locals with a made-up patch's touches, lift_fixes, then this one).
The switch: nx2/lift.py imported in a new process for each value (unset, 0, hot, HOT with spaces, all, 1, hot again),
the environment given explicitly: only hot installs this module's emit and turns the flags' default off.

python -I -B tests/test_hot_local_regs.py [--cc <C compiler>] [--regs 4|6]
(the compiler: --cc, else CC, else the configured llvm-mingw's clang, else clang, gcc or cc on PATH)
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import kit  # noqa: E402,F401  (the kit's lift/ and tools/ on sys.path)
import a64_lift  # noqa: E402
import guest_locals  # noqa: E402
import lift_fixes  # noqa: E402
import hot_local_regs  # noqa: E402
import toolchain  # noqa: E402

ANCHOR = "/* patch anchor */"   # (a made-up patch: it changes a function whose context-kept text holds this)
guest_locals.install(lambda text: ANCHOR in text)
guest_locals.install_plain()
lift_fixes.install()
hot_local_regs.install()


def compiler(given):
    """--cc, CC, the configured llvm-mingw's clang, then clang, gcc or cc on PATH (as tests/test_fastfp_regions.py)"""
    for c in (given, os.environ.get("CC")):
        if c:
            return shutil.which(c) or (c if os.path.isfile(c) else None)
    if toolchain.mingw(host=True):
        c = toolchain.find("clang", host=True)
        if os.path.isfile(c):
            return c
    for n in ("clang", "gcc", "cc"):
        if shutil.which(n):
            return shutil.which(n)
    return None


HEADER = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#define A64_NOESC
#define TAILCALL(f) do { f(c); return; } while (0)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; } Ctx;
'''
UNSET = ("A64_LOCAL_FLAGS", "A64_PACKED_FLAGS", "A64_PIN_REGS")


class HotLocalRegs(unittest.TestCase):
    cc = None
    regs = 4

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="hot-local-regs-")
        self.addCleanup(self.tmp.cleanup)
        self.folder = Path(self.tmp.name)
        self.hot = self.folder / "hot.txt"
        self.hot.write_text("", encoding="utf-8")
        env = mock.patch.dict(os.environ, {"A64_LOCAL_FUNCS": "hot", "A64_LOCAL_REGS": str(self.regs), "A64_DEVIRT": "",
                                          "A64_HOT_FUNCS": str(self.hot), "A64_KEEP_FLAGS": "", "A64_MARK_FRAME": ""})
        env.start()
        self.addCleanup(env.stop)
        for name in UNSET:
            os.environ.pop(name, None)
        self.texts = {}

    def function(self, *instructions):
        body = {}
        labels = set()
        for pc, kind, text in instructions:
            word = len(self.texts) + 1 if kind[0] == "op" else 0
            body[pc] = kind, word
            if kind[0] == "op":
                self.texts[word] = text, 0
            if kind[0] in ("b", "bcond", "cbz", "tbz"):
                labels.add(kind[1])
        return body, labels

    def lifter(self, funcs, *, names=None):
        image = SimpleNamespace(entries=set(funcs), hooks={}, names=names or {}, eh_starts=set(funcs))
        lifter = a64_lift.Lifter(image)
        lifter.funcs = funcs
        lifter.setjmp_owner = {}
        return lifter

    def emit(self, lifter, *hot, native=True):
        self.hot.write_text("".join("f_%08x\n" % e for e in hot), encoding="utf-8")
        hot_local_regs.configure(lifter, native=native)
        return {e: lifter.emit_function(e, self.texts)[0] for e in hot}

    def run_c(self, emitted, helpers, main):
        if not self.cc:
            self.skipTest("no C compiler")
        prototypes = "\n".join("void f_%08x(Ctx *c);" % e for e in emitted)
        source = HEADER + prototypes + "\n" + helpers + "\n" + "\n".join(emitted.values()) + "\n" + main
        path = self.folder / "fixture.c"
        path.write_text(source, encoding="utf-8")
        exe = self.folder / ("fixture.exe" if os.name == "nt" else "fixture")
        flags = toolchain.native_target(host=True) + toolchain.native_link(host=True) if (
            os.name == "nt" and "clang" in os.path.basename(self.cc).lower() and toolchain.mingw(host=True)) else []
        subprocess.run([self.cc] + flags + ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", str(path), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)

    def test_flags_and_both_asked(self):
        """with the switch the flags' default is off; asking for flag locals too stops the lift"""
        self.assertFalse(guest_locals.local_flags())
        os.environ["A64_LOCAL_FLAGS"] = "0"
        self.assertFalse(guest_locals.local_flags())
        os.environ["A64_LOCAL_FLAGS"] = "1"
        with self.assertRaises(SystemExit):
            hot_local_regs.configure(self.lifter({0x1000: self.function((0x1000, ("ret",), ""))}), native=True)

    def test_default_hot_unlisted_and_nonnative_execution(self):
        funcs = {e: self.function((e, ("op",), "    c->x[0] += 1;"), (e + 4, ("ret",), ""))
                 for e in (0x1000, 0x2000)}
        cases = (("", True, (0x1000,)), (str(self.regs), True, (0x1000,)),
                 (str(self.regs), True, ()), (str(self.regs), False, (0x1000, 0x2000)), ("0", True, (0x1000,)))
        for regs, native, hot in cases:
            with self.subTest(regs=regs, native=native, hot=hot), mock.patch.dict(os.environ, {"A64_LOCAL_REGS": regs}):
                lifter = self.lifter(funcs)
                emitted = self.emit(lifter, *hot, native=native)
                for e in funcs:
                    if e not in emitted:
                        emitted[e] = lifter.emit_function(e, self.texts)[0]
                local = {e for e, text in emitted.items() if guest_locals.LOCAL_DECL.search(text)}
                self.assertEqual(local, set(hot) if native and regs != "0" else set())
                self.run_c(emitted, "", "int main(void) { Ctx c = {0}; f_00001000(&c); f_00002000(&c); CHECK(c.x[0] == 2); }")

    def test_loop_branch_joins_export_context(self):
        loop = self.function(
            (0x1000, ("op",), "    c->x[0] = 0; c->x[1] = 4; c->x[19] = 1; c->x[20] = 0; c->x[31] -= 32;"),
            (0x1004, ("op",), "    c->x[19] += 2; c->x[1]--; c->z = (c->x[1] & 1) == 0;"),
            (0x1008, ("bcond", 0x1014, 0), ""),
            (0x100c, ("op",), "    c->x[20] += c->x[19];"),
            (0x1010, ("b", 0x1018), ""),
            (0x1014, ("op",), "    c->x[0] += 3;"),
            (0x1018, ("bl", 0x2000), ""),
            (0x101c, ("op",), "    c->x[0] += c->x[2]; c->z = c->x[1] != 0;"),
            (0x1020, ("bcond", 0x1004, 0), ""),
            (0x1024, ("op",), "    c->x[31] += 32; c->x[0] += c->x[19] + c->x[20] + c->x[31];"),
            (0x1028, ("ret",), ""))
        lifter = self.lifter({0x1000: loop, 0x2000: self.function((0x2000, ("ret",), ""))})
        emitted = self.emit(lifter, 0x1000)
        self.run_c(emitted, r'''
static unsigned calls;
void f_00002000(Ctx *c) {
    const uint64_t before[] = {0, 18, 34, 54};
    CHECK(calls < 4);
    CHECK(c->x[0] == before[calls] && c->x[1] == 3 - calls);
    CHECK(c->x[19] == 3 + 2 * calls && c->x[20] == (calls < 2 ? 3 : 10));
    CHECK(c->x[31] == 992 && c->x[30] == 0x101c);
    c->x[0] += 5; c->x[2] = 10 + calls; calls++;
}
''', r'''
int main(void) {
    Ctx c = {0}; c.x[31] = 1024; f_00001000(&c);
    CHECK(calls == 4 && c.x[0] == 1115 && c.x[1] == 0 && c.x[31] == 1024);
}
''')

    def test_call_svc_and_tail_synchronization(self):
        caller = self.function(
            (0x1000, ("op",), "    c->x[0] = c->x[0] + 3; c->x[1] = 4; c->x[19] = 30; c->x[31] -= 16;"),
            (0x1004, ("bl", 0x2000), ""),
            (0x1008, ("op",), "    c->x[0] += c->x[1] + c->x[19] + c->x[31];"),
            (0x100c, ("ret",), ""))
        svc = self.function(
            (0x3000, ("op",), "    c->x[0] = 10; c->x[19] = 30; c->x[31] = 40;"),
            (0x3004, ("svc", 7), ""),
            (0x3008, ("op",), "    c->x[0] += c->x[19] + c->x[31];"),
            (0x300c, ("ret",), ""))
        tail = self.function(
            (0x4000, ("op",), "    c->x[9] = 123; c->x[9] += 1; c->x[31] = 900;"),
            (0x4004, ("b", 0x5000), ""))
        lifter = self.lifter({0x1000: caller, 0x2000: self.function((0x2000, ("ret",), "")), 0x3000: svc,
                              0x4000: tail, 0x5000: self.function((0x5000, ("ret",), ""))})
        emitted = self.emit(lifter, 0x1000, 0x3000, 0x4000)
        self.assertTrue(all(guest_locals.LOCAL_DECL.search(text) for text in emitted.values()), "all three have locals")
        helpers = r'''
void f_00002000(Ctx *c) {
    CHECK(c->x[0] == 5 && c->x[1] == 4 && c->x[19] == 30 && c->x[31] == 984 && c->x[30] == 0x1008);
    c->x[0] = 8; c->x[1] = 9;
}
void a64_svc(Ctx *c, unsigned id) {
    CHECK(id == 7 && c->x[0] == 10 && c->x[19] == 30 && c->x[31] == 40);
    c->x[0] = 1; c->x[19] = 2; c->x[31] = 3;
}
void f_00005000(Ctx *c) { CHECK(c->x[9] == 124 && c->x[31] == 900); c->x[0] = 42; }
'''
        self.run_c(emitted, helpers, r'''
int main(void) {
    Ctx c = {0}; c.x[0] = 2; c.x[31] = 1000; f_00001000(&c);
    CHECK(c.x[0] == 1031 && c.x[19] == 30 && c.x[31] == 984);
    f_00003000(&c); CHECK(c.x[0] == 6 && c.x[19] == 2 && c.x[31] == 3);
    f_00004000(&c); CHECK(c.x[0] == 42);
}
''')

    def test_injections_and_unknown_helpers_keep_context(self):
        funcs = {0x1000: self.function((0x1000, ("op",), "    c->x[0] = 10; c->x[19] = 20;"),
                                       (0x1004, ("op",), "    c->x[0] += c->x[19];"), (0x1008, ("ret",), "")),
                 0x2000: self.function((0x2000, ("op",), "    opaque(c); c->x[0] += c->x[19];"),
                                       (0x2004, ("ret",), ""))}
        lifter = self.lifter(funcs)
        lifter.after[0x1000] = "    opaque(c);"
        emitted = self.emit(lifter, *funcs)
        self.assertFalse(any(guest_locals.LOCAL_DECL.search(text) for text in emitted.values()))
        self.assertEqual(lifter.no_local, set(funcs))
        self.run_c(emitted, "void opaque(Ctx *c) { c->x[19] += c->x[0]; }", r'''
int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 40 && c.x[19] == 30);
    f_00002000(&c); CHECK(c.x[0] == 110 && c.x[19] == 70); }
''')

    def test_patched_function_keeps_context(self):
        """a function the patches would change keeps the context (guest_locals.install's touches), its neighbour does not;
        the edit made after the emit writes the context, and the function's code after it reads it"""
        patched, plain = 0x1000, 0x2000
        lifter = self.lifter({
            patched: self.function((patched, ("op",), "    c->x[25] = 3; c->x[26] = 5;"),
                                   (patched + 4, ("op",), "    c->x[25] += 4; " + ANCHOR),
                                   (patched + 8, ("op",), "    c->x[0] = c->x[25] + c->x[26];"), (patched + 12, ("ret",), "")),
            plain: self.function((plain, ("op",), "    c->x[25] = 3;"), (plain + 4, ("op",), "    c->x[0] = c->x[25];"),
                                 (plain + 8, ("ret",), ""))})
        before = lifter.stats["hot_local_functions"]
        emitted = self.emit(lifter, patched, plain)
        self.assertIsNone(guest_locals.LOCAL_DECL.search(emitted[patched]))
        self.assertIsNotNone(guest_locals.LOCAL_DECL.search(emitted[plain]))
        self.assertEqual(lifter.stats["hot_local_functions"] - before, 1, "only the function with locals is counted")
        self.assertEqual(emitted[patched].count(ANCHOR), 1)
        emitted[patched] = emitted[patched].replace(ANCHOR, "if (off()) c->x[25] = 1;")
        self.run_c(emitted, "static int skip; static int off(void) { return skip; }", r'''
int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 12 && c.x[25] == 7);
    skip = 1; f_00001000(&c); CHECK(c.x[0] == 6 && c.x[25] == 1); f_00002000(&c); CHECK(c.x[0] == 3); }
''')

    def test_below_entry_and_alternate_entry(self):
        low, entry, alternate = 0x1000, 0x2000, 0x3004
        lifter = self.lifter({entry: self.function(
            (low, ("op",), "    c->x[9] += 1;"), (low + 4, ("ret",), ""),
            (entry, ("op",), "    c->x[9] = 10;"), (entry + 4, ("b", low), "")),
            0x3000: self.function((0x3000, ("op",), "    c->x[0] = 9;"),
                                  (alternate, ("op",), "    c->x[0] += 2;"), (alternate + 4, ("ret",), "")),
            alternate: self.function((alternate, ("op",), "    c->x[0] += 2;"), (alternate + 4, ("ret",), ""))})
        emitted = self.emit(lifter, entry, 0x3000, alternate)
        self.assertEqual(lifter.no_local, {entry, 0x3000})
        self.run_c(emitted, "", r'''
int main(void) { Ctx c = {0}; f_00002000(&c); CHECK(c.x[9] == 11);
    f_00003000(&c); CHECK(c.x[0] == 11); f_00003004(&c); CHECK(c.x[0] == 13); }
''')

    def test_longjmp_restores_wrapper_and_continuation_context(self):
        owner, resume, caller, setjmp_fn, longjmp_fn = 0x5000, 0x5008, 0x6000, 0x7000, 0x7100
        continuation = ((resume, ("cbz", 0x5020, 0, 1, False), ""),
                        (resume + 4, ("op",), "    c->x[0] = c->x[19] + c->x[31];"),
                        (resume + 8, ("ret",), ""), (0x5020, ("bl", longjmp_fn), ""), (0x5024, ("ret",), ""))
        lifter = self.lifter({
            owner: self.function((owner, ("op",), "    c->x[0] = 0;"), (owner + 4, ("bl", setjmp_fn), ""), *continuation),
            resume: self.function(*continuation),
            caller: self.function((caller, ("op",), "    c->x[19] = 11; c->x[31] = 22;"),
                                  (caller + 4, ("bl", owner), ""),
                                  (caller + 8, ("op",), "    c->x[0] += c->x[19] + c->x[31];"),
                                  (caller + 12, ("ret",), "")),
            setjmp_fn: self.function((setjmp_fn, ("ret",), "")),
            longjmp_fn: self.function((longjmp_fn, ("ret",), ""))}, names={setjmp_fn: "_setjmp", longjmp_fn: "longjmp"})
        lifter.setjmp_owner = {owner: [resume]}
        emitted = self.emit(lifter, owner, resume, caller)
        self.assertEqual(lifter.no_local, {owner, resume, caller, setjmp_fn, longjmp_fn})
        helpers = r'''
static jmp_buf jump;
#define recomp_sj_setjmp(p) setjmp(jump)
void **recomp_sj_push(Ctx *c, uint64_t a, uint64_t b, uint64_t d, uint64_t e) {
    (void)c; CHECK(a == 0x5008 && !b && !d && !e); return NULL;
}
void recomp_sj_pop(void **p) { (void)p; }
uint64_t recomp_sj_target(void **p) { (void)p; return 0x5008; }
void a64_icall(Ctx *c, uint64_t target) { CHECK(target == 0x5008); f_00005008(c); }
void f_00007000(Ctx *c) { c->x[0] = 0; }
void f_00007100(Ctx *c) { c->x[0] = 1; c->x[19] = 77; c->x[31] = 888; longjmp(jump, 1); }
'''
        self.run_c(emitted, helpers, "int main(void) { Ctx c = {0}; f_00006000(&c); CHECK(c.x[0] == 1930); }")

    def test_indirect_context_and_missing_metadata(self):
        lifter = self.lifter({
            0x1000: self.function((0x1000, ("op",), "    c->x[0] = 0x4000; c->x[19] = 10; c->x[31] = 100;"),
                                  (0x1004, ("blr", 0), ""),
                                  (0x1008, ("op",), "    c->x[0] = c->x[19] + c->x[31];"),
                                  (0x100c, ("ret",), "")),
            0x2000: self.function((0x2000, ("op",), "    c->x[0] = 0x5000; c->x[9] = 15;"),
                                  (0x2004, ("br", 0), ""))})
        emitted = self.emit(lifter, 0x1000, 0x2000)
        self.assertEqual(lifter.no_local, {0x1000, 0x2000})
        self.run_c(emitted, r'''
#define A64_ICALL(c, target) a64_icall(c, target)
#define A64_IJUMP(c, target) a64_ijump(c, target)
void a64_icall(Ctx *c, uint64_t target) {
    CHECK(target == 0x4000 && c->x[19] == 10 && c->x[31] == 100);
    c->x[19] = 20; c->x[31] = 300;
}
void a64_ijump(Ctx *c, uint64_t target) { CHECK(target == 0x5000 && c->x[9] == 15); c->x[0] = 42; }
''', "int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 320); f_00002000(&c); CHECK(c.x[0] == 42); }")
        missing = self.lifter({0x3000: self.function((0x3000, ("op",), "    c->x[9] += 1;"),
                                                    (0x3004, ("ret",), ""))})
        missing.img.eh_starts = []
        emitted = self.emit(missing, 0x3000)
        self.assertEqual(missing.no_local, {0x3000})
        self.run_c(emitted, "", "int main(void) { Ctx c = {0}; f_00003000(&c); CHECK(c.x[9] == 1); }")


# (a new process: the lift's modules as nx2/lift.py loads them, with capstone, lz4 and numpy stood in where they are not
# installed, as tests/test_lift_cache.py does; what the switch did, as JSON)
CHILD = ("import importlib, json, sys, types\n"
         "class Stub(types.ModuleType):\n    def __getattr__(self, n):\n"
         "        if n.startswith('__'):\n            raise AttributeError(n)\n        return 0\n"
         "for name in ('capstone', 'lz4', 'lz4.block', 'numpy'):\n"
         "    try:\n        importlib.import_module(name)\n    except ImportError:\n"
         "        sys.modules[name] = Stub(name)\n"
         "sys.path.insert(0, sys.argv[1])\nsys.argv[1:] = []\n"
         "import lift, a64_lift, guest_locals\n"
         "print(json.dumps([a64_lift.Lifter.emit_function.__module__, guest_locals.hot_only(), a64_lift.local_flags()]))\n")


class Switch(unittest.TestCase):
    """nx2/lift.py with A64_LOCAL_FUNCS unset, 0, hot (twice, and as HOT with spaces), all and 1: a new process each, the
    other A64_ variables removed from its environment"""

    def lift(self, value):
        env = {k: v for k, v in os.environ.items() if not k.startswith("A64_")}
        if value is not None:
            env["A64_LOCAL_FUNCS"] = value
        run = subprocess.run([sys.executable, "-I", "-B", "-c", CHILD, str(ROOT / "nx2")], env=env,
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr[-2000:])
        return json.loads(run.stdout.strip().splitlines()[-1])

    def test_values(self):
        for value, on in ((None, False), ("0", False), ("hot", True), (" HOT ", True), ("all", False), ("1", False),
                          ("hot", True)):
            with self.subTest(value=value):
                module, hot, flags = self.lift(value)
                self.assertEqual(module == "hot_local_regs", on, "the lift's emit_function is %s's" % module)
                self.assertEqual(hot, on)
                self.assertEqual(flags, not on, "the flags as locals: main's default unless hot")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc")
    parser.add_argument("--regs", type=int, choices=(4, 6), default=4)
    args, rest = parser.parse_known_args()
    HotLocalRegs.cc = compiler(args.cc)
    HotLocalRegs.regs = args.regs
    unittest.main(argv=[sys.argv[0]] + rest)
