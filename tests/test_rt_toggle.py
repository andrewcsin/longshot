"""The live Ray tracing: show switch (gpu/vk/rt_toggle.h, the Graphics tab's row, the F8 key): its rules built as C++ and run
(tests/test_rt_toggle.cpp), that each part asks it (the mask part writes nothing into the light mask while it is hidden, global
illumination and reflections take their "off" path), that nothing runs without a Ray tracing row on (hidden() is false with no
part on, the key does nothing), that the row is not saved and is On at every start, that the key is read as the menu's keys are
and cannot be bound, and that the row and key are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_toggle.py [--cxx g++]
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

    # 1. the rules, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_toggle.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_toggle.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_toggle.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_toggle.cpp failed:\n" + r.stderr + r.stdout)

    header = (VK / "rt_toggle.h").read_text(encoding="utf-8")
    need("inline bool hidden(int parts, int shown) { return parts != 0 && shown == 0; }" in header,
         "hidden() must be false with no part on (the switch costs nothing then)")

    # 2. each part asks the state, with the row's value and the parts on
    mask = (VK / "vk_rt_mask.cpp").read_text(encoding="utf-8")
    run_pass = function(mask, "void run_pass(")
    at = run_pass.index("hidden(mode(), opts.rt_shown)")
    need(at < run_pass.index("make_pipes()") and at < run_pass.index("make_image("),
         "the mask part must leave the light mask alone before it makes or records any pass")
    hidden_block = function(run_pass[at:], "{")
    need("scene_tlas(cmd)" in hidden_block, "the top level keeps being built while the game's own picture is shown")
    need("sun_eye[0]" in hidden_block, "the sun gate must take the return as a camera cut")
    need("changed(opts.rt_shown)" in function(mask, "void mask_present()") and "vk: rt: shown" in mask, "the change is logged")
    gi = (VK / "vk_rt_gi.cpp").read_text(encoding="utf-8")
    need("bool off() { return tune().off || hidden(mode(), opts.rt_shown); }" in gi, "gi: off() is the control file's off or hidden")
    need(gi.count("!off() && compute(cmd, k)") == 2 and "!tune().off &&" not in gi, "gi: both places that run the passes ask off()")
    refl = (VK / "vk_rt_refl.cpp").read_text(encoding="utf-8")
    need("bool off() { return tune().off || hidden(mode(), opts.rt_shown); }" in refl, "refl: off() is the control file's off or hidden")
    need("off() ? 0 : prepare(" in refl and 'if (off()) return (void)(k.capture_why' in refl and "tune().off" not in refl.replace("return tune().off ||", ""),
         "refl: the frame's set and the capture ask off(): no lit draw traces, every lookup is the game's")
    lamps = (VK / "vk_rt_lamps.cpp").read_text(encoding="utf-8")
    need("bool off() { return tune().off || hidden(mode(), opts.rt_shown); }" in lamps, "lamps: off() is the control file's off or hidden")
    need("!off() && prepare(cmd, k) > 0" in lamps and "tune().off" not in lamps.replace("return tune().off ||", ""),
         "lamps: the frame's set asks off(): hidden, no lit draw traces and every lamp's answer is 1 (the block's eye.w stays 0)")
    need("shown" not in function(lamps, "uint32_t lamps_patch_fragment("), "lamps: the patched modules do not depend on the state: it is live")
    need("shown" not in function(refl, "uint32_t refl_patch_fragment(") and "rt_shown" not in function(gi, "bool gi_patch_fragment("),
         "the patched modules do not depend on the state: it is live, in a run started without a control file")

    # 3. the row: not saved, On at every start, not a restart row; the key: read as the menu's keys, a free key, never bindable
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    h = (VK / "vk_menu.h").read_text(encoding="utf-8")
    need("int rt_shown = 1;" in h, "opts.rt_shown starts On")
    row = re.search(r'\{TAB_GRAPHICS, "Ray tracing: show", &opts\.rt_shown, 0, 1, 1, tx_onoff,.*?, nullptr, (\w+), (\w+)\}', menu, re.S)
    need(row and row.group(1) == "false" and row.group(2) == "true", "the row is Off/On, applied at once, preset-exempt")
    rows = menu[menu.index("Row rows[] = {"):]
    need(rows.index('"Reflections: max roughness"') < rows.index('"Ray tracing: show"') < rows.index('"GPU and memory"'),
         "the row follows the Ray tracing rows")
    need("r.value != &opts.rt_shown" in function(menu, "void save() {"), "the row is not saved: it is On at every start")
    tick = function(menu, "void menu_tick() {")
    need(re.search(r"VK_END,\s*//[^\n]*\n\s*VK_F8,\s*//[^\n]*\n\s*VK_F7,\s*//", tick) and "K_N = 22" in tick, "F8 is read with the menu's keys (F7, the view key's, after it)")
    need("rt::flipped(rt::mode(), opts.rt_shown)" in tick and "if (rt::mode()) logf" in tick, "the key flips the row only with a part on")
    need("if (c != VK_F8 && c != VK_F7 && c != VK_F6 && c != VK_F5 && c != VK_F4)" in function(menu, "const std::vector<int>& bindable_keys()"), "F8 cannot be bound to a game button (nor F7, the view key)")
    for path in (ROOT / "gpu" / "vk" / "vk_replay.cpp", ROOT / "host" / "display.c"):
        need("VK_F8" not in path.read_text(encoding="utf-8", errors="replace"), "F8 is used by " + path.name)

    # 4. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    readme = (ROOT / "README.md").read_text(encoding="utf-8")
    need("Ray tracing: show" in doc and "F8" in doc and "vk: rt: shown" in doc, "docs/ray-tracing.md: the row, the key and the log line")
    need("| | Ray tracing: show |" in readme and "F8" in readme, "README.md: the option table's line and the key")
    print("ok: test_rt_toggle")


if __name__ == "__main__":
    main()
