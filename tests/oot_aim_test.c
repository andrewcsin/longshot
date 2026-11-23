/* tests/test_oot_aim.py: the pure pieces of the bridge's `aim` (host/oot_aim.h), no game: the layer names and presets (parsing,
   refusals, the text back), the ray through a point of the picture from a view matrix (eye and direction, the centre and a corner,
   a turned camera), what a normal says (floor, wall, ceiling, slope) and the facing out of a wall, the pad's camera-relative nudge,
   and the ring of place and nudge events (numbering, since, lost ones). */
#include "oot_aim.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failed;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) failed++, printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 1e-3f)

/* a view (world to camera) for a camera at eye turned by yaw about +y: camera -z (forward) toward (sin yaw, 0, cos yaw) */
static void view_at(float v[12], const float eye[3], float yaw) {
    const float fx = sinf(yaw), fz = cosf(yaw);
    const float right[3] = {-fz, 0, fx}, up[3] = {0, 1, 0}, back[3] = {-fx, 0, -fz};
    const float *rows[3] = {right, up, back};
    for (int r = 0; r < 3; r++) {
        float t = 0;
        for (int i = 0; i < 3; i++) v[r * 4 + i] = rows[r][i], t += rows[r][i] * eye[i];
        v[r * 4 + 3] = -t;
    }
}

int main(void) {
    uint64_t m = 0;
    char text[400];
    /* layers: presets, names (case ignored), bit numbers, refusals */
    CHECK(oot_aim_layers_parse("", &m) && m == OOT_AIM_SOLID);
    CHECK(oot_aim_layers_parse(NULL, &m) && m == OOT_AIM_SOLID);
    CHECK(oot_aim_layers_parse("all", &m) && m == OOT_AIM_ALL && !(m >> 3 & 1) && (m >> 4 & 1) && !(m >> 14 & 1));
    CHECK(oot_aim_layers_parse("character,GROUNDOBJECT", &m) && m == ((1ull << 4) | (1ull << 2)));
    CHECK(oot_aim_layers_parse("solid+Water", &m) && m == (OOT_AIM_SOLID | (1ull << 5)));
    CHECK(oot_aim_layers_parse("0 21", &m) && m == ((1ull << 0) | (1ull << 21)));
    CHECK(!oot_aim_layers_parse("22", &m));
    CHECK(!oot_aim_layers_parse("Ground", &m));   /* (not a name of the block) */
    CHECK(!oot_aim_layers_parse("solid,x", &m));
    oot_aim_layers_text((1ull << 2) | (1ull << 4), text, sizeof text);
    CHECK(!strcmp(text, "GroundObject,Character"));
    oot_aim_layers_text(OOT_AIM_SOLID, text, sizeof text);
    CHECK(!strcmp(text, "Object,SmallObject,GroundObject,GroundHighRes,GroundHighResSmooth,GroundHighResRough,GroundStaticTree,HitOnlyGround,LowTree"));
    CHECK(OOT_AIM_LAYERS == 22 && !strcmp(oot_aim_layer_names[14], "NoHit") && !strcmp(oot_aim_layer_names[15], "CustomReceiver"));

    /* the ray: the centre looks where the camera looks, from the eye */
    float v[12], eye[3], dir[3];
    const float at[3] = {99.5f, 106.9f, -30.0f};
    view_at(v, at, 0.0f);
    CHECK(oot_aim_view_ray(v, 1.0f, 16.0f / 9.0f, 0.5f, 0.5f, eye, dir));
    CHECK(NEAR(eye[0], 99.5f) && NEAR(eye[1], 106.9f) && NEAR(eye[2], -30.0f));
    CHECK(NEAR(dir[0], 0) && NEAR(dir[1], 0) && NEAR(dir[2], 1));
    view_at(v, at, 1.5707963f);   /* (turned toward +x) */
    CHECK(oot_aim_view_ray(v, 1.0f, 16.0f / 9.0f, 0.5f, 0.5f, eye, dir));
    CHECK(NEAR(eye[0], 99.5f) && NEAR(eye[2], -30.0f) && NEAR(dir[0], 1) && NEAR(dir[2], 0));
    /* the top of the picture: up by half the field of view */
    CHECK(oot_aim_view_ray(v, 1.0f, 16.0f / 9.0f, 0.5f, 0.0f, eye, dir));
    CHECK(NEAR(atan2f(dir[1], dir[0]), 0.5f));
    /* the right edge: toward the camera's right, which for a camera looking +x is +z */
    CHECK(oot_aim_view_ray(v, 1.0f, 1.0f, 1.0f, 0.5f, eye, dir));
    CHECK(dir[2] > 0.4f && NEAR(dir[1], 0));
    /* refusals */
    CHECK(!oot_aim_view_ray(v, 0.0f, 1.0f, 0.5f, 0.5f, eye, dir));
    CHECK(!oot_aim_view_ray(v, 1.0f, 1.0f, 1.5f, 0.5f, eye, dir));
    float bad[12] = {0};
    CHECK(!oot_aim_view_ray(bad, 1.0f, 1.0f, 0.5f, 0.5f, eye, dir));

    /* surfaces and the facing out of a wall */
    const float up[3] = {0, 1, 0}, down[3] = {0, -1, 0}, wall[3] = {1, 0, 0}, ramp[3] = {0, 0.6f, 0.8f}, none[3] = {0, 0, 0};
    CHECK(!strcmp(oot_aim_surface(up), "floor") && !strcmp(oot_aim_surface(down), "ceiling") && !strcmp(oot_aim_surface(wall), "wall"));
    CHECK(!strcmp(oot_aim_surface(ramp), "slope") && !strcmp(oot_aim_surface(none), "none"));
    int ok = 0;
    CHECK(NEAR(oot_aim_yaw_out(wall, &ok), 1.5707963f) && ok);
    const float south[3] = {0, 0, -1};
    CHECK(NEAR(fabsf(oot_aim_yaw_out(south, &ok)), 3.1415927f) && ok);
    CHECK(oot_aim_yaw_out(up, &ok) == 0.0f && !ok);
    CHECK(oot_aim_yaw_out(down, &ok) == 0.0f && !ok);
    /* a vaulted ceiling (normal y -0.8, across the ground 0.6) is a ceiling: no facing; a slope (y 0.6) keeps one */
    const float vault[3] = {0.6f, -0.8f, 0}, steep[3] = {0.8f, 0.6f, 0};
    CHECK(!strcmp(oot_aim_surface(vault), "ceiling") && oot_aim_yaw_out(vault, &ok) == 0.0f && !ok);
    CHECK(!strcmp(oot_aim_surface(steep), "slope") && oot_aim_yaw_out(steep, &ok) != 0.0f && ok);
    CHECK(oot_aim_yaw_out(none, &ok) == 0.0f && !ok);

    /* the nudge: camera looking +z, right is -x (right = (-fz, 0, fx)); up the screen is forward */
    view_at(v, at, 0.0f);
    float d[3];
    CHECK(oot_aim_nudge(v, 4, 0.25f, d) && NEAR(d[0], -0.25f) && NEAR(d[1], 0) && NEAR(d[2], 0));
    CHECK(oot_aim_nudge(v, 2, 0.25f, d) && NEAR(d[2], 0.25f) && NEAR(d[0], 0));
    CHECK(oot_aim_nudge(v, 8 | 1, 0.25f, d) && NEAR(d[2], -0.25f) && NEAR(d[0], 0.25f));
    CHECK(oot_aim_nudge(v, 16, 0.25f, d) && NEAR(d[1], 0.25f));
    CHECK(oot_aim_nudge(v, 32, 0.25f, d) && NEAR(d[1], -0.25f));
    CHECK(!oot_aim_nudge(v, 0, 0.25f, d));
    CHECK(!oot_aim_nudge(v, 1 | 4, 0.25f, d));   /* (left and right at once: no move) */

    /* the ring: numbered from 1, since, lost ones */
    static OotAimRing r;
    OotAimEvent e, out[OOT_AIM_EVENTS];
    memset(&e, 0, sizeof e);
    unsigned lost = 0;
    CHECK(oot_aim_since(&r, 0, out, OOT_AIM_EVENTS, &lost) == 0);
    e.kind = OOT_AIM_PLACE, e.pos[0] = 1;
    CHECK(oot_aim_push(&r, &e) == 1);
    e.kind = OOT_AIM_NUDGE, e.d[0] = 0.25f;
    CHECK(oot_aim_push(&r, &e) == 2);
    CHECK(oot_aim_since(&r, 0, out, OOT_AIM_EVENTS, &lost) == 2 && out[0].seq == 1 && out[0].kind == OOT_AIM_PLACE && out[1].seq == 2 && !lost);
    CHECK(oot_aim_since(&r, 1, out, OOT_AIM_EVENTS, &lost) == 1 && out[0].seq == 2);
    CHECK(oot_aim_since(&r, 2, out, OOT_AIM_EVENTS, &lost) == 0);
    for (int i = 0; i < 100; i++) oot_aim_push(&r, &e);
    CHECK(r.next == 103);
    CHECK(oot_aim_since(&r, 0, out, OOT_AIM_EVENTS, &lost) == OOT_AIM_EVENTS && lost == 102 - OOT_AIM_EVENTS && out[0].seq == 103 - OOT_AIM_EVENTS && out[OOT_AIM_EVENTS - 1].seq == 102);
    CHECK(oot_aim_since(&r, 100, out, 1, &lost) == 1 && out[0].seq == 101 && !lost);

    /* facing (hands-on 17): a floor or slope faces Link, a wall faces out of the wall, a ceiling faces Link */
    {
        const float floor_n[3] = {0, 1, 0}, wall_n[3] = {1, 0, 0}, ceil_n[3] = {0, -1, 0}, slope_n[3] = {0.6f, 0.8f, 0};
        const float hit[3] = {10, 5, 20}, link_east[3] = {14, 5, 20}, link_south[3] = {10, 5, 12}, link_on[3] = {10.01f, 5, 20};
        int fok;
        const char *how;
        CHECK(NEAR(oot_aim_yaw_face(floor_n, hit, link_east, 1, &fok, &how), 1.5707963f) && fok && !strcmp(how, "link"));   /* (Link to the +x side: +pi/2) */
        CHECK(NEAR(fabsf(oot_aim_yaw_face(floor_n, hit, link_south, 1, &fok, &how)), 3.1415927f) && fok);
        CHECK(NEAR(oot_aim_yaw_face(ceil_n, hit, link_east, 1, &fok, &how), 1.5707963f) && fok && !strcmp(how, "link"));
        CHECK(NEAR(oot_aim_yaw_face(slope_n, hit, link_east, 1, &fok, &how), 1.5707963f) && fok && !strcmp(how, "link"));
        CHECK(NEAR(oot_aim_yaw_face(wall_n, hit, link_south, 1, &fok, &how), 1.5707963f) && fok && !strcmp(how, "out"));   /* (a wall ignores Link) */
        CHECK(NEAR(oot_aim_yaw_face(wall_n, hit, link_south, 0, &fok, &how), 1.5707963f) && fok);
        oot_aim_yaw_face(floor_n, hit, link_east, 0, &fok, &how);
        CHECK(!fok && !strcmp(how, "none"));
        oot_aim_yaw_face(floor_n, hit, link_on, 1, &fok, &how);   /* (Link on top of the spot: no direction) */
        CHECK(!fok);
        const float bad_n[3] = {0, 0, 0};
        oot_aim_yaw_face(bad_n, hit, link_east, 1, &fok, &how);
        CHECK(!fok);
    }

    /* the buttons: names, and the single button's tap (place), hold (remove) and separate buttons */
    {
        uint64_t mk = 99;
        CHECK(oot_aim_button_parse("B", &mk) && mk == (1ull << 1));
        CHECK(oot_aim_button_parse("zr", &mk) && mk == (1ull << 9));
        CHECK(oot_aim_button_parse("MINUS", &mk) && mk == (1ull << 11) && oot_aim_button_parse("none", &mk) && mk == 0);
        CHECK(!oot_aim_button_parse("Q", &mk) && !oot_aim_button_parse("", &mk) && !oot_aim_button_parse(NULL, &mk) && !oot_aim_button_parse("AB", &mk));
        const uint64_t B = 1ull << 1, X = 1ull << 2;
        OotAimBtn st;
        uint64_t sw;
        memset(&st, 0, sizeof st);
        const int64_t ms = 1000000LL;
        /* same button: a tap places on the release (the press is kept from the game) */
        CHECK(oot_aim_btn_step(&st, 0, 0, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == 0);
        CHECK(oot_aim_btn_step(&st, B, 100 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == B);
        CHECK(oot_aim_btn_step(&st, B, 200 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == B);
        CHECK(oot_aim_btn_step(&st, 0, 300 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_PLACE && sw == 0);
        CHECK(oot_aim_btn_step(&st, 0, 400 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE);
        /* a hold removes once, at hold time, and its release places nothing */
        CHECK(oot_aim_btn_step(&st, B, 1000 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE);
        CHECK(oot_aim_btn_step(&st, B, 1500 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE);
        CHECK(oot_aim_btn_step(&st, B, 1600 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_REMOVE && sw == B);
        CHECK(oot_aim_btn_step(&st, B, 1900 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE);
        CHECK(oot_aim_btn_step(&st, 0, 2000 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == 0);
        /* a tap, a tap: two places */
        CHECK(oot_aim_btn_step(&st, B, 3000 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE);
        CHECK(oot_aim_btn_step(&st, 0, 3050 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_PLACE);
        CHECK(oot_aim_btn_step(&st, B, 3100 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE);
        CHECK(oot_aim_btn_step(&st, 0, 3150 * ms, B, B, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_PLACE);
        /* two buttons: B places on the press, X removes on the press, others are left alone */
        memset(&st, 0, sizeof st);
        CHECK(oot_aim_btn_step(&st, B, 0, B, X, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_PLACE && sw == B);
        CHECK(oot_aim_btn_step(&st, B, 10 * ms, B, X, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == B);
        CHECK(oot_aim_btn_step(&st, 0, 20 * ms, B, X, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == 0);
        CHECK(oot_aim_btn_step(&st, X | 1, 30 * ms, B, X, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_REMOVE && sw == X);
        CHECK(oot_aim_btn_step(&st, 1, 40 * ms, B, 0, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_NONE && sw == 0);   /* (A alone: nothing) */
        /* the remove button switched off */
        CHECK(oot_aim_btn_step(&st, B | X, 50 * ms, B, 0, OOT_AIM_HOLD_NS, &sw) == OOT_AIM_BTN_PLACE && sw == B);
    }

    if (failed) return printf("%d failed\n", failed), 1;
    printf("oot_aim: all passed\n");
    return 0;
}
