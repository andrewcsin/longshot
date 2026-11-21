"""A64_FPX_LEAF (nx2/fpx_helpers.py, lift time), RX_FPX_ASM (nx2/build.py fpx_asm_on) and the leaf header's place in the
lift's order (nx2/fpx_helpers.py after nx2/fpxkeep.py), game-free: no compiler, no game.

A64_FPX_LEAF, an experiment off by default, each case in a fresh process: unset, 0, empty, 2, off, no and false give
a64_fpx.h exactly as main's lift writes it (fpxkeep installed, fpx_helpers not), to the byte, with no leaf; 1, true,
ON and " yes " the leaves (a64_fpx_rest_<op>, fpx.S's six in the assembly form).

RX_FPX_ASM, each case in a fresh process whose environment the test sets explicitly (RX_*, A64_* of this shell
cleared): unset, 1, and any other value (2, yes, on) on; 0, false, OFF, " no " and empty off. Flipped within one
process between two builds' reads (unset, 0, 1, 0): read each time, no cache. Off in a build that is not standalone,
with no gen/a64_fpx.h, and with one in main's form (lifted without A64_FPX_LEAF), whatever the switch says. Each header
is the lifter's own: a64_lift.fpx_header for the ten FPX shapes (host/asm/fpx.S's six among them), with nx2/fpxkeep.py
and nx2/fpx_helpers.py installed as nx2/lift.py installs them (A64_FPX_LEAF=1), written to a
temporary gen folder.
nx2/build.py is imported as tests/test_asm_build.py imports it (its own variables cleared, RX_MARCH fixed, no process).

The order: fpx_helpers.install() before fpxkeep.install() stops (fpxkeep would find no kit wrapper to add its rescues
to); in lift.py's order, A64_FPXKEEP's rescue is in the C rest (a64_fpx_rest_<op>: for a shape of fpx.S its
assembly-form and its C definition, else the C one) of each of the eight shapes fpxkeep edits and in no leaf; with
A64_FPXKEEP=0 no rescue of fpxkeep's.

    python -I -B tests/test_fpx_asm_switch.py
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHAPES = [("mul32", "fma32", 2, 3), ("fma32", "fma32", 3, 3), ("add32", "add32", 2, 2), ("sub32", "sub32", 2, 2),
          ("div32", "div32", 2, 2), ("sqrt32", "sqrt32", 1, 1), ("add64", "add64", 2, 2), ("sub64", "sub64", 2, 2),
          ("mul64", "fma64", 2, 3), ("fma64", "fma64", 3, 3)]   # (every shape FPX1 outlines)
ASM = ["fma32_fma32", "add32_add32", "sub32_sub32", "sqrt32_sqrt32", "add64_add64", "sub64_sub64"]   # (fpx.S's)

# (a fresh process: the lifter's header for SHAPES into argv[1], installed in argv[2]'s order)
HEADER = r"""
import sys
root = sys.argv[3]
sys.path[:0] = [root + "/third_party/a64-kit/lift", root + "/third_party/a64-kit/tools", root + "/nx2"]
import a64_lift
import fpxkeep
import fpx_helpers
if sys.argv[2] in ("lift", "main"):
    fpxkeep.install()
    if sys.argv[2] == "lift":
        fpx_helpers.install()
else:
    try:
        fpx_helpers.install()
    except SystemExit as e:
        print("refused: %%s" %% e)
        raise SystemExit(0)
    print("installed before fpxkeep")
    raise SystemExit(0)
shapes, asm = %r, %r
assert sorted(fpx_helpers.ASM_SHAPES) == sorted(asm), fpx_helpers.ASM_SHAPES
with open(sys.argv[1], "w", encoding="utf-8", newline="\n") as f:
    f.write(a64_lift.fpx_header(set(shapes)))
print(sorted(("%%s_%%s" %% k, v) for k, v in fpxkeep.WRAPPED.items()))
""" % (SHAPES, ASM)

# (a fresh process: nx2/build.py's fpx_asm_on(argv[1], argv[2] == "1") once per value of argv[4:], each "-" unset;
# argv[3]: tests/, for tests/test_asm_build.py's import of nx2/build.py)
SWITCH = r"""
import os, sys
sys.path.insert(0, sys.argv[3])
import test_asm_build
for value in sys.argv[4:]:
    if value == "-":
        os.environ.pop("RX_FPX_ASM", None)
    else:
        os.environ["RX_FPX_ASM"] = value
    print(test_asm_build.build.fpx_asm_on(sys.argv[1], sys.argv[2] == "1"))
"""


def clean_env(**set_vars):
    """this shell's environment without the build's and the lift's variables, then set_vars"""
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("RX_", "A64_", "LONGSHOT_", "OOT_"))}
    env.update(set_vars)
    return env


def run(code, args, env):
    r = subprocess.run([sys.executable, "-I", "-B", "-c", code] + [str(a) for a in args], env=env, capture_output=True,
                       text=True)
    if r.returncode:
        raise AssertionError("child exit %d:\n%s%s" % (r.returncode, r.stdout, r.stderr))
    return r.stdout


class Base(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="fpx-asm-switch-")
        self.addCleanup(temporary.cleanup)
        self.tmp = Path(temporary.name)

    def header(self, name, mode="lift", **env):
        """the lifter's a64_fpx.h in a gen folder of its own, lift.py's order (mode "main": fpxkeep alone, as main's lift):
        (the folder, the text, fpxkeep's calls)"""
        gen = self.tmp / name
        gen.mkdir()
        out = run(HEADER, [gen / "a64_fpx.h", mode, ROOT], clean_env(**env))
        return gen, (gen / "a64_fpx.h").read_text(encoding="utf-8"), dict(eval(out.strip().splitlines()[-1]))

    def switch(self, gen, standalone, *values):
        out = run(SWITCH, [gen, "1" if standalone else "0", ROOT / "tests"] + list(values), clean_env())
        return [line == "True" for line in out.split()]


class Leaf(Base):
    def test_unset_and_other_values_lift_mains_form(self):
        _, main, _ = self.header("main", "main")
        self.assertNotIn("a64_fpx_rest_", main)
        for i, value in enumerate((None, "0", "", "2", "off", "no", "false")):
            with self.subTest(A64_FPX_LEAF="unset" if value is None else repr(value)):
                _, text, _ = self.header("off%d" % i, **({} if value is None else {"A64_FPX_LEAF": value}))
                self.assertEqual(text, main, "a64_fpx.h as main's lift writes it")

    def test_on_values_lift_the_leaves(self):
        _, main, _ = self.header("main", "main")
        for i, value in enumerate(("1", "true", "ON", " yes ")):
            with self.subTest(A64_FPX_LEAF=repr(value)):
                _, text, _ = self.header("on%d" % i, A64_FPX_LEAF=value)
                self.assertNotEqual(text, main)
                self.assertIn("a64_fpx_rest_", text)
                self.assertIn("#define A64_FPX_ASM_ON 1", text)


class Switch(Base):
    def setUp(self):
        super().setUp()
        self.gen, text, _ = self.header("asm", A64_FPX_LEAF="1")
        self.assertIn("#define A64_FPX_ASM_ON 1", text, "the ten shapes' header has fpx.S's six in the assembly form")

    def test_on_and_off_values_each_in_a_fresh_process(self):
        for value, on in (("-", True), ("1", True), ("2", True), ("yes", True), ("on", True), ("0", False),
                          ("false", False), ("OFF", False), (" no ", False), ("", False)):
            with self.subTest(RX_FPX_ASM="unset" if value == "-" else repr(value)):
                self.assertEqual(self.switch(self.gen, True, value), [on])

    def test_read_by_each_build(self):
        self.assertEqual(self.switch(self.gen, True, "-", "0", "1", "0"), [True, False, True, False])

    def test_off_outside_the_standalone_build(self):
        self.assertEqual(self.switch(self.gen, False, "-", "1"), [False, False])

    def test_off_without_a_header(self):
        self.assertEqual(self.switch(self.tmp / "none", True, "-", "1"), [False, False])

    def test_off_with_mains_form(self):
        gen, text, _ = self.header("main")
        self.assertNotIn("A64_FPX_ASM_ON", text)
        self.assertEqual(self.switch(gen, True, "-", "1"), [False, False])


class Order(Base):
    def definitions(self, text, name):
        """(the rest's definitions, the leaf's): the lines that define a64_fpx_rest_<name> and a64_fpx_<name>"""
        lines = [x for x in text.split("\n") if "{" in x]
        return ([x for x in lines if " a64_fpx_rest_%s(Ctx *c, " % name in x],
                [x for x in lines if " a64_fpx_%s(Ctx *c, " % name in x])

    def test_fpx_helpers_before_fpxkeep_stops(self):
        out = run(HEADER, [self.tmp / "a64_fpx.h", "reversed", ROOT], clean_env())
        self.assertIn("refused: fpx_helpers: install() before nx2/fpxkeep.py's", out)

    def test_fpxkeep_rescues_are_in_the_rests(self):
        _, text, wrapped = self.header("keep", A64_FPX_LEAF="1")
        self.assertEqual(len(wrapped), 8)
        for name, call in sorted(wrapped.items()):
            with self.subTest(name):
                rests, leaves = self.definitions(text, name)
                self.assertEqual(len(rests), 2 if name in ASM else 1, "the assembly form's rest and the C form's")
                self.assertEqual(len(leaves), 1)
                for rest in rests:
                    self.assertIn("if (%s) return v; } return recomp_fpe_" % call, rest)
                self.assertNotIn("a64_fpxk_", leaves[0])

    def test_fpxkeep_off_leaves_no_rescue_of_its_own(self):
        _, text, _ = self.header("nokeep", A64_FPXKEEP="0", A64_FPX_LEAF="1")
        self.assertIn("#define A64_FPX_ASM_ON 1", text)
        self.assertNotIn("a64_fpxk_", text)


if __name__ == "__main__":
    unittest.main()
