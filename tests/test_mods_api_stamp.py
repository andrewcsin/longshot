"""Game-free: the build stamps the script mods' API version into longshot_version.txt (mods_api=<major.minor>), which the
launcher reads to leave out mods this game would turn off (docs/dev/reference/mods.md, "What the build stamps for the launcher").

Checks that nx2/make_game.py's mods_api_version reads host/modapi/longshot_api.h's LSAPI_VERSION (and that it is the
schema's version, modapi/schema/api.toml), says None without the header, and that the stamp's writer writes the line
beside version= and source=.

And the system mods' trust table (system_mods=<name>:<sha256>:<flags>,...): nx2/make_game.py's system_mods_trust reads
host/modapi/system_mods.h's rows (the table compiled into the game), says None without the header or with rows that are not
MODRT_SYSTEM_MODS of them, and [] for a table with none; each row's hash is the tree hash of the system mod's folder in the
checkout and of the folder the build installs (nx2/system_mods.py install), which is what the launcher checks; and the
stamp's writer writes the line after mods_switches=.

Run with: python -I tests/test_mods_api_stamp.py
"""
import importlib.util
import os
from pathlib import Path
import re
import tempfile
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "nx2" / "make_game.py"
spec = importlib.util.spec_from_file_location("make_game_mods_api_under_test", SOURCE)
make_game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_game)
sys.path.insert(0, str(ROOT / "nx2"))
import system_mods  # noqa: E402

HEADER = """#pragma once
#define MODRT_SYSTEM_MODS %d

static const ModRtSystemMod modrt_system_mods[MODRT_SYSTEM_MODS ? MODRT_SYSTEM_MODS : 1] = {
%s};
"""


class ModsApiStamp(unittest.TestCase):
    def test_the_header_s_version_is_the_schema_s(self):
        schema = (ROOT / "modapi" / "schema" / "api.toml").read_text(encoding="utf-8")
        want = re.search(r'^version = "(\d+\.\d+)"', schema, re.M).group(1)
        self.assertEqual(make_game.mods_api_version(), want)

    def test_a_header_of_another_version_and_none(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertIsNone(make_game.mods_api_version(d))
            (Path(d) / "host" / "modapi").mkdir(parents=True)
            (Path(d) / "host" / "modapi" / "longshot_api.h").write_text(
                '#pragma once\n#define LSAPI_VERSION "2.13"\n#define LSAPI_VERSION_MAJOR 2\n', encoding="utf-8")
            self.assertEqual(make_game.mods_api_version(d), "2.13")

    def test_the_stamp_writes_it_beside_version_and_source(self):
        text = SOURCE.read_text(encoding="utf-8")
        at = text.index('os.path.join(out, "longshot_version.txt")')
        block = text[at:at + 2500]
        self.assertLess(block.index('f.write("source=%s\\n"'), block.index('f.write("mods_api=%s\\n" % api)'))
        self.assertIn("api = mods_api_version()", block)


class SystemModsStamp(unittest.TestCase):
    def test_the_table_is_the_checkout_s_and_the_installed_folders(self):
        trust = make_game.system_mods_trust()
        mods = system_mods.system_mods(str(ROOT))
        self.assertEqual([r[0] for r in trust], [n for n, _ in mods])
        with tempfile.TemporaryDirectory() as out:
            system_mods.install(str(ROOT), out)
            for (name, digest, flags), (_, folder) in zip(trust, mods):
                self.assertEqual(digest, system_mods.tree_hash(folder), name)
                self.assertEqual(digest, system_mods.tree_hash(os.path.join(out, system_mods.INSTALLED, name)), name)
                self.assertIn(flags, range(16), name)
                self.assertFalse(flags & 4 and not flags & 1, "%s: required, and off" % name)
                # (8 is reserved, never reused: it was "with-presence", gone 2026-11-20)
                self.assertFalse(flags & 8, "%s: the reserved bit 8" % name)

    def test_a_header_of_two_none_and_a_broken_one(self):
        a, b = "a" * 64, "0123456789abcdef" * 4
        with tempfile.TemporaryDirectory() as d:
            self.assertIsNone(make_game.system_mods_trust(d))
            (Path(d) / "host" / "modapi").mkdir(parents=True)
            h = Path(d) / "host" / "modapi" / "system_mods.h"
            # (a row's last field, its "system"."legacySwitch" key or 0, is not the stamp's)
            h.write_text(HEADER % (2, '    {"mod-inspector", "%s", 1u, 0},   /* x */\n    {"z.y_x", "%s", 7u, "old_key"},\n'
                                   % (a, b)), encoding="utf-8")
            self.assertEqual(make_game.system_mods_trust(d), [("mod-inspector", a, 1), ("z.y_x", b, 7)])
            h.write_text(HEADER % (0, "    {0, 0, 0u, 0},\n"), encoding="utf-8")
            self.assertEqual(make_game.system_mods_trust(d), [])
            h.write_text(HEADER % (2, '    {"mod-inspector", "%s", 1u, 0},\n' % a), encoding="utf-8")
            self.assertIsNone(make_game.system_mods_trust(d), "a row the stamp cannot read")

    def test_the_stamp_writes_it_after_mods_switches(self):
        text = SOURCE.read_text(encoding="utf-8")
        at = text.index('os.path.join(out, "longshot_version.txt")')
        block = text[at:text.index("PHASES.part(", at)]
        line = 'f.write("system_mods=%s\\n" % ",".join("%s:%s:%d" % row for row in trust))'
        self.assertLess(block.index('f.write("mods_switches=%s\\n"'), block.index(line))
        self.assertIn("trust = system_mods_trust()", block)
        self.assertIn("if trust is not None:", block)


if __name__ == "__main__":
    unittest.main()
