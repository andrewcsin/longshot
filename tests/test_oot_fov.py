"""Field of view's hook site and its wiring, game-free: the site camera.lens (after the camera update's load of its
vertical angle, game/sites/sites.toml) is in the supported build's table at its place, with its words; game/sites.def
gives it a slot; the core installs its engine callback there (game/crates/oot/src/engine.rs: the mods' cameras at the
game's angle) and the Field of view system mod handles it (game/mods/fov, its manifest's sites); the setting keeps the
Insert menu row's key, range and old option id (51), so longshot_options.ini and input movies read the same.

The lens itself (the percentage, the bounds, camera zero's gameplay view, events, broken links, the register written
only when it changes) is tested in Rust: game/crates/oot/src/sysmods/fov.rs and game/mods/fov. This file was the C's
check too (tests/fixtures/oot_fov.c, compiled with the site's hook); that C and #2411's hos_oot_fov export are gone, and
their cases are the Rust tests' (sysmods::fov's world tests).

python -I -B tests/test_oot_fov.py
"""
import json
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from sitecheck import host_sites, site  # noqa: E402


# (the angle load, the half-angle's multiply and the projection angle's store, as main's nx2/oot_fov.py checked them)
WORDS = (0xbd413e60, 0x1e210808, 0xbd00a280)


def lens():
    return site("camera.lens", "f_804e48c0", "after", 0xa38)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


class FieldOfViewTests(unittest.TestCase):
    def test_site(self):
        x = lens()
        self.assertEqual(x.signature_offset, x.offset, "camera.lens's signature does not start at the angle's load")
        self.assertEqual([w for w, _ in x.signature], list(WORDS))
        self.assertTrue(all(m == 0xffffffff for _, m in x.signature))
        self.assertEqual(host_sites().get(x.ident), "camera.lens", "game/sites.def has no slot for camera.lens")
        self.assertIn('HOS_SITE_ENGINE(camera_lens, "camera.lens",', read("game/sites.def"))

    def test_the_core_and_the_mod_are_on_the_site(self):
        engine = read("game/crates/oot/src/engine.rs")
        self.assertRegex(engine, r'rust\("camera\.lens", on_camera_lens\)', "the core's callback is not installed on camera.lens")
        self.assertIn("crate::sysmods::fov::lens(cx.guest(), crate::sysmods::fov::row_now())", engine,
                      "the core's lens is not the row the mod hands down (100 % without it)")
        fov = read("game/mods/fov/src/lib.rs")
        self.assertIn('pub const LENS: &str = "camera.lens";', fov)
        manifest = json.loads(read("game/mods/fov/mod.json"))
        self.assertEqual(manifest["sites"], ["camera.lens"], "the Field of view mod does not name camera.lens among its sites")
        self.assertIn("oot::sysmods::fov::lens(g, settings::percent(row))", fov)
        self.assertIn("oot::sysmods::fov::with_row(", fov, "the mod hands its row down the chain")
        oot = read("game/crates/oot/src/lib.rs")
        self.assertNotRegex(oot, r"pub mod fov;|no_mangle", "oot exports nothing: #2411's hos_oot_fov is gone")
        self.assertFalse((ROOT / "game/crates/oot/src/fov.rs").exists())

    def test_the_setting_keeps_the_rows_key_range_and_id(self):
        s = read("game/mods/fov/src/settings.rs")
        self.assertIn('pub const FIELD_OF_VIEW: &str = "field_of_view";', s)
        self.assertIn("pub const ORIGINAL: i64 = 100;", s)
        (row,) = json.loads(read("game/mods/fov/mod.json"))["settings"]
        self.assertEqual((row["id"], row["type"], row["min"], row["max"], row["step"], row["default"]),
                         ("field_of_view", "slider", 50, 150, 5, 100))
        self.assertEqual((row["native"]["store"], row["native"]["legacyId"]), ("options", 51))
        frozen = read("tests/test_menu_ini_keys.py")
        self.assertTrue(re.search(r'"field_of_view"', frozen), "field_of_view is not in test_menu_ini_keys.py's FROZEN")


if __name__ == "__main__":
    result = unittest.TextTestRunner().run(unittest.defaultTestLoader.loadTestsFromTestCase(FieldOfViewTests))
    raise SystemExit(0 if result.wasSuccessful() else 1)
