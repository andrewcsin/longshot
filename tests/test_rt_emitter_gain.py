"""The live Ray tracing: lantern light row (gpu/vk/rt_emitter_gain.h, the Graphics tab's row, the F5 and F6 keys): its step arithmetic built as C++ and run
(tests/test_rt_emitter_gain.cpp), that it is the lantern light look setting's arithmetic (the rest of the look settings' wiring is tests/test_rt_look.py's), that no light is made
with a gain and that the switch is documented. No game, GPU or Vulkan.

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

    # 2. the lantern light is the first look setting (rt_look.h): its steps are these, its default is the owner's x0.21, its switch is the old one
    policy = (VK / "rt_emitters_policy.h").read_text(encoding="utf-8")
    look = (VK / "rt_look.h").read_text(encoding="utf-8")
    gain = (VK / "rt_emitter_gain.h").read_text(encoding="utf-8")
    mid = re.search(r"kGainMid = (\d+);", gain)
    default = re.search(r"kGainDefaultStep = kGainMid - (\d+);", gain)
    need(mid and default, "rt_emitter_gain.h: the middle step and the default")
    lantern = re.search(r'\{"Lantern light", "lantern_light", "RX_VK_RT_EMITTER_GAIN", 0, (\d+), (\d+), kGeometric, 1\.25f, (\d+),', look)
    need(lantern and int(lantern.group(1)) == 2 * int(mid.group(1)) and int(lantern.group(3)) == int(mid.group(1)) and
         int(lantern.group(2)) == int(mid.group(1)) - int(default.group(1)), "the lantern light's steps, middle and default are the gain header's (x0.21)")
    need("float gain = 0.2097152f;" in policy and "2026-11-16" in policy, "the switch's default is 1.25^-7, with where it comes from")
    need("* t.gain" not in policy and "kMinColour *" not in policy, "no light is made with a gain: the lanterns' lights are made at 1 and the look settings are applied when they are given")
    for path in (ROOT / "gpu" / "vk" / "vk_replay.cpp", ROOT / "host" / "display.c"):
        text = path.read_text(encoding="utf-8", errors="replace")
        need("VK_F5" not in text and "VK_F6" not in text, "F5 or F6 is used by " + path.name)

    # 3. documented
    doc = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("Lantern light" in doc and "F5" in doc and "F6" in doc and "RX_VK_RT_EMITTER_GAIN" in doc, "docs/ray-tracing.md: the row, the keys and the switch")
    print("ok: test_rt_emitter_gain")


if __name__ == "__main__":
    main()
