"""The settings page's table (docs/user/graphics-and-controls.md, which the website publishes) has a line for every row of
the Insert menu's Graphics, Audio, Gameplay, Controls and NFC tabs, in the menu's order.

The rows are the menu system mod's layout (game/mods/menu/src/layout.ts TABS, #2434 f: the area mods' settings by
their labels, its links and its own lines, in its order) and the lines are the page's
"| Tab | Option | Choices | Default |" table. Restart and Quit are actions with no choice to list; the
Controls page's two rows have lines of their own among the Controls tab's; the Motion page's rows are on the Motion
line, the Graphics tab's section titles have none, and the Debug tab's lines at the table's end are left out. The system
mods' settings (GAME_ROWS: the CRT filter, the HUD, Colour vision, Shadow resolution, Steady sun shadows, Field of view,
Text, Skip title, Walk, Sprint, Area name banner) are placed by their own declarations, not the layout: their lines are
checked to be the system mods' (their labels in game/mods), and left out of the order check.

    python -I -B tests/test_settings_table.py
"""
import os
from functools import lru_cache
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import re  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, os.path.join(ROOT, "scripts"))   # (devtools.mod_manifest: a mod's mod.toml or mod.json)
from devtools import mod_manifest  # noqa: E402
PAGE = (ROOT / "docs" / "user" / "graphics-and-controls.md").read_text(encoding="utf-8")
ACTIONS = {"Restart", "Quit"}
# (the system mods' settings on the four tabs, by their labels: each placed by its declaration, menu_places.tsv)
GAME_ROWS = {"CRT filter", "CRT lines", "Ultrawide menus", "HUD layout", "Hearts and magic horizontal",
             "Hearts and magic vertical", "Hearts and magic size", "Action and item buttons horizontal",
             "Action and item buttons vertical", "Action and item buttons size", "Minimap horizontal", "Minimap vertical",
             "Minimap size", "Reset HUD placement", "Colour vision correction", "Shadow resolution", "Steady sun shadows",
             "Field of view", "Text speed", "Text size", "Skip title screen", "Skip opening", "Walk mode",
             "Walk speed", "Sprint", "Area name banner"}

PAGES = {"GRAPHICS": "graphics", "AUDIO": "audio", "GAMEPLAY": "gameplay", "CONTROLS": "controls", "PAGE": "controls_page",
         "NFC": "nfc", "DEBUG": "debug"}
# (a line of the menu mod's own, no setting: its label)
OWN = {"microphone_level": "Microphone level"}


@lru_cache(maxsize=None)
def built():
    """{page: [(heading, label)]}: the menu system mod's layout (game/mods/menu/src/layout.ts TABS), each setting by its
    declaration's label (GAME_ROWS, the system mods' settings placed by their own declarations, left out)"""
    decls = {}
    for folder in sorted((ROOT / "game" / "mods").iterdir()):
        if (folder / "mod.toml").exists() or (folder / "mod.json").exists():
            for s in mod_manifest.read(folder).get("settings", []):
                # (the Controls page's grid of bindings has its own lines; GAME_ROWS are checked apart)
                if s.get("type") != "binding" and s.get("label") not in GAME_ROWS:
                    decls[s["id"]] = s
    text = (ROOT / "game" / "mods" / "menu" / "src" / "layout.ts").read_text(encoding="utf-8")
    text = text[text.index("export const TABS"):]
    out = {}
    for m in re.finditer(r'\{ key: "(\w+)", label: "[^"]*", entries: \[(.*?)\] \}', text, re.S):
        items = []
        for e in re.finditer(r'\{ heading: "\w+", label: "([^"]+)"[^}]*\}|\{ link: "\w+", opens: "\w+", label: "([^"]+)"[^}]*\}'
                             r'|\{ own: "(\w+)" \}|"([\w:-]+)"', m.group(2)):
            if e.group(1):
                items.append((True, e.group(1)))
            elif e.group(2):
                items.append((False, e.group(2)))
            elif e.group(3):
                items.append((False, OWN.get(e.group(3), e.group(3))))
            elif e.group(4) in decls:
                items.append((False, decls[e.group(4)]["label"]))
        out[m.group(1)] = items
    return out


def headings():
    return [label for items in built().values() for heading, label in items if heading]


def menu_rows(tabs="GRAPHICS|AUDIO|GAMEPLAY|CONTROLS|PAGE|NFC"):
    """(tab, label) of the tabs' rows, each tab's in the menu's order, the tabs as named"""
    return [(tab, label) for tab in tabs.split("|") for heading, label in built().get(PAGES[tab], []) if not heading]


def table_lines(include_debug=False, game=False):
    """The table's lines (cells), the system mods' settings' (GAME_ROWS) only with game"""
    start = PAGE.index("| Tab | Option | Choices | Default |")
    lines = PAGE[start:PAGE.index("\n\n", start)].split("\n")[2:]
    rows = [[cell.strip() for cell in line.strip().strip("|").split("|")] for line in lines]
    if not game:   # (no tab's first line, which names the tab, is one of them)
        rows = [cells for cells in rows if cells[1] not in GAME_ROWS]
    debug = next((i for i, cells in enumerate(rows) if cells[0] == "Debug"), len(rows))
    return rows if include_debug else rows[:debug]   # (the Debug tab's lines end the table: its Developer rows, not checked here)


class SettingsTableTests(unittest.TestCase):
    def test_the_tables_are_found(self):
        self.assertGreater(len(menu_rows()), 40)
        self.assertGreater(len(table_lines()), 40)
        self.assertIn(("GRAPHICS", "Quality preset"), menu_rows())
        self.assertIn("Resolution and upscaling", headings())

    def test_every_row_of_the_four_tabs_has_a_line(self):
        listed = {cells[1] for cells in table_lines()}
        missing = [name for _, name in menu_rows() if name not in listed and name not in ACTIONS]
        self.assertEqual(missing, [], "menu rows with no line in the settings page's table")

    def test_every_line_is_a_row_the_menu_has(self):
        rows = {name for _, name in menu_rows()}
        gone = [cells[1] for cells in table_lines() if cells[1] not in rows]
        self.assertEqual(gone, [], "lines in the settings page's table for rows the menu no longer has")

    def test_the_lines_keep_the_menus_order(self):
        page = {name for _, name in menu_rows("PAGE")}   # (the Controls page's rows: listed with the Controls tab's)
        order = [name for _, name in menu_rows("GRAPHICS|AUDIO|GAMEPLAY|CONTROLS|NFC") if name not in ACTIONS and name not in page]
        listed = [cells[1] for cells in table_lines() if cells[1] not in page]
        self.assertEqual(listed, order)

    def test_the_system_mods_settings_have_their_lines(self):
        listed = {cells[1] for cells in table_lines(game=True)}
        self.assertEqual(sorted(GAME_ROWS - listed), [], "system mods' settings with no line in the settings page's table")
        shown = {name for _, name in menu_rows()}
        self.assertEqual(sorted(GAME_ROWS & shown), [], "rows the renderer describes itself, listed as the game's")

    def test_damage_taken_is_listed_in_debug_player(self):
        tab = ""
        found = []
        for cells in table_lines(include_debug=True):
            tab = cells[0] or tab
            if "Damage taken" in cells[1]:
                found.append((tab, cells[1], cells[3]))
        self.assertEqual(found, [("Debug", "Player: Damage taken", "Normal")])
        # (the damage system mod's setting, drawn from the game side: its declaration places it on the Debug tab, under
        # Heart protection, and the renderer describes no row of it)
        mod = mod_manifest.read(ROOT / "game" / "mods" / "damage")
        setting = next(s for s in mod["settings"] if s["label"] == "Damage taken")
        self.assertEqual((setting["place"]["tab"], setting["place"].get("after")), ("debug", "heart_protection"))
        self.assertEqual(setting["options"][setting["default"]], "Normal")
        for tab in ("DEBUG", "GAMEPLAY"):
            self.assertNotIn((tab, "Damage taken"), menu_rows(tab))

    def test_every_line_has_its_four_cells_and_a_default(self):
        for cells in table_lines():
            with self.subTest(option=cells[1]):
                self.assertEqual(len(cells), 4)
                self.assertTrue(cells[2])
                self.assertTrue(cells[3] or cells[1] in ("Motion", "Controller speaker", "Controls", "Bug report", "Tap tag", "Remove tag",
                                          "Scan tag on controller", "Compare ReShade Preset",
                                          "Rescan ReShade presets", "Microphone level"))  # actions and the meter have no default


if __name__ == "__main__":
    unittest.main()
