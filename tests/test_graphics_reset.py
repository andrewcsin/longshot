"""The Graphics tab's Reset to defaults (#1117): every Graphics row back as a new install starts on this PC.

"Default" is what a first start gives, not Options{} alone: a first start puts the Quality preset on Auto (this PC), which
chooses the scaling rows for the card (menu_auto_for_gpu), and the Output resolution at the screen's size where it is
smaller than the game's (menu_init). Options{} alone would give a small card the full-size picture: a GTX 1050 lost the
device at the first scene that way (Discord 2026-11-10). So graphics_reset must take the same steps and switches as a first
start, the Output resolution through the same function as menu_init, and leave the other tabs alone. As the tab's first
row it is pressed twice, as Restart and Quit, and the tab still opens on the Quality preset. The source is read from
gpu/vk/vk_menu.cpp and gpu/vk/menu_i18n.h; nothing runs.

    python -I -B tests/test_graphics_reset.py
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
MENU = (ROOT / "gpu" / "vk" / "vk_menu.cpp").read_text(encoding="utf-8")
I18N = (ROOT / "gpu" / "vk" / "menu_i18n.h").read_text(encoding="utf-8")


def function(marker):
    """A function's text, from its signature to its closing brace"""
    start = MENU.index(marker)
    depth = 0
    for at in range(MENU.index("{", start), len(MENU)):
        depth += MENU[at] == "{"
        depth -= MENU[at] == "}"
        if depth == 0:
            return MENU[start:at + 1]
    raise AssertionError("unterminated: " + marker)


def code(text):
    """text without its // comments, so a check reads what runs"""
    return re.sub(r"//[^\n]*", "", text)


def graphics_rows():
    table = MENU[MENU.index("Row rows[] = {"):]
    table = table[:table.index("\n};")]
    return re.findall(r'\n    \{TAB_GRAPHICS, "([^"]+)", ([^,]+),', table)


class GraphicsResetTests(unittest.TestCase):
    def setUp(self):
        self.reset = code(function("void graphics_reset() {"))

    def test_the_row_is_the_tabs_first_and_an_action(self):
        rows = graphics_rows()
        self.assertEqual(rows[0], ("Reset to defaults", "nullptr"))
        self.assertEqual(rows[1][0], "Quality preset")

    def test_the_tab_opens_on_the_quality_preset(self):
        # (the first row is Reset to defaults: one press of A on opening the menu must not be one step from it)
        self.assertRegex(MENU, r"\nint tab_selected\[TAB_FPS_DEV \+ 1\] = \{1\};")
        self.assertIn("TAB_GRAPHICS = 0,", MENU)

    def test_it_takes_two_presses(self):
        self.assertIn("bool confirms_row(const Row& r) { return &r == &rows[kRestartRow] || &r == &rows[kQuitRow] || "
                      "is_reset_row(r); }", MENU)
        tick = code(MENU[MENU.index("const bool confirm_selected = confirms_row(r);"):])
        first, second = tick.index("pending = &r, changed = true;"), tick.index("graphics_reset();")
        self.assertLess(first, second, "the first press only marks the row pending")
        self.assertIn("} else if (is_reset_row(r)) {", tick[first:second])
        self.assertEqual(MENU.count("graphics_reset();"), 1, "graphics_reset runs from the second press only")
        # (the prompts, full menu and compact bar, say Confirm on the second press as for Restart and Quit)
        self.assertEqual(MENU.count("const bool confirms = confirms_row("), 2)

    def test_only_the_graphics_rows_change(self):
        self.assertIn("if (r.tab != TAB_GRAPHICS || !r.value || at < (const char*)&opts || at >= (const char*)(&opts + 1)) "
                      "continue;", self.reset)
        self.assertIn("static const Options defaults{};", self.reset)
        self.assertIn("env_release(r.value);", self.reset)   # (the menu's from now on, as a preset's rows)
        for other in ("TAB_AUDIO", "TAB_GAMEPLAY", "TAB_CONTROLS", "TAB_DEBUG", "host->bind("):
            self.assertNotIn(other, self.reset)

    def test_this_pcs_screen_and_card_stay(self):
        # (a reset for a game that runs badly: not out of fullscreen, onto another monitor, off the HDR levels set for the
        # display, or back to a GPU Auto chose wrong)
        keeps = code(function("bool reset_keeps(const int* value) {"))
        kept = set(re.findall(r"value == &(\w+(?:\.\w+)?)", keeps))
        self.assertEqual(kept, {"opts.fullscreen", "monitor_pick", "opts.gpu_device", "opts.hdr", "opts.hdr_white",
                                "opts.hdr_peak", "opts.hdr_contrast", "opts.hdr_tonemap"})
        loop = self.reset[:self.reset.index("env_release(r.value);")]
        self.assertIn("if (reset_keeps(r.value)) continue;", loop)
        for untouched in ("monitor_chosen", "monitor_pick", "gpu_saved_card", "gpu_card_missing", "opts.fullscreen",
                          "opts.gpu_device", "opts.hdr"):
            self.assertNotIn(untouched, self.reset)
        # (every HDR row of the tab is kept: one added later must be added there too)
        hdr_rows = {value for name, value in graphics_rows() if name.startswith("HDR") and value != "nullptr"}
        self.assertTrue(hdr_rows and all(v.lstrip("&") in kept for v in hdr_rows), hdr_rows)
        help_text = MENU[MENU.index('{TAB_GRAPHICS, "Reset to defaults"'):MENU.index('{TAB_GRAPHICS, "Quality preset"')]
        self.assertIn("Fullscreen, the monitor, HDR and the GPU device stay as you set them.", re.sub(r'"\s*\n\s*"', "", help_text))

    def test_the_preset_is_a_first_starts(self):
        auto = code(function("void menu_auto_for_gpu("))
        init = code(function("void menu_init() {"))
        # (the same switches as a first start: RX_VK_AUTO_PRESET=0 keeps the defaults, RX_VK_LOW_SPEC is Minimum, lighter)
        self.assertIn('!env_int("RX_VK_AUTO_PRESET", 1) || env_on("RX_VK_LOW_SPEC")', auto)
        self.assertIn('env_on("RX_VK_LOW_SPEC")', init)
        low = self.reset.index('if (env_on("RX_VK_LOW_SPEC")) {')
        on_auto = self.reset.index('} else if (env_int("RX_VK_AUTO_PRESET", 1) && auto_choice.tier >= 1) {')
        self.assertLess(low, on_auto)
        self.assertIn("apply_preset(1);\n        opts.upscale = 0, opts.sharpness = 0;", self.reset[low:on_auto])
        self.assertIn("apply_auto();", self.reset[on_auto:])
        self.assertIn("opts.budget = defaults.budget;", self.reset)

    def test_the_output_resolution_is_a_new_installs(self):
        # (one function for both, so a first start and a reset never part)
        self.assertIn("Out new_install_output() {", MENU)
        self.assertIn("hos_output_default(sw, sh, &w, &h);", code(function("Out new_install_output() {")))
        self.assertIn("const Out o = new_install_output();", code(function("void menu_init() {")))
        self.assertIn("new_install_output()", self.reset)
        # (through Custom output size's own apply: the Aspect ratio's shapes and the restart's slots kept in step, the
        # Aspect ratio at the monitor's shape, ultrawide=1's)
        self.assertIn("opts.ultrawide = aspect_monitor_value();", self.reset)
        self.assertLess(self.reset.index("opts.ultrawide = aspect_monitor_value();"), self.reset.index("output_field_apply()"))
        self.assertIn("if (r.value == &opts.output_res || r.value == &opts.ultrawide) continue;", self.reset)

    def test_it_applies_and_is_kept(self):
        self.assertIn("samplers_changed();", self.reset)
        self.assertIn("temporal_reset_failure();", self.reset)
        note, saved = self.reset.index("restart_state.note(now);"), self.reset.rindex("save();")
        self.assertLess(note, saved, "the restart rows noted before the save, as set_row does")

    def test_its_cell_and_close(self):
        cell = code(function("void row_value_cell("))
        pending = cell.index('else if (pending == &r) choice_cell(c, va, vb, "Press again to confirm"')
        own = cell.index('else if (is_reset_row(r)) choice_cell(c, va, vb, graphics_reset_done ? "Done" : "Apply"')
        self.assertLess(pending, own, "the second press's text first")
        self.assertIn("graphics_reset_done = false;", MENU[MENU.index("if (!now_open) {"):])

    def test_its_words_are_translated(self):
        tables = re.findall(r"inline constexpr Entry (k\w+)\[\] = \{\n(.*?)\n\};", I18N, re.S)
        self.assertGreaterEqual(len(tables), 13)
        row = MENU[MENU.index('{TAB_GRAPHICS, "Reset to defaults"'):MENU.index('{TAB_GRAPHICS, "Quality preset"')]
        help_text = re.findall(r'"((?:[^"\\]|\\.)*)"', re.sub(r'"\s*\n\s*"', "", row))[-1]   # (its help, joined)
        self.assertTrue(help_text.startswith("Puts the Graphics rows back"), help_text)
        for name, body in tables:
            for text in ("Reset to defaults", "Press again to confirm", "Apply", "Done", "Confirm", help_text):
                with self.subTest(table=name, text=text):
                    self.assertIn('    {"%s", "' % text, body)


if __name__ == "__main__":
    unittest.main()
