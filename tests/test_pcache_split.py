"""The files of the start's pipeline caches past the first (gpu/vk/pcache_split.h; no game or GPU required): the header compiled
and run, the parts' file names. Then that vk_draw.cpp's pcache_init takes the split from device policy (pcache_split: Qualcomm's own
driver, which keeps only the first 1024.5 MB put into a cache, issue 1551; its rule and RX_VK_PCACHE_SPLIT_MB are
tests/test_device_policy.py's), and that the parts' files are the pipeline cache's to the files that list them (pcache_stamp.h,
which drops another translator's; scripts/devtools/packs.py). What the split does to two starts on a driver that caps a cache is
tests/test_pipeline_play_cache.py's cases cap and cap-off.

python -I -B tests/test_pcache_split.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def check_source():
    problems = []
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    if '#include "pcache_split.h"' not in draw:
        problems.append("vk_draw.cpp does not include pcache_split.h")
    if "(size_t)dev.policy.pcache_split : 0;" not in draw:
        problems.append("vk_draw.cpp's pcache_init does not take the split from device policy (dev.policy.pcache_split)")
    if '"RX_VK_PCACHE_SPLIT_MB"' in draw:
        problems.append("vk_draw.cpp reads RX_VK_PCACHE_SPLIT_MB itself: device policy applies it (device_policy_env)")
    stamp = (ROOT / "gpu/vk/pcache_stamp.h").read_text(encoding="utf-8")
    split = (ROOT / "gpu/vk/pcache_split.h").read_text(encoding="utf-8")
    prefix = re.search(r'kPartPrefix = "([^"]+)"', split).group(1)
    if 'kPartPrefix = "%s"' % prefix not in stamp:
        problems.append("pcache_stamp.h's kPartPrefix is not pcache_split.h's %s: another translator's parts would stay" % prefix)
    packs = (ROOT / "scripts/devtools/packs.py").read_text(encoding="utf-8")
    if "PART_FILES = re.compile(r\"%s[1-9][0-9]?\\.bin\")" % prefix not in packs:
        problems.append("scripts/devtools/packs.py's PART_FILES does not match %s<n>.bin" % prefix)
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    problems = check_source()
    with tempfile.TemporaryDirectory(prefix="pcache-split-") as tmp:
        exe = Path(tmp) / "pcache_split_test.exe"
        r = subprocess.run([a.cxx, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_pcache_split.cpp"),
                            "-o", str(exe)], capture_output=True, text=True, timeout=120)
        if r.returncode:
            print(r.stdout + r.stderr)
            problems.append("test_pcache_split.cpp does not compile")
        else:
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            sys.stdout.write(run.stdout + run.stderr)
            if run.returncode:
                problems.append("pcache_split's checks failed")
    for line in problems:
        print("FAIL: " + line)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
