"""The live Ray tracing: lantern light row (gpu/vk/rt_emitter_gain.h, the Graphics tab's row, the F5 and F6 keys): its step arithmetic built as C++ and run
(tests/test_rt_emitter_gain.cpp), that the gain is applied when the lights are given to the passes and is not in a stored light, that the row is not saved and starts at
RX_VK_RT_EMITTER_GAIN's nearest step, that the keys are read as the menu's keys are and cannot be bound, that each change is logged, and that the row, keys and switch
are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_emitter_gain.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def function(text, marker):
    start = text.index(marker)
    depth = 0
    for at in range(text.index("{", start), len(text)):
        depth += text[at] == "{"
        depth -= text[at] == "}"
        if depth == 0:
            return text[start:at + 1]
    raise SystemExit("unterminated: " + marker)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the steps, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_emitter_gain.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_emitter_gain.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_emitter_gain.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_emitter_gain.cpp failed:\n" + r.stderr + r.stdout)

    # 2. the gain is applied in the pass's list, to a copy; the lights are made at gain 1
    part = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    policy = (VK / "rt_emitters_policy.h").read_text(encoding="utf-8")
    tuning = function(part, "const rt_emitters::Tuning& tuning()")
    need("* t.gain" not in policy and "kMinColour *" not in policy, "no light is made with a gain: the switch's is the row's start")
    frame = function(part, "void grid_frame(")
    grid = (VK / "rt_light_grid.h").read_text(encoding="utf-8")
    need("S.book.update(eligible, gain_of(opts.rt_emitter_gain), dt);" in frame, "grid_frame feeds the light grid the row's gain")
    need('logf("vk: rt emitters: gain now %s", gain_text(opts.rt_emitter_gain))' in frame and "gain_changed(opts.rt_emitter_gain)" in frame, "grid_frame logs a change of the gain")
    need("rt_emitters::apply_gain(e, gain * entries_[i].fade);" in grid and "inline void apply_gain(Emitter& e, float gain)" in policy,
         "the grid's lights have the gain (and the fade) on their colour, on copies, in the lights' words only")
    need("float start_gain()" in (VK / "vk_rt_emitters.h").read_text(encoding="utf-8") and '"RX_VK_RT_EMITTER_GAIN"' in part and "return tuning().gain;" in function(part, "float start_gain()"),
         "RX_VK_RT_EMITTER_GAIN is the row's start")

    # 3. the row: not saved, the start's nearest step, not a restart row; the keys: read as the menu's keys, free, never bindable
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    h = (VK / "vk_menu.h").read_text(encoding="utf-8")
    gain = (VK / "rt_emitter_gain.h").read_text(encoding="utf-8")
    mid = re.search(r"kGainMid = (\d+);", gain)
    default = re.search(r"kGainDefaultStep = kGainMid - (\d+);", gain)
    need(mid and default and re.search(r"int rt_emitter_gain = %d;" % (int(mid.group(1)) - int(default.group(1))), h), "opts.rt_emitter_gain starts at the default step (x0.0859)")
    need("float gain = 0.0858993459f;" in policy and "2026-11-16" in policy, "the switch's default is 1.25^-11, with where it comes from")
    row = re.search(r'\{TAB_GRAPHICS, "Ray tracing: lantern light", &opts\.rt_emitter_gain, 0, rt::kGainSteps, 1, tx_rt_gain,.*?, nullptr, (\w+), (\w+)\}', menu, re.S)
    need(row and row.group(1) == "false" and row.group(2) == "true", "the row is applied at once, preset-exempt")
    rows = menu[menu.index("Row rows[] = {"):]
    need(rows.index('"Ray tracing: view"') < rows.index('"Ray tracing: lantern light"') < rows.index('"GPU and memory"'), "the row follows the Ray tracing rows")
    need("return rt::gain_text(v);" in function(menu, "const char* tx_rt_gain("), "the row's text is the gain's")
    need("r.value != &opts.rt_emitter_gain" in function(menu, "void save() {"), "the row is not saved: every start is the switch's step")
    need("opts.rt_emitter_gain = rt::step_of(rt::emitters::start_gain());" in function(menu, "void menu_init() {"), "the start takes RX_VK_RT_EMITTER_GAIN's nearest step")
    tick = function(menu, "void menu_tick() {")
    need(re.search(r"VK_F7,\s*//[^\n]*\n\s*VK_F5,\s*//[^\n]*\n\s*VK_F6\};", tick) and "K_N = 21" in tick, "F5 and F6 are read with the menu's keys, after F7")
    need("opts.rt_emitter_gain = rt::gain_stepped(opts.rt_emitter_gain, press[19] ? -1 : 1);" in tick and "if (rt::lights_on())" in tick, "the keys step the row, with the lamp list read")
    need("c != VK_F6 && c != VK_F5" in function(menu, "const std::vector<int>& bindable_keys()"), "F5 and F6 cannot be bound to a game button")
    for path in (ROOT / "gpu" / "vk" / "vk_replay.cpp", ROOT / "host" / "display.c"):
        text = path.read_text(encoding="utf-8", errors="replace")
        need("VK_F5" not in text and "VK_F6" not in text, "F5 or F6 is used by " + path.name)

    # 4. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    need("Ray tracing: lantern light" in doc and "F5" in doc and "F6" in doc and "vk: rt emitters: gain now" in doc and "RX_VK_RT_EMITTER_GAIN" in doc,
         "docs/ray-tracing.md: the row, the keys, the log line and the switch")
    need("| | Ray tracing: lantern light |" in readme and "F5" in readme and "F6" in readme, "README.md: the option table's line and the keys")
    print("ok: test_rt_emitter_gain")


if __name__ == "__main__":
    main()
