"""Two mods' ExeFS patches that write one place differently (nx2/exefs_patches.py, overlaps): the file lower in the list
wins, also where it writes the game's own byte, and the build's log and both files' notes say where.

Modelled on a real case: two HUD mods put a stub at 0x83c66700-0x83c66778, inside the range a character mod's patch writes
(0x83c66660-0x83c6685c). Here, on a made-up main (no game bytes; the FakeNso of tests/test_exefs_patches.py: .text
0x0-0x1800, padding to .rodata at 0x2000, .data with a MOD0 at 0x2800, a RELATIVE word at 0x2c00):
  - "Characters" writes 0x1900-0x1afb, "HUD" writes 0x19a0-0x1a17 differently: lower in the list, HUD's 120 bytes are
    used; both notes and one log line name the place; the other way round, the character mod's are used;
  - the same bytes from both: nothing to say;
  - a lower file that writes the game's own byte back over a higher file's change: the game's byte is used (before
    this, Main.classify left that byte out of the lower file's writes and the higher file's byte stayed);
  - an "empty" file (every byte the game's) that puts bytes back is code now;
  - a file that is off, another version's, or a byte into a relocated word: no clash;
  - many places: the note names the first three and counts the rest; a byte both write alike does not split a place;
  - collect() over mods folders with mods.json's order: the notes reach exefs_patches.txt.

python -I -B tests/test_exefs_overlaps.py
"""
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import mods_build  # noqa: E402  (write_lists: mods.json and its trust file, where acceptance is read)
import exefs_patches as ep  # noqa: E402
from test_exefs_patches import BID, FakeNso  # noqa: E402

CS = range(0x1900, 0x1afc)      # (the character mod's patch)
HUD = range(0x19a0, 0x1a18)     # (a HUD mod's stub inside it: 120 bytes)


def entry(mod, writes, name=None, on=True, main=None):
    """A file entry as collect() makes it, and its writes as written: (entry, {offset: byte})"""
    main = main or ep.Main(FakeNso())
    kind, note, keep = main.classify(writes) if on else ("off", "", {})
    return ({"mod": mod, "file": name or BID.upper() + ".ips", "hash": "0", "kind": kind, "note": note, "on": on,
             "writes": [[o, keep[o]] for o in sorted(keep)]}, writes if on else None)


def run(*entries):
    main = ep.Main(FakeNso())
    files = [e for e, _ in entries]
    lines = []
    found = ep.overlaps(main, files, [w for _, w in entries], log=lines.append)
    return files, found, lines


def applied(files):
    n = FakeNso()
    with tempfile.TemporaryDirectory(prefix="exefs-overlaps-") as tmp:
        path = os.path.join(tmp, "p.json")
        with open(path, "w", encoding="utf-8") as o:
            json.dump(files, o)
        ep.apply([n], path, log=lambda *_: None)
    return n.image


class Overlaps(unittest.TestCase):
    def test_the_lower_file_wins_and_both_are_told(self):
        files, found, lines = run(entry("Characters", {o: 0xC5 for o in CS}), entry("HUD", {o: 0x4D for o in HUD}))
        self.assertEqual([(i, j, len(offs)) for i, j, offs in found], [(0, 1, 120)])
        self.assertEqual(files[0]["note"], "120 of its bytes are taken by HUD lower in the list (main+19A0-1A17)")
        self.assertEqual(files[1]["note"],
                         "120 of its bytes are written differently by Characters higher in the list; this one's are used "
                         "(main+19A0-1A17)")
        self.assertEqual(lines, ["exefs: Characters/exefs/%s.ips and HUD/exefs/%s.ips write 120 bytes differently "
                                 "(main+19A0-1A17): the lower one's are used, HUD" % (BID.upper(), BID.upper())])
        image = applied(files)
        self.assertEqual((image[0x1900], image[0x19a0], image[0x1a17], image[0x1a18]), (0xC5, 0x4D, 0x4D, 0xC5))

    def test_the_other_way_round(self):
        files, found, _ = run(entry("HUD", {o: 0x4D for o in HUD}), entry("Characters", {o: 0xC5 for o in CS}))
        self.assertEqual(files[0]["note"], "120 of its bytes are taken by Characters lower in the list (main+19A0-1A17)")
        image = applied(files)
        self.assertEqual(image[0x19a0], 0xC5)

    def test_the_same_bytes_say_nothing(self):
        files, found, lines = run(entry("A", {o: 0xC5 for o in CS}), entry("B", {o: 0xC5 for o in HUD}))
        self.assertEqual((found, lines, files[0]["note"], files[1]["note"]), ([], [], "", ""))

    def test_the_games_own_byte_back(self):
        """FakeNso's main has 1F 20 03 D5 at 0x100: A changes it, B (lower) writes the game's bytes back"""
        a = entry("A", {0x100: 0, 0x101: 0, 0x102: 0x80, 0x103: 0xd2})
        b = entry("B", {0x100: 0x1f, 0x101: 0x20, 0x102: 0x03, 0x103: 0xd5, 0x104: 7})
        self.assertEqual(b[0]["writes"], [[0x104, 7]])           # (Main.classify leaves the game's bytes out)
        before = applied([a[0], b[0]])
        self.assertEqual(bytes(before[0x100:0x104]), b"\x00\x00\x80\xd2")   # (the fault: A's bytes stayed)
        files, found, _ = run(a, b)
        self.assertEqual(len(found[0][2]), 4)
        self.assertEqual(bytes(applied(files)[0x100:0x104]), b"\x1f\x20\x03\xd5")
        self.assertIn("4 of its bytes are taken by B", files[0]["note"])

    def test_an_empty_file_that_puts_bytes_back(self):
        a = entry("A", {0x100: 0})
        b = entry("B", {0x100: 0x1f})
        self.assertEqual(b[0]["kind"], "empty")
        files, found, _ = run(a, b)
        self.assertEqual((files[1]["kind"], files[1]["writes"]), ("code", [[0x100, 0x1f]]))
        self.assertEqual(applied(files)[0x100], 0x1f)

    def test_what_does_not_clash(self):
        on = entry("A", {o: 0xC5 for o in HUD})
        files, found, _ = run(on, entry("Off", {o: 0x4D for o in HUD}, on=False))
        self.assertEqual(found, [])
        other = ({"mod": "Other", "file": "x.ips", "hash": "0", "kind": "other", "note": "", "on": True, "writes": []}, None)
        self.assertEqual(run(on, other)[1], [])
        # (a relocated word's byte: left out of the writes, so it takes nothing)
        files, found, _ = run(entry("A", {0x2c00: 5, 0x2f00: 1}), entry("B", {0x2c00: 6}))
        self.assertEqual(found, [])

    def test_many_places(self):
        a = entry("A", {o: 1 for o in range(0x1900, 0x1a00)})
        b = entry("B", {o: 2 for k in range(5) for o in range(0x1900 + 0x20 * k, 0x1904 + 0x20 * k)})
        files, found, _ = run(a, b)
        self.assertEqual(files[0]["note"], "20 of its bytes are taken by B lower in the list (main+1900-1903, main+1920-1923, "
                                           "main+1940-1943 and 2 more places)")

    def test_a_byte_written_alike_does_not_split_a_place(self):
        b = {o: 2 for o in range(0x1900, 0x1908)}
        b[0x1903] = 1                                           # (as A has it)
        files, found, _ = run(entry("A", {o: 1 for o in range(0x1900, 0x1a00)}), entry("B", b))
        self.assertEqual(files[0]["note"], "7 of its bytes are taken by B lower in the list (main+1900-1907)")

    def test_a_switch_and_a_mod_built_in_for_good(self):
        """the built-in file's line says which switch it meets and on which side (host/mods.c switch_order): over when it
        is lower in the list (its bytes win), under when it is higher; two switches or two built-in files: nothing"""
        for first, second, side in (("S", "N", "over"), ("N", "S", "under")):
            a, b = entry(first, {0x1900: 1}), entry(second, {0x1900: 2})
            for e, _ in (a, b):
                e["switch"] = 4 if e["mod"] == "S" else None
            files, found, _ = run(a, b)
            fixed = next(f for f in files if f["mod"] == "N")
            self.assertEqual((fixed["order"], "order" in next(f for f in files if f["mod"] == "S")), ([[side, 4]], False))
            with tempfile.TemporaryDirectory(prefix="exefs-overlaps-") as tmp:
                ep.write_list(files, os.path.join(tmp, "list.txt"), log=lambda *_: None)
                text = open(os.path.join(tmp, "list.txt"), encoding="utf-8").read()
            self.assertIn("N\t%s.ips\t0\tcode+%s4\t" % (BID.upper(), side), text)
            self.assertIn("S\t%s.ips\t0\tcode+switch4\t" % BID.upper(), text)
        a, b = entry("A", {0x1900: 1}), entry("B", {0x1900: 2})
        a[0]["switch"], b[0]["switch"] = 1, 2
        files, _, _ = run(a, b)
        self.assertFalse(any("order" in f for f in files))
        files, _, _ = run(entry("A", {0x1900: 1}), entry("B", {0x1900: 2}))
        self.assertFalse(any("order" in f for f in files))

    def test_two_files_of_one_mod(self):
        files, _, _ = run(entry("M", {0x1900: 1}, name="a.pchtxt"), entry("M", {0x1900: 2}, name="b.pchtxt"))
        self.assertEqual(files[0]["note"], "1 of its bytes is taken by b.pchtxt lower in the list (main+1900)")


class Collect(unittest.TestCase):
    def test_the_notes_reach_the_list(self):
        import kit  # noqa: F401  (a64-kit on the path, as collect has it)
        import nso2  # noqa: F401  (it wraps nso.Nso when collect imports it: first)
        import nso
        with tempfile.TemporaryDirectory(prefix="exefs-overlaps-") as tmp:
            for mod, rng, byte in (("Characters", CS, 0xC5), ("HUD", HUD, 0x4D)):
                os.makedirs(os.path.join(tmp, "mods", mod, "exefs"))
                text = "@nsobid-%s\n@enabled\n" % BID + "".join("%08X %02X\n" % (o + ep.NSO_HEADER, byte) for o in rng)
                with open(os.path.join(tmp, "mods", mod, "exefs", "p.pchtxt"), "w") as o:
                    o.write(text)
            mods_build.write_lists(os.path.join(tmp, "mods.json"), [   # (the character mod lower: it wins; both accepted)
                {"id": "local/" + m, "enabled": True, "accepted": ep.code_hash(os.path.join(tmp, "mods", m))}
                for m in ("HUD", "Characters")])
            real, nso.Nso = nso.Nso, lambda _path: FakeNso()
            try:
                lines = []
                files = ep.collect(os.path.join(tmp, "exefs"), tmp, log=lines.append)
            finally:
                nso.Nso = real
            listing = os.path.join(tmp, "exefs_patches.txt")
            ep.write_list(files, listing)
            text = open(listing, encoding="utf-8").read()
        self.assertEqual([f["mod"] for f in files], ["HUD", "Characters"])
        self.assertIn("HUD\tp.pchtxt\t", text)
        # (both mods are switched at a start, nx2/exefs_switch.py: the list has each file's switch, and the note says when it holds.
        # The switches are numbered by the first byte each writes, not by the list: Characters (0x1900) is 0, HUD (0x19a0) 1)
        self.assertIn("\tcode+switch1\t120 of its bytes are taken by Characters lower in the list while that mod is on "
                      "(main+19A0-1A17)\n", text)
        self.assertTrue(lines[-1].endswith("the lower one's are used, Characters"), lines[-1])


if __name__ == "__main__":
    unittest.main()
