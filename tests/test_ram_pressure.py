# SPDX-License-Identifier: GPL-3.0-or-later
"""The RAM hold of either OS (gpu/vk/ram_pressure.h; the map-change proposal 03's step 2).

Windows watched its commit limit alone and nothing read its available RAM: 16 GB PCs paged the game out going from the Field
into the Market with commit far from its limit. The hold that Linux had (MemAvailable, SwapFree) now looks at Windows too
(GlobalMemoryStatusEx's available physical RAM, the commit headroom with the page files' growth, the low-memory
notification), every 30 presents or half a second rather than every 30 presents inside the every-10th-present pass.

Checked without a GPU or game, by tests/ram_pressure_test.cpp over samples:
- two short looks in a row enter on Windows, one on Linux; a single dip never enters;
- the textures' hold steps back 256 MB a look once both reserves clear by 256 MB, and holds again (no new entry) at a short
  look on the way; a deeper shortfall lowers it from the baseline at entry; never under 512 MB;
- a 64 GB PC with room is never short; Windows' low-memory notice is at least 256 MB short while the RAM reserve is on;
- Windows' commit headroom under the RAM available (a small fixed page file) is short by the commit's own figure;
- a Linux look gives linux_pressure's shortfall, and PressureHold enters at its first short look (linux_pressure_test.cpp
  pins Linux's numbers through the same hold);
- a look is due after 30 presents or 500 ms.
And by tests/ram_frame_test.cpp, vk_texture.cpp's ram_sample (its Windows part) and ram_frame cut out and run against a fake
GlobalMemoryStatusEx and low-memory notification:
- a readable short look reaches the hold (two in a row), publishes its shortfall, asks the arbiter once and lets go of the
  arenas in the memory that is short (system RAM's; on Windows' commit VRAM's too); room again ends it, said with its time;
- the commit room is the look's own figure, its page files' growth asked up to where the hold steps back;
- a look that could not be read between two short ones leaves no entry, and kFailedMax of them end a hold;
- RX_VK_TEST_RAM_AVAIL_MB=1000 plays the hold on a PC with room, and a value not a whole number of MB is no cap.
And in the source: the policy's rule holds only an integrated GPU's textures (tests/test_linux_pressure.py checks the wiring
in texture_frame).

python -I -B tests/test_ram_pressure.py [--cxx g++]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def check_source():
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    policy = (ROOT / "gpu/vk/device_policy.h").read_text(encoding="utf-8")
    if "inline bool ram_hold_caps_budget(bool integrated) { return integrated; }" not in policy:
        raise SystemExit("FAIL: device_policy.h: the RAM hold's texture rule is not 'an integrated GPU, either OS'")
    if "return policy_rule::ram_hold_caps_budget(dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);" not in tex:
        raise SystemExit("FAIL: vk_texture.cpp ram_hold_caps() does not ask the policy's rule")


def ram_frame_fixture():
    """tests/ram_frame_test.cpp with vk_texture.cpp's ram_sample (its Windows part) and ram_frame as they are"""
    tex = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    sample = block(tex, "bool ram_sample(ram_pressure::Sample* s)")
    win = sample[sample.index("#if defined(_WIN32)\n") + len("#if defined(_WIN32)\n"):sample.index("#else\n")]
    actual = "bool ram_sample(ram_pressure::Sample* s) {\n" + win + "}\n" + block(tex, "void ram_frame(int64_t now_ms)") + "\n"
    return (ROOT / "tests/ram_frame_test.cpp").read_text(encoding="utf-8").replace("/* ACTUAL */", actual)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="ram-pressure-") as tmp:
        exe = Path(tmp) / "ram-pressure-test.exe"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT),
                        str(ROOT / "tests/ram_pressure_test.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=30)
        cpp, frame_exe = Path(tmp) / "ram_frame.cpp", Path(tmp) / "ram-frame-test.exe"
        cpp.write_bytes(ram_frame_fixture().encode("utf-8"))
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT), str(cpp), "-o",
                        str(frame_exe)], check=True)
        env = {k: v for k, v in os.environ.items() if k != "RX_VK_TEST_RAM_AVAIL_MB"}
        for case in ("enter", "commit", "later", "failed", "low", "cap"):
            subprocess.run([str(frame_exe), case], check=True, timeout=30, env=env)
        for cap in ("1000", "off", "-5", "1.5"):
            subprocess.run([str(frame_exe), "cap"], check=True, timeout=30, env={**env, "RX_VK_TEST_RAM_AVAIL_MB": cap})


if __name__ == "__main__":
    main()
