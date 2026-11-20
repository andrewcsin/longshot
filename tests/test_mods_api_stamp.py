"""Game-free: the build stamps the script mods' API version into longshot_version.txt (mods_api=<major.minor>), which the
launcher reads to leave out mods this game would turn off (docs/dev/reference/mods.md, "What the build stamps for the launcher").

Checks that nx2/make_game.py's mods_api_version reads host/modapi/longshot_api.h's LSAPI_VERSION (and that it is the
schema's version, modapi/schema/api.toml), says None without the header, and that the stamp's writer writes the line
beside version= and source=.

Run with: python -I tests/test_mods_api_stamp.py
"""
import importlib.util
from pathlib import Path
import re
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "nx2" / "make_game.py"
spec = importlib.util.spec_from_file_location("make_game_mods_api_under_test", SOURCE)
make_game = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_game)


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


if __name__ == "__main__":
    unittest.main()
