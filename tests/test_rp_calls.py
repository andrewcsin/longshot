"""gpu/vk/rp_calls.def lists every member of the renderer interface (gpu/vk/vk_api.h's MkwVkRenderer and MkwVkHost) for the
renderer's own process: one row a member, in the table's order, with its return type and arguments as vk_api.h declares
them, whether the caller may wait in it (BLOCKS or PROMPT), how it crosses in the split (T, S, L, I or R) and the thread
that calls it. Fails when the two disagree: a
member added, removed, renamed, moved or retyped without its row, or a row with no member. Game-free, Python's standard
library only.

python -I -B tests/test_rp_calls.py
"""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
API = ROOT / "gpu" / "vk" / "vk_api.h"
DEF = ROOT / "gpu" / "vk" / "rp_calls.def"
ROW = re.compile(r'^(RP_CALL|RP_CALLBACK)\((\w+), "([^"]*)", "([^"]*)", (BLOCKS|PROMPT), ([TSLIRA]), "([^"]+)"\)$')


def _code(text):
    """text without its comments"""
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def _norm(s):
    return " ".join(s.replace("*", " * ").replace("(", " ( ").replace(")", " ) ").replace(",", " , ")
                    .replace("[", " [ ").replace("]", " ] ").split())


def members(api, struct):
    """[(name, return, arguments)] of a function-pointer table in vk_api.h, `version` left out"""
    body = _code(api.split("typedef struct %s {" % struct, 1)[1].split("} %s;" % struct, 1)[0])
    out = []
    for decl in body.split(";"):
        decl = " ".join(decl.split())
        if not decl or decl == "uint32_t version":
            continue
        m = re.match(r"(.*?)\(\*(\w+)\)\((.*)\)$", decl)
        if not m:
            raise AssertionError("%s: not a function pointer: %r" % (struct, decl))
        out.append((m.group(2), _norm(m.group(1)), _norm(m.group(3))))
    return out


def rows(text, kind):
    """[(name, return, arguments)] of the .def's rows of a kind; raises on a line that is no row, comment or directive"""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith(("//", "#")):
            continue
        m = ROW.match(line)
        if not m:
            raise AssertionError("rp_calls.def:%d: not a row: %r" % (n, line))
        if m.group(1) == kind:
            out.append((m.group(2), _norm(m.group(3)), _norm(m.group(4))))
    return out


def disagreements(api, defs):
    """what is wrong, as lines (none when the two agree)"""
    bad = []
    for struct, kind in (("MkwVkRenderer", "RP_CALL"), ("MkwVkHost", "RP_CALLBACK")):
        want, have = members(api, struct), rows(defs, kind)
        names_w, names_h = [m[0] for m in want], [r[0] for r in have]
        for name in sorted(set(names_w) - set(names_h)):
            bad.append("%s.%s has no %s row" % (struct, name, kind))
        for name in sorted(set(names_h) - set(names_w)):
            bad.append("%s row %s is no member of %s" % (kind, name, struct))
        if not bad and names_w != names_h:
            bad.append("%s rows are not in %s's order" % (kind, struct))
        for w in want:
            h = next((r for r in have if r[0] == w[0]), None)
            if h and h != w:
                bad.append("%s.%s is %s(%s) in vk_api.h, %s(%s) in rp_calls.def" % (struct, w[0], w[1], w[2], h[1], h[2]))
    return bad


class RpCallsTest(unittest.TestCase):
    def test_def_matches_api(self):
        bad = disagreements(API.read_text(encoding="utf-8"), DEF.read_text(encoding="utf-8"))
        self.assertEqual(bad, [], "\n".join(bad))

    def test_catches_drift(self):
        """the check itself: each kind of drift is found"""
        api, defs = API.read_text(encoding="utf-8"), DEF.read_text(encoding="utf-8")
        cases = {
            "member added": api.replace("} MkwVkHost;", "    void (*rp_new_member)(void);\n} MkwVkHost;"),
            "member retyped": api.replace("void (*resize)(int width, int height);", "void (*resize)(int width, long height);"),
        }
        for what, changed in cases.items():
            with self.subTest(what):
                self.assertNotEqual(changed, api)
                self.assertTrue(disagreements(changed, defs), what + " not caught")
        lines = defs.splitlines()
        i = next(k for k, l in enumerate(lines) if l.startswith("RP_CALL(resize,"))
        moved = lines[:i - 1] + [lines[i], lines[i - 1]] + lines[i + 1:]
        self.assertIn("RP_CALL rows are not in MkwVkRenderer's order", disagreements(api, "\n".join(moved)))
        self.assertTrue(disagreements(api, defs.replace("RP_CALLBACK(log,", "RP_CALLBACK(log2,")), "a renamed row not caught")


if __name__ == "__main__":
    sys.exit(0 if unittest.main(exit=False, verbosity=1).result.wasSuccessful() else 1)
