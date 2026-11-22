"""A mod's ExeFS patch file that changes a place where Longshot hooks the game's code is refused, and Longshot's hook stays
(nx2/exefs_patches.py port_hooks; Modding API spec 8.4: the mod is refused and named, not the engine's hook dropped).

Widescreen, the field of view and the upscalers' camera jitter add Longshot's own C after some of the game's
instructions: the hook sites of exefs_patches.PORT_SITES (wide.*, ui.*, camera.lens, jitter.*), found by their
signatures' words; were a patch to change one of those words, the site would not resolve. Checked here, on a made-up main
as large as the real one's code (zeros, with the sites' own signature and guard words at places of the test's; no game
bytes but the table's own words):
  - port_sites(main) is those sites of the supported build's table, each word they need as main has it (their
    signatures', guards' and hook points': nx2/hooks.py guarded), every one of them there;
  - a file that changes a widescreen site's word, one of the field of view's words, or a jitter site's word refuses
    its whole mod: every file of it "unsupported" and hooked (exefs_patches.txt "unsupported+hooked", by which the game
    holds the mod back whole), no writes (applied() leaves the site's word as the game has it), each note naming the
    place, the hook site and the file, a log line; another mod is kept; its code modules are refused too (exefs_modules
    collect, by hooked_mods); two sites are counted, two words of one site once; one that writes the same word, writes
    next to a site, is off or is another version's, is left as it is; nor does a site this main does not have (another
    game version) refuse anything;
  - collect refuses such a file before the switches' plan (port_hooks is called before exefs_switch.plan);
  - why: each such write is one nx2/hooks.py patch_clashes names for its site (the site would not resolve, and the lift
    would stop).

python -I -B tests/test_exefs_port_hooks.py
"""
import os
import tempfile
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import exefs_patches as ep  # noqa: E402
import hooks  # noqa: E402
from test_exefs_patches import BID  # noqa: E402

SIZE = 0x3c48000
SPACING = 0x10000   # (each site's function at its own place: far enough apart that no two overlap)
NOP = 0xD503201F


def port_table():
    """[(site, what)] of the build's table that port_sites covers, in the table's order"""
    return [(s, what) for s in hooks.load(BID) if s.kind == "code" for prefix, what in ep.PORT_SITES
            if s.name == prefix or (prefix.endswith(".") and s.name.startswith(prefix))]


PORT = port_table()
ENTRY = {s.name: SPACING * (i + 1) for i, (s, _) in enumerate(PORT)}   # (each site's function entry in the made-up main)


def first(prefix):
    return next(s for s, _ in PORT if s.name.startswith(prefix))


class BigMain:
    """main as exefs_patches.Main reads it: its code as large as the game's, zeros but for the sites' words"""

    def __init__(self, without=()):
        self.name = "main"
        self.build_id = BID
        self.image = bytearray(SIZE + 0x1000)
        for s, _ in PORT:
            if s.name in without:
                continue
            entry = ENTRY[s.name]
            at = entry + s.signature_offset
            for j, (value, _mask) in enumerate(s.signature):
                self.image[at + 4 * j:at + 4 * j + 4] = struct.pack("<I", value)
            for off, words in s.guards or ():
                for j, (value, _mask) in enumerate(words):
                    self.image[entry + off + 4 * j:entry + off + 4 * j + 4] = struct.pack("<I", value)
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
        cls.sites = ep.port_sites(cls.main)
        cls.runs = {}   # (site name: its runs, [(offset, bytes)])
        for o, b, what in cls.sites:
            cls.runs.setdefault(what.split(" (the hook site ")[1][:-1], []).append((o, b))

    def run_on(self, *files, main=None):
        lines = []
        hits = ep.port_hooks(main or self.main, list(files), log=lines.append)
        return hits, lines

    def at(self, prefix, word=0):
        """a word the first site of prefix needs (its word-th, in order): its offset, its run's offset, the site"""
        s = first(prefix)
        words = [(o + 4 * j, o) for o, b in self.runs[s.name] for j in range(len(b) // 4)]
        return words[word][0], words[word][1], s

    def test_the_lists(self):
        self.assertEqual(len([n for n in ENTRY if n.startswith(("wide.", "ui."))]), 23)
        self.assertIn("camera.lens", ENTRY)
        self.assertEqual(len([n for n in ENTRY if n.startswith("jitter.")]), 3)
        self.assertEqual(set(self.runs), set(ENTRY))   # (every site found once, each with its words)
        for s, _ in PORT:
            at = ENTRY[s.name] + s.signature_offset
            covered = {o + i for o, b in self.runs[s.name] for i in range(0, len(b), 4)}
            self.assertEqual(covered, {4 * k for k in hooks.guarded(s, at // 4)}, s.name)
            self.assertTrue(set(range(at, at + 4 * len(s.signature), 4)) <= covered, s.name)
        for o, b, what in self.sites:
            self.assertEqual(bytes(self.raw.image[o:o + len(b)]), b)
            self.assertTrue(o + len(b) <= SIZE and what.split(" (the hook site ")[0] in
                            ("widescreen", "the field of view", "the upscalers' camera jitter"), what)

    def test_a_changed_word_refuses_the_mod(self):
        """Modding API spec 8.4: the whole mod, every ExeFS file of it, not only the file that writes there"""
        lens = len(self.runs["camera.lens"][0][1]) // 4
        for prefix, what, word in (("wide.", "widescreen", 0), ("camera.lens", "the field of view", min(1, lens - 1)),
                                   ("jitter.", "the upscalers' camera jitter", 0)):
            off, run, s = self.at(prefix, word)
            more = {0x100 + i: b for i, b in enumerate(struct.pack("<I", NOP))}
            f = entry(self.main, {**word_at(off, NOP), **more})
            g = dict(entry(self.main, word_at(0x200, NOP)), file="q.ips")      # (the same mod's other file: harmless)
            h = dict(entry(self.main, word_at(0x300, NOP)), mod="Other")       # (another mod: kept)
            hits, lines = self.run_on(f, g, h)
            note = ("its p.ips changes main+%X, where Longshot hooks the game's code for %s (the hook site %s): the whole mod "
                    "is left out, Longshot's hook stays" % (run, what, s.name))
            self.assertEqual(hits, {"M": note})
            self.assertEqual(ep.hooked_mods, {"M": note})
            for refused in (f, g):
                self.assertEqual((refused["kind"], refused["writes"], refused["note"], refused.get("hooked")),
                                 ("unsupported", [], note, True))
            self.assertEqual((h["kind"], h.get("hooked")), ("code", None))
            self.assertEqual(lines, ["exefs: M: " + note])
            self.assertEqual(ep.applied([f, g, h]), dict(h["writes"]))
            with tempfile.TemporaryDirectory(prefix="port-hooks-") as tmp:
                ep.write_list([f, g, h], os.path.join(tmp, "list.txt"), log=lambda *_: None)
                with open(os.path.join(tmp, "list.txt"), encoding="utf-8") as fh:
                    text = fh.read()
            self.assertIn("M\tq.ips\t0\tunsupported+hooked\t" + note + "\n", text)
            self.assertIn("Other\tp.ips\t0\tcode\t", text)

    def test_two_places(self):
        wide, _, _ = self.at("wide.")
        jitter, _, _ = self.at("jitter.")
        f = entry(self.main, {**word_at(wide, NOP), **word_at(jitter, NOP)})
        hits, lines = self.run_on(f)
        self.assertEqual((f["kind"], len(hits), len(lines)), ("unsupported", 1, 1))
        self.assertTrue(f["note"].endswith("(and 1 more such place): the whole mod is left out, Longshot's hook stays"), f["note"])
        # (two words of one site: one place)
        s = first("wide.")
        words = [o + 4 * j for o, b in self.runs[s.name] for j in range(len(b) // 4)]
        self.assertGreater(len(words), 1, s.name)
        f = entry(self.main, {**word_at(words[0], NOP), **word_at(words[-1], NOP)})
        self.run_on(f)
        self.assertEqual(f["kind"], "unsupported")
        self.assertNotIn("more such place", f["note"])

    def test_modules_of_a_refused_mod(self):
        """nx2/exefs_modules.py collect refuses the code modules of a mod port_hooks refused, with its note, marked hooked"""
        src = (ROOT / "nx2" / "exefs_modules.py").read_text(encoding="utf-8")
        body = src[src.index("def collect("):]
        body = body[:body.index("\ndef ")]
        self.assertIn("hooked = exefs_patches.hooked_mods.get(name)", body)
        self.assertIn('kind, note = "unsupported", hooked', body)
        self.assertIn('entry["hooked"] = True', body)
        self.assertLess(body.index("elif name in asks:"), body.index("elif hooked:"))

    def test_refused_before_the_plan(self):
        src = (ROOT / "nx2" / "exefs_patches.py").read_text(encoding="utf-8")
        body = src[src.index("def collect("):]
        body = body[:body.index("\ndef ")]
        self.assertLess(body.index("port_hooks(main, out, log)"), body.index("exefs_switch.plan("))
        self.assertEqual(body.count("port_hooks("), 1)

    def test_what_is_not_named(self):
        off, _, _ = self.at("wide.")
        taken = {o + i for o, b, _ in self.sites for i in range(len(b))}
        free = next(o for o in range(off + 4, off + SPACING, 4) if o not in taken)
        old = struct.unpack_from("<I", self.raw.image, off)[0]
        same = entry(self.main, word_at(off, old))      # (the word it has: nothing kept)
        beside = entry(self.main, word_at(free, NOP))
        gone = entry(self.main, word_at(off, NOP), kind="off")
        other = entry(self.main, word_at(off, NOP), kind="other")
        hits, lines = self.run_on(same, beside, gone, other)
        self.assertEqual((hits, lines), ({}, []))
        self.assertEqual([f["note"] for f in (same, beside)], ["", ""])
        self.assertEqual([f["kind"] for f in (same, beside, gone, other)], ["empty", "code", "off", "other"])

    def test_another_game_version(self):
        s = first("wide.")
        main = ep.Main(BigMain(without=(s.name,)))
        self.assertFalse([w for _, _, w in ep.port_sites(main) if w.endswith("(the hook site %s)" % s.name)])
        at = ENTRY[s.name] + s.signature_offset
        hits, _ = self.run_on(entry(main, word_at(at, NOP)), main=main)
        self.assertEqual(hits, {})

    def test_the_site_would_not_resolve(self):
        """why the file is refused: nx2/hooks.py patch_clashes, the lift's own check, names the site for each such write"""
        code = bytes(self.raw.image[:SIZE - 0x1000])
        for prefix in ("wide.", "camera.lens", "jitter."):
            off, _, s = self.at(prefix)
            writes = [[o, b] for o, b in sorted(word_at(off, NOP).items())]
            clashes = hooks.patch_clashes(BID, code, 0, [writes])
            self.assertIn(s.name, [site for _, site, _ in clashes], prefix)


if __name__ == "__main__":
    unittest.main()
