"""The Grass distance row and reach stay at the game's value while larger lists are disabled, including for saved settings and
the environment override. The programs grass_words changes are the three that pick and draw the short grass blades and the one that
thins the main grass by distance.
Nothing runs; no game or GPU.

    python -I -B tests/test_grass_distance.py
"""
from pathlib import Path
import re
import unittest

VK = Path(__file__).resolve().parents[1] / "gpu" / "vk"
MENU = (VK / "menu" / "grass.cpp").read_text(encoding="utf-8")
DRAW = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
HEADER = (VK / "vk_menu.h").read_text(encoding="utf-8")


class GrassDistance(unittest.TestCase):
    def test_row_labels_and_reaches_agree(self):
        row = re.search(r'\.key = "grass_distance",.*?\.value = &opts\.grass_distance,\s*\.lo = (\d+), \.hi = (\d+),.*?tx_grass_distance\(v\)', MENU, re.S)
        self.assertTrue(row, "no Grass distance row")
        lo, hi = int(row.group(1)), int(row.group(2))
        labels = re.search(r'const char\* tx_grass_distance\(int v\) \{\s*static const char\* t\[\] = \{([^}]*)\}', MENU)
        self.assertTrue(labels)
        n_labels = len(re.findall(r'"[^"]*"', labels.group(1)))
        self.assertEqual(lo, 0)
        self.assertEqual(hi + 1, n_labels)
        self.assertEqual(hi, 0, "larger distances need safe enlarged lists")
        self.assertRegex(DRAW, r'float grass_reach\(\) \{\s*return 1\.0f;\s*\}')
        default = int(re.search(r'int grass_distance = (\d+);', HEADER).group(1))
        self.assertEqual(default, 0, "default to the game's reach until measured")

    def test_the_programs(self):
        body = re.search(r'int grass_words\(.*?\n\}', DRAW, re.S).group(0)
        keys = set(re.findall(r'case 0x([0-9a-f]{16})ull', body))
        self.assertEqual(keys, {"383a566958350efe", "43ec86f35fd937b9", "8a8304edb7bdf4bf", "d5a9475f2790532e"})


if __name__ == "__main__":
    unittest.main()
