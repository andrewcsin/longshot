"""The cut-outs' alpha reference (gpu/vk/rt_fade_policy.h, vk_rt_fade.cpp; the hooks in vk_rt_scene.cpp; docs/ray-tracing.md "Cut-outs that fade out"): the rule built as C++ and run (tests/test_rt_fade.cpp), the
scene's hooks as the text has them (the word read as the game reads it, a hidden model baked for nothing and taken by no ray, the probes' line), the live word and the switch documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_fade.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, text):
    if not ok:
        raise SystemExit(text)


def read(path):
    return path.read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_fade.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_fade.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_fade.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_fade.cpp failed:\n" + r.stderr + r.stdout)

    scene = read(VK / "vk_rt_scene.cpp")
    need("k.thr_raw = f;" in scene and "const rt_fade::Rule rule = fade::note(f);" in scene and "if (rule.known) k.threshold = rule.used;" in scene, "cut_note does not read the word by the fade rule")
    need("if (f > 0.0f && f <= 1.0f) k.threshold = f;" not in scene, "the old clamp of cut_note is still there")
    need("if (n.c.threshold >= rt_fade::kHidden) return {};" in scene, "a hidden cut-out is baked")
    need("n.c.threshold >= rt_fade::kHidden) in.mask = 0;" in scene and scene.index("n.c.threshold >= rt_fade::kHidden) in.mask = 0;") < scene.index("glass::passes(n.program)) in.mask = 0;"),
         "a hidden cut-out is not taken by no ray")
    need("fade::tick();" in scene, "the status line is not ticked")
    need("bp.cut_tex = n.c.tex & 0xFFFFF, bp.thr_raw = n.c.thr_raw, bp.thr_used = n.c.threshold;" in scene and "bp.age = cost_age;" in scene, "the probes' line does not get the cut's facts")
    big = read(VK / "rt_scene_big_policy.h")
    need("alpha reference word %g (bits made with %g%s)" in big and "the camera drew it " in big, "the probes' line does not say the reference and the age")
    alphax = read(VK / "vk_rt_alphax.cpp")
    need('env_int("RX_VK_RT_ALPHA_FADE", 1, 0, 1)' in alphax and "bool fade_rule()" in alphax, "RX_VK_RT_ALPHA_FADE's default is not 1")
    need('else if ((v = value("fade"))) t.fade = std::atoi(v) != 0;' in read(VK / "rt_alpha_exact_math.h"), "the live word fade=")
    docs = read(ROOT / "docs" / "ray-tracing.md")
    for word in ("RX_VK_RT_ALPHA_FADE", "`fade=0|1`", "alpha reference word", "vk: rt alpha fade:"):
        need(word in docs, "docs/ray-tracing.md does not say " + word)
    print("PASS rt fade: the reference as the game reads it (over 1 left out, at or under 0 whole, in between to 1/64), the hooks, the probes' line, the live word documented")


if __name__ == "__main__":
    main()
