"""Compile and run the rule by which host/code_warm.c picks the code it keeps in memory (tests/code_warm_test.c over
host/code_warm.h; no game needed), and check that the thread still uses it, starts with the game, reads the switch by the
one rule and has its row."""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def check_source():
    needles = {
        "host/code_warm.c": ('#include "code_warm.h"', "hos_maps_exec_line(line, &lo, &hi)", 'env_on_or("HOS_CODE_WARM", 1)',
                             "mincore(", "PRIO_PROCESS"),
        "host/hos_main.c": ("hos_code_warm_start();",),
        "gpu/vk/switches.def": ("SW(HOS_CODE_WARM,",),
    }
    for path, wanted in needles.items():
        src = (ROOT / path).read_text(encoding="utf-8")
        for needle in wanted:
            if needle not in src:
                raise SystemExit(f"{path} no longer has: {needle}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="code-warm-") as tmp:
        exe = Path(tmp) / "code-warm"
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/code_warm_test.c"), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
