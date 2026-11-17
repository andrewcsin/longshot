"""The AA Strength pass (gpu/vk/eden/shader_recompiler/ir_opt/aa_strength_pass.h) on synthetic IR: on a program shaped as the
game's AA, after the working gamut pass, each written channel is the square root of lerp(the pixel's scene colour, the
anti-aliased one, strength) in the AA's basis, 1 the AA's own (tests/aa_strength_ir.cpp). And the wiring: the pass runs on
the AA after the working gamut, its bank slot 0 with PsychoV35 (the game's AA off) and 1 without it.

python -I -B tests/test_aa_strength_pass.py [--cxx clang++]
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import concurrent.futures
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
ENV_ON_H = str(VK / "compat" / "longshot_env.h")


def build_and_run(cxx):
    sources = sorted((VK / "eden" / "shader_recompiler" / "frontend" / "ir").glob("*.cpp"))
    flags = ["-std=c++20", "-include", ENV_ON_H, "-O1", "-D_CRT_SECURE_NO_WARNINGS", "-DMKWVK_INCLUDES=2"]
    for header in ("algorithm", "cstdio", "cstdlib", "cstring", "functional", "string", "vector"):
        flags += ["-include", header]
    flags += ["-I" + str(p) for p in (VK / "compat", ROOT / "gpu" / "compat", VK / "eden", ROOT / "gpu" / "third_party" / "suyu")]
    with tempfile.TemporaryDirectory(prefix="aa-strength-") as temp:
        folder = Path(temp)
        sources = [ROOT / "tests" / "aa_strength_ir.cpp", *sources]
        objs = [folder / ("%03d.o" % i) for i in range(len(sources))]
        with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 2) as pool:
            list(pool.map(lambda job: subprocess.run([cxx, *flags, "-c", str(job[0]), "-o", str(job[1])], check=True),
                          zip(sources, objs)))
        exe = folder / "fixture.exe"
        subprocess.run([cxx, *map(str, objs), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], capture_output=True, text=True)
        print(run.stdout, end="")
        print(run.stderr, end="")
        if run.returncode != 0 or "PASS" not in run.stdout:
            raise SystemExit("FAIL: the AA Strength pass on synthetic IR")


def wiring():
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    fails = []
    gamut = shader.find("SceneReadsToBt2020Pass(t->program)")
    strength = shader.find("AaStrengthPass(t->program)")
    if gamut < 0 or strength < 0 or strength < gamut:
        fails.append("the AA Strength pass not run on the AA after the working gamut")
    if "out[pv::kSettingAaStrength] = scene_tonemap_on() ? 0.0f : 1.0f;" not in menu:
        fails.append("the game's AA not off with PsychoV35 (the mod's author's advice), or not the game's without it")
    if "PsychoV35 AA strength" in menu:
        fails.append("an AA strength row: the game's AA is off with PsychoV35, not a choice")
    if fails:
        raise SystemExit("FAIL: " + "; ".join(fails))
    print("wiring: the pass's order, the row, the bank and the reset agree")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    wiring()
    build_and_run(a.cxx)
    print("PASS: the AA Strength pass")


if __name__ == "__main__":
    main()
