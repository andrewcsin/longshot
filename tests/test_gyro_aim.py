"""Exercise custom gyro maths and check the builder and Motion settings contracts."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from sitecheck import ROOT, check, site

RUN_ALL_ARGS = ["--cc", "{clang}"]


def hook_checks():
    stick = site("camera.gyroStick", "f_8039c300", "before", 0x15C)
    activity = site("camera.gyroActivity", "f_8039c300", "before", 0x1F4)
    check(stick.args == ("x20:ptr:camera", "w21:u32:cameraFlags", "s1:f32:stickX", "s0:f32:stickY"),
          "stick hook must expose the camera and the processed axes")
    check(activity.args == ("w8:u32:flags",), "activity hook must expose the final flags register")
    for hook in (stick, activity):
        check(hook.shape == "filter" and hook.thread == "serial", hook.name + " must allow register edits")
        slot = (hook.offset - hook.signature_offset) // 4
        check(0 <= slot < len(hook.signature), hook.name + " must guard the hooked instruction")
    engine = (ROOT / "game/crates/game-core/src/engine.rs").read_text(encoding="utf-8")
    for name, callback in ((stick.name, "gyro_stick"), (activity.name, "gyro_activity")):
        check(f'site: "{name}", handler: Handler::C(host_sys::sites::{callback}())' in engine,
              name + " must be installed by the engine")


def settings_checks():
    with (ROOT / "game/mods/controls/mod.toml").open("rb") as f:
        rows = {row["id"]: row for row in tomllib.load(f)["settings"]}
    defaults = {
        "motion_style": 0, "gyro_active": 0, "gyro_space": 0, "horizontal_sensitivity": 20,
        "vertical_sensitivity": 20, "gyro_dead_zone": 0, "gyro_tightening": 15, "touchpad_pauses_gyro": True,
    }
    order = -1
    for key, default in defaults.items():
        row = rows[key]
        check(row["default"] == default and row["abi"] == ["host"] and row["store"] == "options",
              key + " must be saved and reach the host with its default")
        check(row["place"]["tab"] == "motion" and row["place"]["order"] > order, key + " must be in order on Motion")
        check(row.get("hideWhen") == (None if key == "motion_style" else "motion_style != 1"),
              key + " has incorrect visibility")
        order = row["place"]["order"]
    check(rows["motion_deadzone"]["hideWhen"] == "motion_style == 1", "Original dead zone must be hidden in Custom")
    recalibrate = rows["recalibrate_gyro"]
    check(recalibrate["type"] == "button" and "store" not in recalibrate and "hideWhen" not in recalibrate,
          "Recalibrate gyro must be a transient action in both styles")
    check([v["text"] for v in recalibrate["textWhen"]] == ["Set it down", "Done", "No motion controller", "Start"],
          "Recalibrate gyro must report the pad's progress")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    args = parser.parse_args()
    hook_checks()
    settings_checks()
    with tempfile.TemporaryDirectory(prefix="gyro-aim-") as temp:
        executable = Path(temp) / ("gyro.exe" if os.name == "nt" else "gyro")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "host"),
                        str(ROOT / "tests/gyro_aim_test.c"), "-o", str(executable), "-lm"], check=True)
        subprocess.run([str(executable)], check=True)
    print("PASS: gyro maths, builder hook sites and Motion settings")


if __name__ == "__main__":
    main()
