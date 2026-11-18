"""Mirror mode (gpu/vk/vk_mirror.cpp, host/nn_hid.c, host/mouse_native.c): the world mirrored, the HUD not, and left still
left on screen. No game; the input helpers are compiled from host/nn_hid.c, the renderer's hooks are read.

- Renderer: every path that writes the gameplay upscale's picture (the game's network, the FSR 3.1, temporal and TAAU
  stand-ins, the fallback stub) goes through picture_written, which mirrors before frame generation's copy; the picture is
  found for Mirror mode on its own (not only for FSR 3.1's frames), at 100% Render resolution too; the blit reverses x.
- Input: the sticks' x are swapped only while Mirror mode is on, the Insert menu closed and Link playing; the most negative
  value does not overflow; the mouse camera's horizontal inversion is swapped by the same rule.
- The row, its option id, the callback and the README line are there.

    python -I -B tests/test_mirror_mode.py [--cc gcc]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def renderer_checks():
    draw = read("gpu/vk/vk_draw.cpp")
    written = block(draw, "static void picture_written(VkCommandBuffer cmd, Texture* picture, uint32_t level) {")
    assert written.index("mirror_picture(cmd, picture, level);") < written.index("framegen_hud_before(cmd, picture, level);"), \
        "the picture is mirrored after frame generation copied it"
    # (framegen_hud_before is called nowhere but picture_written: every upscale path mirrors)
    assert draw.count("framegen_hud_before(") == 1, "an upscale path calls framegen_hud_before without mirroring"
    for path in ("if (fsr3_stand_in(cmd, s, p)) return picture_written(cmd, picture, picture_level)",
                 "if (temporal_stand_in(cmd, s, p)) return picture_written(cmd, picture, picture_level)",
                 "if (taau_stand_in(cmd, s, p)) return picture_written(cmd, picture, picture_level)",
                 "picture_written(cmd, picture, picture_level);   // (the game's own network drew the gameplay upscale)",
                 "if (stub_picture && (fsr3fi::frames_wanted() || mirror_on())) picture_written(cmd, stub_picture, 0);"):
        assert path in draw, path
    find = block(draw, "static Texture* upscale_picture(const NvnState& s, const Program& p, uint32_t* level) {")
    assert "(!fsr3fi::frames_wanted() && !mirror_on())" in find, "the picture is found only for FSR 3.1's frames"
    assert "const bool known = gameplay_network(p.key);" in find and "known && width == in->width" in find, \
        "100% Render resolution is left out"
    mirror = read("gpu/vk/vk_mirror.cpp")
    # (its commands through the recorder, as every file that records does: vk_work.h's macros, included last)
    includes = [line for line in mirror.splitlines() if line.startswith("#include")]
    assert includes and includes[-1].startswith('#include "vk_work.h"'), "vk_mirror.cpp records without vk_work.h's routing"
    assert "b.srcOffsets[0] = {w, 0, 0}, b.srcOffsets[1] = {0, h, 1};" in mirror, "the blit does not reverse x"
    assert "b.dstOffsets[0] = {0, 0, 0}, b.dstOffsets[1] = {w, h, 1};" in mirror
    assert "VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT" in mirror, "blits asked of a format without them"
    assert mirror.index("vkCmdBlitImage") < mirror.index("vkCmdCopyImage(cmd, st.scratch.image"), "the copy back comes first"
    # (the scratch made GENERAL at each use, before the blit: a one-time change in whichever recorded part came first lost
    # the GPU, Xid 32, when the parts ran in another order)
    use = block(mirror, "void mirror_picture(VkCommandBuffer cmd, Texture* picture, uint32_t level) {")
    assert use.index("scratch_general(cmd);") < use.index("vkCmdBlitImage"), "the scratch's layout set once, not at each use"
    assert "oldLayout = VK_IMAGE_LAYOUT_UNDEFINED" in block(mirror, "void scratch_general(VkCommandBuffer cmd) {")


def setting_checks():
    api = read("gpu/vk/vk_api.h")
    assert "enum { HOS_OPT_MIRROR = 75 };" in api
    assert "if (id == HOS_OPT_MIRROR) return opts.mirror_mode;" in read("gpu/vk/vk_replay.cpp")
    assert "int mirror_mode = 0;" in read("gpu/vk/vk_menu.h")
    module = read("gpu/vk/menu/gameplay.cpp")
    assert module.count('.key = "mirror_mode"') == 1, "the Gameplay module has no row saved as mirror_mode"
    row = module[module.index('.key = "mirror_mode"'):]
    row = row[:row.index("menu::before(")]
    assert '.label = "Mirror mode"' in row and "menu::Kind::Toggle" in row and ".value = &opts.mirror_mode" in row
    assert ".preset_exempt = true" in row and ".restart" not in row, "Mirror mode takes a restart, or changes the Quality preset"
    assert "| | Mirror mode | Off, On" in read("docs/user/graphics-and-controls.md")
    mouse = block(read("host/mouse_native.c"), "static int invert_x(void) {")
    assert "!= hos_mirror_input()" in mouse, "the mouse camera's left and right are not swapped in Mirror mode"


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
enum { HOS_OPT_MIRROR = 75 };
static int mirror, menu, playing;
int rx_option(int id, int otherwise) { return id == HOS_OPT_MIRROR ? mirror : id == 1 ? menu : otherwise; }
int hos_oot_player_seen(void) { return playing; }
@HELPERS@
int main(void) {
    for (mirror = 0; mirror < 2; mirror++)
        for (menu = 0; menu < 2; menu++)
            for (playing = 0; playing < 2; playing++)
                assert(hos_mirror_input() == (mirror && !menu && playing));
    assert(mirror_axis(1000) == -1000 && mirror_axis(-32768) == 32768 && mirror_axis(0) == 0);
    assert(mirror_axis(INT32_MIN) == INT32_MAX);
    puts("mirror input ok");
    return 0;
}
'''


def input_checks(cc):
    hid = read("host/nn_hid.c")
    helper = block(hid, "int hos_mirror_input(void) {")
    axis = hid[hid.index("static int32_t mirror_axis(int32_t v)"):]
    axis = axis[:axis.index("\n") + 1]
    flip = "if (hos_mirror_input()) stick[0] = mirror_axis(stick[0]), stick[2] = mirror_axis(stick[2]);"
    states = block(hid, "static void npad_states(")
    assert flip in states, "the sticks are not mirrored where the game reads them"
    assert states.index("read_input(&buttons, &taps, stick);") < states.index(flip), "mirrored before the input was read"
    with tempfile.TemporaryDirectory(prefix="mirror-") as tmp:
        src, exe = Path(tmp) / "m.c", Path(tmp) / "m.exe"
        src.write_text(HARNESS.replace("@HELPERS@", helper + "\n" + axis), encoding="utf-8")
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    renderer_checks()
    setting_checks()
    input_checks(args.cc)
    print("PASS: Mirror mode mirrors every upscale path's picture before the HUD, and the input with it")


if __name__ == "__main__":
    main()
