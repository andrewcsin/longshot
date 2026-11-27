"""Compile and run the Quality preset Auto (this PC)'s rules (gpu/vk/auto_settings.h; no game/GPU), and check that the menu and
the renderer still use them: the preset row reaches Auto, a first start starts on it, and the hardware is read once the window is
known.

python -I -B tests/test_auto_settings.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]
import sys  # noqa: E402
sys.path.insert(0, str(ROOT / "tests"))
from menu_model_fixture import menu_sources  # noqa: E402
from area_settings import setting  # noqa: E402


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit(where + " no longer has: " + needle)


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_source():
    menu = menu_sources(ROOT)   # (vk_menu.cpp and its modules, their rows as table lines, #1633)
    # (#2434 f: the row is system/graphics' declaration, Auto (this PC) its last choice)
    preset = setting("quality_preset")
    if not preset or preset.get("options", [])[-1:] != ["Auto (this PC)"] or len(preset["options"]) != 7:
        raise SystemExit("system/graphics: the Quality preset row does not end in Auto (this PC), its seventh")
    need("vk_menu.cpp", menu, ["if (first) opts.preset = kAutoPreset;",
                               "::auto_settings::choose(hw)", "if (fp == auto_for)",
                               # (the renderer's own lines, auto_for, auto_tuned and auto_steps, handed to the game, which
                               # writes them: settings_now.rs below)
                               "own_lines.auto_for = auto_for, own_lines.auto_tuned = auto_tuned;",
                               "own_lines.auto_steps = auto_for ? auto_tuning.steps : 0",
                               # (the measured tuning in play: from the replay's windows, finished once for this PC, its steps
                               # kept across restarts)
                               "::auto_settings::tune(tuning,", 'if (!strcmp(line, "auto_steps"))',
                               # (the hardware changed, or Auto chosen on the row: all of its rows)
                               "auto_chosen();   // (the hardware changed", "apply_auto();   // (chosen on the row"])
    now = (ROOT / "game/crates/longshot-game/src/settings_now.rs").read_text(encoding="utf-8")
    need("settings_now.rs", now, ['out.push(("auto_for", format!("{:016x}", s.auto_for)));',
                                  'out.push(("auto_tuned", format!("{:016x}", s.auto_tuned)));', 'out.push(("auto_steps",'])
    need("vk_menu.h", (ROOT / "gpu/vk/vk_menu.h").read_text(encoding="utf-8"), ["constexpr int kAutoPreset = 6;"])
    if "constexpr int kAutoPreset" in menu:
        raise SystemExit("vk_menu.cpp defines kAutoPreset again: vk_menu.h has it")
    # (the upscaler set before the tier's rows: apply_preset snaps the Render resolution to it)
    auto = body(menu, "void apply_auto() {")
    if not auto.index("opts.dlss = c.upscaler;") < auto.index("apply_preset(c.tier);"):
        raise SystemExit("apply_auto: opts.dlss must be set before apply_preset")
    # (Auto never sets the Output resolution: host/hos_main.c reads it at boot, before the card is known, so a size chosen here
    # only applied at the next start, and a new install's first close of the menu asked to restart for it)
    if "output_res" in auto or "output_w" in (ROOT / "gpu/vk/auto_settings.h").read_text(encoding="utf-8"):
        raise SystemExit("apply_auto: Auto sets the Output resolution (a new install's first menu close asks to restart)")
    if "auto_output" in menu or "auto_output" in now:
        raise SystemExit("auto_output= is written again (Auto sets no Output resolution)")
    # (the CPU holding the frame rate ends the tuning for this run only: no auto_tuned for it)
    tune = body(menu, "void menu_auto_tune(double gpu_ms, double draws, double fps) {")
    need("menu_auto_tune", tune, ["::auto_settings::resolution_for(c, ur::engine(u), v,"])
    cpu = tune[tune.index("verdict == ::auto_settings::CPU_BOUND) {"):]
    cpu = cpu[:cpu.index("} else {")]
    if "auto_tuned" in cpu or "return;" not in cpu:
        raise SystemExit("menu_auto_tune: the CPU-bound verdict must end this run's tuning without auto_tuned")
    # (the tiers' own Render resolution in auto_settings.h is apply_preset's)
    preset = body(menu, "void apply_preset(int p) {")
    own = {int(n): int(r) for n, r in re.findall(r"case (\d): //[^\n]*\n\s*opts\.resolution = (\d);", preset)}
    rules = (ROOT / "gpu/vk/auto_settings.h").read_text(encoding="utf-8")
    table = re.search(r"constexpr int kTierResolution\[\] = \{([^}]*)\};", rules)
    if not table or len(own) != 5:
        raise SystemExit("auto_settings.h kTierResolution or apply_preset's cases not found")
    values = [int(x) for x in table.group(1).split(",")]
    if any(values[p] != own[p] for p in own):
        raise SystemExit("auto_settings.h kTierResolution %s is not apply_preset's %s" % (values, own))
    # (#2434 d: a preset chosen through the game, the bridge or a mod, runs the game's copy of these rules: longshot-game
    # engine_rules.rs preset_lines, the Upscaler first and never the Output resolution, its tests run them; Auto's tier
    # and choice from the renderer's capabilities)
    rules_rs = (ROOT / "game/crates/longshot-game/src/engine_rules.rs").read_text(encoding="utf-8")
    lines = body(rules_rs, "pub fn preset_lines(")
    need("engine_rules.rs preset_lines", lines, ['let mut out = vec![("dlss", auto.upscaler)];', "if auto.tier < 1 || auto.tier > 5 {"])
    if "output_res" in lines:
        raise SystemExit("engine_rules.rs preset_lines: a preset sets the Output resolution (a first menu close asks to restart)")
    main = (ROOT / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    need("vk_main.cpp", main, ["auto_profile();   // (the Quality preset Auto (this PC)", "menu_auto_for_gpu(p, hw);",
                               "hw.mesh_native = dev.mesh_capable;", "hw.mesh_as_compute = dev.mesh_capable && !dev.mesh_shader;"])
    # (the card's mesh shaders from its feature query, before the Mesh shaders mode turns them off for this run)
    if not main.index("dev.mesh_capable = m.meshShader && m.taskShader;") < main.index(
            "if (mesh_mode_used == 2) dev.mesh_shader = false;"):
        raise SystemExit("vk_main.cpp: dev.mesh_capable must be read before the Mesh shaders mode is applied")
    need("vk_replay.cpp", (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8"), ["menu_auto_tune(gpu_ms, draws, 120.0 / secs);"])
    api = (ROOT / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    need("vk_api.h", api, ["#define MKWVK_WINDOW_VERSION 3", "void (*desktop_size)(void *window, int *width, int *height);"])
    host = (ROOT / "host/posix/display_sdl.c").read_text(encoding="utf-8")
    need("host/posix/display_sdl.c", host, ["refresh_mhz, desktop_size};"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="auto-settings-") as tmp:
        exe = Path(tmp) / "auto-settings"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_auto_settings.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
