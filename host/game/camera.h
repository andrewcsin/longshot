/* The gameplay camera, for mods (host/game/camera.c; docs/dev/reference/camera.md): its view as the game last built it, and a view a mod
   sets in its place. The game's half runs where the free camera and the field-of-view row already sit: hos_main.c's
   hos_oot_free_view (camera zero's view, after the game's own camera update: nx2/oot_patches.py patch_view) and
   host/oot_fov.c (the projection's vertical angle, the camera.lens hook site). host/modapi/camera.c reads and sets it at the acquire
   phase. Those hooks may run on the game's job workers: each side copies whole records under a sequence count.

   With nothing watched or overridden (no mod uses the camera), each hook costs one relaxed load. */
#ifndef LONGSHOT_GAME_CAMERA_H
#define LONGSHOT_GAME_CAMERA_H
#include <stdint.h>

typedef struct {
    double eye[3], target[3];   /* metres, the game's axes (y up) */
    double fov;                 /* the vertical angle the projection was built with, radians; 0 unknown */
    int64_t at_ns;              /* when the view was last built (hos_now_ns) */
    /* the view matrix the frame is drawn with (the view's +8 after the hooks: the game's, the free camera's or a mod's), as
       the game lays it out: world to view, row-major 3x4, rows right, up and back (the view looks along -back), column 3
       -dot(row, eye). matrix_ns 0 while none was recorded since watching began */
    float matrix[12];
    int64_t matrix_ns;
} GameCamera;

#define GAME_CAMERA_LIVE_NS 250000000LL   /* a view built within it is the camera now (none: a title screen, a load) */

/* Records (1) or stops recording (0) the views the game builds */
void game_camera_watch(int on);
/* The view as last built: 1 while it is live (GAME_CAMERA_LIVE_NS); 0 when none is; -1 when every copy was torn (the
   caller keeps what it had) */
int game_camera_last(GameCamera *out);
/* The view the game builds from now on: on, from eye to target, fov radians (0: the game's own); off: the game's */
void game_camera_set(int on, const double eye[3], const double target[3], double fov);

/* (hos_main.c hos_oot_free_view, camera zero's view) The game's eye and target recorded when watched; 1 with the override's
   eye and target when one is on (the hook writes its matrix instead of the game's), else 0 */
int game_camera_view_hook(const double eye[3], const double target[3], double out_eye[3], double out_target[3]);
/* (host/oot_fov.c, camera zero's projection outside events) The angle recorded when watched; the override's angle in its
   place when one is on with a field of view: 1 with *angle changed */
int game_camera_fov_hook(float *angle);
/* (hos_main.c hos_oot_free_view, once the view's matrix is written for the frame) The 12 floats at the view's +8, recorded
   when watched: World roots and ui.project project with them (host/modapi/camera.c) */
void game_camera_matrix_hook(const float m[12]);
/* 1 when anything is watched or set (the hooks' first look: one relaxed load) */
int game_camera_active(void);

#endif
