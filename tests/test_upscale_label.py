"""The Insert menu's upscale label stays inside its three names, and RX_VK_UPSCALE stays inside the row.

#2434 f: the row is system/graphics' declaration (Off, Catmull-Rom, Lanczos: the menu shows a value past them as no
choice of its own), the renderer's display module takes it held to 0..2, and RX_VK_UPSCALE is the game's switch layer,
held to the row's range as the options file's line is: settings_now::tests::the_environments_values_reach_the_snapshot_and_are_never_saved
runs RX_VK_UPSCALE=9 to 2.

    python -I -B tests/test_upscale_label.py
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from area_settings import setting  # noqa: E402


def main():
    row = setting("upscaling")
    if not row or row.get("options") != ["Off", "Catmull-Rom", "Lanczos"]:
        raise SystemExit("FAIL: the upscale row is not Off, Catmull-Rom and Lanczos")
    display = (ROOT / "gpu/vk/menu/display.cpp").read_text(encoding="utf-8")
    if "take_setting(opts.upscale, now.upscaling, 0, 2);" not in display:
        raise SystemExit("FAIL: the renderer does not hold the upscale row to its three values")
    rules = (ROOT / "game/crates/longshot-game/src/engine_rules.rs").read_text(encoding="utf-8")
    now = (ROOT / "game/crates/longshot-game/src/settings_now.rs").read_text(encoding="utf-8")
    if 'put("upscaling", crate::options_store::atoi(&e).to_string());' not in rules or \
            '"RX_VK_UPSCALE" => Some("9".to_owned()),' not in now:
        raise SystemExit("FAIL: RX_VK_UPSCALE is not the game's switch, held to the row's range")
    print("PASS: the upscale row's three names; RX_VK_UPSCALE held to them")


if __name__ == "__main__":
    main()
