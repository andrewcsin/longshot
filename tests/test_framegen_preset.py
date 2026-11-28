"""Only the scaling rows reset the temporal upscaler's failures: the Upscaler, Render resolution and DLSS model
(gpu/vk/menu/upscaler.cpp's applier), not a Quality preset's other rows or frame generation. That presets leave frame
generation and the frame rate cap, and which rows are presetExempt, are engine_rules.rs's tests. No game or GPU is
needed.

    python -I -B tests/test_framegen_preset.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def fail(why):
    raise SystemExit("FAIL: " + why)


def main():
    up = (ROOT / "gpu/vk/menu/upscaler.cpp").read_text(encoding="utf-8")
    applier = up[up.index('MENU_SETTINGS(upscaler, "dlss", "dlss_model", "fsr4_model", "resolution") {'):]
    applier = applier[:applier.index("\n}\n")]
    if applier.count("temporal_reset_failure();") != 3:
        fail("upscaler.cpp: the Upscaler, DLSS model and Render resolution do not each reset the temporal failures")
    others = [p for p in (ROOT / "gpu/vk/menu").glob("*.cpp") if p.name != "upscaler.cpp"]
    if any("temporal_reset_failure" in p.read_text(encoding="utf-8") for p in others):
        fail("another row resets the temporal failures (a preset's or frame generation's)")
    print("PASS: only the scaling rows reset temporal failures")


if __name__ == "__main__":
    main()
