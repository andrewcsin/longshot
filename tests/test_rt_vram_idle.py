"""Bottom levels over the video memory's bound (vk_rt_scene_inst.inc vram_idle_pass and memory_report, vk_vma.cpp rt_memory_by_file): the first version freed every idle bottom level over 85 % and held back the builds of kept casters; in the Market
(87 to 94 % of the allowed memory all the time) it threw away 19,000 bottom levels and the owner lost the shadows of off-screen casters, while the bottom levels are 3 % of the memory in use. Now only a bottom level NOTHING refers to (no store slot, no
remembered copy, no static shadow map caster, no carried or late draw, no note of the frame) is freed, over RX_VK_RT_IDLE_FREE_AT (88 %), the oldest first; the referred-to ones are spared and counted; no build is ever held back; the store's own
video-memory rule (which lets go of remembered casters) sits at 93 % (RX_VK_RT_VRAM_HIGH); and a line says what our parts hold, counted at our allocation sites. Text checks. No game, GPU or Vulkan.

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
    vma = (VK / "vk_vma.cpp").read_text(encoding="utf-8")
    internal = (VK / "vk_internal.h").read_text(encoding="utf-8")
    fn = inc[inc.index("void blas_orphans("):]
    fn = fn[:fn.index("void memory_report(State& S) {")]
    need('env_int("RX_VK_RT_IDLE_FREE_AT", 88)' in fn, "the orphans' bound is 88 % unless asked")
    need("now - kv.second.used <= keep || inst::store().pinned(&kv.second)) continue;" in fn and 'env_int("RX_VK_RT_IDLE_KEEP", 600)' in fn and "casters::idlekeep_word()" in fn, "a pinned or recently used bottom level is not a candidate")
    for what in ("S.remembered", "S.statics", "S.carried", "S.late", "S.notes"):
        need("for " in fn and what in fn[fn.index("referred"):fn.index("orphans;")], "a bottom level named by " + what + " is in use")
    need("if (referred.count(kv.first) || kv.second.built == now || kv.second.queued == now) spared++" in fn, "what is referred to is spared and counted")
    need("if (freed >= need) break;" in fn and "return a.first < b.first;" in fn, "the oldest orphans first, down to the lower mark")
    need("if (!inst::active()) return;" not in fn, "not behind the store")
    need("S.vram_hot" in inc and "st_build_held" not in scene + inc and "S.vram_hot && at >= own" not in scene, "no build is held back")
    need("vram_idle_pass(S, now);" in scene and scene.index("vram_idle_pass(S, now);") < scene.index("inst_bound_pass(S, now, budget);"), "run every 64 presents, before the store's pass")
    need('"RX_VK_RT_VRAM_HIGH") ? getenv("RX_VK_RT_VRAM_HIGH") : "93"' in inc, "the store's video-memory rule, which lets go of remembered casters, sits at 93 %")
    need("if (S.presents % 600 == 0) memory_report(S);" in scene and "vk: rt memory: ours" in inc, "the memory line every 600 presents")
    need("std::vector<std::pair<std::string, uint64_t>> rt_memory_by_file();" in internal and "std::source_location from = std::source_location::current()" in internal, "the allocation sites are counted by their source file")
    need("static void rt_track(" in vma and "rt_untrack(allocation);" in vma and vma.count("rt_track(allocation, from);") == 3 and vma.count("return rt_ok(allocation, from);") >= 1, "create_buffer, create_device_buffer and create_image record, destroy_buffer and destroy_image forget")
    need("void warp_free_pass(State& S, uint64_t now) {" in inc and 'env_int("RX_VK_RT_WARP_FREE", 0)' in inc and "casters::warpfree_word()" in inc and "blas_orphans(S, now, now - S.warp_frame, orphans, spared, spared_bytes);" in inc.split("void warp_free_pass")[1].split("void vram_idle_pass")[0],
         "3 frames after a camera jump the orphans are freed, behind the word warpfree and RX_VK_RT_WARP_FREE, counted, and only what nothing refers to")
    need("S.warp_frame = frame, S.warp_pending = true;" in scene and "warp_free_pass(S, now);" in scene and scene.index("warp_free_pass(S, now);") < scene.index("vram_idle_pass(S, now);"), "the jump arms it and it runs before the memory rule")
    need("S.warp_frame = frame, S.warp_pending = true;" in scene and "if (frame != S.frame + 1) S.warp_frame" in scene and "S.st_jump_kept++" in scene and 'env_int("RX_VK_RT_JUMP_CLEAR", 0)' in scene, "a loading screen arms the warp pass; a 30 m jump with none keeps the remembered models unless jumpclear=1")
    need("note_freed(S, geo, now);" in inc and "S.st_thrash++, S.tot_thrash++;" in scene, "a bottom level we freed and built again is counted")
    need("cloth_keep_frames()" in scene and "S.st_cloth_kept++" in scene and 'RX_VK_RT_CLOTH_KEEP", 3600' in scene, "an unseen swaying draw keeps its last captured shape")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("RX_VK_RT_IDLE_FREE_AT" in docs and "vk: rt memory:" in docs and "RX_VK_RT_VRAM_HIGH" in docs, "docs/ray-tracing.md says the rule, the line and the store's bound")
    print("ok: test_rt_vram_idle")


if __name__ == "__main__":
    main()
