"""A64_LOCAL_FUNCS=hot (nx2/guest_locals.py keep_not_hot), this branch's default: main's choice of the functions whose
guest registers become C locals, with the lift's hot list (A64_HOT_FUNCS) in place of nx2/ran_funcs.txt.

Hand-made lifter bodies, no game input. The choice, made as nx2/lift.py makes it (keep_spliced, keep_entered_below, then
keep_not_hot), and written through guest_locals', lift_fixes' and entry_hooks' emit as the lift installs them: a listed
function has its locals whatever it calls or jumps to (an indirect call, a jump table, a function with an entry hook, a
hooked function, a setjmp owner, a function with a second entry inside it), an unlisted one has none, and main's own
rules still keep spliced C (but a vector-only splice), a body below its entry and a function a (made-up) patch would
change in the context. The C written for those shapes is compiled and run, checking the context at every place code
outside the function can read it (main's context marks): a call, an SVC, a tail call, a loop's joins, an indirect call,
a jump table and its default, an entry hook reading x0-x2, a host longjmp into a setjmp continuation, a patch's edit.
An empty hot list gives no function locals, and the lift's line says why. The switch: unset (or empty), hot and HOT
with spaces choose the hot list, registers only unless A64_LOCAL_FLAGS=1 (then the flags too, written back at the same
marks); ran, all and 0 are main's choice and main's flags; and in a new process, nx2/lift.py imported with each value,
the environment given explicitly, and four made-up functions chosen and written through every emit wrapper nx2/lift.py
installs (the serial emit).

python -I -B tests/test_hot_local_regs.py [--cc <C compiler>] [--regs 4|6]
(the compiler: --cc, else CC, else the configured llvm-mingw's clang, else clang, gcc or cc on PATH; one asked for that is
not there stops the check, and none found fails the C fixtures instead of skipping them; --regs: guest_locals.REGS, 6)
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
import entry_hooks  # noqa: E402
import guest_locals  # noqa: E402
import lift_fixes  # noqa: E402
import oot_wide  # noqa: E402
import toolchain  # noqa: E402

ANCHOR = "/* patch anchor */"   # (a made-up patch: it changes a function whose context-kept text holds this)
guest_locals.install(lambda text: ANCHOR in text)
guest_locals.install_plain()
lift_fixes.install()
entry_hooks.install()


def compiler(given):
    """--cc, CC, the configured llvm-mingw's clang, then clang, gcc or cc on PATH (as tests/test_fastfp_regions.py).
    A compiler asked for (--cc, CC) that is not there stops the check, naming it"""
    for how, c in (("--cc", given), ("CC", os.environ.get("CC"))):
        if c:
            found = shutil.which(c) or (c if os.path.isfile(c) else None)
            if not found:
                raise SystemExit("tests/test_hot_local_regs.py: the C compiler %s %s is not there" % (how, c))
            return found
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
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#define A64_NOESC
#define TAILCALL(f) do { f(c); return; } while (0)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct { uint64_t x[32]; uint8_t n, z, c, v; } Ctx;
'''
UNSET = ("A64_LOCAL_FUNCS", "A64_LOCAL_FLAGS", "A64_PACKED_FLAGS", "A64_PIN_REGS")


def local(text):
    """the function's C declares register locals (guest_locals' LOCAL_DECL)"""
    return guest_locals.LOCAL_DECL.search(text) is not None


class HotLocalRegs(unittest.TestCase):
    cc = None
    regs = guest_locals.REGS   # (the lift's default; --regs 4 too)

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="hot-local-regs-")
        self.addCleanup(self.tmp.cleanup)
        self.folder = Path(self.tmp.name)
        self.hot = self.folder / "hot.txt"
        self.hot.write_text("", encoding="utf-8")
        env = mock.patch.dict(os.environ, {"A64_LOCAL_REGS": str(self.regs), "A64_DEVIRT": "",
                                          "A64_HOT_FUNCS": str(self.hot), "A64_KEEP_FLAGS": "", "A64_MARK_FRAME": ""})
        env.start()
        self.addCleanup(env.stop)
        for name in UNSET:   # (A64_LOCAL_FUNCS unset: the branch's default, hot)
            os.environ.pop(name, None)
        self.texts = {}

    def function(self, *instructions, labels=()):
        body = {}
        labels = set(labels)
        for pc, kind, text in instructions:
            word = len(self.texts) + 1 if kind[0] == "op" else 0
            body[pc] = kind, word
            if kind[0] == "op":
                self.texts[word] = text, 0
            if kind[0] in ("b", "bcond", "cbz", "tbz"):
                labels.add(kind[1])
        return body, labels

    def lifter(self, funcs, *, names=None):
        image = SimpleNamespace(entries=set(funcs), hooks={}, names=names or {})
        lifter = a64_lift.Lifter(image)
        lifter.funcs = funcs
        lifter.setjmp_owner = {}
        return lifter

    def choose(self, lifter, *hot):
        """the hot list written, the functions with locals chosen as nx2/lift.py chooses them; the line it prints"""
        self.hot.write_text("".join("f_%08x\n" % e for e in hot), encoding="utf-8")
        guest_locals.keep_spliced(lifter)
        guest_locals.keep_entered_below(lifter)
        guest_locals.keep_mentioned(lifter, ())
        return guest_locals.keep_not_hot(lifter)

    def emit(self, lifter, *hot):
        self.choose(lifter, *hot)
        return {e: lifter.emit_function(e, self.texts)[0] for e in hot}

    def run_c(self, emitted, helpers, main):
        if not self.cc:   # (no C compiler: a failure, not a skip, so a run that compiled none of the fixtures does not pass)
            self.fail("no C compiler: --cc, CC, the configured llvm-mingw, or clang, gcc or cc on PATH")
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

    def test_switch_and_flags(self):
        """unset, empty, hot and HOT with spaces choose the hot list, the flags in the context unless A64_LOCAL_FLAGS=1;
        ran, all and 0 are main's choice with main's flags (on unless A64_LOCAL_FLAGS=0); A64_PACKED_FLAGS still wins"""
        for value, hot in ((None, True), ("", True), ("hot", True), (" HOT ", True), ("ran", False), ("all", False),
                           ("0", False), (None, True)):
            for flags, on in ((None, not hot), ("0", False), ("1", True)):
                with self.subTest(value=value, flags=flags):
                    for name, v in (("A64_LOCAL_FUNCS", value), ("A64_LOCAL_FLAGS", flags)):
                        os.environ.pop(name, None)
                        if v is not None:
                            os.environ[name] = v
                    self.assertEqual(guest_locals.hot_only(), hot)
                    self.assertEqual(guest_locals.local_flags(), on)
                    with mock.patch.dict(os.environ, {"A64_PACKED_FLAGS": "1"}):
                        self.assertFalse(guest_locals.local_flags())

    def test_choice_is_mains_with_the_hot_list(self):
        """every listed function has its locals but those main's own rules keep in the context (spliced C that is not
        vector-only, a body below its entry, a function a patch would change, an entry-hooked function); an unlisted one
        has none. The shapes main gives locals to stay as main writes them: an indirect call, a jump table, a call of a
        function with an entry hook, of a hooked one or of a setjmp owner, and a second entry inside a body"""
        plain, blr, table, calls_hooked_entry, calls_hook, calls_owner, owner = (
            0x1000, 0x2000, 0x3000, 0x4000, 0x5000, 0x6000, 0x6800)
        two_entries, second, below, spliced, vector, patched, unlisted, hooked_entry, hook = (
            0x7000, 0x7004, 0x8010, 0x9000, 0x9800, 0xa000, 0xb000, 0xc000, 0xd000)

        def ops(e, *more, labels=()):
            return self.function((e, ("op",), "    c->x[19] = 1; c->x[0] += c->x[19];"), *more, labels=labels)
        funcs = {
            plain: ops(plain, (plain + 4, ("ret",), "")),
            blr: ops(blr, (blr + 4, ("blr", 0), ""), (blr + 8, ("ret",), "")),
            table: ops(table, (table + 4, ("br", 1), ""), (table + 8, ("ret",), ""), labels=(table + 8,)),
            calls_hooked_entry: ops(calls_hooked_entry, (calls_hooked_entry + 4, ("bl", hooked_entry), ""),
                                    (calls_hooked_entry + 8, ("ret",), "")),
            calls_hook: ops(calls_hook, (calls_hook + 4, ("bl", hook), ""), (calls_hook + 8, ("ret",), "")),
            calls_owner: ops(calls_owner, (calls_owner + 4, ("bl", owner), ""), (calls_owner + 8, ("ret",), "")),
            owner: ops(owner, (owner + 4, ("ret",), "")),
            two_entries: ops(two_entries, (second, ("op",), "    c->x[0] += 2;"), (second + 4, ("ret",), "")),
            second: self.function((second, ("op",), "    c->x[0] += 2;"), (second + 4, ("ret",), "")),
            below: self.function((below - 0x10, ("op",), "    c->x[19] += 1;"), (below - 0xc, ("ret",), ""),
                                 (below, ("op",), "    c->x[19] = 2;"), (below + 4, ("b", below - 0x10), "")),
            spliced: ops(spliced, (spliced + 4, ("ret",), "")),
            vector: ops(vector, (vector + 4, ("ret",), "")),
            patched: ops(patched, (patched + 4, ("op",), "    c->x[0] += 1; " + ANCHOR), (patched + 8, ("ret",), "")),
            unlisted: ops(unlisted, (unlisted + 4, ("ret",), "")),
            hooked_entry: ops(hooked_entry, (hooked_entry + 4, ("ret",), "")),
        }
        lifter = self.lifter(funcs)
        lifter.jt[table + 4] = [table + 8]
        lifter.hooks[hook] = "host_hook"
        lifter.entries.add(hook)
        lifter.setjmp_owner = {owner: [owner + 4]}
        lifter.after[spliced] = "    host_reads(c);"
        lifter.after[vector] = oot_wide.VectorOnly("    host_vectors(c);")
        lifter.entry_hooks = {hooked_entry: entry_hooks.line("memcpy")}   # (as entry_hooks.add records it)
        lifter.no_local.add(hooked_entry)
        listed = sorted(set(funcs) - {unlisted})
        line = self.choose(lifter, *listed)
        written = {e: lifter.emit_function(e, self.texts)[0] for e in funcs}
        self.assertEqual({e for e, text in written.items() if local(text)},
                         {plain, blr, table, calls_hooked_entry, calls_hook, calls_owner, owner, two_entries, second,
                          vector})
        self.assertEqual(lifter.no_local, {below, spliced, unlisted, hooked_entry})
        self.assertIn("entry_sym_memcpy(c)", written[hooked_entry])
        self.assertIn(ANCHOR, written[patched])
        self.assertIn("1 functions off the hot list kept in the context", line)
        self.assertIn("%d of the hot list's %d functions may have them" % (len(listed) - 3, len(listed)), line)

    def test_empty_hot_list(self):
        """no hot list (A64_HOT_FUNCS unset or empty, LONGSHOT_HOT_LIST=0): no function has locals; the line says why"""
        for setting in ("empty", "unset"):
            with self.subTest(setting=setting):
                if setting == "unset":
                    os.environ.pop("A64_HOT_FUNCS")
                funcs = {e: self.function((e, ("op",), "    c->x[19] = 1;"), (e + 4, ("ret",), ""))
                         for e in (0x1000, 0x2000)}
                lifter = self.lifter(funcs)
                line = self.choose(lifter)
                self.assertEqual(lifter.no_local, set(funcs))
                self.assertFalse(any(local(lifter.emit_function(e, self.texts)[0]) for e in funcs))
                self.assertIn("the hot list is empty", line)

    def test_unlisted_and_registers(self):
        funcs = {e: self.function((e, ("op",), "    c->x[0] += 1;"), (e + 4, ("ret",), "")) for e in (0x1000, 0x2000)}
        for regs, hot in (("", (0x1000,)), (str(self.regs), (0x1000,)), (str(self.regs), ()), ("0", (0x1000,))):
            with self.subTest(regs=regs, hot=hot), mock.patch.dict(os.environ, {"A64_LOCAL_REGS": regs}):
                lifter = self.lifter(funcs)
                self.choose(lifter, *hot)
                emitted = {e: lifter.emit_function(e, self.texts)[0] for e in funcs}
                self.assertEqual({e for e, text in emitted.items() if local(text)}, set(hot) if regs != "0" else set())
                self.run_c(emitted, "",
                           "int main(void) { Ctx c = {0}; f_00001000(&c); f_00002000(&c); CHECK(c.x[0] == 2); }")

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
        self.assertTrue(local(emitted[0x1000]), "the loop has its locals: the joins are theirs")
        self.assertIn("x19_", emitted[0x1000])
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
        self.assertTrue(all(local(text) for text in emitted.values()), "all three have locals")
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

    def test_indirect_call_jump_table_and_indirect_jump(self):
        """an indirect call, a jump table (a case, and its default) and a BR without a table, each in a listed function
        with its locals: the context is written back before them and read again after the call"""
        lifter = self.lifter({
            0x1000: self.function((0x1000, ("op",), "    c->x[0] = 0x4000; c->x[19] = 10; c->x[31] = 100;"),
                                  (0x1004, ("blr", 0), ""),
                                  (0x1008, ("op",), "    c->x[0] += c->x[19] + c->x[31];"),
                                  (0x100c, ("ret",), "")),
            0x2000: self.function((0x2000, ("op",), "    c->x[0] = 0x5000; c->x[9] = 15;"),
                                  (0x2004, ("br", 0), "")),
            0x3000: self.function((0x3000, ("op",), "    c->x[19] = 5; c->x[9] = 7; c->x[1] = c->x[1] + 0x3010;"),
                                  (0x3004, ("br", 1), ""),
                                  (0x3010, ("op",), "    c->x[0] = c->x[19] + c->x[9];"), (0x3014, ("ret",), ""),
                                  (0x3018, ("op",), "    c->x[0] = 0;"), (0x301c, ("ret",), ""),
                                  labels=(0x3010, 0x3018))})
        lifter.jt[0x3004] = [0x3010, 0x3018]
        emitted = self.emit(lifter, 0x1000, 0x2000, 0x3000)
        self.assertTrue(all(local(text) for text in emitted.values()), "all three have locals")
        self.assertIn("switch (", emitted[0x3000])
        self.run_c(emitted, r'''
#define A64_ICALL(c, target) a64_icall(c, target)
#define A64_IJUMP(c, target) a64_ijump(c, target)
void a64_icall(Ctx *c, uint64_t target) {
    CHECK(target == 0x4000 && c->x[19] == 10 && c->x[31] == 100 && c->x[30] == 0x1008);
    c->x[0] = 5;
}
void a64_ijump(Ctx *c, uint64_t target) {
    if (target == 0x5000) { CHECK(c->x[9] == 15); c->x[0] = 42; return; }
    CHECK(target == 0x3020 && c->x[19] == 5 && c->x[9] == 7); c->x[0] = 99;
}
''', r'''
int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 115 && c.x[19] == 10 && c.x[31] == 100);
    f_00002000(&c); CHECK(c.x[0] == 42);
    c.x[1] = 0; f_00003000(&c); CHECK(c.x[0] == 12);
    c.x[1] = 0x10; f_00003000(&c); CHECK(c.x[0] == 99); }
''')

    def test_call_of_entry_hooked_function(self):
        """a listed caller with its locals calls a function with an entry hook (the hook reads x0-x2 from the context
        and may return at once): the arguments are written back before the call, the result read again after it"""
        caller, copy = 0x1000, 0x2000
        lifter = self.lifter({
            caller: self.function(
                (caller, ("op",), "    c->x[0] = 0x100; c->x[1] = 0x200; c->x[2] = 24; c->x[19] = 3;"),
                (caller + 4, ("bl", copy), ""),
                (caller + 8, ("op",), "    c->x[0] += c->x[19];"), (caller + 12, ("ret",), "")),
            copy: self.function((copy, ("op",), "    c->x[0] = 1;"), (copy + 4, ("ret",), ""))})
        lifter.entry_hooks = {copy: entry_hooks.line("memcpy")}
        lifter.no_local.add(copy)
        emitted = self.emit(lifter, caller, copy)
        self.assertTrue(local(emitted[caller]))
        self.assertFalse(local(emitted[copy]))
        self.run_c(emitted, r'''
static int hooked;
int entry_sym_memcpy(Ctx *c) {
    CHECK(c->x[0] == 0x100 && c->x[1] == 0x200 && c->x[2] == 24 && c->x[30] == 0x1008);
    if (!hooked) return 0;
    c->x[0] = 0x777; return 1;
}
''', r'''
int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 4 && c.x[19] == 3);
    hooked = 1; f_00001000(&c); CHECK(c.x[0] == 0x77a); }
''')

    def test_flag_locals_asked(self):
        """A64_LOCAL_FLAGS=1 with the hot list: the flags are locals too, written back where control leaves (a tail
        call)"""
        os.environ.update(A64_LOCAL_FLAGS="1", A64_KEEP_FLAGS="1")   # (the flag store kept: the tail call reads it)
        lifter = self.lifter({0x1000: self.function((0x1000, ("op",), "    c->x[0] = 0; c->z = c->x[0] == 0;"),
                                                    (0x1004, ("b", 0x2000), "")),
                              0x2000: self.function((0x2000, ("ret",), ""))})
        emitted = self.emit(lifter, 0x1000)
        self.assertIn("fz_ = c->z", emitted[0x1000])
        self.run_c(emitted, "void f_00002000(Ctx *c) { CHECK(c->z == 1); c->x[0] = 7; }",
                   "int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 7); }")
        os.environ.pop("A64_LOCAL_FLAGS")
        lifter = self.lifter({0x1000: self.function((0x1000, ("op",), "    c->x[0] = 0; c->z = c->x[0] == 0;"),
                                                    (0x1004, ("b", 0x2000), "")),
                              0x2000: self.function((0x2000, ("ret",), ""))})
        self.assertNotIn("fz_", self.emit(lifter, 0x1000)[0x1000], "unset: the flags stay in the context")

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
        emitted = self.emit(lifter, patched, plain)
        self.assertFalse(local(emitted[patched]))
        self.assertTrue(local(emitted[plain]))
        self.assertEqual(emitted[patched].count(ANCHOR), 1)
        emitted[patched] = emitted[patched].replace(ANCHOR, "if (off()) c->x[25] = 1;")
        self.run_c(emitted, "static int skip; static int off(void) { return skip; }", r'''
int main(void) { Ctx c = {0}; f_00001000(&c); CHECK(c.x[0] == 12 && c.x[25] == 7);
    skip = 1; f_00001000(&c); CHECK(c.x[0] == 6 && c.x[25] == 1); f_00002000(&c); CHECK(c.x[0] == 3); }
''')

    def test_below_entry_and_alternate_entry(self):
        """a body below its entry keeps the context (main's keep_entered_below); a function with a second entry inside
        it and that entry's own function both have their locals"""
        low, entry, alternate = 0x1000, 0x2000, 0x3004
        lifter = self.lifter({entry: self.function(
            (low, ("op",), "    c->x[9] += 1;"), (low + 4, ("ret",), ""),
            (entry, ("op",), "    c->x[9] = 10;"), (entry + 4, ("b", low), "")),
            0x3000: self.function((0x3000, ("op",), "    c->x[0] = 9;"),
                                  (alternate, ("op",), "    c->x[0] += 2;"), (alternate + 4, ("ret",), "")),
            alternate: self.function((alternate, ("op",), "    c->x[0] += 2;"), (alternate + 4, ("ret",), ""))})
        emitted = self.emit(lifter, entry, 0x3000, alternate)
        self.assertEqual(lifter.no_local, {entry})
        self.assertTrue(local(emitted[0x3000]) and local(emitted[alternate]))
        self.run_c(emitted, "", r'''
int main(void) { Ctx c = {0}; f_00002000(&c); CHECK(c.x[9] == 11);
    f_00003000(&c); CHECK(c.x[0] == 11); f_00003004(&c); CHECK(c.x[0] == 13); }
''')

    def test_longjmp_into_setjmp_continuation(self):
        """a listed caller of a setjmp owner, the owner and its continuation, all with their locals: a host longjmp
        brings the restored registers through the context into the continuation, and the caller reads its result"""
        owner, resume, caller, setjmp_fn, longjmp_fn = 0x5000, 0x5008, 0x6000, 0x7000, 0x7100
        continuation = ((resume, ("cbz", 0x5020, 0, 1, False), ""),
                        # (the owner's epilogue gives the caller its x19 and SP back, as the ABI has it)
                        (resume + 4, ("op",), "    c->x[0] = c->x[19] + c->x[31]; c->x[19] = 11; c->x[31] = 22;"),
                        (resume + 8, ("ret",), ""), (0x5020, ("bl", longjmp_fn), ""), (0x5024, ("ret",), ""))
        lifter = self.lifter({
            owner: self.function((owner, ("op",), "    c->x[0] = 0;"), (owner + 4, ("bl", setjmp_fn), ""),
                                 *continuation),
            resume: self.function(*continuation),
            caller: self.function((caller, ("op",), "    c->x[19] = 11; c->x[31] = 22;"),
                                  (caller + 4, ("bl", owner), ""),
                                  (caller + 8, ("op",), "    c->x[0] += c->x[19] + c->x[31];"),
                                  (caller + 12, ("ret",), "")),
            setjmp_fn: self.function((setjmp_fn, ("ret",), "")),
            longjmp_fn: self.function((longjmp_fn, ("ret",), ""))}, names={setjmp_fn: "_setjmp", longjmp_fn: "longjmp"})
        lifter.setjmp_owner = {owner: [resume]}
        emitted = self.emit(lifter, owner, resume, caller)
        self.assertEqual(lifter.no_local, {setjmp_fn, longjmp_fn})
        self.assertTrue(all(local(text) for text in emitted.values()), "the owner, its continuation and the caller")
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
void f_00007100(Ctx *c) {
    CHECK(c->x[19] == 11 && c->x[31] == 22);
    c->x[0] = 1; c->x[19] = 77; c->x[31] = 888; longjmp(jump, 1);
}
'''
        self.run_c(emitted, helpers, "int main(void) { Ctx c = {0}; f_00006000(&c); "
                                     "CHECK(c.x[0] == 998 && c.x[19] == 11 && c.x[31] == 22); }")


# (a new process: the lift's modules as nx2/lift.py loads them, with capstone, lz4 and numpy stood in where they are not
# installed, as tests/test_lift_cache.py does; what the switch did, as JSON: hot_only, local_flags, and the four
# made-up functions chosen as nx2/lift.py chooses them (keep_not_hot with the switch, keep_not_ran without) and written
# through the emit_function every module nx2/lift.py installs wraps (one process: the serial emit), each answered with
# whether it declares register locals)
CHILD = r'''import importlib, json, sys, types
from types import SimpleNamespace
class Stub(types.ModuleType):
    def __getattr__(self, n):
        if n.startswith('__'):
            raise AttributeError(n)
        return 0
for name in ('capstone', 'lz4', 'lz4.block', 'numpy'):
    try:
        importlib.import_module(name)
    except ImportError:
        sys.modules[name] = Stub(name)
sys.path.insert(0, sys.argv[1])
sys.argv[1:] = []
import lift, a64_lift, guest_locals, oot_patches
texts = {1: ("    c->x[19] = 1; c->x[0] += c->x[19];", 0)}
plain = lambda e: ({e: (("op",), 1), e + 4: (("ret",), 0)}, set())
funcs = {0x1000: plain(0x1000), 0x2000: plain(0x2000),
         0x3000: ({0x3000: (("op",), 1), 0x3004: (("blr", 0), 0), 0x3008: (("ret",), 0)}, set()),
         0x5000: ({0x5000: (("op",), 1), 0x5004: (("b", 0x4000), 0)}, {0x4000})}
L = a64_lift.Lifter(SimpleNamespace(entries=set(funcs) | {0x4000}, hooks={0x4000: "host_hook"}, names={}))
L.funcs = funcs
L.setjmp_owner = {}
guest_locals.keep_spliced(L)
guest_locals.keep_entered_below(L)
guest_locals.keep_mentioned(L, oot_patches.mentioned_addresses())
if guest_locals.hot_only():   # (A64_HOT_FUNCS lists 0x1000, 0x3000 and 0x5000)
    guest_locals.keep_not_hot(L)
else:
    guest_locals.keep_not_ran(L)
local = sorted(e for e in funcs if guest_locals.LOCAL_DECL.search(L.emit_function(e, texts)[0]))
print(json.dumps([guest_locals.hot_only(), a64_lift.local_flags(), local]))
'''


class Switch(unittest.TestCase):
    """nx2/lift.py with A64_LOCAL_FUNCS unset, empty, hot, HOT with spaces, ran, all, 0 and unset again, and hot with
    A64_LOCAL_FLAGS=1: a new process each, the other A64_ variables removed from its environment but the hot list's"""

    def lift(self, value, **more):
        with tempfile.TemporaryDirectory(prefix="hot-local-regs-") as d:
            hot = Path(d, "hot.txt")
            hot.write_text("f_00001000\nf_00003000\nf_00005000\n", encoding="utf-8")
            env = {k: v for k, v in os.environ.items() if not k.startswith("A64_")}
            env.update(more, A64_HOT_FUNCS=str(hot))
            if value is not None:
                env["A64_LOCAL_FUNCS"] = value
            return subprocess.run([sys.executable, "-I", "-B", "-c", CHILD, str(ROOT / "nx2")], env=env,
                                  capture_output=True, text=True)

    def test_values(self):
        # (ran: nx2/ran_funcs.txt names none of the made-up functions; all: every one)
        for value, more, expected in ((None, {}, [True, False, [0x1000, 0x3000, 0x5000]]),
                                      ("", {}, [True, False, [0x1000, 0x3000, 0x5000]]),
                                      ("hot", {}, [True, False, [0x1000, 0x3000, 0x5000]]),
                                      (" HOT ", {}, [True, False, [0x1000, 0x3000, 0x5000]]),
                                      ("hot", {"A64_LOCAL_FLAGS": "1"}, [True, True, [0x1000, 0x3000, 0x5000]]),
                                      ("ran", {}, [False, True, []]),
                                      ("all", {}, [False, True, [0x1000, 0x2000, 0x3000, 0x5000]]),
                                      ("0", {}, [False, True, []]),
                                      (None, {}, [True, False, [0x1000, 0x3000, 0x5000]])):
            with self.subTest(value=value, **more):
                run = self.lift(value, **more)
                self.assertEqual(run.returncode, 0, run.stderr[-2000:])
                self.assertEqual(json.loads(run.stdout.strip().splitlines()[-1]), expected)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc")
    parser.add_argument("--regs", type=int, choices=(4, 6), default=guest_locals.REGS)
    args, rest = parser.parse_known_args()
    HotLocalRegs.cc = compiler(args.cc)
    HotLocalRegs.regs = args.regs
    unittest.main(argv=[sys.argv[0]] + rest)
