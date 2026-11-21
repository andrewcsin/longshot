"""The host's files are compiled with the lifted code's watch-bitmap setting (nx2/build.py MARK_BITMAP), read from
build.py's text, without a build or a compiler:

- MARK_BITMAP is -DA64_MARK_BITMAP unless RX_MARK_BITMAP is 0 / off / false / no;
- the lifted code's flags and every host compile job (the loop over host_srcs) take MARK_BITMAP unconditionally, so
  a native hook's A64_MARK tests the bitmap exactly as a lifted store's does (nx2/rtgen.py), and RX_MARK_BITMAP=0
  turns it off for both.

python -I -B tests/test_mark_bitmap_host.py
"""
import ast
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("LONGSHOT_BUILD_TEST_SOURCE", ROOT / "nx2" / "build.py"))


def terms(node):
    """The operands of a chain of + (a list concatenation), left to right."""
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Add):
        return terms(node.left) + terms(node.right)
    return [node]


def takes_mark_bitmap(expr):
    return any(isinstance(t, ast.Name) and t.id == "MARK_BITMAP" for t in terms(expr))


def main():
    tree = ast.parse(SOURCE.read_text(encoding="utf-8"), str(SOURCE))
    bad = []

    defs = [n for n in ast.walk(tree) if isinstance(n, ast.Assign)
            and any(isinstance(t, ast.Name) and t.id == "MARK_BITMAP" for t in n.targets)]
    if len(defs) != 1:
        bad.append("MARK_BITMAP is assigned %d times, not once" % len(defs))
    else:
        text = ast.unparse(defs[0].value)
        if "RX_MARK_BITMAP" not in text or "-DA64_MARK_BITMAP" not in text or not isinstance(defs[0].value, ast.IfExp):
            bad.append("MARK_BITMAP is not -DA64_MARK_BITMAP switched off by RX_MARK_BITMAP: %s" % text)

    lifted = [n for n in ast.walk(tree) if isinstance(n, ast.FunctionDef) and n.name == "flags"]
    if len(lifted) != 1 or not any(isinstance(r, ast.Return) and takes_mark_bitmap(r.value) for r in ast.walk(lifted[0])):
        bad.append("the lifted code's flags() does not take MARK_BITMAP")

    loops = [n for n in ast.walk(tree) if isinstance(n, ast.For)
             and isinstance(n.iter, ast.Name) and n.iter.id == "host_srcs"]
    if not loops:
        bad.append("no loop over host_srcs (the host compile jobs) found")
    for loop in loops:
        appends = [c for c in ast.walk(loop) if isinstance(c, ast.Call) and isinstance(c.func, ast.Attribute)
                   and c.func.attr == "append" and isinstance(c.func.value, ast.Name) and c.func.value.id == "jobs"]
        if not appends:
            bad.append("the host_srcs loop at line %d appends no compile job" % loop.lineno)
        for call in appends:
            tup = call.args[0] if call.args else None
            if not isinstance(tup, ast.Tuple) or len(tup.elts) < 4:
                bad.append("line %d: a host job that is not (cc, source, object, flags, ...)" % call.lineno)
            elif not takes_mark_bitmap(tup.elts[3]):
                bad.append("line %d: a host compile job without an unconditional MARK_BITMAP" % call.lineno)

    if bad:
        for b in bad:
            print("FAIL:", b)
        sys.exit(1)
    print("PASS: MARK_BITMAP (RX_MARK_BITMAP) reaches the lifted code and every host compile job (%d)" % len(loops))


if __name__ == "__main__":
    main()
