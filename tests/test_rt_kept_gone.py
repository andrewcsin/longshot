"""The remembered copies the game has replaced (gpu/vk/rt_kept_gone.h; vk_rt_scene.cpp; keptgone=0|1, RX_VK_RT_KEPT_GONE, default on): the rule built as C++ (tests/test_rt_kept_gone.cpp: a copy wholly in view, nearer than it was
last drawn, drawn by neither the pre-pass nor a cascade for a few frames is let go; behind the camera, off screen, farther than last drawn, beyond the cascades' reach or still drawn by a cascade it is kept) and that the scene
refreshes the cascade's draw time, judges only in the remembered loop, and says what it let go. No game, GPU or Vulkan.

python -I -B tests/test_rt_kept_gone.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_kept_gone.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_kept_gone.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_kept_gone.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_kept_gone.cpp failed:\n" + r.stderr + r.stdout)
    header = (VK / "rt_kept_gone.h").read_text(encoding="utf-8")
    need("vulkan" not in header.lower().replace("nothing of vulkan here", ""), "rt_kept_gone.h is free of Vulkan")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("if (const auto f = S.remembered.find(h); f != S.remembered.end()) f->second.cseen = frame, f->second.cascade_known = true;" in scene and "casc_dists.push_back(std::sqrt(d2));" in scene, "a cascade's note of the key refreshes the copy, and the cascades' reach is learnt from their notes")
    need("f->second.cseen = frame, f->second.cascade_known = true;" in scene and "kc.cascade_known = r.cascade_known;" in scene and "S.static_keys.count(it->first)" in scene and "S.st_gone_spared++" in scene, "the cascade proof, and a caster the static shadow map holds at the place is spared and counted")
    need("r.cseen = frame, r.sphere = geo_sphere(n.g, n.m, r.sc, &r.sr);" in scene and "r.seen_d = std::sqrt(d2);" in scene, "a copy has its sphere and the distance it was last drawn at")
    judge = scene[scene.index("if (gone_on && r.sphere && r.seen != frame && r.frames >= 8) {"):]
    judge = judge[:judge.index("if (S.log_frame)")]
    need("kept_gone::superseded(kgv, kc)" in judge and "rem_erase();" in judge and "T.release(r.inst - 1)" in judge, "a replaced copy is released and erased, in the remembered loop")
    need('env_int("RX_VK_RT_KEPT_GONE", 0)' in scene and "casters::keptgone_word()" in scene, "the word over the environment, default OFF")
    need("remembered copies let go as replaced by the game" in scene and "S.gone_by_program" in scene, "the status line counts them by program")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("Kept copies the game has replaced" in docs and "keptgone=0|1" in docs, "docs/ray-tracing.md says the rule")
    print("ok: test_rt_kept_gone")


if __name__ == "__main__":
    main()
