"""The Debug tab's Progress row and page are wired into the Insert menu (gpu/vk/vk_menu.cpp): the row has the next free tool
number and a place in the tab's order and groups, every table indexed by tool number has an entry for it, Enter on it opens the
page, the page has its drawing, its keys and its mouse, the host's three calls are the editor's FlagIO, the API version is bumped
for them, and the settings page (docs/user/graphics-and-controls.md) lists the row. The page's navigation itself runs in tests/test_progress_page.py. Nothing runs here.

    python -I -B tests/test_progress_menu.py
"""
from pathlib import Path
import re
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MENU = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
API = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
PAGE = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")


def tool_rows():
    """Row::cheat of every Debug tab tool row, from the table"""
    rows = between(MENU, "Row rows[] = {", "constexpr int kCoreRows")   # (the core's own table, #1633: the tools' panel rows stay there)
    found = []
    for row in re.split(r"\n    \{TAB_", rows)[1:]:   # (a row per piece: its help text has commas and semicolons)
        m = re.match(r'DEBUG, "[^"]+", nullptr, 0, 0, 0, nullptr,.*, false, true, (\d+)\}', row, re.S)
        if m:
            found.append(int(m.group(1)))
    return sorted(found)


class ProgressMenuTests(unittest.TestCase):
    def test_the_row_is_the_next_tool(self):
        tools = tool_rows()
        self.assertEqual(tools, list(range(len(tools))), "the tool numbers are not 0..n-1 once each: %s" % tools)
        self.assertEqual(len(tools), int(re.search(r"constexpr int kCheatRows = (\d+);", MENU).group(1)))
        self.assertIn(12, tools)
        self.assertRegex(MENU, r'(?s)\{TAB_DEBUG, "Progress", nullptr, 0, 0, 0, nullptr,\s*"[^}]*?nullptr, false, true, 12\}')

    def test_the_tables_by_tool_number_have_the_entry(self):
        n = int(re.search(r"constexpr int kCheatRows = (\d+);", MENU).group(1))
        for fn in ("cheat_confirm", "cheat_button_text"):
            body = block(MENU, "const char* %s(int i)" % fn)
            items = re.findall(r'"[^"]*"|nullptr', re.search(r"= \{([^;]*)\};", body).group(1))
            self.assertEqual(len(items), n, "%s has %d entries for %d tools" % (fn, len(items), n))
        self.assertIn('"Edit progress"', MENU)

    def test_the_order_and_groups_hold_it_once(self):
        order = [int(v) for v in re.search(r"debug_tools_order\[\] = \{([^}]*)\}", MENU).group(1).split(",")]
        self.assertEqual(order.count(12), 1)
        # (Inventory item and Change quantity, 5 and 6, are not shown: the Inventory page edits every amount)
        rows = int(re.search(r"constexpr int kCheatRows = (\d+);", MENU).group(1))   # (a later tool row is one more in the order, not a failure here)
        self.assertEqual(sorted(v for v in order if v >= 0), [v for v in range(rows) if v not in (5, 6)])
        groups = re.findall(r'\{"([^"]+)", (\d+), (\d+)\}', re.search(r"debug_groups\[\] = \{([^;]*)\};", MENU).group(1))
        self.assertEqual(groups[0][1], "0")
        self.assertEqual(groups[-1][2], str(len(order)), "the last group must end at the order's end")
        for (_, _, end), (_, start, _) in zip(groups, groups[1:]):
            self.assertEqual(end, start, "the groups do not follow one another")
        self.assertLess(order.index(10), order.index(12), "Progress comes after Inventory")
        self.assertEqual(order.index(12) - order.index(10), 1)

    def test_enter_opens_the_page_and_the_page_is_wired(self):
        press = block(MENU, "void cheat_press(int i, const bool* press, bool& changed)")
        self.assertIn("if (press[7] && i == 12) open_progress(), changed = true;", press)
        opened = block(MENU, "void open_progress()")
        for text in ("std::make_unique<progress::Editor>(&progress_flags)", "host->romfs_dir", "progress_editor->start(", "progress_page.open();", "page = 6;"):
            self.assertIn(text, opened)
        self.assertIn("else if (page == 6 && progress_editor) draw_progress(k);", MENU)
        tick = between(MENU, "} else if (open_now.load() && page == 6 && progress_editor) {", "} else if (open_now.load() && page == 3)")
        for text in ("progress_mouse(", "progress_page.press(*progress_editor, k, progress_visible)", "progress::Page::Next::Leave) page = 0",
                     "progress_editor->refresh(progress_page.path())"):
            self.assertIn(text, tick)
        # (the keys it takes: the arrows, back, confirm, the pages, home and end, the two tab keys)
        for key in ("k.up = press[1]", "k.down = press[2]", "k.left = press[3]", "k.right = press[4]", "k.back = press[5]", "k.confirm = press[7]",
                    "k.page_up = press[13]", "k.page_down = press[14]", "k.home = press[15]", "k.end = press[16]", "k.tab_left = tab_left"):
            self.assertIn(key, tick)

    def test_the_editor_reaches_the_game_through_the_hosts_three_calls(self):
        flags = block(MENU, "struct HostFlags : progress::FlagIO")
        for call in ("host->progress_read", "host->progress_apply", "host->progress_state"):
            self.assertIn(call, flags)
        host = block(API, "typedef struct MkwVkHost")
        self.assertIn("int (*progress_read)(const MkwVkFlag *flags, int n, int32_t *values);", host)
        self.assertIn("int (*progress_apply)(const MkwVkProgressOp *ops, int n);", host)
        self.assertIn("int (*progress_state)(int ticket);", host)
        self.assertGreaterEqual(int(re.search(r"#define MKWVK_API_VERSION (\d+)", API).group(1)), 28, "MkwVkHost grew: the version is bumped")

    def test_the_settings_page_lists_the_row(self):
        line = next(l for l in PAGE.splitlines() if l.startswith("| Debug | Debug tools |"))
        self.assertIn("Progress", line)


if __name__ == "__main__":
    unittest.main()
