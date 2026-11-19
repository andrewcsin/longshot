// The map editor's depth pick, the pure part (gpu/vk/vk_editor_depth_logic.h) with invented words: the formats handled and refused, what the first
// word of a copy decodes to per format, the texel a picture pixel maps to (a 1707x960 target in a 1280x720 picture), and the world point under each
// convention of the calibration, with the sky refused.
#include "../gpu/vk/vk_editor_depth_logic.h"

#include <cstdio>

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_depth;
namespace me = mkwvk::map_editor;

static bool near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps * (1.0f + std::fabs(b)); }

static me::Mat4 perspective(bool zero_to_one, float n = 1.0f, float f = 101.0f) {
    me::Mat4 p;
    std::memset(p.m, 0, sizeof p.m);
    p.m[0] = 1.0f, p.m[5] = 1.0f;
    p.m[11] = zero_to_one ? -f * n / (f - n) : -2.0f * f * n / (f - n);
    p.m[10] = zero_to_one ? -f / (f - n) : -(f + n) / (f - n);
    p.m[14] = -1.0f;
    return p;
}
static float stored(float dist, bool zero_to_one, bool reversed, float n = 1.0f, float f = 101.0f) {
    const float zc = zero_to_one ? (-f * -dist - f * n) / (f - n) : ((f + n) * dist - 2 * f * n) / (f - n);
    const float s = zero_to_one ? zc / dist : (zc / dist + 1) * 0.5f;
    return reversed ? 1 - s : s;
}

int main() {
    // ---- the switch: on unless 0, off, false or no ----
    CHECK("on by default", enabled_by(nullptr) && enabled_by("") && enabled_by("1") && enabled_by("on") && enabled_by("yes") && enabled_by("2"));
    CHECK("turned off", !enabled_by("0") && !enabled_by("off") && !enabled_by("OFF") && !enabled_by("False") && !enabled_by("no") && !enabled_by("0x"));
    // ---- the formats ----
    CHECK("handled", kind_of_format(126) == Kind::kD32F && kind_of_format(130) == Kind::kD32F && kind_of_format(129) == Kind::kD24 && kind_of_format(125) == Kind::kD24 && kind_of_format(124) == Kind::kD16);
    CHECK("refused", kind_of_format(127) == Kind::kUnsupported && kind_of_format(128) == Kind::kUnsupported && kind_of_format(0) == Kind::kUnsupported && kind_of_format(37) == Kind::kUnsupported &&
                         kind_of_format(1000) == Kind::kUnsupported);
    // ---- the words ----
    float d;
    const float half = 0.5f;
    uint32_t w;
    std::memcpy(&w, &half, 4);
    CHECK("D32F", decode_depth(Kind::kD32F, w, &d) && near(d, 0.5f));
    const float one = 1.0f;
    std::memcpy(&w, &one, 4);
    CHECK("D32F at the far end", decode_depth(Kind::kD32F, w, &d) && d == 1.0f);
    const float over = 1.5f, nan = std::nanf("");
    std::memcpy(&w, &over, 4);
    CHECK("D32F out of range", !decode_depth(Kind::kD32F, w, &d));
    std::memcpy(&w, &nan, 4);
    CHECK("D32F not finite", !decode_depth(Kind::kD32F, w, &d));
    CHECK("D24: the low 24 bits (the stencil's byte above is not the depth)", decode_depth(Kind::kD24, 0xAB800000u, &d) && near(d, 8388608.0f / 16777215.0f) && decode_depth(Kind::kD24, 0x00FFFFFFu, &d) && d == 1.0f &&
                                                                               decode_depth(Kind::kD24, 0, &d) && d == 0.0f);
    CHECK("D16: the low half", decode_depth(Kind::kD16, 0xFFFF8000u, &d) && near(d, 32768.0f / 65535.0f) && decode_depth(Kind::kD16, 0xFFFFu, &d) && d == 1.0f);
    CHECK("unsupported", !decode_depth(Kind::kUnsupported, 0, &d));
    // ---- the texel of a 1707x960 target in a 1280x720 picture (the window is the picture's size here) ----
    const mkwvk::PresentRect pic{0, 0, 1280, 720};
    Texel t = texel_of(640.0f, 360.0f, pic, 1707, 960);
    CHECK("the middle", t.ok && t.x == 853 && t.y == 480);   // (0.5 * 1707 = 853.5, 0.5 * 960)
    t = texel_of(0.5f, 0.5f, pic, 1707, 960);
    CHECK("the top left", t.ok && t.x == 0 && t.y == 0);
    t = texel_of(1279.5f, 719.5f, pic, 1707, 960);
    CHECK("the bottom right: the last texel, not past it", t.ok && t.x == 1706 && t.y == 959);
    t = texel_of(320.0f, 180.0f, pic, 1707, 960);
    CHECK("a quarter", t.ok && t.x == 426 && t.y == 240);
    CHECK("outside the picture", !texel_of(-1.0f, 10.0f, pic, 1707, 960).ok && !texel_of(1280.0f, 10.0f, pic, 1707, 960).ok && !texel_of(10.0f, 720.0f, pic, 1707, 960).ok);
    // (a letterboxed picture: the bars are outside it; the picture's own corner is texel 0)
    const mkwvk::PresentRect boxed{100, 0, 1080, 720};
    t = texel_of(100.5f, 0.5f, boxed, 1707, 960);
    CHECK("letterbox", t.ok && t.x == 0 && t.y == 0 && !texel_of(50.0f, 300.0f, boxed, 1707, 960).ok);
    CHECK("no target", !texel_of(10.0f, 10.0f, pic, 0, 0).ok);
    // ---- the world point, under every combination of the depth convention ----
    for (int variant = 0; variant < 8; variant++) {
        me::DepthConvention conv;
        conv.ndc_z_zero_to_one = variant & 1, conv.reversed = variant & 2, conv.flip_y = variant & 4;
        const me::Mat4 vp = perspective(conv.ndc_z_zero_to_one);
        // the centre of a square picture, a point 10 m ahead on the axis
        const mkwvk::PresentRect sq{0, 0, 200, 200};
        Point p = world_point(100, 100, sq, 100, 100, stored(10, conv.ndc_z_zero_to_one, conv.reversed), conv, vp);
        CHECK("a surface", p.surface && near(p.world.x, 0, 1e-3f) && near(p.world.y, 0, 1e-3f) && near(p.world.z, -10, 2e-3f));
        // (a quarter right of the centre at 20 m: ndc x = 0.5, so x = 0.5 * 20 = 10 for this 90 degree view)
        p = world_point(150, 100, sq, 100, 100, stored(20, conv.ndc_z_zero_to_one, conv.reversed), conv, vp);
        CHECK("off the axis", p.surface && near(p.world.x, 10, 3e-3f) && near(p.world.z, -20, 4e-3f));
        // (the sky: the far end of the range, whichever way it runs)
        p = world_point(100, 100, sq, 100, 100, conv.reversed ? 0.0f : 1.0f, conv, vp);
        CHECK("the sky is no surface", !p.surface);
    }
    // (the wrong convention lands elsewhere: the check's reason for the calibration's switches)
    me::DepthConvention right, wrong;
    wrong.reversed = true;
    const mkwvk::PresentRect sq{0, 0, 200, 200};
    const Point a = world_point(100, 100, sq, 100, 100, stored(10, false, false), right, perspective(false));
    const Point b = world_point(100, 100, sq, 100, 100, stored(10, false, false), wrong, perspective(false));
    CHECK("the wrong convention", a.surface && (!b.surface || std::fabs(b.world.z - a.world.z) > 1.0f));
    std::puts("ok");
    return 0;
}
