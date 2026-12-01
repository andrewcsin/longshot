"""The Progress tab's live read of the game's flags (game/oot_tracker.c, game.h game_track_read).

tests/oot_tracker_test.c runs it over a GameDataMgr made up in two windows of guest memory, with game/flags.c: no save
loaded (no GameDataMgr, no pouch manager), flags that do not read as a container, a Bool, an Int, an Enum, 64-bit keys
found again after the game moves them, and what is never a flag. The source check keeps the read on game/flags.h, the
one reader of GameDataMgr, and the tab's read in MkwVkHost.
python -I -B tests/test_oot_tracker.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

HOS_H = r'''#pragma once
#include <stdint.h>
#include <string.h>
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
extern unsigned char slots[0x300000], heap[0x100000];
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return (void *)0;
}
#define HOS_WRITTEN(p, n) ((void)(p), (void)(n))
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    tracker = (ROOT / "game" / "oot_tracker.c").read_text(encoding="utf-8")
    check('#include "flags.h"' in tracker and "game_flag_bool64(" in tracker,
          "game/oot_tracker.c does not read through game/flags.h")
    check("game_call(" not in tracker and "recomp_" not in tracker, "game/oot_tracker.c calls into the game")
    api = (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")
    check("track_read" in api, "MkwVkHost has no track_read")
    check("game_track_read" in (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8"),
          "host/rx_backend.c does not give the renderer game_track_read")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="oot-tracker-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "game_host.h").write_text('#include "hos.h"\n', encoding="utf-8")
        for path in [*(ROOT / "game").glob("*.h"), ROOT / "game" / "flags.c", ROOT / "game" / "oot_tracker.c"]:
            (tmp / "game" / path.name).write_text(path.read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("oot_tracker_test.exe" if os.name == "nt" else "oot_tracker_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "oot_tracker_test.c"), str(tmp / "game" / "flags.c"),
                        str(tmp / "game" / "oot_tracker.c"), "-lm", "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout.strip())
    if r.returncode:
        raise SystemExit("FAIL: tests/oot_tracker_test.c exited %d\n%s" % (r.returncode, r.stderr))


if __name__ == "__main__":
    main()
