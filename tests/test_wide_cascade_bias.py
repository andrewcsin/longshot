"""The sun's cascade depth bias on maps past 4096 texels, and the pool's room the Shadows mod reads (issue 2274).

RX_VK_CASCADE_BIAS unset: 3,4 for a sun shadow map past 4096 texels (Highest on a picture wider than 16:9; 16:9's 4096
keeps none); set (0,0 too): as it says (gpu/vk/vk_draw.cpp). The render targets' pool publishes the sun's size it has
room for (host/nn_applet.c, hos_shadow_res_granted), which the Shadows system mod's cascade hook reads.

    python -I -B tests/test_wide_cascade_bias.py
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    start = draw.index("static bool cascade_set = false;")
    block = draw[start:draw.index("d.bias_en = true;", start)]
    for line in ('if (const char* e = getenv("RX_VK_CASCADE_BIAS")) cascade_set = true,',
                 "const bool wide_bias = !cascade_set && at.width > 4096;",
                 "const float bu = wide_bias ? 3.0f : cu, bs = wide_bias ? 4.0f : cs;",
                 "if (bu != 0 || bs != 0) d.bias[0] += bu, d.bias[2] += bs,"):
        if line not in block:
            raise SystemExit(f"vk_draw.cpp's cascade bias lost: {line}")
    applet = (ROOT / "host/nn_applet.c").read_text(encoding="utf-8")
    for line in ("hos_shadow_res_granted = sun > HOS_SHADOW_RES_GAME ? sun : 0;",
                 "if (forced == 0 && (e || (extra && pool + extra > most))) sun = 0, extra = 0;"):
        if line not in applet:
            raise SystemExit(f"nn_applet.c's room for the sun's shadows lost: {line}")
    ffi = (ROOT / "game/crates/host-sys/src/ffi.rs").read_text(encoding="utf-8")
    if "pub static hos_shadow_res_granted: core::sync::atomic::AtomicU32;" not in ffi:
        raise SystemExit("host-sys no longer reads hos_shadow_res_granted: the Shadows mod cannot see the pool's room")
    print("PASS: the wide sun maps' cascade bias, and the pool's room read by the Shadows mod")


if __name__ == "__main__":
    main()
