/* (longshot; renderer version 47) The radar marks' optional wire boxes, no game and no renderer needed so tests/radar_box_test.c
   can run it in seconds: the text a mark line carries, the eight corners of a box turned by the marker's yaw, and the clipping of an
   edge against the camera's near plane. Used by host/control_radar.inc (parsing `radar set` lines) and gpu/vk/vk_menu.cpp draw_labels3d.

   The text: after a mark's z (and its yaw in degrees for P and V) an optional "[x0 y0 z0 x1 y1 z1]", the box's minimum and maximum
   corners in the actor's own space (feet near y = 0, forward +z, x to its right: the layout of the game's ActorInfo ModelAabbMin and
   ModelAabbMax), then the label. The corners go to the world the way the facing arrow's do: forward (sin yaw, cos yaw), right
   (cos yaw, -sin yaw) across the ground, up y. A box a client sends without a yaw is drawn unturned (yaw 0). */
#ifndef MKWVK_RADAR_BOX_H
#define MKWVK_RADAR_BOX_H
#include <math.h>
#include <stdio.h>
#include <string.h>

#define MKWVK_BOX_LIMIT 1000.0f /* (a corner further from the marker than this, in metres, is not a box) */

/* a corner's bits: 1 x max, 2 y max, 4 z max; an edge joins two corners that differ in one bit */
static const unsigned char mkwvk_box_edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};

/* s, just after a mark's z or yaw: 1 and the box in bmin and bmax with *used the characters through the "]" (spaces before the "["
   included), 0 no box here (*used 0), -1 a "[" that is not a good box (not six finite numbers, a min above a max, or too big) */
static inline int mkwvk_box_parse(const char* s, float bmin[3], float bmax[3], int* used) {
    *used = 0;
    const char* p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '[') return 0;
    float v[6];
    int m = 0;
    if (sscanf(p, "[ %f %f %f %f %f %f%n", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &m) != 6) return -1;
    while (p[m] == ' ' || p[m] == '	') m++;
    if (p[m] != ']') return -1;
    const int n = m + 1;
    for (int i = 0; i < 6; i++)
        if (!isfinite(v[i]) || fabsf(v[i]) > MKWVK_BOX_LIMIT) return -1;
    for (int i = 0; i < 3; i++)
        if (v[i] > v[i + 3]) return -1;
    for (int i = 0; i < 3; i++) bmin[i] = v[i], bmax[i] = v[i + 3];
    *used = (int)(p - s) + n;
    return 1;
}

/* the box's eight corners in the world: the marker at `at`, turned by yaw (radians) */
static inline void mkwvk_box_corners(const float bmin[3], const float bmax[3], float yaw, const float at[3], float out[8][3]) {
    const float fx = sinf(yaw), fz = cosf(yaw), rx = fz, rz = -fx;
    for (int i = 0; i < 8; i++) {
        const float lx = i & 1 ? bmax[0] : bmin[0], ly = i & 2 ? bmax[1] : bmin[1], lz = i & 4 ? bmax[2] : bmin[2];
        out[i][0] = at[0] + rx * lx + fx * lz;
        out[i][1] = at[1] + ly;
        out[i][2] = at[2] + rz * lx + fz * lz;
    }
}

/* an edge's ends in camera space (looking down -z, depth = -z): 0 when it is wholly nearer than `znear`, else 1 with the end(s)
   behind it moved along the edge to depth znear */
static inline int mkwvk_box_clip_near(float a[3], float b[3], float znear) {
    const float da = -a[2], db = -b[2];
    if (da < znear && db < znear) return 0;
    if (da >= znear && db >= znear) return 1;
    const float t = (znear - da) / (db - da);
    float* moved = da < znear ? a : b;
    for (int i = 0; i < 3; i++) moved[i] = a[i] + (b[i] - a[i]) * t;
    return 1;
}
#endif
