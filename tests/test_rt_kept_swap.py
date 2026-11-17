"""The remembered copies a level of detail has replaced (gpu/vk/rt_kept_swap.h; vk_rt_scene.cpp; keptswap=0|1, RX_VK_RT_KEPT_SWAP, default OFF; keptgone=0 is the kill switch too): the rule built as C++ (tests/test_rt_kept_swap.cpp: a swap lets the copy
go; parts of one building drawn together, a culled building beside a neighbour, a late arrival are kept; a far picture is replaced by one of several near parts) and that the scene learns the pairs drawn together, judges
only in the remembered loop, and says what it let go. No game, GPU or Vulkan.

python -I -B tests/test_rt_kept_swap.py [--cxx g++]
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
        exe = Path(tmp) / "test_rt_kept_swap.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2", str(ROOT / "tests" / "test_rt_kept_swap.cpp"), "-o", str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_kept_swap.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_kept_swap.cpp failed:\n" + r.stderr + r.stdout)
    header = (VK / "rt_kept_swap.h").read_text(encoding="utf-8")
    need("vulkan" not in header.lower().replace("nothing of vulkan here", ""), "rt_kept_swap.h is free of Vulkan")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need('getenv("RX_VK_RT_KEPT_SWAP") && atoi(getenv("RX_VK_RT_KEPT_SWAP")) != 0' in scene and "casters::keptswap_word()" in scene, "the word over the environment, default OFF")
    need("if (casters::keptgone_word() == 0) return false;" in scene, "keptgone=0 is the kill switch of the swap rule too")
    need("const bool new_run = r.seen + 2 < frame;" in scene and "if (new_run) r.streak = frame;" in scene, "a run of the camera's draws is tracked")
    need("S.codrawn.add(drawn_now[i].key, drawn_now[j].key)" in scene and "kept_swap::overlap(drawn_now[i], drawn_now[j])" in scene, "the pairs drawn together are learnt")
    judge = scene[scene.index("if (swap_eval && r.sphere && r.seen != frame && r.frames >= 8) {"):]
    judge = judge[:judge.index("if (gone_on && r.sphere")]
    need("kept_swap::replaces(eb, ea, S.codrawn)" in judge and "rem_erase();" in judge and "T.release(r.inst - 1)" in judge, "a replaced copy is released and erased, in the remembered loop")
    need("remembered copies let go as replaced by a level of detail" in scene, "the status line")
    need("kv.second.sphere && kv.second.frames >= 8) swap_grid[" in scene, "a replacer is one the store places as a copy (8 frames), else the camera turning leaves a hole")
    need("RX_VK_RT_KEPT_SWAP_PROBE" in scene and "vk: rt scene swap probe:" in scene and "if (replaced && !swap_on) {" in scene, "the probe says what the rule would let go and lets nothing go")
    need("&& !S.codrawn.full()) S.codrawn.add(" in scene and "together.full() ||" in header, "a full history learns nothing and refuses every replacement")
    need("memory_read_as_submitted(g.ibuf + static_cast<uint64_t>(at) * isz, &index, isz)" in scene, "a copy's sphere is of the draw's own indices' vertices")
    need("swap_min_pct" in scene and "S.st_swap_coarser++" in scene and "keptswap_word() == 2" in scene, "keptswap=1 keeps a copy for a coarser replacer (under half its triangles), counted; keptswap=2 takes any")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("Kept copies a level of detail has replaced" in docs and "keptswap=0|1" in docs, "docs/ray-tracing.md says the rule")
    print("ok: test_rt_kept_swap")


if __name__ == "__main__":
    main()
