"""Quality presets preserve the player's frame-generation choice (#2434 f: the game's presets, the renderer's appliers).

A preset sets the game's settings by engine_rules.rs preset_lines (the Upscaler, then PRESET_KEYS: the resolution, the
filter, sharpness, frame pacing, game speed, the profile, and memory_budget): Frame generation, its multiplier, who
makes the frames and the Game frame rate cap are none of them and are presetExempt, so a preset leaves them and a change
of them leaves the preset (tests/test_preset_exempt.py checks every row so; engine_rules.rs's tests and
settings_now::tests::a_preset_chosen_in_the_game_sets_its_rows_and_a_row_changed_makes_it_custom run the presets).
The Game frame rate cap keeps its saved key, frame_rate_cap, whatever its label. Only the Upscaler, Render resolution
and DLSS model reset the temporal upscaler's failures when they change (gpu/vk/menu/upscaler.cpp's applier), not a
preset's other rows or frame generation. That the multiplier stops at DLSS FG's top is tests/test_framegen_dlss_cap.py's.
No game or GPU is needed.

    python -I -B tests/test_framegen_preset.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import setting  # noqa: E402

FRAMEGEN = ("frame_generation", "frame_generation_multiplier", "frame_generation_by", "frame_rate_cap")


def fail(why):
    raise SystemExit("FAIL: " + why)


def main():
    rules = (ROOT / "game/crates/longshot-game/src/engine_rules.rs").read_text(encoding="utf-8")
    keys = re.search(r"pub const PRESET_KEYS: \[&str; \d+\] =\s*\[([^\]]*)\]", rules)
    if not keys:
        fail("engine_rules.rs: no PRESET_KEYS")
    preset = set(re.findall(r'"(\w+)"', keys.group(1)))
    lines = rules[rules.index("pub fn preset_lines("):rules.index("pub const SHADOW_RESOLUTION")]
    for key in FRAMEGEN:
        decl = setting(key)
        if not decl or not decl.get("presetExempt") or decl.get("restart"):
            fail("%s is not a row a preset leaves alone, at once" % key)
        if key in preset or '"%s"' % key in lines:
            fail("a Quality preset sets %s" % key)
    if setting("frame_rate_cap").get("label") != "Game frame rate cap":
        fail("the game frame rate cap row is not saved as frame_rate_cap")
    up = (ROOT / "gpu/vk/menu/upscaler.cpp").read_text(encoding="utf-8")
    applier = up[up.index('MENU_SETTINGS(upscaler, "dlss", "dlss_model", "fsr4_model", "resolution") {'):]
    applier = applier[:applier.index("\n}\n")]
    if applier.count("temporal_reset_failure();") != 3:
        fail("upscaler.cpp: the Upscaler, DLSS model and Render resolution do not each reset the temporal failures")
    others = [p for p in (ROOT / "gpu/vk/menu").glob("*.cpp") if p.name != "upscaler.cpp"]
    if any("temporal_reset_failure" in p.read_text(encoding="utf-8") for p in others):
        fail("another row resets the temporal failures (a preset's or frame generation's)")
    print("PASS: presets leave frame generation and the frame rate cap; only the scaling rows reset temporal failures")


if __name__ == "__main__":
    main()
