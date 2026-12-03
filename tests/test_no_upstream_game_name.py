"""No file of the tree names the upstream port's game: the renderer, the host and the game side came from a port of
another Switch 2 game, and its names (the title, its initials as a word or an identifier's part) were made neutral.
Comments say "the upstream port" and "the upstream game"; the renamed identifiers are in gpu/PROVENANCE.md's table.
The words are spelled in pieces below so this file does not name them.

The exceptions are the few places that must name it, each with its reason (ALLOWED_FILES, ALLOWED_SPANS).

    python -I -B tests/test_no_upstream_game_name.py
"""
from pathlib import Path
import re
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from test_no_game_title import tracked  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]

_T, _I = "Mar" "io\\s*Ka" "rt", "mk" "w"
NAME = re.compile(r"(?i:" + _T + r")|(?i:" + _I + r")")

# Whole files that name it, and why.
ALLOWED_FILES = {
    "host/PROVENANCE.md": "where the host's parts came from, and the upstream's own file names",
    "gpu/PROVENANCE.md": "where the renderer's parts came from, and the table of the names renamed",
}

# Spans allowed anywhere: names that are not ours to change.
ALLOWED_SPANS = re.compile("|".join((
    _I + r"-recomp",                  # the upstream project's name, in the credits and the lineage
    _I + r"_vk_pipelines",            # the pipeline cache's old files, on players' disks (layout.rs moves them)
    r'"' + _I + r'_vk"',              # the renderer threads' old prefix, in profiling captures made before the rename
    r"GONE\(HOS_" + _I.upper() + r"_INTERVAL\b",   # the switch gone: kept so a run that still sets it is told
)))


def hits(rel, text):
    text = ALLOWED_SPANS.sub("", text)
    return ["%s:%d: %s" % (rel, text.count("\n", 0, m.start()) + 1, m.group(0)) for m in NAME.finditer(text)]


class NoUpstreamGameName(unittest.TestCase):
    def test_pattern(self):
        for text in ("Mar" "io Kart", "mar" "iokart", "MK" "W", "mk" "wvk_init", "Mk" "wVkHost", "hos_" "mk" "w_pacer",
                     "host/" "mk" "w_glue.c"):
            self.assertTrue(hits("x", text), text)
        for text in ("Mario", "the upstream game", "lsvk_init", "LsVkHost", "mk" "w-recomp", "mk" "w_vk_pipelines.bin"):
            self.assertFalse(hits("x", text), text)

    def test_no_file_names_it(self):
        files = tracked()
        self.assertGreater(len(files), 1000)
        found = []
        for rel in files:
            found += hits(rel, rel)
            if rel in ALLOWED_FILES:
                continue
            try:
                text = (ROOT / rel).read_text(encoding="utf-8")
            except (UnicodeDecodeError, OSError):
                continue
            found += hits(rel, text)
        self.assertEqual(found, [], "say \"the upstream port\" or \"the upstream game\" (or use the renamed names in "
                                    "gpu/PROVENANCE.md), or add an exception with its reason")

    def test_allowed_files_exist(self):
        self.assertEqual([f for f in ALLOWED_FILES if not (ROOT / f).is_file()], [])


if __name__ == "__main__":
    unittest.main()
