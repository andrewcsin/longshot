"""The build's plan line names the game's flags, not the last job's.

`main()`'s object-store loop used `fl` as its loop variable, and Python's loop variables outlive the loop: with
`LONGSHOT_OBJ_STORE` set (every player's build, and every build on a PC with a shared store), the `N files, N jobs, <flags>`
line after it reported the last job's flags instead — on Linux the posix object's `-O2 -D_GNU_SOURCE`, and in #1906's log a
bare `-O2` where the game's chunks are at `-O1`. That line, with `object store …: N objects from it` above it, is what a
player pastes when an update compiles everything.

The `object keys:` fingerprints are printed before the loop and were never affected.

python -I -B tests/test_plan_line_flags.py
"""
import os
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILD_SOURCE = Path(os.environ.get("LONGSHOT_BUILD_TEST_SOURCE", ROOT / "nx2" / "build.py"))


def main_body():
    src = BUILD_SOURCE.read_text(encoding="utf-8")
    return src[src.index("\ndef main("):]


class PlanLineTests(unittest.TestCase):
    def test_the_object_stores_loop_does_not_rebind_the_games_flags(self):
        """The loop's own key uses the job's flags; the name it leaves behind must not be `fl`, which the line below reads"""
        main = main_body()
        loop = main[main.index("if OBJ_STORE:"):main.index("if counted:")]
        self.assertNotIn("for _, src, obj, fl, deps in jobs:", loop,
                         "the object store's loop rebinds fl: the plan's line reports the last job's flags, not the game's")

    def test_the_loop_still_keys_each_object_by_its_own_flags(self):
        """The fix is a name, not a behaviour: each object is still keyed by the flags its own job carries"""
        loop = main_body()[main_body().index("if OBJ_STORE:"):main_body().index("if counted:")]
        self.assertIn("PLANNED[(src, obj)] = key_of(src, job_fl, deps)", loop)

    def test_the_plan_line_still_names_the_games_flags(self):
        """`shown` is made from `fl`: the game's flags, which the loop must leave alone"""
        self.assertIn('shown = " ".join(f for f in fl if f.startswith("-D") or f.startswith("-O"))', main_body())


if __name__ == "__main__":
    unittest.main()
