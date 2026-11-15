"""The hot code's compile, guarded where no profile covers it and ordered by what takes the compiler longest (after Project
ReLink eeab6b58). Made-up functions only.

- nx2/build.py gives the hot pieces -mllvm -disable-hoisting-to-hotter-blocks=all whatever RX_PGO says (with a matching profile
  the objects are the same; without one, a ~2 MB vector float function had every loop invariant hoisted and one compiler went
  past 15 GB), and only the hot pieces;
- nx2/split_hot.py counts a function of over 2 MB of C 2.2 times in its piece's cost, so that piece starts first (build.py
  starts the costliest first), and leaves the pieces themselves as they were.

python -I -B tests/test_hot_compile_guard.py
"""
import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import kit  # noqa: E402,F401  (a64-kit on the path)
import chunks  # noqa: E402
import split_hot  # noqa: E402

FLAG = '["-mllvm", "-disable-hoisting-to-hotter-blocks=all"]'


def function(addr, size):
    head = "void f_%08x(Ctx *__restrict A64_NOESC c) {\n" % addr
    line = "c->x[1] = c->x[2] + 1;\n"
    return head + line * max(1, (size - len(head) - 2) // len(line)) + "}\n"


class HotCompileGuardTests(unittest.TestCase):
    def test_the_hot_pieces_get_the_guard_in_every_mode(self):
        build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
        start = build.index('hot_fl = [("-" + os.environ.get("RX_HOT_OPT", "O2"))')
        guard = build.index("hot_fl = hot_fl + " + FLAG, start)
        # (before RX_PGO's two branches, so the instrumented build, a profiled one and one with no profile all have it)
        self.assertLess(guard, build.index('if PGO == "gen":', start))
        self.assertEqual(build.count("-disable-hoisting-to-hotter-blocks"), 1)
        # (the hot pieces only: the lifted chunks and the runtime keep their flags)
        self.assertIn('hot_fl if os.path.basename(s).startswith("code_hot") else', build[guard:])

    def test_a_giant_function_starts_its_piece_first(self):
        addrs = [0x80000000 + 0x100 * i for i in range(12)]
        sizes = {a: 40000 + 3000 * i for i, a in enumerate(addrs)}
        giant = addrs[3]
        sizes[giant] = 2100000
        names = sorted(sizes)
        preamble = '#include "a64.h"\n' + "".join("void f_%08x(Ctx *A64_NOESC);\n" % a for a in names) + "\n"
        bodies = {a: function(a, sizes[a]) for a in names}
        with tempfile.TemporaryDirectory() as d:
            gen = Path(d) / "sa" / "gen"
            gen.mkdir(parents=True)
            (Path(d) / "image").mkdir()
            (gen / "code_hot.c").write_text(preamble + "".join(bodies[a] for a in names), newline="")
            with contextlib.redirect_stdout(io.StringIO()):
                split_hot.split(str(gen), 4, split_hot.pieces_file(str(gen)))
            costs = {}
            for line in (gen / chunks.COSTS).read_text().splitlines():
                name, _, n = line.partition(" ")
                costs[name] = int(n)
            pieces = {p.name: p.read_text() for p in gen.glob("code_hot_*.c")}
            home = next(n for n, t in pieces.items() if "void f_%08x(Ctx *__restrict" % giant in t)
            # (each piece's cost: its text's preamble plus its functions' fn_cost, and 1.2 more of a giant's)
            for name, text in pieces.items():
                mine = [a for a in names if "void f_%08x(Ctx *__restrict" % a in text]
                plain = len(text) - sum(len(bodies[a]) for a in mine) + sum(chunks.fn_cost(len(bodies[a])) for a in mine)
                extra = chunks.fn_cost(len(bodies[giant])) * 12 // 10 if name == home else 0
                self.assertEqual(costs[name], plain + extra, name)
            self.assertEqual(max(costs, key=lambda n: costs[n] if n.startswith("code_hot_") else -1), home)


if __name__ == "__main__":
    unittest.main()
