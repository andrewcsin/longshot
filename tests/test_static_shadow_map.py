"""OoT's static shadow map made smaller (gpu/vk/static_shadow_map.h, issue 1295; no game/GPU).

The header's rules (which textures, their sides, the game's rectangles in them) compiled and run. Then the renderer's own
code, cut out of gpu/vk/vk_texture.cpp and gpu/vk/vk_draw.cpp and run on made-up state: create makes the map, and only the
map, at the policy's share on both sides; targets takes that share for a pass that draws the map alone; the draws'
viewport and scissor (dynamic_state) and the clears' rectangle (clear_rect) in an image at 50 % and 75 % of the game's side
land on the same place as the game's in the whole one, and at 100 % are the game's. The copies (their regions, a copy
with a buffer skipped) are run in tests/test_vulkan_clear_mip.py, the PCs and the switch in tests/test_device_policy.py.
What needs more of the renderer than a cut (the pass's key, the upload, the write-back) is checked in the source.

    python -I -B tests/test_static_shadow_map.py --headers <Vulkan-Headers/include> [--cxx g++]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "static_shadow_map.h"
struct NvnState {
    float viewport[16][4]{};
    float depth_near = 0.0f, depth_far = 1.0f;
    int32_t scissor[4]{0, 0, 0, 0};
};
struct Texture {
    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    VkFormat format = VK_FORMAT_D16_UNORM;
    uint32_t width = 12288, height = 12288, rt_pct = 100;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint64_t gpu = 0x1000;
};
struct Targets {
    Texture* depth = nullptr;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    uint32_t depth_level = 0, depth_layer = 0;
    int n = 0;
    uint32_t width = 0, height = 0, depth_pct = 100;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};
struct DynState { VkViewport vp; VkRect2D sc; };
template <typename... T> void logf(const char*, T...) {}
void viewport_scissor(const NvnState& s, const Targets& at, DynState& d) {
@@DYNAMIC@@
}
@@CLEAR@@
// (create: the texture made at its share, as vk_texture.cpp has it)
struct nvn_tex { uint64_t gpu = 0x1000; };
struct Made { VkImageType type = VK_IMAGE_TYPE_2D; uint32_t width = 12288, height = 12288, levels = 1, layers = 1, rt_pct = 100; };
struct Desc { int format = 0x32; int samples = 1; };
struct Policy { uint32_t shadow_map_pct = 100; };
struct Dev { Policy policy; } dev;
static Made create_sized(Made x, Desc d, uint32_t policy_pct) {
    dev.policy.shadow_map_pct = policy_pct;
    const nvn_tex tt, *t = &tt;
@@CREATE@@
    return x;
}
// (targets: the depth target's share taken for the pass, as vk_draw.cpp has it)
struct nvn_view {};
enum class ViewUse { Sample, Attachment, Storage };
struct Rt { const nvn_tex* depth = nullptr; bool has_dview = false; nvn_view dview; };
struct PassState { Rt rt; };
static Texture the_depth;
static Texture* texture_get(const nvn_tex*, bool) { return &the_depth; }
static VkImageView texture_view(Texture*, const nvn_tex*, const nvn_view*, VkImageViewType, ViewUse, VkFormat*) {
    return (VkImageView)1;
}
static unsigned view_level(const nvn_view*) { return 0; }
static unsigned view_layer(const nvn_view*) { return 0; }
static unsigned image_level(const Texture*, unsigned l) { return l; }
static Targets pass_of(uint32_t rt_pct, int colour_targets) {
    the_depth = Texture{};
    the_depth.rt_pct = rt_pct, the_depth.width = the_depth.height = rt_pct == 100 ? 12288 : 12288 * rt_pct / 100;
    const nvn_tex depth_tex;
    PassState s;
    s.rt.depth = &depth_tex;
    Targets at;
    at.n = colour_targets;
@@TARGETS@@
    return at;
}
static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), failures++;
}
static bool rect(const VkRect2D& r, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    return r.offset.x == x && r.offset.y == y && r.extent.width == w && r.extent.height == h;
}
// The game's viewport and scissor (texels of its 12288 image), drawn into an image of side `side` at pct %
static DynState draw(float vx, float vy, float vw, float vh, int32_t sx, int32_t sy, int32_t sw, int32_t sh, uint32_t side,
                     uint32_t pct) {
    NvnState s;
    s.viewport[0][0] = vx, s.viewport[0][1] = vy, s.viewport[0][2] = vw, s.viewport[0][3] = vh;
    s.scissor[0] = sx, s.scissor[1] = sy, s.scissor[2] = sw, s.scissor[3] = sh;
    Targets at;
    at.width = at.height = side, at.depth_pct = pct;
    DynState d{};
    viewport_scissor(s, at, d);
    return d;
}
static bool vp(const DynState& d, float x, float y, float w, float h) {   // (as Vulkan has it: upside down)
    return d.vp.x == x && d.vp.y == y + h && d.vp.width == w && d.vp.height == -h;
}
int main() {
    // the draws: the map's own (the whole image) and a part of it, at 50 and 75
    DynState d = draw(0, 0, 12288, 12288, 0, 0, 12288, 12288, 6144, 50);
    expect(vp(d, 0, 0, 6144, 6144) && rect(d.sc, 0, 0, 6144, 6144), "the map's draw at 50: the whole smaller image");
    d = draw(0, 0, 12288, 12288, 0, 0, 12288, 12288, 9216, 75);
    expect(vp(d, 0, 0, 9216, 9216) && rect(d.sc, 0, 0, 9216, 9216), "the map's draw at 75: the whole smaller image");
    d = draw(1024, 2048, 4096, 2048, 3, 5, 4, 2, 6144, 50);   // (scissor texels 3..6, 5..6: 1..3, 2..3 at half)
    expect(vp(d, 512, 1024, 2048, 1024), "a part's viewport at 50: the same place, halved");
    expect(rect(d.sc, 1, 2, 3, 2), "a part's scissor at 50: its edges rounded outward");
    d = draw(4096, 0, 4096, 4096, 5, 1, 2, 2, 9216, 75);   // (5..7 -> 3.75..5.25: 3..6; 1..3 -> 0.75..2.25: 0..3)
    expect(vp(d, 3072, 0, 3072, 3072) && rect(d.sc, 3, 0, 3, 3), "a part at 75");
    d = draw(0, 0, 12288, 12288, 8192, 8192, 8192, 8192, 6144, 50);   // (past the image's edge: cut at it)
    expect(rect(d.sc, 4096, 4096, 2048, 2048), "a scissor past the edge at 50: cut at the smaller image's edge");
    d = draw(0, 0, 0, 0, 100, 100, 200, 200, 6144, 50);   // (no viewport set: the whole target)
    expect(vp(d, 0, 0, 6144, 6144) && rect(d.sc, 50, 50, 100, 100), "no viewport at 50: the target's own");
    d = draw(1024, 2048, 4096, 2048, 3, 5, 4, 2, 12288, 100);
    expect(vp(d, 1024, 2048, 4096, 2048) && rect(d.sc, 3, 5, 4, 2), "a target at 100: the game's own");

    // the clears: cut by scissor 0 at the target's share
    NvnState s;
    s.scissor[0] = 3, s.scissor[1] = 5, s.scissor[2] = 4, s.scissor[3] = 2;
    expect(rect(clear_rect(s, 6144, 6144, 50), 1, 2, 3, 2), "a clear's rectangle at 50: rounded outward");
    expect(rect(clear_rect(s, 12288, 12288), 3, 5, 4, 2), "a clear at 100 (the default): the game's");
    s.scissor[0] = 0, s.scissor[1] = 0, s.scissor[2] = 12288, s.scissor[3] = 12288;
    expect(rect(clear_rect(s, 9216, 9216, 75), 0, 0, 9216, 9216), "a whole clear at 75: the whole smaller image");
    s.scissor[0] = 8192, s.scissor[1] = 0, s.scissor[2] = 8192, s.scissor[3] = 4096;
    expect(rect(clear_rect(s, 6144, 6144, 50), 4096, 0, 2048, 2048), "a clear past the edge at 50: cut at it");
    s.scissor[2] = 0;
    expect(rect(clear_rect(s, 6144, 6144, 50), 0, 0, 6144, 6144), "no scissor: the whole target");

    // create: the map at the policy's share, both sides; every other texture as the game made it
    Made m = create_sized(Made{}, Desc{}, 75);
    expect(m.rt_pct == 75 && m.width == 9216 && m.height == 9216, "the map at the policy's 75: 9216 x 9216");
    m = create_sized(Made{}, Desc{}, 50);
    expect(m.rt_pct == 50 && m.width == 6144 && m.height == 6144, "the map at 50: 6144 x 6144");
    m = create_sized(Made{}, Desc{}, 100);
    expect(m.rt_pct == 100 && m.width == 12288 && m.height == 12288, "the policy's 100: whole");
    Made mips;
    mips.levels = 2;
    m = create_sized(mips, Desc{}, 75);
    expect(m.rt_pct == 100 && m.width == 12288, "with mipmaps: not the map, whole");
    Made array;
    array.layers = 6;
    m = create_sized(array, Desc{}, 75);
    expect(m.rt_pct == 100 && m.width == 12288, "an array: whole");
    Desc colour;
    colour.format = 0x25;
    m = create_sized(Made{}, colour, 75);
    expect(m.rt_pct == 100 && m.height == 12288, "another format: whole");
    Made cascade;
    cascade.width = cascade.height = 3072;
    m = create_sized(cascade, Desc{}, 75);
    expect(m.rt_pct == 100 && m.width == 3072, "a sun cascade (3072): whole");

    // targets: the pass's draws scaled by the map's share when it is drawn alone
    Targets at = pass_of(75, 0);
    expect(at.depth_pct == 75 && at.width == 9216, "the map drawn alone at 75: the pass at 75");
    at = pass_of(50, 0);
    expect(at.depth_pct == 50, "at 50: the pass at 50");
    at = pass_of(75, 1);
    expect(at.depth_pct == 100, "with a colour target beside it: not scaled (logged)");
    at = pass_of(100, 0);
    expect(at.depth_pct == 100 && at.width == 12288, "a whole depth target: 100");

    if (failures) return EXIT_FAILURE;
    std::printf("static shadow map: made at its share; the draws and clears land where the game's do\n");
    return EXIT_SUCCESS;
}
'''


def check_source():
    """The renderer asks the rules where the map is made, drawn, uploaded and written back (these run only with the game)"""
    needles = {
        "gpu/vk/vk_texture.cpp": ['#include "static_shadow_map.h"', "tex->writeback_noted || tex->rt_pct != 100"],
        "gpu/vk/vk_texture.h": ["uint32_t rt_pct = 100;"],
        "gpu/vk/vk_draw.cpp": ['#include "static_shadow_map.h"', "| at.depth_pct << 1;",
                               "clear_rect(s, at.width, at.height, at.depth_pct);"],
        "gpu/vk/vk_xfer.cpp": ['#include "static_shadow_map.h"', "(r.xoffset, r.yoffset, r.width, r.height, s.tex->rt_pct);"],
    }
    for path, wanted in needles.items():
        src = (ROOT / path).read_text(encoding="utf-8")
        for needle in wanted:
            if needle not in src:
                raise SystemExit(f"FAIL: {path} no longer has: {needle}")
    # (an upload into the smaller map: its first one, the image still empty, clears it; any later one, a page the CPU wrote
    # after the GPU cleared or drew it, is left out, so what the GPU put there stays: a clear then would take every shadow
    # of the area. Either way done, never left to be tried again)
    upload = block((ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8"), "bool upload_inner(Texture& tex, const Ranges* dirty) {")
    branch = between(upload, "if (tex.rt_pct != 100) {", "st_uploads++;\n    {")
    first = "if (!tex.uploaded && !tex.gpu_written) {\n            clear_to_zero(tex);\n            return true;\n        }"
    if (first not in branch or branch.count("clear_to_zero(tex);") != 1 or "upload_all_zero" in branch
            or "return false;" in branch or not branch.rstrip().endswith("return true;\n    }")):
        raise SystemExit("FAIL: vk_texture.cpp upload_inner: an upload into the smaller map clears it only while it is "
                         "empty, and is done")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", required=True, type=Path)
    args = parser.parse_args()
    check_source()
    draw = (ROOT / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    texture = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    fixture = FIXTURE.replace("@@DYNAMIC@@", between(draw, "    // the viewport upside down (negative height)",
                                                     "    std::memcpy(d.blend, s.blend_color")) \
                     .replace("@@CLEAR@@", block(draw, "VkRect2D clear_rect(")) \
                     .replace("@@CREATE@@", between(texture, "    {   // (longshot, issue 1295) the static shadow map (12288",
                                                    "    if (!texture_size_ok(x.type")) \
                     .replace("@@TARGETS@@", between(draw, "    if (s.rt.depth) {", "    targets_serial = s.rt_serial;"))
    with tempfile.TemporaryDirectory(prefix="static-shadow-map-") as tmp:
        unit, cut = Path(tmp) / "static-shadow-map", Path(tmp) / "static-shadow-map-draws"
        src = Path(tmp) / "draws.cpp"
        src.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        str(ROOT / "tests/test_static_shadow_map.cpp"), "-o", str(unit)], check=True)
        subprocess.run([str(unit)], check=True, timeout=10)
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                        "-I" + str(args.headers), "-I" + str(ROOT / "gpu/vk"), str(src), "-o", str(cut)], check=True)
        subprocess.run([str(cut)], check=True, timeout=10)


if __name__ == "__main__":
    main()
