"""The overlay panel (the control bridge's `overlay` command, docs/control.md): the text the renderer holds (gpu/vk/overlay_panel.h,
cleaned by overlay_text.h again), and where it is drawn: beside or under the FPS counter, never over it, inside the window, at
every FPS counter level, corner and size, every Menu size and a range of windows (tests/test_overlay_panel.cpp); and that the
renderer, the host and the bridge are wired: the renderer API's hook and version, the host's wrapper, the menu's record paths
(a panel alone is drawn, with the counter Off, after the counter, never while the Insert menu is open), the counter's box
published by draw_fps from the same functions the test sweeps. No game or GPU.

python -I -B tests/test_overlay_panel.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def body(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def need(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    vk = ROOT / "gpu" / "vk"
    menu = (vk / "vk_menu.cpp").read_text(encoding="utf-8")
    header = (vk / "vk_menu.h").read_text(encoding="utf-8")
    api = (vk / "vk_api.h").read_text(encoding="utf-8")
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    backend = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    control = (ROOT / "host" / "control.c").read_text(encoding="utf-8")
    ui = (vk / "vk_ui.h").read_text(encoding="utf-8")

    # (the test's copy of ui::unit: still the unit it sweeps)
    unit = body(ui, "inline float unit(")
    need("size == 1 ? 0.85f : size == 3 ? 1.3f : 1.0f" in unit and "size == 3 ? 0.05f : 0.025f" in unit and "h / 720.0f * k" in unit,
         "ui::unit changed: tests/test_overlay_panel.cpp sweeps a copy of it; bring the copy to the new one")
    need("return std::min(fixed[opts.fps_size - 1], c.h / 720.0f * 1.3f);" in body(menu, "float fps_scale("),
         "fps_scale changed: tests/test_overlay_panel.cpp sweeps a copy of it")

    # ---- the renderer API: a hook at the end of MkwVkRenderer, the version up, the host's wrapper, the bridge's table ----
    version = int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1))
    need(version >= 36, "vk_api.h: the overlay hook was added without an MKWVK_API_VERSION bump past main's 35 (the Mods tab's functions)")
    renderer = body(api, "typedef struct MkwVkRenderer {") if "typedef struct MkwVkRenderer {" in api else api[api.index("MkwVkRenderer"):]
    need(re.search(r"\(version 36, longshot[^*]*\*/\s*int \(\*overlay_text\)\(const char ?\* ?text\);", api, re.S),
         "vk_api.h: MkwVkRenderer has no overlay_text(const char* text) with its version 36 comment")
    need(api.index("nvn_program_created") < api.index("overlay_text"), "overlay_text is not appended after the older renderer hooks")
    need("int (*nvn_invalidate_quick)(" in renderer and renderer.index("int (*nvn_invalidate_quick)(") < renderer.index("int (*overlay_text)("),
         "vk_api.h: overlay_text is not appended after main's nvn_invalidate_quick (version 31) at the end of MkwVkRenderer")
    need("t.overlay_text = menu_overlay_text;" in replay, "vk_replay.cpp does not give the host the panel's setter")
    need("int menu_overlay_text(const char* text);" in header, "vk_menu.h does not declare menu_overlay_text")
    wrapper = body(backend, "int rx_control_overlay(")
    need("vk && vk->overlay_text" in wrapper and "return 0" in wrapper, "rx_control_overlay: no renderer or no hook is 0 (unavailable)")
    need(".overlay = rx_control_overlay" in control and "int rx_control_overlay(const char *text);" in control,
         "host/control.c does not give the bridge the renderer's hook")

    # ---- the menu: the text under its own lock, the counter's box, the panel after the counter, never under the open menu ----
    need("overlay_panel::Store pilot_store;" in menu, "vk_menu.cpp: no store for the panel's text")
    setter = body(menu, "int menu_overlay_text(const char* text)")
    need("pilot_store.set(text)" in setter and "menu_mu" not in setter, "menu_overlay_text must use the panel's own lock, not the menu's (menu_tick holds that)")
    fps = body(menu, "void draw_fps(")
    need("fs::column_height(" in fps and "fs::column_width(" in fps and "fs::column_box(" in fps and "fps_box = " in fps,
         "draw_fps does not lay its column out through fps_stats.h's functions and publish its box")
    # (the review of #1358: the footer's lines are drawn at the column's edge and reach inward by their own width, so they are fitted, and the
    # widest counted in the column's width, before the column is measured: a box that does not hold them lets the panel onto the text)
    need("fs::fit_line(" in fps and "fs::footer_width(" in fps and fps.index("fs::fit_line(") < fps.index("fs::footer_width(") < fps.index("fs::column_width("),
         "draw_fps does not fit the footer's lines and measure their width before it measures the column")
    need(re.search(r"fs::column_width\([^;]*,\s*foot_w\);", fps) and "fs::footer_width(fit, foot, " in fps,
         "draw_fps does not give fs::column_width the width of the footer's lines it shows")
    need("fps_box_drawn = true" in fps, "draw_fps does not say it published a box")
    draw = body(menu, "void draw_pilot_panel(")
    need("pilot_store.take(" in draw and "overlay_panel::place(" in draw and "fps_box_drawn ? &fps_box : nullptr" in draw,
         "draw_pilot_panel does not take the text, or place it by the counter's box")
    need("i18n::tr" not in draw and "ui::text(" not in draw and "ui::size_of(" not in draw,
         "the panel's text is a client's, not a menu string: it must not go through the menu's translation (ui::text, ui::size_of)")
    # (the pictures right after a Menu size change had a line cut to "..." that fitted: a new size is measured once to settle, and a
    # line is cut only past a little over its room)
    need("settled_px" in draw and "room * 1.02f" in draw, "draw_pilot_panel cuts a line the moment it measures over its room again")
    for rec in ("void menu_record(", "void menu_record_image("):
        text = body(menu, rec)
        need("pilot_store.active()" in text, rec + " does not look at the panel's text when deciding whether anything shows")
        need(text.index("draw_fps(c, open)") < text.index("draw_pilot_panel(c)"), rec + " draws the panel before the counter")
        need("fps_box_drawn = false" in text, rec + " does not forget the last frame's counter box before drawing")
        need(re.search(r"!open && !fps && !pilot\)|!start && !fps && !open && !pilot\)", text), rec + ": a panel alone must not be skipped")
        need("if (pilot && !open) draw_pilot_panel(c);" in text, rec + " draws the panel under the open Insert menu, or not after the counter")

    # ---- the text rules are the bridge's: the same header, the renderer cleans what it is handed again ----
    panel = (vk / "overlay_panel.h").read_text(encoding="utf-8")
    need('#include "overlay_text.h"' in panel and "overlay_text_clean(" in panel, "the renderer's store does not apply the shared text rules")
    need('#include "../gpu/vk/overlay_text.h"' in control, "host/control.c does not use the shared text rules")

    with tempfile.TemporaryDirectory(prefix="overlay-panel-") as tmp:
        exe = Path(tmp) / "overlay-panel"
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        str(ROOT / "tests" / "test_overlay_panel.cpp"), "-o", str(exe), "-pthread"], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the overlay panel: its text, its place beside the FPS counter at every level, corner and size, and its wiring")


if __name__ == "__main__":
    main()
