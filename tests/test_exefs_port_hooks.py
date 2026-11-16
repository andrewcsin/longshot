"""A mod's ExeFS patch that changes a place where Longshot hooks the game's code is named (nx2/exefs_patches.py,
port_hooks).

The lift adds Longshot's own C after a few of the game's instructions (nx2/oot_wide.py, oot_fov.py, oot_jitter.py), each
found by its address and instruction word; where a patch changes that word the hook is left out. Checked here, on a
made-up main as large as the real one's code (zeros, with the hooks' own words at their places; no game bytes):
  - port_sites() is those three modules' lists, at their offsets, with their words;
  - a file that changes a widescreen site's word, one of the field of view's three words, or a jitter site's word gets a
    note and a log line naming the place and the hook; one that writes the same word, writes next to a site, is off or
    is another version's, does not; nor does a site whose word this main does not have (another game version: the hook
    is left out anyway);
  - the claim holds: oot_wide.install and oot_jitter.install leave out a site whose word differs, and oot_fov.install
    its hook when any of its words differs.

python -I -B tests/test_exefs_port_hooks.py
"""
import contextlib
import io
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import exefs_patches as ep  # noqa: E402
import oot_fov  # noqa: E402
import oot_jitter  # noqa: E402
import oot_wide  # noqa: E402
from test_exefs_patches import BID  # noqa: E402

SIZE = 0x3c48000
WIDE = oot_wide.SITES[0][0]
FOV = oot_fov.SITE - oot_fov.MAIN
JITTER = oot_jitter.SITES[0][0]


class BigMain:
    """main as exefs_patches.Main reads it: its code as large as the game's, zeros but for the hooks' words"""

    def __init__(self, without=()):
        self.name = "main"
        self.build_id = BID
        self.image = bytearray(SIZE + 0x1000)
        for off, data, _ in ep.port_sites():
            if off not in without:
                self.image[off:off + len(data)] = data
        self.segments = [(0, SIZE - 0x1000, ".text"), (SIZE - 0x1000, 0x800, ".rodata"), (SIZE, 0x1000, ".data")]
        self.mod0 = SIZE
        self.image[SIZE:SIZE + 8] = b"MOD0" + struct.pack("<i", 0x10)
        self.dynamic = {}
        self.relocs = []


def entry(main, writes, kind=None):
    k, note, keep = main.classify(writes)
    return {"mod": "M", "file": "p.ips", "hash": "0", "kind": kind or k, "note": note, "on": True,
            "writes": [[o, keep[o]] for o in sorted(keep)]}


def word_at(off, w):
    return {off + i: b for i, b in enumerate(struct.pack("<I", w))}


class PortHooks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.raw = BigMain()
        cls.main = ep.Main(cls.raw)

    def run_on(self, *files, main=None):
        lines = []
        hits = ep.port_hooks(main or self.main, list(files), log=lines.append)
        return hits, lines

    def test_the_lists(self):
        sites = ep.port_sites()
        self.assertEqual(len(sites), len(oot_wide.SITES) + 1 + len(oot_jitter.SITES))
        self.assertEqual([(o, struct.unpack("<I", b)[0]) for o, b, _ in sites[:len(oot_wide.SITES)]],
                         [(o, w) for o, w, _ in oot_wide.SITES])
        fov = sites[len(oot_wide.SITES)]
        self.assertEqual((fov[0], struct.unpack("<3I", fov[1])), (FOV, oot_fov.WORDS))
        self.assertTrue(all(o + len(b) <= SIZE for o, b, _ in sites))

    def test_a_changed_word_is_named(self):
        for off, what in ((WIDE, "widescreen (nx2/oot_wide.py)"), (FOV + 4, "the field of view (nx2/oot_fov.py)"),
                          (JITTER, "the upscalers' camera jitter (nx2/oot_jitter.py)")):
            f = entry(self.main, word_at(off, 0xD503201F))
            hits, lines = self.run_on(f)
            site = FOV if off == FOV + 4 else off
            text = "it changes main+%X, where Longshot hooks the game's code for %s: that hook is left out" % (site, what)
            self.assertEqual(f["note"], text)
            self.assertEqual(lines, ["exefs: M/exefs/p.ips: " + text])
            self.assertEqual(len(hits), 1)

    def test_what_is_not_named(self):
        same = entry(self.main, word_at(WIDE, oot_wide.SITES[0][1]))      # (the word it has: nothing kept)
        beside = entry(self.main, word_at(WIDE + 4, 0xD503201F))
        off = entry(self.main, word_at(WIDE, 0xD503201F), kind="off")
        other = entry(self.main, word_at(WIDE, 0xD503201F), kind="other")
        hits, lines = self.run_on(same, beside, off, other)
        self.assertEqual((hits, lines), ([], []))
        self.assertEqual([f["note"] for f in (same, beside)], ["", ""])

    def test_another_game_version(self):
        main = ep.Main(BigMain(without=(WIDE,)))
        hits, _ = self.run_on(entry(main, word_at(WIDE, 0xD503201F)), main=main)
        self.assertEqual(hits, [])

    def test_the_hook_is_left_out(self):
        """what the note says, from the hooks' own install code"""
        image = BigMain()
        image.image[WIDE:WIDE + 4] = struct.pack("<I", 0xD503201F)
        image.image[FOV + 4:FOV + 8] = struct.pack("<I", 0xD503201F)
        image.image[JITTER:JITTER + 4] = struct.pack("<I", 0xD503201F)

        class Img:
            def word(self, pc):
                return struct.unpack_from("<I", image.image, pc - oot_wide.MAIN)[0]

        class Lifter:
            after = {}
        with contextlib.redirect_stdout(io.StringIO()) as said:
            oot_wide.install(Lifter, Img())
            oot_fov.install(Lifter, Img(), BID)
            oot_jitter.install(Lifter, Img())
        self.assertNotIn(oot_wide.MAIN + WIDE, Lifter.after)
        self.assertIn(oot_wide.MAIN + oot_wide.SITES[1][0], Lifter.after)
        self.assertNotIn(oot_fov.SITE, Lifter.after)
        self.assertNotIn(oot_wide.MAIN + JITTER, Lifter.after)
        self.assertIn("left out", said.getvalue())


if __name__ == "__main__":
    unittest.main()
