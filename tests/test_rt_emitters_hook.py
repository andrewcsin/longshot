"""The emitters' draw hook's order (rt_emitters_policy.h draw_plan and blend_kind, taken by vk_rt_emitters.cpp draw and bulb_draw): one draw of each kind through it, flames on and off (tests/test_rt_emitters_hook.cpp), and that a
program whose code could not be read is read again later (vk_rt_emit.cpp ensure_read). No game, GPU or Vulkan.

python -I -B tests/test_rt_emitters_hook.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
SH = VK / "shaders"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_emitters_hook.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_emitters_hook.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_emitters_hook.cpp did not build:" + chr(10) + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_emitters_hook.cpp failed:" + chr(10) + r.stderr + r.stdout)
    em = (VK / "vk_rt_emitters.cpp").read_text(encoding="utf-8")
    emit = (VK / "vk_rt_emit.cpp").read_text(encoding="utf-8")
    need("rt_emitters::draw_plan(skinned," in em and "if (plan.blend_paths) bulb_draw(s, p, d, v);" in em and "if (plan.pane_paths) pane_draw(s, p, d, v, panes);" in em, "draw takes its first decisions from draw_plan")
    need("rt_emitters::blend_kind(false, emit::reads_storage(p)" in em, "bulb_draw takes the particle decision from blend_kind")
    need("void ensure_read(Program_& pg, const Stage& fs)" in emit and emit.count("ensure_read(*it->second, *fs);") == 4 and "read_code(*fs, code)) analyse" not in emit,
         "a program whose code could not be read is read again later, at every place that analyses a fragment stage")
    need("S.vertex_retry" in emit and "tried again, not given up for good" in emit, "a vertex stage that could not be read is tried again")
    print("PASS emitters hook: each kind of draw takes its path, flames on and off; a failed read of a program is tried again")


if __name__ == "__main__":
    main()
