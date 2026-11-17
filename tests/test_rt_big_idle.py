"""An idle control file keeps the instance store on (vk_rt_scene_big.cpp active(), vk_rt_scene.cpp): RX_VK_RT_SCENE_CTL alone turned the store off for a whole run (11,500 to 13,400 instances placed each frame, 33 ms of
CPU in the top level); now the store is off only while the environment or the file's words hold a leave rule or sun probes, or RX_VK_RT_SCENE_BIG is set. Text checks of the hooks and the docs. No game, GPU or Vulkan.

python -I -B tests/test_rt_big_idle.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    big = (VK / "vk_rt_scene_big.cpp").read_text(encoding="utf-8")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    need("bool active() {" in big and "static const bool env = top_count() || !leave_env().empty() || !who_env().empty();" in big, "active() is the environment's list, leave rule or probes, or the file's words now")
    need("g_live_active.store(!S.live.leave.empty() || S.live.who.n > 0" in big, "the control file's words set it when read")
    need("if (!wanted() || !active()) return Verdict::kKeep;" in big, "an idle control file leaves nothing and lists nothing")
    need("inst::frame_begin(frame, big::active() ?" in scene, "the store is forced off by active(), not by wanted()")
    need(scene.count("big::active()") >= 3 and "if (big::wanted()) {   // (ours, not #727's: the biggest" not in scene, "the placement hooks run only when active")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("only while it holds a leave rule or sun probes" in docs, "docs say it")
    print("ok: test_rt_big_idle")


if __name__ == "__main__":
    main()
