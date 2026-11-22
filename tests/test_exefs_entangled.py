"""Two switched mods whose hooks' ways back depend on each other are no switches (nx2/exefs_switch.py entangled), also
where a mod's way back depends on every other switched mod being out, and where a mod built in for good (no switch) has
its way back decided with a switched mod's bytes there.

exefs_patches.make_returns writes a hook's B back as RET from the image with every file applied, the files of switched
mods that are off included. entangled compares what it writes for the whole list with what it writes with one switched mod
out, with all but one out, and with all out, over every file that applies. Checked here without a game: make_returns is
replaced by a made-up one whose RET for a file depends on which mods are there, so only entangled's comparison is
tested:
  - nothing depends on anything: no mod is named;
  - A's way back changes without B: both are named (as before);
  - A's way back changes only when B and C are both out (the state A alone is on in): A is named;
  - a mod built in for good (N, no switch) whose way back changes without the switched A: A is named, N is not (it is
    no switch already); with A the only switched mod too.

python -I -B tests/test_exefs_entangled.py
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import exefs_patches as ep  # noqa: E402
import exefs_switch as sw  # noqa: E402


def fake_returns(main, files, log=print):
    """make_returns' stand-in: a file whose ret_if(the mods there) is true gets one more write, its "RET" """
    present = {f["mod"] for f in files}
    for f in files:
        rule = f.get("ret_if")
        if rule and rule(present):
            f["writes"] = f["writes"] + [[0x999, 0xC0]]
    return 0


def mod(name, switch, ret_if=None):
    return {"mod": name, "file": name.lower() + ".ips", "kind": "code", "note": "", "on": True, "switch": switch,
            "writes": [[0x100 + switch if switch is not None else 0x200, 1]], "ret_if": ret_if}


class Entangled(unittest.TestCase):
    def setUp(self):
        self.kept = ep.make_returns
        ep.make_returns = fake_returns

    def tearDown(self):
        ep.make_returns = self.kept

    def test_nothing_depends(self):
        self.assertEqual(sw.entangled(None, [mod("A", 0), mod("B", 1), mod("N", None)]), {})

    def test_one_out(self):
        got = sw.entangled(None, [mod("A", 0, lambda p: "B" not in p), mod("B", 1), mod("C", 2)])
        self.assertEqual(sorted(got), ["A", "B"])
        self.assertIn("when B is in the game", got["A"])

    def test_all_others_out(self):
        got = sw.entangled(None, [mod("A", 0, lambda p: "B" in p or "C" in p), mod("B", 1), mod("C", 2)])
        self.assertEqual(sorted(got), ["A"], got)
        self.assertIn("the other switched mods are out of the game", got["A"])

    def test_built_in_for_good(self):
        got = sw.entangled(None, [mod("A", 0), mod("B", 1), mod("N", None, lambda p: "A" in p)])
        self.assertEqual(sorted(got), ["A"], got)
        self.assertIn("the hook of N", got["A"])
        got = sw.entangled(None, [mod("A", 0), mod("N", None, lambda p: "A" in p)])   # (one switched mod alone)
        self.assertEqual(sorted(got), ["A"], got)

    def test_built_in_for_good_with_all_out(self):
        got = sw.entangled(None, [mod("A", 0), mod("B", 1), mod("N", None, lambda p: "A" in p or "B" in p)])
        self.assertEqual(sorted(got), ["A", "B"], got)


if __name__ == "__main__":
    unittest.main()
