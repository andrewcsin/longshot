"""Idle bottom levels over the video memory's bound (vk_rt_scene_inst.inc vram_idle_pass, vk_rt_scene.cpp): a Market night run held 10,000 bottom levels nothing used (1,156 of 1,536 MB, under the bottom levels' own budget)
while the video memory went to 12.4 of 13.4 GB and the watchdog closed the game. Over vram_high of what the driver allows the idle ones are freed at once, the oldest first, with the store or without it, no new bottom level
of a kept caster is built meanwhile, and the status line says how many and how much. Text checks. No game, GPU or Vulkan.

python -I -B tests/test_rt_vram_idle.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    inc = (VK / "vk_rt_scene_inst.inc").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    fn = inc[inc.index("void vram_idle_pass(State& S, uint64_t now) {"):]
    fn = fn[:fn.index("/// Every 64 presents (scene_present)")]
    need("S.vram_hot = static_cast<double>(used) > L.vram_high * static_cast<double>(allowed);" in fn, "the bound is the store's vram_high")
    need("now - kv.second.used > 2 && !inst::store().pinned(&kv.second)" in fn, "only what nothing holds: not pinned by a slot, unused for more than 2 frames")
    need("return a.first < b.first;" in fn and "if (freed >= need) break;" in fn and "drop_blas(S, it->second);" in fn, "the oldest first, until the use is down to vram_low")
    need("vram_idle_pass(S, now);" in scene and scene.index("vram_idle_pass(S, now);") < scene.index("inst_bound_pass(S, now, budget);"), "run every 64 presents, before the store's pass, and not only when the store is on")
    need("if (!inst::active()) return;" not in fn, "not behind the store")
    need("if (stale && !b.built && S.vram_hot && at >= own) {" in scene and "S.st_build_held++;" in scene, "no new bottom level for a kept caster while it is over")
    need("idle bottom levels freed because the video memory was over" in inc, "the status line says the count and the bytes")
    print("ok: test_rt_vram_idle")


if __name__ == "__main__":
    main()
