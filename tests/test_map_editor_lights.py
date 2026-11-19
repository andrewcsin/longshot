"""The map editor's lighting logic, compiled and run without the game, over invented data:

- tests/test_map_editor_file.cpp: the per-scene file, format 2 (gpu/vk/map_editor_file.h): the writer's bytes and the round trip, every
  truncation and a set of malformed documents, the version 1 upgrade, a newer version refused, unknown fields tolerated, mutated documents.
- tests/test_editor_geom.cpp: the geometry (gpu/vk/vk_editor_geom.h) on hand-computed cases, with every candidate of the rotation order, the
  angles' sign, a rectangle's extents and its normal: boxes of objects, a ray against boxes, a rectangle's outline, a spot's cone, a
  sphere's circles, a light placed on an object's bone.
- tests/test_editor_light_logic.cpp: the merged light list (gpu/vk/vk_editor_light_logic.h, vk_editor_light_edit.h, vk_editor_snapshot.h,
  vk_editor_verbs.h): overrides applied in their order, missing and stale targets kept and reported, user lights on objects and bones, the
  edits (an override holds only what changed and is removed when it changes nothing), the markers, the lists, the covered windows, the
  scripted verbs, and a snapshot made by hand (MkwVkMapSnapshot version 37) flattened.

    python -I -B tests/test_map_editor_lights.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
TESTS = ("test_map_editor_file", "test_editor_geom", "test_editor_rt_geom", "test_editor_live_logic", "test_editor_look", "test_editor_surface_draw", "test_editor_fly", "test_editor_filter", "test_editor_time", "test_editor_light_scale", "test_editor_card_text", "test_editor_layout", "test_editor_seethrough", "test_editor_emitters", "test_editor_pick_sizes", "test_editor_gizmo", "test_editor_depth", "test_editor_light_logic")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="map-editor-lights-") as tmp:
        for name in TESTS:
            exe = Path(tmp) / name
            subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"), str(ROOT / "tests" / (name + ".cpp")),
                            "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
    print("PASS: the map editor's lighting logic")


if __name__ == "__main__":
    main()
