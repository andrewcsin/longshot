// The one mapping every editor path uses (gpu/vk/map_editor.h: project() world -> window pixel, pick() window pixel -> scene texel, clip space, ray and, with a depth,
// the world point), at every size the game is played at: the scene's own size is what the game renders (1280x720, or 1707x960 with a render scale), the window and the
// picture's rectangle are what is shown (2560x1440 fullscreen, 3840x2160, a letterboxed picture, an ultrawide window). The round trip must hold in each: a world point
// projected to its pixel and picked there returns to the same ray, at the right texel of the scene's target, and its depth gives the point back.
#include "../gpu/vk/map_editor.h"

#include <cmath>
#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::map_editor;

static Mat4 camera() {   // a perspective camera at (-7.1, 104.3, 58.5) looking along (-0.96, 0.18, -0.23), 45 degrees up and down, 16:9, near 0.1, far 1000.5
    double C[3] = {-7.1, 104.3, 58.5}, f[3] = {-0.96, 0.18, -0.23};
    const auto norm = [](double* v) { const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); for (int i = 0; i < 3; i++) v[i] /= l; };
    norm(f);
    double r[3] = {f[1] * 0 - f[2] * 1, f[2] * 0 - f[0] * 0, f[0] * 1 - f[1] * 0};   // f x up
    norm(r);
    const double u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
    const double V[4][4] = {{r[0], r[1], r[2], -(r[0] * C[0] + r[1] * C[1] + r[2] * C[2])}, {u[0], u[1], u[2], -(u[0] * C[0] + u[1] * C[1] + u[2] * C[2])},
                            {-f[0], -f[1], -f[2], f[0] * C[0] + f[1] * C[1] + f[2] * C[2]}, {0, 0, 0, 1}};
    const double n = 0.1, fa = 1000.5, fy = 1.0 / std::tan(22.5 * 3.14159265358979 / 180.0), fx = fy * 9.0 / 16.0;
    const double P[4][4] = {{fx, 0, 0, 0}, {0, fy, 0, 0}, {0, 0, -(fa + n) / (fa - n), -2 * fa * n / (fa - n)}, {0, 0, -1, 0}};
    Mat4 m;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double s = 0;
            for (int k = 0; k < 4; k++) s += P[i][k] * V[k][j];
            m.m[i * 4 + j] = (float)s;
        }
    return m;
}

struct Case {
    const char* name;
    mkwvk::PresentRect rect;   // where the picture is in the window
    uint32_t scene_w, scene_h; // the scene's target
};

static float stored_depth(float distance) {   // the depth a surface `distance` along the view axis has: OpenGL style, far 1000.5, near 0.1 (ndc -1..1, stored 0..1)
    const double n = 0.1, f = 1000.5, ndc = (f + n) / (f - n) - 2 * f * n / ((f - n) * distance);
    return (float)(0.5 * ndc + 0.5);
}

int main() {
    const Case cases[] = {
        {"1280x720 window, scene 1280x720", {0, 0, 1280, 720}, 1280, 720},
        {"2560x1440 window, scene 1280x720 (a 1440p window)", {0, 0, 2560, 1440}, 1280, 720},
        {"2560x1440 window, scene 1707x960 (a render scale)", {0, 0, 2560, 1440}, 1707, 960},
        {"3840x2160 window, scene 1280x720", {0, 0, 3840, 2160}, 1280, 720},
        {"a 16:9 picture letterboxed in a 2560x1600 window", {0, 80, 2560, 1440}, 1280, 720},
        {"an ultrawide 3440x1440 window with the picture pillarboxed", {440, 0, 2560, 1440}, 1280, 720},
    };
    const Mat4 vp = camera();
    DepthConvention conv;
    conv.ndc_z_zero_to_one = false, conv.reversed = false, conv.flip_y = true;
    // (points in the view: along the forward axis f from the eye, with a sideways and an upward offset of the view's own axes)
    double f[3] = {-0.96, 0.18, -0.23};
    const double fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (double& x : f) x /= fl;
    double r[3] = {-f[2], 0, f[0]};
    const double rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
    r[0] /= rl, r[2] /= rl;
    const double u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
    const double offsets[4][3] = {{1.5, 0.3, 0.1}, {3.0, -0.8, 0.5}, {6.0, 2.0, -1.0}, {12.0, -4.0, 2.5}};   // (distance, right, up)
    Vec3 world[4];
    for (int i = 0; i < 4; i++)
        world[i] = {(float)(-7.1 + f[0] * offsets[i][0] + r[0] * offsets[i][1] + u[0] * offsets[i][2]), (float)(104.3 + f[1] * offsets[i][0] + r[1] * offsets[i][1] + u[1] * offsets[i][2]),
                    (float)(58.5 + f[2] * offsets[i][0] + r[2] * offsets[i][1] + u[2] * offsets[i][2])};
    for (const Case& c : cases) {
        // the picture's centre is clip (0, 0) and the middle texel of the scene, whatever the window
        PickInput mid;
        mid.x = (float)c.rect.x + (float)c.rect.w * 0.5f, mid.y = (float)c.rect.y + (float)c.rect.h * 0.5f, mid.rect = c.rect, mid.scene_w = c.scene_w, mid.scene_h = c.scene_h, mid.conv = conv, mid.view_proj = vp;
        const PickResult m = pick(mid);
        CHECK(c.name, m.inside && std::fabs(m.ndc_x) < 1e-5f && std::fabs(m.ndc_y) < 1e-5f && m.scene_x == c.scene_w / 2 && m.scene_y == c.scene_h / 2);
        // the corners: the first pixel is texel (0, 0), the last the scene's last
        PickInput first = mid, last = mid;
        first.x = (float)c.rect.x + 0.5f, first.y = (float)c.rect.y + 0.5f;
        last.x = (float)(c.rect.x + c.rect.w) - 0.5f, last.y = (float)(c.rect.y + c.rect.h) - 0.5f;
        CHECK(c.name, pick(first).inside && pick(first).scene_x == 0 && pick(first).scene_y == 0 && pick(last).inside && pick(last).scene_x == c.scene_w - 1 && pick(last).scene_y == c.scene_h - 1);
        // the bars are outside the picture
        if (c.rect.x) { PickInput bar = mid; bar.x = (float)c.rect.x - 1.0f; CHECK(c.name, !pick(bar).inside); }
        if (c.rect.y) { PickInput bar = mid; bar.y = (float)c.rect.y - 1.0f; CHECK(c.name, !pick(bar).inside); }
        // the round trip of world points: projected to a pixel, picked there with the depth it has, the same point comes back
        for (const Vec3& w : world) {
            const ProjectResult pr = project(vp, w, conv, c.rect);
            CHECK(c.name, pr.status == ProjectStatus::kOk);
            PickInput in = mid;
            in.x = pr.x, in.y = pr.y, in.has_depth = true, in.depth = pr.depth;
            const PickResult back = pick(in);
            CHECK(c.name, back.inside && back.has_point);
            const double err = std::sqrt(std::pow(back.point.x - w.x, 2) + std::pow(back.point.y - w.y, 2) + std::pow(back.point.z - w.z, 2));
            CHECK(c.name, err < 0.02);   // (a hundredth of a metre at these distances)
            // and the scene texel is the one under the pixel in the picture's own proportions
            CHECK(c.name, back.scene_x == std::min((uint32_t)(back.u * (float)c.scene_w), c.scene_w - 1) && back.scene_y == std::min((uint32_t)(back.v * (float)c.scene_h), c.scene_h - 1));
            // the point is in front of the camera: along the forward direction (the matrix's w row), not behind it
            const double ahead = vp.m[12] * (back.point.x + 7.1) + vp.m[13] * (back.point.y - 104.3) + vp.m[14] * (back.point.z - 58.5);
            CHECK(c.name, ahead > 0.0);
        }
        // a click whose depth is the sky is no point
        PickInput sky = mid;
        sky.has_depth = true, sky.depth = 1.0f;
        CHECK(c.name, !pick(sky).has_point);
    }
    // the same pixel at two window sizes is the same ray (the picture is stretched, not cropped): the centre of the picture's right half, say
    PickInput a, b;
    a.rect = {0, 0, 1280, 720}, a.x = 960, a.y = 180;
    b.rect = {0, 0, 2560, 1440}, b.x = 1920, b.y = 360;
    a.scene_w = b.scene_w = 1280, a.scene_h = b.scene_h = 720, a.conv = b.conv = conv, a.view_proj = b.view_proj = vp;
    const PickResult ra = pick(a), rb = pick(b);
    CHECK("same ray at two sizes", std::fabs(ra.ray_dir.x - rb.ray_dir.x) < 1e-5 && std::fabs(ra.ray_dir.y - rb.ray_dir.y) < 1e-5 && std::fabs(ra.ray_dir.z - rb.ray_dir.z) < 1e-5 && ra.scene_x == rb.scene_x && ra.scene_y == rb.scene_y);
    (void)stored_depth;
    std::puts("ok");
    return 0;
}
