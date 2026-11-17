"""The Grass distance row (gpu/vk/menu/detail.cpp) and the reach it gives (gpu/vk/vk_draw.cpp grass_reach) agree: as many
choices on the row as labels in tx_grass_distance and reaches in grass_reach's table, Game's the first at 1x, the default
(vk_menu.h) one of them; and the programs grass_words changes are the three that pick and draw the short grass blades and the one that
thins the main grass by distance.
Nothing runs; no game or GPU.

    python -I -B tests/test_grass_distance.py
"""
from pathlib import Path
import re
import unittest

VK = Path(__file__).resolve().parents[1] / "gpu" / "vk"
MENU = (VK / "menu" / "detail.cpp").read_text(encoding="utf-8")
DRAW = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
HEADER = (VK / "vk_menu.h").read_text(encoding="utf-8")


class GrassDistance(unittest.TestCase):
    def test_row_labels_and_reaches_agree(self):
        row = re.search(r'\.row\(\{\.key = "grass_distance",\s*\.label = "Grass distance",'
                        r'.*?\.value = &opts\.grass_distance,\s*\.lo = (\d+),\s*\.hi = (\d+),'
                        r'.*?\.text = \[\]\(int v\) \{ return std::string\(tx_grass_distance\(v\)\); \}', MENU, re.S)
        self.assertTrue(row, "no Grass distance row")
        lo, hi = int(row.group(1)), int(row.group(2))
        labels = re.search(r'const char\* tx_grass_distance\(int v\) \{\s*static const char\* t\[\] = \{([^}]*)\}', MENU)
        reaches = re.search(r'float grass_reach\(\) \{.*?static const float times\[\] = \{([^}]*)\}', DRAW, re.S)
        self.assertTrue(labels and reaches)
        n_labels = len(re.findall(r'"[^"]*"', labels.group(1)))
        times = [float(x.strip().rstrip("f")) for x in reaches.group(1).split(",")]
        self.assertEqual(lo, 0)
        self.assertEqual(hi + 1, n_labels)
        self.assertEqual(hi + 1, len(times))
        self.assertEqual(times[0], 1.0, "Game's is the game's own reach")
        self.assertEqual(times, sorted(times))
        default = int(re.search(r'int grass_distance = (\d+);', HEADER).group(1))
        self.assertTrue(lo <= default <= hi)

    def test_the_programs(self):
        body = re.search(r'int grass_words\(.*?\n\}', DRAW, re.S).group(0)
        keys = set(re.findall(r'case 0x([0-9a-f]{16})ull', body))
        self.assertEqual(keys, {"383a566958350efe", "43ec86f35fd937b9", "8a8304edb7bdf4bf", "d5a9475f2790532e"})


if __name__ == "__main__":
    unittest.main()
