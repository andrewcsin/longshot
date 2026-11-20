// gpu/vk/world_layer.h: the mods' world layer's math without a GPU. tests/test_gfx_world.py builds and runs it.
// The camera: a point through a view-projection of the game's kind (row major, w row 0 0 -1 0) with its jitter taken out; a
// line cut at the near plane, and none drawn when it is all behind; a line as wide on the screen near as far, across its own
// direction; a billboard facing the camera (its corners moved in the picture's plane only, at its point's depth), half as
// large at twice the distance in metres and the same size in pixels; the distance fade; sRGB to linear; the scene's depth
// against a fragment's with its bias, each occlude mode, and the texel under a picture pixel; UTF-8 to code points; a text
// laid out centred above its point; and the host's list made into quads grouped by texture (a line, an image as wide as its
// shape, a text's background before its letters, an image still loading left out).
#include "../gpu/vk/world_layer.h"
#include "../gpu/vk/world_depth.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace wl = world_layer;

static int failed = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        failed++;
        printf("FAIL: %s\n", what);
    }
}
static bool near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }

/// A camera at the origin looking down -z (the view is the identity), a perspective projection of the game's kind: row major,
/// NVN's clip depth -1 to 1, its w row 0 0 -1 0
static void camera(float n, float f, float aspect, float p[16]) {
    std::memset(p, 0, 16 * sizeof(float));
    const float t = 1.0f / std::tan(0.5f);   // (a field of view of 1 radian)
    p[0] = t / aspect, p[5] = t;
    p[10] = -(f + n) / (f - n), p[11] = -2 * f * n / (f - n);
    p[14] = -1.0f;
}

int main() {
    float m[16];
    camera(0.1f, 1000.0f, 16.0f / 9.0f, m);
    const float none[2] = {0, 0};
    const float W = 1920, H = 1080;

    // ---- projection and jitter ----
    {
        const float p[3] = {1, 2, -10};
        const wl::V4 c = wl::project(m, p, none);
        check(near(c.w, 10, 1e-5), "project: w is the distance along the view");
        check(near(c.x / c.w, m[0] * 1 / 10, 1e-6) && near(c.y / c.w, m[5] * 2 / 10, 1e-6), "project: x and y through the matrix");
        // (a jittered projection: its third column moves the picture by -2 * offset; the jitter given back undoes it)
        float j[16];
        std::memcpy(j, m, sizeof j);
        j[2] = -0.004f, j[6] = 0.002f;   // (vk_temporal.cpp: jitter = -p[2], -p[6])
        const float jitter[2] = {-j[2], -j[6]};
        const wl::V4 a = wl::project(j, p, jitter);
        check(near(a.x / a.w, c.x / c.w, 1e-6) && near(a.y / a.w, c.y / c.w, 1e-6), "project: the jitter is taken out");
    }

    // ---- lines ----
    {
        wl::V4 a{0, 0, 0, 5}, b{1, 0, 0, -5};
        check(wl::clip_near(a, b) && near(b.w, wl::kNear, 1e-6) && near(a.w, 5, 1e-6), "clip_near: the end behind is cut at the near plane");
        check(near(b.x, 1.0 * (5 - wl::kNear) / 10, 1e-5), "clip_near: along the line, in clip space");
        wl::V4 c{0, 0, 0, -1}, d{1, 0, 0, -2};
        check(!wl::clip_near(c, d), "clip_near: a line all behind is not drawn");
        float dist = 1;
        const wl::V4 deg = wl::line_vertex(c, d, 0, 2, 1, W, H, &dist);
        check(deg.x / deg.w > 1.5f, "line_vertex: a line all behind is off the picture");
        // as wide on the screen near as far: a horizontal line at 5 m and at 50 m, 4 px wide (at 1080 lines)
        for (const float z : {5.0f, 50.0f}) {
            const float p0[3] = {-1, 0, -z}, p1[3] = {1, 0, -z};
            const wl::V4 ca = wl::project(m, p0, none), cb = wl::project(m, p1, none);
            const wl::V4 v0 = wl::line_vertex(ca, cb, 0, 4, 1, W, H, &dist);   // (from a, one side)
            const wl::V4 v5 = wl::line_vertex(ca, cb, 5, 4, 1, W, H, &dist);   // (from b... corner 5 is (0, 1): a, the other side)
            const float y0 = v0.y / v0.w * H * 0.5f, y5 = v5.y / v5.w * H * 0.5f;
            check(near(std::fabs(y5 - y0), 4, 1e-3), "line_vertex: 4 px wide across a horizontal line, at any distance");
            check(near(dist, z, 1e-4), "line_vertex: its fragments' distance is the end's");
            check(v0.w == ca.w, "line_vertex: the vertex keeps its end's w");
            const float x0 = v0.x / v0.w * W * 0.5f, xa = ca.x / ca.w * W * 0.5f;
            check(near(xa - x0, 2, 1e-3), "line_vertex: half its width past its end (square ends)");
        }
        // px_scale: at 2160 lines a 4 px line is 8 px
        const float p0[3] = {-1, 0, -5}, p1[3] = {1, 0, -5};
        const wl::V4 ca = wl::project(m, p0, none), cb = wl::project(m, p1, none);
        const wl::V4 v0 = wl::line_vertex(ca, cb, 0, 4, 2, 3840, 2160, &dist), v5 = wl::line_vertex(ca, cb, 5, 4, 2, 3840, 2160, &dist);
        check(near(std::fabs(v5.y / v5.w - v0.y / v0.w) * 1080, 8, 1e-3), "line_vertex: sizes are at 1080 lines, scaled with the picture");
    }

    // ---- billboards ----
    {
        const float rect[4] = {-0.5f, 0, 0.5f, 1}, uv[4] = {0, 0, 1, 1};
        float dist = 0, t[2];
        double h_at[2];
        int k = 0;
        for (const float z : {10.0f, 20.0f}) {
            const float p[3] = {0, 0, -z};
            const wl::V4 c = wl::project(m, p, none);
            const wl::V4 top = wl::quad_vertex(c, rect, 0, 2.0f, false, m[0], m[5], 1, W, H, &dist, t, uv);    // (0,0): x0, top
            const wl::V4 bottom = wl::quad_vertex(c, rect, 5, 2.0f, false, m[0], m[5], 1, W, H, &dist, t, uv); // (0,1): x0, bottom
            check(top.w == c.w && bottom.w == c.w, "quad_vertex: its corners stay at its point's depth (facing the camera)");
            check(near(dist, z, 1e-4), "quad_vertex: its fragments' distance is its point's");
            h_at[k++] = (top.y / top.w - bottom.y / bottom.w) * H * 0.5;
            // (2 m high at z: on the screen 2 * p11 / z of the half-height)
            check(near(h_at[k - 1], 2.0 * m[5] / z * H * 0.5, 1e-2), "quad_vertex: its height through the projection's scale");
            check(near(bottom.y, c.y, 1e-6), "quad_vertex: it stands on its point (its bottom edge's middle)");
            check(t[0] == 0 && t[1] == 1, "quad_vertex: its bottom left corner's uv is (0, 1)");
        }
        check(near(h_at[0], 2 * h_at[1], 1e-2), "quad_vertex: in metres, half as large at twice the distance");
        for (const float z : {10.0f, 40.0f}) {
            const float p[3] = {1, 0, -z};
            const wl::V4 c = wl::project(m, p, none);
            const wl::V4 top = wl::quad_vertex(c, rect, 0, 64.0f, true, m[0], m[5], 1, W, H, &dist, t, uv);
            const wl::V4 bottom = wl::quad_vertex(c, rect, 5, 64.0f, true, m[0], m[5], 1, W, H, &dist, t, uv);
            check(near((top.y / top.w - bottom.y / bottom.w) * H * 0.5, 64, 1e-3), "quad_vertex: in pixels, 64 px at any distance");
        }
        const float behind[3] = {0, 0, 5};
        const wl::V4 c = wl::project(m, behind, none);
        const wl::V4 v = wl::quad_vertex(c, rect, 0, 1, false, m[0], m[5], 1, W, H, &dist, t, uv);
        check(v.x / v.w > 1.5f, "quad_vertex: a billboard behind the camera is off the picture");
    }

    // ---- fade, colour ----
    check(wl::distance_fade(10, 60, 12) == 1 && near(wl::distance_fade(54, 60, 12), 0.5, 1e-6) && wl::distance_fade(60, 60, 12) == 0 &&
              wl::distance_fade(70, 60, 0) == 0 && wl::distance_fade(59, 60, 0) == 1,
          "distance_fade: whole to far - fade, gone from far, linear between");
    check(near(wl::srgb_linear(1), 1, 1e-6) && near(wl::srgb_linear(0), 0, 1e-9) && near(wl::srgb_linear(0.5f), 0.2140, 1e-3),
          "srgb_linear: the sRGB curve");

    // ---- the scene's depth ----
    {
        float p[16];
        camera(0.1f, 1000.0f, 1.0f, p);
        const world_depth::Model md = world_depth::model_of(p);
        check(md.ok, "the scene's projection reads as a depth model");
        const double d10 = world_depth::device_depth(md, 10);
        check(near(world_depth::view_distance(md, d10), 10, 1e-3), "the depth model both ways");
        check(wl::behind_scene(5, 10) && !wl::behind_scene(10, 10) && !wl::behind_scene(9.99f, 10),
              "behind_scene: a wall at 5 m hides a fragment at 10 m; the fragment's own surface, within the bias, does not");
        check(!wl::behind_scene(INFINITY, 10), "behind_scene: the sky hides nothing");
        check(wl::bias(0) > 0 && wl::bias(100) > wl::bias(10), "bias: more far away");
        check(wl::occluded_alpha(MKWVK_WORLD_OCCLUDE_HIDE, true) == 0 && wl::occluded_alpha(MKWVK_WORLD_OCCLUDE_FADE, true) > 0.3f &&
                  wl::occluded_alpha(MKWVK_WORLD_OCCLUDE_FADE, true) < 0.34f && wl::occluded_alpha(MKWVK_WORLD_OCCLUDE_NONE, true) == 1 &&
                  wl::occluded_alpha(MKWVK_WORLD_OCCLUDE_HIDE, false) == 1,
              "occluded_alpha: hide, fade (a third), none");
        int tx, ty;
        wl::scene_texel(1919.5f, 1079.5f, 1920, 1080, 1280, 720, &tx, &ty);
        check(tx == 1279 && ty == 719, "scene_texel: the picture's last pixel is the scene's last texel");
        wl::scene_texel(960, 540, 1920, 1080, 1280, 720, &tx, &ty);
        check(tx == 640 && ty == 360, "scene_texel: the scene fills the picture");
    }

    // ---- text ----
    {
        std::vector<uint32_t> cps;
        wl::code_points("A\xC3\xA9\xE2\x82\xAC\xFF", 7, cps);
        check(cps.size() == 4 && cps[0] == 'A' && cps[1] == 0xE9 && cps[2] == 0x20AC && cps[3] == 0xFFFD,
              "code_points: ASCII, Latin-1, past it, and a broken byte");
        wl::Glyph g[wl::kChars];
        std::memset(g, 0, sizeof g);
        for (int i = 0; i < wl::kChars; i++) g[i] = {(float)i, 0, (float)i + 8, 10, 1, -10, 10};   // (each 8 x 10, its top 10 above)
        g[0] = {0, 0, 0, 0, 0, 0, 5};   // (the space: no box)
        std::vector<wl::LetterQuad> q;
        float box[4];
        wl::layout_text("A B\xE2\x82\xAC", 6, g, 256, 64, 16, 12, q, box);
        check(q.size() == 3, "layout_text: the space has no quad; the euro sign is a ? (past Latin-1)");
        check(near(box[0], -17.5, 1e-4) && near(box[2], 17.5, 1e-4) && box[1] == 0 && box[3] == 16,
              "layout_text: the text's box centred on its point, its line's height high");
        check(near(q[0].rect[0], -17.5 + 1, 1e-4) && near(q[0].rect[3], 16 - 12 + 10, 1e-4) && near(q[0].rect[1], 16 - 12, 1e-4),
              "layout_text: a letter from the pen and the baseline (4 above the bottom), y up");
        check(near(q[2].uv[0], ('?' - 32) / 256.0, 1e-6), "layout_text: the ? letter's uv");
    }

    // ---- the host's list as quads ----
    {
        MkwVkWorldItem items[5];
        std::memset(items, 0, sizeof items);
        items[0].kind = MKWVK_WORLD_LINE, items[0].size = 2, items[0].color = 0xff0000ff, items[0].far_m = 60, items[0].fade_m = 12;
        items[0].b[0] = 1;
        items[1].kind = MKWVK_WORLD_QUAD, items[1].image = 1, items[1].size = 1, items[1].far_m = 60;   // (an image 2:1)
        items[2].kind = MKWVK_WORLD_QUAD, items[2].image = 2, items[2].size = 1, items[2].far_m = 60;   // (still loading)
        items[3].kind = MKWVK_WORLD_TEXT_ITEM, items[3].size = 0.5f, items[3].text = 0, items[3].text_len = 2;
        items[3].background = 0x00000080, items[3].occlude = MKWVK_WORLD_OCCLUDE_FADE, items[3].far_m = 60;
        items[4].kind = MKWVK_WORLD_QUAD, items[4].size = 32, items[4].pixels = 1, items[4].far_m = 60;   // (a plain square)
        MkwVkUiImage imgs[2];
        std::memset(imgs, 0, sizeof imgs);
        static const uint8_t px[8 * 4 * 4] = {0};
        imgs[0] = {7, MKWVK_UI_IMAGE_READY, 8, 4, px};
        imgs[1] = {8, MKWVK_UI_IMAGE_LOADING, 0, 0, nullptr};
        MkwVkWorldList l{};
        l.version = MKWVK_WORLD_VERSION, l.nitems = 5, l.items = items, l.ntext = 2, l.text = "Hi", l.nimages = 2, l.images = imgs;
        wl::Glyph g[wl::kChars];
        for (int i = 0; i < wl::kChars; i++) g[i] = {0, 0, 8, 10, 0, -10, 9};
        std::vector<wl::Quad> quads;
        std::vector<wl::Group> groups;
        wl::build(l, g, 256, 64, 16, 12, quads, groups);
        check(quads.size() == 1 + 1 + 1 + 2 + 1, "build: a line, an image, a square, a text's background and its two letters");
        check(groups.size() == 3 && groups[0].texture == 0 && groups[0].count == 3 && groups[1].texture == 1 && groups[1].count == 2 &&
                  groups[2].texture == 2 && groups[2].count == 1,
              "build: grouped by texture (none: the line, the square, the background; the font; the ready image)");
        const wl::Quad& line = quads[0];
        check((line.e[1] & wl::kKindMask) == wl::kFlagLine && line.a[3] == 2 && line.b[0] == 1 && line.d[0] == 60 && line.d[1] == 12 &&
                  line.e[0] == 0xff0000ff,
              "build: a line's ends, width, distances and colour");
        const wl::Quad& square = quads[2];   // (the group's order: the line, the text's background, the square)
        check((square.e[1] & wl::kPixels) && square.a[3] == 32 && square.b[0] == -0.5f && square.b[2] == 0.5f,
              "build: a square in pixels, as wide as high");
        const wl::Quad& bg = quads[1];
        check(bg.e[0] == 0x00000080 && (bg.e[1] & wl::kTexBits) == wl::kTexNone &&
                  ((bg.e[1] >> wl::kOccludeShift) & 3) == MKWVK_WORLD_OCCLUDE_FADE && bg.b[0] < -9 && bg.b[2] > 9,
              "build: the text's background in its own colour, around its letters, with the text's occlusion");
        check(near(bg.a[3], 0.5 / 16, 1e-7), "build: a text's unit is its size over the font's line height");
        const wl::Quad& image = quads[5];
        check((image.e[1] & wl::kTexBits) == wl::kTexImage && image.b[0] == -1 && image.b[2] == 1 && image.b[3] == 1,
              "build: an image as wide as its shape (2:1, its height 1)");
        std::vector<wl::Quad> q2;
        std::vector<wl::Group> g2;
        wl::build(l, nullptr, 0, 0, 0, 0, q2, g2);
        check(q2.size() == 3, "build: with no font, texts are left out");
    }

    if (failed) {
        printf("world_layer_test: %d failed\n", failed);
        return 1;
    }
    printf("world_layer_test: all passed\n");
    return 0;
}
