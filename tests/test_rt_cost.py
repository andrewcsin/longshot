"""The ray tracing scene's cost counters (RX_VK_RT_COST; gpu/vk/vk_rt_cost.h, vk_rt_cost.cpp): off by default, read once, the scene's hooks are there, the
report is made every 600 presents, and the docs say the switch. Reads the source; no game, GPU or Vulkan.

python -I -B tests/test_rt_cost.py
"""
from pathlib import Path

RUN_ALL_ARGS = []

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, why):
    if not ok:
        raise SystemExit("FAIL: " + why)


def main():
    cost = (VK / "vk_rt_cost.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_rt_cost.h").read_text(encoding="utf-8")
    need('getenv("RX_VK_RT_COST")' in cost and "static const int m = mode_read();" in header and "frame_next(" in cost, "RX_VK_RT_COST is read once, one frame in 8 timed by default")
    need("return atoi(e) == 0 ? 0 : 1;" in cost and "return 2;" in cost, "sampled by default, 0 none, any other number every frame")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    for want in ('#include "vk_rt_cost.h"', "cost::TotalSpan cost_total", "cost::Span cost_near", "cost::Span cost_place", "cost::Span cost_hooks",
                 "S.cost.main +=", "S.cost.remembered +=", "S.cost.flush +=", "cost::report(S.cost)", "cost::kept(S.cost"):
        need(want in scene, "vk_rt_scene.cpp has " + want)
    need("S.presents % 600 == 0) cost::report" in scene and "cost::frame_next(S.presents);" in scene, "the report is every 600 presents")
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    need("`RX_VK_RT_COST=<0\|1>`" in docs and "vk: rt scene cost" in docs, "docs/ray-tracing.md says the switch and the line")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    for hook in ("kLights", "kSceneNote", "kMaskNote", "kGiNote", "kMaskBefore", "kGuidesBefore", "kGiBefore", "kReflBefore", "kLampsBefore", "kBinds", "kAfter", "kXfb", "kDispatch"):
        need("rt_cost::" + hook in draw, "vk_draw.cpp times " + hook)
    need("rt_cost::kPresent" in (VK / "vk_replay.cpp").read_text(encoding="utf-8"), "vk_replay.cpp times the frame's end")
    need("cost::kEmit" in scene and "cost::kEmitters" in scene, "scene_note_draw times the two lines it calls first")
    print("ok: test_rt_cost")


if __name__ == "__main__":
    main()
