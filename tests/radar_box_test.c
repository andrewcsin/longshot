/* tests/test_radar_box.py: the radar marks' wire boxes (gpu/vk/radar_box.h), no game: the "[x0 y0 z0 x1 y1 z1]"
   text (good, none, malformed, min above max, not finite, too big), the corners turned by the yaw (forward = +z at yaw 0, (sin, cos) after)
   and the near-plane clip of an edge. */
#include "radar_box.h"

#include <stdio.h>
#include <string.h>

static int failed;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) failed++, printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-4f)

int main(void) {
    float lo[3] = {9, 9, 9}, hi[3] = {9, 9, 9};
    int used = -1;
    const char* t = " [-1.5 0 -0.5 1.5 3 2.5] Stalfos";
    CHECK(mkwvk_box_parse(t, lo, hi, &used) == 1 && NEAR(lo[0], -1.5f) && NEAR(hi[2], 2.5f) && NEAR(hi[1], 3.0f));
    CHECK(!strcmp(&t[used], " Stalfos"));
    const char* t2 = "[1 2 3 4 5 6]Moblin";
    CHECK(mkwvk_box_parse(t2, lo, hi, &used) == 1 && !strcmp(&t2[used], "Moblin"));
    CHECK(mkwvk_box_parse("[1 2 3 4 5 6 ]", lo, hi, &used) == 1);
    CHECK(mkwvk_box_parse(" Stalfos", lo, hi, &used) == 0 && used == 0);
    CHECK(mkwvk_box_parse("", lo, hi, &used) == 0);
    CHECK(mkwvk_box_parse("[1 2 3 4 5] Foo", lo, hi, &used) == -1);
    CHECK(mkwvk_box_parse("[1 2 3 4 5 6 Foo", lo, hi, &used) == -1);
    CHECK(mkwvk_box_parse("[1 2 3 0 5 6] Foo", lo, hi, &used) == -1);   /* min above max */
    CHECK(mkwvk_box_parse("[1 2 3 nan 5 6] Foo", lo, hi, &used) == -1);
    CHECK(mkwvk_box_parse("[-5000 0 0 1 1 1] Foo", lo, hi, &used) == -1);
    CHECK(mkwvk_box_parse("[0 0 0 0 0 0] Dot", lo, hi, &used) == 1);   /* a flat box is allowed */

    /* corners: bit 1 x, 2 y, 4 z; at yaw 0 the +z face is to the marker's +z */
    const float bmin[3] = {-1, 0, -2}, bmax[3] = {1, 3, 4}, at[3] = {10, 5, 20};
    float c[8][3];
    mkwvk_box_corners(bmin, bmax, 0.0f, at, c);
    CHECK(NEAR(c[0][0], 9) && NEAR(c[0][1], 5) && NEAR(c[0][2], 18));
    CHECK(NEAR(c[7][0], 11) && NEAR(c[7][1], 8) && NEAR(c[7][2], 24));
    /* yaw 90 degrees: forward (sin, cos) = +x, right (cos, -sin) = -z: local z 4 lands at x +4, local x 1 at z -1 */
    mkwvk_box_corners(bmin, bmax, 1.5707963f, at, c);
    CHECK(NEAR(c[7][0], 14) && NEAR(c[7][2], 19) && NEAR(c[7][1], 8));
    CHECK(NEAR(c[0][0], 8) && NEAR(c[0][2], 21));
    /* yaw 180: forward -z */
    mkwvk_box_corners(bmin, bmax, 3.14159265f, at, c);
    CHECK(NEAR(c[4][2], 16) && NEAR(c[4][0], 11));   /* local (-1, 0, 4) */
    /* every edge joins corners that differ in exactly one bit, and the 12 are distinct */
    for (int i = 0; i < 12; i++) {
        const int d = mkwvk_box_edges[i][0] ^ mkwvk_box_edges[i][1];
        CHECK(d == 1 || d == 2 || d == 4);
        for (int j = 0; j < i; j++)
            CHECK(!(mkwvk_box_edges[i][0] == mkwvk_box_edges[j][0] && mkwvk_box_edges[i][1] == mkwvk_box_edges[j][1]));
    }

    /* near-plane clip (camera looks down -z, depth = -z, near 0.1) */
    float a[3] = {0, 0, -5}, b[3] = {2, 0, -3};
    CHECK(mkwvk_box_clip_near(a, b, 0.1f) == 1 && NEAR(a[2], -5) && NEAR(b[0], 2));   /* wholly in front: unchanged */
    float p[3] = {0, 0, 1}, q[3] = {0, 0, 2};
    CHECK(mkwvk_box_clip_near(p, q, 0.1f) == 0);   /* wholly behind: dropped */
    float e[3] = {0, 0, 2}, f[3] = {4, 0, -2};   /* e behind the eye, f at depth 2: cut where depth is 0.1 */
    CHECK(mkwvk_box_clip_near(e, f, 0.1f) == 1 && NEAR(-e[2], 0.1f) && NEAR(e[0], 4.0f * (2.1f / 4.0f)) && NEAR(f[0], 4) && NEAR(f[2], -2));
    float g[3] = {4, 0, -2}, h[3] = {0, 0, 2};   /* the other way round */
    CHECK(mkwvk_box_clip_near(g, h, 0.1f) == 1 && NEAR(-h[2], 0.1f) && NEAR(h[0], 2.1f));

    if (failed) return 1;
    printf("radar_box_test: ok\n");
    return 0;
}
