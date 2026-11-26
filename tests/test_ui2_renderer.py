"""UI2's drawer (gpu/vk/vk_ui2.cpp, a spike behind LONGSHOT_UI2 drawing through ImGui's draw list; its contract
docs/dev/reference/ui2-draw-list.md), game-free:

  - the C twins of the draw list and the input (gpu/vk/ui2_draw.h) compiled as C and as C++, their static_asserts holding
    the sizes and offsets the Rust twins (game/crates/ui/src/draw.rs, input.rs) test too;
  - the wiring, in the source: nothing past the switch's flag while LONGSHOT_UI2 is off; MkwVkHost's three members of
    version 64 after 56's, and host/rx_backend.c's table filling them; UI2 drawn inside the overlays' ImGui frame under the old mods'
    UI, its tick right after modui_tick's; only changed pages and fresh images uploaded, no pipeline of its own; the
    switch's row.

python -I -B tests/test_ui2_renderer.py [--cxx g++]
"""
import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402
from vk_host_members import api_version, host_members, host_table, in_order  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu/vk"


class Checks:
    def __init__(self):
        self.failures = []

    def true(self, what, ok, detail=""):
        if not ok:
            self.failures.append(what + ("\n    " + str(detail)[:1500] if detail else ""))

    def eq(self, what, got, want):
        self.true(what, got == want, "got %r, want %r" % (got, want))


def check_header_compiles(cxx, tmp, c):
    """ui2_draw.h as C (game.h's way) and as C++, its static_asserts held; and the numbers the Rust twins test"""
    src = tmp / "ui2_draw_check.c"
    src.write_text('#include "ui2_draw.h"\nint main(void) { return MKW_UI2_VERSION == 3u ? 0 : 1; }\n', encoding="utf-8")
    for lang, std in (("c", "c11"), ("c++", "c++17")):
        r = subprocess.run([cxx, "-x", lang, "-std=" + std, "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(src)],
                           capture_output=True, text=True, timeout=120)
        c.true("ui2_draw.h compiles as %s, its sizes held" % lang, r.returncode == 0, r.stdout + r.stderr)
    draw = (ROOT / "game/crates/ui/src/draw.rs").read_text(encoding="utf-8")
    for line in ("size_of::<Quad>(), 112", "size_of::<Vertex>(), 24", "size_of::<Clip>(), 48", "size_of::<Batch>(), 20",
                 "size_of::<Page>(), 48", "size_of::<Image>(), 24", "pub const VERSION: u32 = 2;"):
        c.true("draw.rs: its twins hold %s, as ui2_draw.h" % line, line in draw)
    header = (VK / "ui2_draw.h").read_text(encoding="utf-8")
    c.true("ui2_draw.h: the frame is 136 bytes, as draw.rs's FrameC (24 + 9 pointers + 10 counts)",
           "sizeof(MkwUi2Frame) == 136" in header and "size_of::<FrameC>(), 24 + 9 * 8 + 10 * 4" in draw)
    for name, value in (("SHAPE", "0u"), ("SHADOW", "1u"), ("MASK", "2u"), ("IMAGE", "3u")):
        c.true("ui2_draw.h: MKW_UI2_QUAD_%s is %s, as draw.rs's" % (name, value), "#define MKW_UI2_QUAD_%s %s" % (name, value) in header)


def check_wiring(c):
    ui2 = (VK / "vk_ui2.cpp").read_text(encoding="utf-8")
    c.true("vk_ui2.cpp: the switch is LONGSHOT_UI2, read once", ui2.count('env_on("LONGSHOT_UI2")') == 1)
    for fn in ("void ui2_tick() {", "void ui2_draw(ImDrawList* dl) {"):
        body = block(ui2, fn)
        c.true("vk_ui2.cpp: %s does nothing while the switch is off (its first line)" % fn.split("(")[0],
               body.split("\n")[1].strip().startswith("if (!usable()"), body[:300])
    tex = block(ui2, "void take_textures(const MkwUi2Frame& f) {")
    c.true("vk_ui2.cpp: a page uploads its dirty rect alone, an image only when fresh",
           "(int)p.dirty[0], (int)p.dirty[1], (int)p.dirty[2], (int)p.dirty[3], p.pixels" in tex
           and "if (!im.fresh || !im.rgba) continue;" in tex)
    draw = block(ui2, "void ui2_draw(ImDrawList* dl) {")
    c.true("vk_ui2.cpp: a frame with the same lists takes no texture change again",
           "if (!f->same || f->serial != serial_taken)" in draw)
    c.true("vk_ui2.cpp: no pipeline of its own (ImGui's draw list; the renderer's drawer comes at its swap)",
           "vkCmd" not in ui2 and "VkPipeline" not in ui2)
    menu = (VK / "vk_menu.cpp").read_text(encoding="utf-8")
    record = block(menu, "void menu_record(")
    c.true("vk_menu.cpp: UI2 drawn in the overlays' frame, before the old mods' UI (under it and the menu)",
           0 <= record.index("ui2_draw(c.d);") < record.index("modui_draw(c, open);"), record[:400])
    c.true("vk_menu.cpp: a frame of UI2's makes an ImGui frame (its textures are taken each present)",
           "!mods && !ui2) {" in record)
    tick = block(menu, "void menu_tick() {")
    c.true("vk_menu.cpp: UI2's tick right after modui_tick's (an old window's keys first)",
           0 <= tick.index("modui_tick();") < tick.index("ui2_tick();"))
    api = (VK / "vk_api.h").read_text(encoding="utf-8")
    # (version 64's after version 56's, the last before them; later versions' after them: tests/vk_host_members.py)
    c.true("vk_api.h: version 64's three members together in MkwVkHost, after version 56's",
           in_order(host_members(api), ["game_world_models", "ui2_present", "ui2_theme", "ui2_font"]))
    c.true("vk_api.h: MKWVK_API_VERSION 64 or later", api_version(api) >= 64)
    c.true("vk_api.h: version 66's input method and clipboard together, after version 65's",
           in_order(host_members(api), ["engine_text", "text_compose", "text_area", "clipboard_put"]))
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    c.true("host/rx_backend.c: vk_host has them in the same place",
           in_order(host_table(backend), ["game_world_models", "game_ui2_present", "game_ui2_theme", "game_ui2_font"]))
    c.true("host/rx_backend.c: version 66's in the same place",
           in_order(host_table(backend), ["game_engine_text", "host_text_compose", "host_text_area", "host_clipboard_put"]))
    game = (ROOT / "game/game.h").read_text(encoding="utf-8")
    for decl in ("const struct MkwUi2Frame *game_ui2_present(", "void game_ui2_theme(int theme);",
                 "void game_ui2_font(const unsigned char *data, size_t len);"):
        c.true("game/game.h declares %s" % decl, decl in game)
    rows = (VK / "switches.def").read_text(encoding="utf-8")
    c.true("switches: LONGSHOT_UI2 has a row, an attempt (off for every PC)", "SW(LONGSHOT_UI2, attempt, bool, " in rows)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    cxx = shutil.which(a.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + a.cxx)
    c = Checks()
    with tempfile.TemporaryDirectory(prefix="ui2-renderer-") as tmp:
        check_header_compiles(cxx, Path(tmp), c)
    check_wiring(c)
    if c.failures:
        print("FAIL: " + "\n".join(c.failures))
        sys.exit(1)
    print("PASS: UI2's drawer (the draw list's C twins, the wiring behind LONGSHOT_UI2)")


if __name__ == "__main__":
    main()
