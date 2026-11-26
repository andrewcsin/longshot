"""The mods' UI's scrolling: gpu/vk/modui_layout.cpp compiled with tests/test_modui_scroll.cpp, which lays out a Scroll of 30
rows and checks modui::reveal_delta brings a row past the view's end into it (a Scroll's `selected` child, the focused
control), and the sources checked for the rest: the renderer keeps a Scroll's selected child in view, and a settings page
(the Mods tab's, the Insert menu's body) keeps its focused control in view and lets its Scrolls scroll; and Down on a
settings page reaches a row wholly past its view (modui::drawn with reach, the page's controls drawn clipped out).

    python -I -B tests/test_modui_scroll.py [--cxx g++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "g++"]

ROOT = Path(__file__).resolve().parents[1]


def sources():
    modui = (ROOT / "gpu" / "vk" / "vk_modui.cpp").read_text(encoding="utf-8")
    if "n.type == MKWVK_UI_SCROLL && (n.flags & MKWVK_UI_FLAG_HAS_SELECTED)" not in modui:
        raise SystemExit("vk_modui.cpp: a Scroll's selected child is not kept in view")
    page = modui[modui.index("void modui_draw_settings("):]
    if "modui::Inputs{scrolled.data(), tabs.data()}" not in page:
        raise SystemExit("vk_modui.cpp: a settings page's Scrolls do not scroll")
    if "modui::drawn(L, snap->nodes[node].type == MKWVK_UI_TEXT, d.page && d.collect)" not in modui:
        raise SystemExit("vk_modui.cpp: a settings page's controls past its view are not drawn: the arrow keys cannot reach them")
    if "*scroll = std::clamp(sc + delta" not in page:
        raise SystemExit("vk_modui.cpp: a settings page does not keep its focused control in view")
    props = (ROOT / "game" / "crates" / "api" / "src" / "services" / "ui" / "props.rs").read_text(encoding="utf-8")
    if 'pr("selected", K::Int, None, 0.0, (NODES - 1) as f64, &[], e(El::Tabs) | e(El::List) | e(El::Scroll))' not in props:
        raise SystemExit("props.rs: a Scroll does not take selected")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    sources()
    with tempfile.TemporaryDirectory(prefix="modui-scroll-") as tmp:
        exe = Path(tmp) / "modui-scroll"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk"),
                        str(ROOT / "tests" / "test_modui_scroll.cpp"), str(ROOT / "gpu" / "vk" / "modui_layout.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the mods' UI's scrolling")


if __name__ == "__main__":
    main()
