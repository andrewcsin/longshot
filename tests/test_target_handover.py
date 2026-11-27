"""Compile and run the render-target hand-over's rules (gpu/vk/target_handover.h; no game/GPU required).

tests/test_target_handover.cpp runs each rule by itself, then plays scenarios seen in the game (the market's layout
shift, the castle's history target, Hyrule Field's terrain tile, the far LODs) through a small model of the renderer's
texture map, frame by frame: it counts targets made new, handed over, bursts, bytes and drawings lost, and checks that
each rule is what keeps its case. A timing of the rules at the renderer's sizes is printed.
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def check_source(src):
    """vk_texture.cpp decides with the header, not with copies of its rules"""
    for needle in ('#include "target_handover.h"', 'env_on_or("RX_VK_TARGET_HANDOVER", 1)',
                   "target_handover::donor(*o, frame_no, has_image, gpu, gpu + size)",
                   "target_handover::better_donor(*o, old, gpu)",
                   "target_handover::touched(*tex, for_sampling, frame_no)",
                   "target_handover::drawn(*tex, rendered_targets, rendered_longest)",
                   "rendered_targets.insert(target_handover::sorted_place(rendered_targets, tex), tex)",
                   # (a handed-over image is cleared at its first use, a read too)
                   "if (for_sampling && tex->pending_clear) clear_pending(*tex);",
                   # (a donor leaves the table: the handle cache must hear it, or it touches the freed texture: heap corruption)
                   "gone_note(old->id);   // (what was resolved to it is stale"):
        if needle not in src:
            raise SystemExit("vk_texture.cpp no longer has: " + needle)
    for stale in ("rendered_targets.push_back(", "o->last_frame > old->last_frame", "carry_take(", "pending_unique"):
        if stale in src:
            raise SystemExit("vk_texture.cpp has a copy of a rule the header holds, or an unsorted insert: " + stale)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source((ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(prefix="target-handover-") as tmp:
        exe = Path(tmp) / "target-handover"
        subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_target_handover.cpp"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
