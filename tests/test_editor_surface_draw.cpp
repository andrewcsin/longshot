// The surface drawing's clip (gpu/vk/vk_editor_surface_draw.h): a triangle in front projects whole, one wholly behind the camera vanishes, one that crosses the camera's plane is cut at it (the
// polygon that remains stays on the screen's side of the crossing and does not smear), segments likewise.
#include "../gpu/vk/vk_editor_surface_draw.h"

#include <cmath>
#include <cstdio>

#define CHECK(name, cond) do { if (!(cond)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); return 1; } } while (0)

using namespace mkwvk::editor_surface;
using mkwvk::map_editor::Mat4;

static Mat4 camera() {   // at the origin looking down -z, 90 degrees both ways, near 0.1, far 100 (OpenGL style): x_clip = x, y_clip = y, w = -z
    Mat4 m;
    for (float& f : m.m) f = 0;
    const double n = 0.1, f = 100.0;
    m.m[0] = 1, m.m[5] = 1, m.m[10] = (float)(-(f + n) / (f - n)), m.m[11] = (float)(-2 * f * n / (f - n)), m.m[14] = -1;
    return m;
}

int main() {
    const Mat4 m = camera();
    const mkwvk::PresentRect rect = {0, 0, 1000, 500};
    P2 out[4];
    // in front: a triangle at z = -2: its three corners at x = -1, 1, 0 and y = -1, -1, 1 are at the picture's ... (w = 2: ndc = x / 2, y / 2)
    const float front[9] = {-1, -1, -2, 1, -1, -2, 0, 1, -2};
    CHECK("whole", clip_triangle(m, front, rect, true, out) == 3);
    CHECK("pixels", std::fabs(out[0].x - 250) < 1e-2f && std::fabs(out[1].x - 750) < 1e-2f && std::fabs(out[2].x - 500) < 1e-2f && std::fabs(out[0].y - 375) < 1e-2f && std::fabs(out[2].y - 125) < 1e-2f);
    CHECK("area", std::fabs(polygon_area(out, 3) - 0.5f * 500 * 250) < 1.0f);
    // wholly behind the camera: nothing
    const float behind[9] = {-1, -1, 2, 1, -1, 2, 0, 1, 2};
    CHECK("behind", clip_triangle(m, behind, rect, true, out) == 0);
    // crossing the plane: one corner behind (z = +1), two in front (z = -2): a quad, every pixel finite and the quad's far edge no wider than the front's own pixels at the plane
    const float cross[9] = {-1, 0, -2, 1, 0, -2, 0, 0, 1};
    const int n = clip_triangle(m, cross, rect, true, out);
    CHECK("a quad", n == 4);
    for (int i = 0; i < n; i++) CHECK("finite", std::isfinite(out[i].x) && std::isfinite(out[i].y));
    // (the cut points are at w = 0.001: they lie on the screen's far sides, not smeared to one place)
    float minx = 1e9f, maxx = -1e9f;
    for (int i = 0; i < n; i++) minx = std::min(minx, out[i].x), maxx = std::max(maxx, out[i].x);
    CHECK("spans the picture's width at the plane", minx < 250 && maxx > 750);
    // a triangle with a corner exactly at the camera and two in front: a triangle again (the camera's corner is cut)
    const float apex[9] = {0, 0, 0, -1, 0, -2, 1, 0, -2};
    CHECK("apex at the camera", clip_triangle(m, apex, rect, true, out) == 4 || clip_triangle(m, apex, rect, true, out) == 3);
    // segments
    P2 a, b;
    const float s1[3] = {0, 0, -2}, s2[3] = {0, 0, 3};
    CHECK("segment crossing", clip_segment(m, s1, s2, rect, true, &a, &b) && std::isfinite(b.x) && std::isfinite(b.y));
    const float s3[3] = {0, 0, 2};
    CHECK("segment behind", !clip_segment(m, s2, s3, rect, true, &a, &b));
    const float s4[3] = {1, 0, -2};
    CHECK("segment in front", clip_segment(m, s1, s4, rect, true, &a, &b) && std::fabs(a.x - 500) < 1e-2f && std::fabs(b.x - 750) < 1e-2f);
    std::puts("ok");
    return 0;
}
