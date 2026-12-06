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
And in the source: Windows' sampler reads the RAM available, the commit headroom and the notification, and the policy's rule
holds only an integrated GPU's textures (tests/test_linux_pressure.py checks the wiring in texture_frame).

python -I -B tests/test_ram_pressure.py [--cxx g++]
"""
import argparse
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
    sample = block(tex, "bool ram_sample(ram_pressure::Sample* s)")
    for needle in ("s->avail = m.ullAvailPhys, s->total = m.ullTotalPhys;",
                   "s->has_commit = commit_headroom(&s->commit_free);",
                   "CreateMemoryResourceNotification(LowMemoryResourceNotification)",
                   "s->low_note = low && QueryMemoryResourceNotification(low, &set) && set;"):
        if needle not in sample:
            raise SystemExit("FAIL: vk_texture.cpp ram_sample() no longer has: " + needle)
    if "inline bool ram_hold_caps_budget(bool integrated) { return integrated; }" not in policy:
        raise SystemExit("FAIL: device_policy.h: the RAM hold's texture rule is not 'an integrated GPU, either OS'")
    if "return policy_rule::ram_hold_caps_budget(dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);" not in tex:
        raise SystemExit("FAIL: vk_texture.cpp ram_hold_caps() does not ask the policy's rule")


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


if __name__ == "__main__":
    main()
