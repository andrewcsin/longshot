"""nx2/lift.py: local registers and flags by default, and the functions that must keep the context, game-free.

The lift turns a function's most-used guest registers and its NZCV flags into C locals (a64-kit's A64_LOCAL_REGS and
A64_LOCAL_FLAGS), written back only at calls, returns, atomics and the like. Checked here, from the source:
  1. LOCAL_DEFAULTS sets both on (6 registers, the flags), and main() puts them in the environment with setdefault (a
     value the developer set wins, A64_LOCAL_REGS=0 turns it off) before the Lifter is made and before discovery, so
     the emit's processes, which read the environment, see them too.
  2. patched_functions(): every f_XXXXXXXX the text patches name (oot_patches.py, lift_fixes.py, fastfp.py) keeps the
     context: those patches find the lifted C by its text (c->x[N], c->z), which local registers rename.
  3. spliced_functions(): every function with C spliced in after one of its instructions (Lifter.after) keeps the
     context: that C hands the context to the host (host/oot_shadow.c reads and writes c->x[23]).
  4. Every module in nx2/ whose text holds lifted C's register or flag names is a patch module (PATCH_MODULES), splices
     its C through Lifter.after, puts the functions it edits in Lifter.no_local itself (entry_hooks.py), or is one of the
     translator's own (KNOWN below): a new patch module must be added to PATCH_MODULES, or its functions break when their
     registers are locals.

    python -I -B tests/test_local_regs_default.py
"""
import ast
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LIFT = ROOT / "nx2" / "lift.py"
REG_TEXT = re.compile(r"c->x\[|c->[nzcv]\b")
# (nx2 modules whose register text is the translator's own, not a patch of lifted C by its text)
KNOWN = {"lift.py", "insn.py", "dead_flags.py", "split_giants.py", "fastfp.py"}

failed = []


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        failed.append(what)


src = LIFT.read_text(encoding="utf-8")
tree = ast.parse(src)
defs = {n.name: n for n in tree.body if isinstance(n, (ast.FunctionDef, ast.Assign))
        for n in [n] if not isinstance(n, ast.Assign)}
assigns = {t.id: n for n in tree.body if isinstance(n, ast.Assign) for t in n.targets if isinstance(t, ast.Name)}

# 1. the defaults, and where main() sets them
defaults = ast.literal_eval(assigns["LOCAL_DEFAULTS"].value) if "LOCAL_DEFAULTS" in assigns else {}
check(defaults.get("A64_LOCAL_REGS", "0") not in ("", "0") and defaults.get("A64_LOCAL_REGS", "").isdigit(),
      "LOCAL_DEFAULTS turns local registers on (A64_LOCAL_REGS=%s)" % defaults.get("A64_LOCAL_REGS"))
check(bool(defaults.get("A64_LOCAL_FLAGS")), "LOCAL_DEFAULTS turns local flags on (A64_LOCAL_FLAGS=%s)"
      % defaults.get("A64_LOCAL_FLAGS"))
main = ast.get_source_segment(src, defs["main"]) if "main" in defs else ""
at = main.find("os.environ.setdefault(name, value)")
check(at >= 0 and "LOCAL_DEFAULTS.items()" in main[:at + 40],
      "main() sets LOCAL_DEFAULTS with setdefault (a value set in the environment wins)")
for later in ("a64_lift.Lifter(", "discover.discover("):
    check(at >= 0 and main.find(later) > at, "main() sets the defaults before %s" % later)
d = main.find("discover.discover(")
check(d >= 0 and main.find("spliced_functions(L)") > d and "L.no_local |= hooked" in main,
      "main() keeps the spliced functions in the context, after discovery")
check("patched_functions()" in main and "L.no_local |= named" in main, "main() keeps the patched functions in the context")

# 2 and 3: run the two functions from lift.py's own text
ns = {"os": os, "re": re, "__file__": str(LIFT)}
check("PATCH_MODULES" in assigns, "lift.py names its patch modules (PATCH_MODULES)")
for name in ("PATCH_MODULES",) if "PATCH_MODULES" in assigns else ():
    exec(compile(ast.Module([assigns[name]], []), str(LIFT), "exec"), ns)
for name in ("patched_functions", "spliced_functions"):
    if name in defs:
        exec(compile(ast.Module([defs[name]], []), str(LIFT), "exec"), ns)
check("patched_functions" in ns and "spliced_functions" in ns, "lift.py has patched_functions and spliced_functions")

if "patched_functions" in ns:
    named = ns["patched_functions"]()
    want = set()
    for mod in ns["PATCH_MODULES"]:
        want |= {int(h, 16) for h in re.findall(r"\bf_([0-9a-f]{8})\b", (ROOT / "nx2" / mod).read_text(encoding="utf-8"))}
    check(len(want) > 0 and named == want, "patched_functions() is every f_ the patch modules name (%d)" % len(named))
    check("oot_patches.py" in ns["PATCH_MODULES"], "oot_patches.py is a patch module (it matches c->z and c->x[N])")

if "spliced_functions" in ns:
    class FakeLifter:
        funcs = {0x1000: ({0x1000: "op", 0x1004: "op", 0x1008: "ret"}, set()),
                 0x2000: ({0x2000: "op", 0x2004: "ret"}, set()),
                 0x3000: ({0x3000: "ret"}, set())}
        after = {0x1004: "{ hos_oot_shadow(c, c->x[19]); }", 0x3000: "{ }"}
    check(ns["spliced_functions"](FakeLifter()) == {0x1000, 0x3000},
          "spliced_functions() is each function with C after one of its instructions, not the others")

# 4. a module that edits lifted C by its text is a patch module
for path in sorted((ROOT / "nx2").glob("*.py")):
    text = path.read_text(encoding="utf-8")
    if not REG_TEXT.search(text) or path.name in KNOWN:
        continue
    splices = re.search(r"\.after\[", text) is not None
    listed = path.name in ns.get("PATCH_MODULES", ())
    keeps = re.search(r"no_local\.(add|update)\(|no_local \|=", text) is not None   # (entry_hooks.py: its own no_local)
    check(splices or listed or keeps, "nx2/%s writes lifted C's register names: a patch module (PATCH_MODULES), a splice "
          "(Lifter.after), or one that keeps its functions in the context itself (Lifter.no_local)" % path.name)

print("local registers default: " + ("ok" if not failed else "%d failed" % len(failed)))
sys.exit(1 if failed else 0)
