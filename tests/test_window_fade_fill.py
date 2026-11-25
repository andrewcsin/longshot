"""Window uses #95's only size hook and projection scales, including cached canvases.

The production planner (game/hos_wide_ui.c) and the hook sites wide.hud and ui.paneSize (game/oot_wide_sites.c, as the
lift lowers them: tests/widesites.py) run against the HUD/layout fixtures. The startup ratio stays 32:9 while the live
aspect crosses tall, wide and 16:9.

python -I -B tests/test_window_fade_fill.py [--cc clang] [--cargo cargo]
"""
import argparse
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "{clang}", "--cargo", "{cargo}"]
sys.path.insert(0, str(ROOT / "tests"))
from widesites import hook  # noqa: E402
import sitehooks  # noqa: E402
from test_hud_layout import FIXTURE_HEAD, FIXTURE_MAIN, build_run, check  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang")
    parser.add_argument("--cargo")
    args = parser.parse_args()
    sitehooks.use(args.cc, args.cargo)
    sites = (ROOT / "game/sites.def").read_text(encoding="utf-8")
    check(len(re.findall(r"hos_site_ui_pane_size\)", sites)) == 1, "loading pane must have exactly #95's size hook")
    host_sites = (ROOT / "game/oot_wide_sites.c").read_text(encoding="utf-8")
    check("hos_wide_ui_size(c, c->x[0]);" in host_sites, "ui.paneSize no longer hands its pane to hos_wide_ui_size")
    check(not (ROOT / "host/hos_wide_fade.c").exists(), "Window fade bridge remains")
    keep = dict(re.findall(r"#define (WIDE_KEEP_\w+) (0x[0-9a-f]+)ULL", host_sites))
    hud_defs, hud_line = hook("wide.hud")
    size_defs, size_line = hook("ui.paneSize")
    body = "".join(line for line in (ROOT / "game/hos_wide_ui.c").read_text(encoding="utf-8").splitlines(keepends=True)
                   if not line.startswith("#include"))
    decl = "extern volatile float hos_wide_ratio;\n"   # (FIXTURE_HEAD defines it, as tests/test_hud_layout.py takes it out)
    check(decl in body, "the host file no longer declares " + decl.strip())
    body = body.replace(decl, "", 1)
    squeeze = (ROOT / "gpu/vk/ui_squeeze.h").read_text(encoding="utf-8").replace("#pragma once", "")
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    start = draw.index("bool ui_squeeze(")
    refit = draw[start:draw.index("\n}\n", start) + 3]
    callback = """
#include <stdbool.h>
static bool window_fit_active(void) { return hos_wide_window != 0; }
static struct { void (*wide_ui_scale)(float out[2]); } callbacks = {hos_wide_ui_scale}, *host = &callbacks;
""" + refit
    # (size_defs starts with the same preamble as hud_defs: only its callback and slot are added)
    helper = "#define A64_NOESC\n" + hud_defs + size_defs[size_defs.index("int hos_site_ui_pane_size("):] + r'''
static void projection(float block[36], uint64_t vt) {
    Ctx k; memset(&k, 0, sizeof k);
    k.x[0] = BASE + 0x30000 + 0x1b8;
    memcpy(mem + 0x30000, &vt, 8);
    const float x = 2.0f / 3840, y = 2.0f / 2160;
    memcpy(k.vreg[1], &x, 4); memcpy((char*)k.vreg[4] + 4, &y, 4);
    { Ctx *c = &k; HUD_HOOK }
    memset(block, 0, 144);
    memcpy(&block[0], k.vreg[1], 4); memcpy(&block[5], (char*)k.vreg[4] + 4, 4);
    block[16] = block[0]; block[21] = -block[5];
    block[15] = block[31] = 1;
    block[32] = block[34] = 3840; block[33] = block[35] = 2160;
}
'''.replace("HUD_HOOK", hud_line)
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
'''.replace("LOADING", keep["WIDE_KEEP_LOADING_FADE"]).replace("EVENT", keep["WIDE_KEEP_EVENT_FADE"])
    # Give the installed size hook its pane in x0 without shadowing the context initializer; x0 is put back after it
    # (the map checks keep the map's screen there)
    main_text = FIXTURE_MAIN.replace("hos_wide_ui_size(&c, p);",
                                     "{ const uint64_t was = c.x[0]; c.x[0] = p; { Ctx *ctx = &c; { Ctx *c = ctx; SIZE_HOOK } } "
                                     "c.x[0] = was; }")
    check("SIZE_HOOK" in main_text, "the HUD fixture no longer sizes panes through hos_wide_ui_size(&c, p)")
    main_text = main_text.replace("SIZE_HOOK", size_line).replace(
        "for (int i = 0; i < 6; i++) { hos_wide_ui_tick(); frame(); }",
        "for (int i = 0; i < 6; i++) { hos_wide_ui_tick(); frame(); }" + verify)
    # The event fade remains kept whole in every normal centred/full-width menu mode.
    main_text = main_text.replace("hos_wide_keep_mask = 0;", "hos_wide_keep_mask = 5;")
    main_text = main_text.replace("float fw, fh, iw, ih;", "float fw, fh, iw, ih; hos_wide_keep_mask = 5;")
    source = FIXTURE_HEAD + squeeze + body + callback + helper + main_text
    build_run(args.cc, source, "monitor-fade")
    build_run(args.cc, source, "window-fade", ("window",))
    print("PASS: Window's loading pane uses the one size hook; cached canvases refit with the planner's scales")


if __name__ == "__main__":
    main()
