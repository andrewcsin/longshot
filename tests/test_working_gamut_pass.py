"""The working gamut passes (gpu/vk/eden/shader_recompiler/ir_opt/working_gamut_pass.h) on synthetic IR: the AA's scene reads
in BT.2020 and the network's picture back in BT.709 while the renderer's bank says PsychoV35 is on, as RenoDX's zelda-oot-oz
(tests/working_gamut_ir.cpp). And the wiring: the compute programs it is for, the bank's slot, the scene kept signed, and the
renderer's own RGBA16F stand-ins writing BT.709 too.

python -I -B tests/test_working_gamut_pass.py [--cxx clang++]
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
    with tempfile.TemporaryDirectory(prefix="working-gamut-") as temp:
        folder = Path(temp)
        sources = [ROOT / "tests" / "working_gamut_ir.cpp", *sources]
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
            raise SystemExit("FAIL: the working gamut passes on synthetic IR")


def wiring():
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    header = (VK / "eden" / "shader_recompiler" / "ir_opt" / "psychov35.h").read_text(encoding="utf-8")
    fails = []
    if "WorkingGamutRoleOf(p.key)" not in shader or "SceneReadsToBt2020Pass(t->program)" not in shader or \
            "WritesToBt709Pass(t->program)" not in shader:
        fails.append("translate_into does not run the working gamut passes on the compute programs")
    if "out[pv::kSettingWorkingGamut] = scene_tonemap_on() ? 1.0f : 0.0f;" not in menu:
        fails.append("the bank's working gamut not PsychoV35's")
    if "o.Max(o.Add(level, out709[i]), zero)" in header:
        fails.append("the scene limited at 0: a colour outside BT.709 lost before the AA")
    for name, define in (("dlss_out.comp", "DLSS_RGBA16F"), ("taau_upscale.comp", "TAAU_RGBA16F")):
        text = (VK / "shaders" / name).read_text(encoding="utf-8")
        converts = ("#ifdef %s\n    c = kBt2020ToBt709 * c;" % define,
                    "#ifdef %s\n    imageStore(dst, g, vec4(kBt2020ToBt709 * c, 1.0));" % define)
        if not any(c in text for c in converts):
            fails.append(name + "'s RGBA16F picture not back in BT.709")
    if fails:
        raise SystemExit("FAIL: " + "; ".join(fails))
    print("wiring: the programs, the bank, the signed scene and the stand-ins agree")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    a = p.parse_args()
    wiring()
    build_and_run(a.cxx)
    print("PASS: the working gamut passes")


if __name__ == "__main__":
    main()
