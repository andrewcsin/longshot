// static_shadow_map (gpu/vk/static_shadow_map.h): OoT's static shadow map made smaller on cards with little VRAM
// (issue 1295): which textures, their sides and the game's rectangles in them. Which PCs: tests/test_device_policy.py.
// tests/test_static_shadow_map.py
#include "../gpu/vk/static_shadow_map.h"

#include <cstdio>
#include <cstdlib>

static int failures = 0;
static void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

int main() {
    using namespace static_shadow_map;

    // which textures
    expect(candidate(true, 0x32, 1, 1, 1, 12288, 12288), "the static shadow map: 12288 x 12288 D16, one level");
    expect(!candidate(true, 0x32, 1, 1, 1, 3072, 3072), "the sun's nearest cascade at Highest (3072): not it");
    expect(!candidate(true, 0x32, 1, 1, 1, 1600, 1600), "a cascade at 1600: not it");
    expect(!candidate(true, 0x34, 1, 1, 1, 768, 768), "a character's own shadow map (NVN 0x34): not it");
    expect(!candidate(true, 0x34, 1, 1, 1, 12288, 12288), "another depth format at that size: not it");
    expect(!candidate(true, 0x32, 2, 1, 1, 12288, 12288), "with mipmaps: not it");
    expect(!candidate(true, 0x32, 1, 6, 1, 12288, 12288), "an array or a cube: not it");
    expect(!candidate(true, 0x32, 1, 1, 4, 12288, 12288), "multisampled: not it");
    expect(!candidate(true, 0x32, 1, 1, 1, 12288, 6144), "not square: not it");
    expect(!candidate(false, 0x32, 1, 1, 1, 12288, 12288), "not 2D: not it");

    // its side
    expect(side(12288, 100) == 12288 && side(12288, 75) == 9216 && side(12288, 50) == 6144, "12288: 9216 and 6144");
    expect(side(8193, 50) == 4097, "an odd side: rounded up");

    // the game's rectangles in the smaller image
    {
        const Rect r = scale_rect(0, 0, 12288, 12288, 50);
        expect(r.x == 0 && r.y == 0 && r.w == 6144 && r.h == 6144, "the whole image at 50: the whole smaller one");
        const Rect q = scale_rect(0, 0, 12288, 12288, 75);
        expect(q.x == 0 && q.y == 0 && q.w == 9216 && q.h == 9216, "the whole image at 75: the whole smaller one");
    }
    {
        const Rect r = scale_rect(3, 5, 4, 2, 50);   // (texels 3..6, 5..6: 1..3, 2..3 at half)
        expect(r.x == 1 && r.y == 2 && r.w == 3 && r.h == 2, "an odd rectangle: its edges rounded outward");
        const Rect q = scale_rect(5, 1, 2, 2, 75);   // (5..7 -> 3.75..5.25: 3..6; 1..3 -> 0.75..2.25: 0..3)
        expect(q.x == 3 && q.y == 0 && q.w == 3 && q.h == 3, "at 75: rounded outward");
    }
    {
        const Rect r = scale_rect(-3, -1, 6, 4, 50);   // (-3..3, -1..3: -2..2, -1..2 at half)
        expect(r.x == -2 && r.y == -1 && r.w == 4 && r.h == 3, "a rectangle past the origin: rounded outward too");
    }
    {
        const Rect r = scale_rect(7, 9, 100, 50, 100);
        expect(r.x == 7 && r.y == 9 && r.w == 100 && r.h == 50, "whole: the game's own");
    }
    {
        const Rect r = scale_rect(10, 10, 0, -4, 50);
        expect(r.w == 0 && r.h == 0, "an empty rectangle stays empty");
    }
    {
        float v[4] = {0.0f, 0.0f, 12288.0f, 12288.0f};
        scale_viewport(v, 50);
        expect(v[0] == 0.0f && v[1] == 0.0f && v[2] == 6144.0f && v[3] == 6144.0f, "the map's viewport at 50");
        float w[4] = {0.0f, 0.0f, 12288.0f, 12288.0f};
        scale_viewport(w, 75);
        expect(w[2] == 9216.0f && w[3] == 9216.0f, "the map's viewport at 75");
        float u[4] = {1024.5f, 2048.0f, 4096.0f, 1.0f};
        scale_viewport(u, 50);
        expect(u[0] == 512.25f && u[1] == 1024.0f && u[2] == 2048.0f && u[3] == 0.5f, "a part of it: the same place, halved");
        float z[4] = {5.0f, 6.0f, 7.0f, 8.0f};
        scale_viewport(z, 100);
        expect(z[0] == 5.0f && z[3] == 8.0f, "whole: unchanged");
    }

    if (failures) return EXIT_FAILURE;
    std::printf("static shadow map: all checks passed\n");
    return EXIT_SUCCESS;
}
