"""Window uses #95's only size hook and projection scales, including cached canvases.

The production planner and installed hooks run against the HUD/layout fixtures.
The startup ratio stays 32:9 while the live aspect crosses tall, wide and 16:9.
"""
import argparse
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from test_hud_layout import FIXTURE_HEAD, FIXTURE_MAIN, build_run, check, oot_wide


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    args = parser.parse_args()
    size_hooks = [text for off, _, text in oot_wide.SITES if off == 0x152ac40]
    check(size_hooks == [oot_wide.UI_SIZE], "loading pane must have exactly #95's size hook")
    check(not (ROOT / "host/hos_wide_fade.c").exists(), "Window fade bridge remains")
    body = "".join(line for line in (ROOT / "host/hos_wide_ui.c").read_text().splitlines(keepends=True)
                   if not line.startswith("#include"))
    squeeze = (ROOT / "gpu/vk/oot_ui_squeeze.h").read_text().replace("#pragma once", "")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text()
    start = draw.index("bool ui_squeeze(")
    refit = draw[start:draw.index("\nVkDescriptorBufferInfo uniform_range", start)]
    callback = """
#include <stdbool.h>
static bool window_fit_active(void) { return hos_wide_window != 0; }
static struct { void (*wide_ui_scale)(float out[2]); } callbacks = {hos_wide_ui_scale}, *host = &callbacks;
""" + refit
    helper = r'''
static void projection(float block[36], uint64_t vt) {
    Ctx k = {0}; Ctx *c = &k;
    k.x[0] = BASE + 0x30000;
    memcpy(mem + (k.x[0] - 0x1b8 - BASE), &vt, 8);
    const float x = 2.0f / 3840, y = 2.0f / 2160;
    memcpy(k.vreg[1], &x, 4); memcpy((char*)k.vreg[4] + 4, &y, 4);
    HUD_HOOK
    memset(block, 0, 144);
    memcpy(&block[0], k.vreg[1], 4); memcpy(&block[5], (char*)k.vreg[4] + 4, 4);
    block[16] = block[0]; block[21] = -block[5];
    block[15] = block[31] = 1;
    block[32] = block[34] = 3840; block[33] = block[35] = 2160;
}
'''.replace("HUD_HOOK", oot_wide.HUD)
    verify = r'''
    float w, h, q[2], block[36], clip[2];
    hos_wide_ui_scale(q);
    projection(block, LOADING);
    if (hos_wide_window) {
        if (hos_wide_keep_mask & 8u) CHECK(!ui_squeeze((unsigned char*)block, sizeof block, clip));
        else CHECK(ui_squeeze((unsigned char*)block, sizeof block, clip));
    }
    drawn_size(fpane, &w, &h);
    CHECK(w * block[0] >= 1.999f && h * block[5] >= 1.999f);
    /* Marked canvases made at another shape refit without losing the HUD's size policy. */
    if (hos_wide_window) {
        static float cached[36];
        if (!cached[32]) projection(cached, 0x1234);
        CHECK(ui_squeeze((unsigned char*)cached, sizeof cached, clip));
        CHECK(fabsf(cached[0] - (2.0f / 3840) * q[0] * OOT_UI_MARK) < 1e-8f);
        CHECK(fabsf(cached[5] - (2.0f / 2160) * q[1]) < 1e-8f);
        CHECK(hos_wide_ratio == 32.0f / 9.0f);
    }
    projection(block, EVENT);
    CHECK(block[0] * 3840 == 2 && block[5] * 2160 == 2);
'''.replace("LOADING", hex(oot_wide.KEEP_VTABLES[3])).replace("EVENT", hex(oot_wide.KEEP_VTABLES[2]))
    # Give the installed hook its pointer without shadowing the context initializer.
    main = FIXTURE_MAIN.replace("hos_wide_ui_size(&c, p);",
                                "c.x[0] = p; { Ctx *ctx = &c; { Ctx *c = ctx; SIZE_HOOK } }")
    main = main.replace("SIZE_HOOK", size_hooks[0]).replace(
        "for (int i = 0; i < 6; i++) { hos_wide_ui_tick(); frame(); }",
        "for (int i = 0; i < 6; i++) { hos_wide_ui_tick(); frame(); }" + verify)
    # The event fade remains kept whole in every normal centred/full-width menu mode.
    main = main.replace("hos_wide_keep_mask = 0;", "hos_wide_keep_mask = 5;")
    main = main.replace("float fw, fh, iw, ih;", "float fw, fh, iw, ih; hos_wide_keep_mask = 5;")
    source = FIXTURE_HEAD + squeeze + body + callback + helper + main
    build_run(args.cc, source, "monitor-fade")
    build_run(args.cc, source, "window-fade", ("window",))


if __name__ == "__main__":
    main()
