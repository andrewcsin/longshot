"""The map editor's snapshot of the scene's lighting and its models (host/map_editor_light_snap.h and host/map_editor_store.h's arena), made
from invented readers: tests/map_editor_light_snap_check.c stubs host/oot_banc.h, oot_scene_light.h and oot_model.h with a made-up scene and
reads the snapshot back: the placed, rigged (per object, with the bone it hangs on and its rest pose, by exact name and by prefix) and
baked lights, the environment, the fog volumes and the light time tables; each model's shapes, materials (the three emission facts kept
apart, the emission maps, values and options), bones and bound, one summary for two actors that share a model, a model that fails to load
carrying its reason, a lighting that fails carrying its reason with the rest usable; nothing pointing into a reader's table; the arena.

    python -I -B tests/test_map_editor_light_snap.py [--cc gcc]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="map-editor-light-snap-") as tmp:
        exe = Path(tmp) / "snap-check"
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(ROOT / "tests" / "map_editor_light_snap_check.c"),
                        "-o", str(exe), "-lm"], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the map editor's lighting and model snapshot")


if __name__ == "__main__":
    main()
