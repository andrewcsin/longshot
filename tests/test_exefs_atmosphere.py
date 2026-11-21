"""A console pack's code patches in atmosphere/exefs_patches/<name>/ are built in (nx2/exefs_patches.py patch_set,
find_mods, patch_dir, patch_files, collect).

Atmosphere (and mod packs laid out for an SD card) keep code patches in atmosphere/exefs_patches/<name>/<build id>.ips,
not in a mod's exefs folder. A folder in an "exefs_patches" folder (any case) that holds .ips or .pchtxt files is now a
mod of its own, its patch files right in it, named by its path as any mod; host/mods.c finds it the same way
(tests/test_mods_sizes.py, Linux: the same tree, the same name, its files built in). Checked here, without the game:
  - pack/atmosphere/exefs_patches/fps (an .ips, a .pchtxt and a readme) is a mod beside an ordinary one, and its
    patch files are the two patches; a folder there without patch files, and patch files in a folder not named
    exefs_patches, are not mods; the name's case does not matter; '-' and '_' still switch a set off;
  - mods.json orders and switches it like any mod (its id local/<its path>);
  - collect() reads its files and builds them in (on a made-up main), and exefs_patches.txt has its line under its
    name, as host/mods.c looks it up.

python -I -B tests/test_exefs_atmosphere.py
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

SET = "pack/atmosphere/exefs_patches/fps"
IPS = b"PATCH" + bytes([0, 0x02, 0x00, 0, 4]) + b"\x00\x00\x80\xd2" + b"EOF"   # (main+0x100: mov x0, #0)


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class Atmosphere(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="exefs-atmosphere-")
        self.game = Path(self.tmp.name)
        mods = self.game / "mods"
        put(mods / SET / (BID.upper() + ".ips"), IPS)
        put(mods / SET / "more.pchtxt", ("@nsobid-%s\n@enabled\n00000300 0A000000\n" % BID).encode())
        put(mods / SET / "readme.txt", b"x")
        put(mods / "pack/atmosphere/exefs_patches/notes/readme.txt", b"no patch files: not a mod")
        put(mods / "other/patches/x" / (BID + ".ips"), IPS)              # (not in an exefs_patches folder)
        put(mods / "Upper/ATMOSPHERE/EXEFS_PATCHES/Cap" / (BID + ".ips"), IPS)
        put(mods / "pack/atmosphere/exefs_patches/_off" / (BID + ".ips"), IPS)
        put(mods / "plain/romfs/a.txt", b"x")
        self.mods = mods

    def tearDown(self):
        self.tmp.cleanup()

    def test_found_as_mods(self):
        found = ep.find_mods(str(self.mods))
        self.assertEqual([n for n, _ in found], ["Upper/ATMOSPHERE/EXEFS_PATCHES/Cap", SET, "plain"])
        path = dict(found)[SET]
        self.assertTrue(ep.patch_set(path))
        self.assertEqual(ep.patch_dir(path), path)
        self.assertEqual(ep.patch_files(path), [BID.upper() + ".ips", "more.pchtxt"])
        self.assertEqual(ep.patch_files(dict(found)["plain"]), [])
        self.assertFalse(ep.patch_set(str(self.mods / "pack/atmosphere/exefs_patches/notes")))
        self.assertFalse(ep.patch_set(str(self.mods / "other/patches/x")))

    def test_ordered_and_switched(self):
        state = self.game / "mods.json"
        state.write_text(json.dumps({"mods": [{"id": "local/plain", "enabled": True}, {"id": "local/" + SET, "enabled": False}]}),
                         encoding="utf-8")
        order = ep.ordered(ep.find_mods(str(self.mods)), str(state))
        self.assertEqual([(n, on) for n, _, on in order],
                         [("plain", True), (SET, False), ("Upper/ATMOSPHERE/EXEFS_PATCHES/Cap", True)])

    def test_built_in(self):
        import kit  # noqa: F401  (a64-kit on the path, as collect has it)
        import nso2  # noqa: F401  (it wraps nso.Nso when collect imports it: first)
        import nso
        # (the build takes a mod's code only as the player accepted it: a patch set's code is its patch files, in the folder
        # itself. Without its "accepted" in mods-trust.json it is left out, "unaccepted", as any mod with code)
        real, nso.Nso = nso.Nso, lambda _path: FakeNso()
        try:
            unasked = ep.collect(str(self.game / "exefs"), str(self.game), log=lambda *_: None)
            self.assertEqual({f["kind"] for f in unasked if f["mod"] == SET}, {"unaccepted"})
            self.assertTrue(ep.code_hash(str(self.mods / SET)).startswith("sha256:"))
            listed = [{"id": "local/" + n, "enabled": True, "accepted": ep.code_hash(p)} for n, p in ep.find_mods(str(self.mods))]
            mods_build.write_lists(self.game / "mods.json", listed)
            files = ep.collect(str(self.game / "exefs"), str(self.game), log=lambda *_: None)
        finally:
            nso.Nso = real
        mine = [f for f in files if f["mod"] == SET]
        self.assertEqual([(f["file"], f["kind"]) for f in mine], [(BID.upper() + ".ips", "code"), ("more.pchtxt", "code")])
        self.assertEqual(mine[0]["writes"], [[0x100, 0], [0x101, 0], [0x102, 0x80], [0x103, 0xd2]])
        self.assertEqual(mine[0]["hash"], "%08x" % ep.fnv32(IPS))
        listing = self.game / "exefs_patches.txt"
        ep.write_list(files, str(listing))
        # (the set is a mod with code: switched at a start, nx2/exefs_switch.py, and the list says which switch is its)
        self.assertRegex(listing.read_text(encoding="utf-8"), "%s\t%s.ips\t%08x\tcode\\+switch\\d+\t" % (SET, BID.upper(), ep.fnv32(IPS)))


if __name__ == "__main__":
    unittest.main()
