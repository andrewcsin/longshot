"""A setting that no Quality preset sets leaves the preset alone when it changes.

The game's settings (game/crates/longshot-game settings_now.rs) turn the Quality preset to Custom when a saved setting
without presetExempt changes. That is right for the settings a preset sets (engine_rules.rs PRESET_KEYS: the
resolution, the filter, sharpness, frame pacing, game speed, the profile; and the Shadow resolution and memory budget
it sets beside them) and wrong for the others: changing Anisotropic filtering or Reflex said Custom although every row
the preset sets was still the preset's. Read the area mods' declarations (tests/area_settings.py) and engine_rules.rs's
preset columns and check that the two agree. No game or GPU is needed.

    python -I -B tests/test_preset_exempt.py
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import settings  # noqa: E402

# Settings no preset sets that still turn the preset to Custom, with the reason
NOT_EXEMPT = {
    "dlss": "another Upscaler moves Render resolution to its own steps (snap_render): the preset's resolution may not hold",
}


def main():
    rules = (ROOT / "game/crates/longshot-game/src/engine_rules.rs").read_text(encoding="utf-8")
    keys = re.search(r"pub const PRESET_KEYS: \[&str; \d+\] =\s*\[([^\]]*)\]", rules)
    shadow = re.search(r'pub const SHADOW_RESOLUTION: \(&str, i32\) = \("(\w+)"', rules)
    if not keys or not shadow or 'out.push(("memory_budget", p.clamp(0, 5)));' not in rules:
        raise SystemExit("FAIL: engine_rules.rs: PRESET_KEYS, SHADOW_RESOLUTION or Custom's memory_budget not as this check reads them")
    set_by_preset = set(re.findall(r'"(\w+)"', keys.group(1))) | {shadow.group(1), "memory_budget", "quality_preset"}
    if not {"resolution", "frame_pacing", "game_speed", "handheld_profile"} <= set_by_preset:
        raise SystemExit("FAIL: the settings a preset sets were not found (%s)" % sorted(set_by_preset))
    now = (ROOT / "game/crates/longshot-game/src/settings_now.rs").read_text(encoding="utf-8")
    if 'd.store == Store::Options && !d.preset_exempt) && int("quality_preset") != 0' not in now:
        raise SystemExit("FAIL: settings_now.rs no longer turns the preset to Custom by a setting's presetExempt")
    decls = settings()
    stale = [k for k in NOT_EXEMPT if k not in decls]
    if stale:
        raise SystemExit("FAIL: NOT_EXEMPT names a setting no area mod declares: " + ", ".join(stale))
    wrong, n = [], 0
    for key, (area, s) in sorted(decls.items()):
        if s.get("store") != "options":
            continue
        n += 1
        exempt = bool(s.get("presetExempt"))
        wanted = key not in set_by_preset and key not in NOT_EXEMPT
        if exempt != wanted:
            wrong.append("%s (%s): presetExempt %s, wanted %s" % (key, area, exempt, wanted))
    if n < 30:
        raise SystemExit("FAIL: read only %d saved settings: has the declarations' shape changed?" % n)
    if wrong:
        raise SystemExit("FAIL: settings whose presetExempt does not match the presets:\n  " + "\n  ".join(wrong))
    print("PASS: %d settings checked: those no preset sets (%s) leave the Quality preset alone" %
          (n, ", ".join(sorted(set_by_preset))))


if __name__ == "__main__":
    main()
