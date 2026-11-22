/* The game's halves of longshot/input, longshot/camera and game.pause (host/modapi/input.c and camera.c are the API's), over
   host/game/pad.h, host/game/camera.h and the host's controller and mouse (host/nn_hid.c, host/pad_sdl.c, host/display.c).
   docs/dev/reference/mods-input.md and docs/dev/reference/camera.md say where each comes from. The game-free tests (tests/modrt_test.c) put a scripted game
   in this file's place.

   Features (modapi/schema, has()):

     input, input.action, input.press, input.pad, input.pad.state, input.pad.intercept, input.pointer,
     input.pointer.capture, input.rumble
                                every build: host/nn_hid.c is the one place the game reads the controller
     camera, camera.state, camera.state.fov, camera.override
                                the build whose camera Longshot knows: the free camera's site (nx2/oot_patches.py
                                patch_view) and the field of view's (camera.lens) are only lifted for it; game.state's
                                mode, read from its flags, says it is that build
     game.pause                 the build whose pause manager Longshot knows (host/game/pause.h: its request and release
                                are in the lift), as camera; longshot/ui's hideGameHud (no feature of the schema's: its
                                native.hideGameHud is given or not) the same with the game's layer action */
#include "modrt_internal.h"

#include <string.h>

#include "game/camera.h"
#include "game/pad.h"
#include "game/pause.h"
#include "game/state.h"

int hos_hid_key(int vk);                          /* host/nn_hid.c */
int hos_hid_input_taken(void);                    /* host/nn_hid.c */
void hos_sdl_rumble_mod(double strength, int ms);  /* host/pad_sdl.c */
int hos_mouse_take(int32_t *dx, int32_t *dy);     /* host/display.c */
extern double hos_mouse_sens;                     /* host/nn_hid.c */

bool modrt_input_game_has(lsapi_feature f) {
    switch (f) {
    case LSAPI_FEATURE_INPUT:
    case LSAPI_FEATURE_INPUT_ACTION:
    case LSAPI_FEATURE_INPUT_PRESS:
    case LSAPI_FEATURE_INPUT_RUMBLE:
    case LSAPI_FEATURE_INPUT_PAD:
    case LSAPI_FEATURE_INPUT_PAD_STATE:
    case LSAPI_FEATURE_INPUT_PAD_INTERCEPT:
    case LSAPI_FEATURE_INPUT_POINTER:
    case LSAPI_FEATURE_INPUT_POINTER_CAPTURE:
        return true;
    case LSAPI_FEATURE_CAMERA:
    case LSAPI_FEATURE_CAMERA_STATE:
    case LSAPI_FEATURE_CAMERA_STATE_FOV:
    case LSAPI_FEATURE_CAMERA_OVERRIDE:
        return (game_state_features() & GAME_STATE_MODE) != 0;
    case LSAPI_FEATURE_GAME_PAUSE:
        return (game_state_features() & GAME_STATE_MODE) && (game_pause_features() & GAME_PAUSE_HOLD);
    default:
        return false;
    }
}

/* lsapi_pad_button's order (a b x y l r zl zr plus minus ls rs dpadLeft dpadUp dpadRight dpadDown) as host/nn_hid.c's bits */
static const int hid_bit[GAME_PAD_BUTTONS] = {0, 1, 2, 3, 6, 7, 8, 9, 10, 11, 4, 5, 12, 13, 14, 15};

static uint32_t to_hid(uint32_t api) {
    uint32_t out = 0;
    for (int i = 0; i < GAME_PAD_BUTTONS; i++)
        if (api >> i & 1u) out |= 1u << hid_bit[i];
    return out;
}

static uint32_t from_hid(uint32_t hid) {
    uint32_t out = 0;
    for (int i = 0; i < GAME_PAD_BUTTONS; i++)
        if (hid >> hid_bit[i] & 1u) out |= 1u << i;
    return out;
}

void modrt_game_pad_watch(int on) { game_pad_watch(on); }

int modrt_game_pad_read(ModRtPad *out) {
    GamePad p;
    const int r = game_pad_last(&p);
    if (r <= 0) return r;
    out->connected = p.connected;
    out->buttons = from_hid(p.buttons);
    for (int i = 0; i < 4; i++) out->stick[i] = (float)p.stick[i] / 32767.0f;
    return 1;
}

void modrt_game_pad_publish(int replace, const ModRtPad *pad, uint32_t consume) {
    GamePad p;
    memset(&p, 0, sizeof p);
    if (replace && pad) {
        p.connected = 1;
        p.buttons = to_hid(pad->buttons);
        for (int i = 0; i < 4; i++) {
            const float v = pad->stick[i] < -1.0f ? -1.0f : pad->stick[i] > 1.0f ? 1.0f : pad->stick[i];
            p.stick[i] = (int32_t)(v * 32767.0f);
        }
    }
    game_pad_set(replace, &p, to_hid(consume));
}

void modrt_game_pad_press(int button, int64_t until_ns) {
    if (button >= 0 && button < GAME_PAD_BUTTONS) game_pad_press(hid_bit[button], until_ns);
}

void modrt_game_pad_press_set(int button, int64_t until_ns) {
    if (button >= 0 && button < GAME_PAD_BUTTONS) game_pad_press_set(hid_bit[button], until_ns);
}

void modrt_game_pointer_hold(int on) { game_pointer_hold(on); }

int modrt_game_key_down(const char *name) {
    const int vk = game_pad_key_vk(name);
    return vk ? hos_hid_key(vk) : -1;
}

int modrt_game_input_taken(void) { return hos_hid_input_taken(); }

void modrt_game_rumble(double strength, int ms) { hos_sdl_rumble_mod(strength, ms); }

int modrt_game_pointer_take(double *dx, double *dy) {
    int32_t x = 0, y = 0;
    const int captured = hos_mouse_take(&x, &y);
    const double sens = hos_mouse_sens > 0 ? hos_mouse_sens : 1.0;
    *dx = x * sens, *dy = y * sens;
    return captured;
}

void modrt_game_camera_watch(int on) { game_camera_watch(on); }

int modrt_game_camera_read(double eye[3], double target[3], double *fov, int *has_fov) {
    GameCamera cam;
    const int r = game_camera_last(&cam);
    if (r <= 0) return r;
    memcpy(eye, cam.eye, sizeof cam.eye);
    memcpy(target, cam.target, sizeof cam.target);
    *has_fov = cam.fov > 0;
    *fov = cam.fov * (180.0 / 3.14159265358979323846);
    return 1;
}

extern volatile float hos_wide_ratio;   /* host/hos_main.c: the widescreen picture's ratio, the cameras' (the wide.* hook sites); 0 16:9 */

int modrt_game_camera_view(ModRtView *out) {
    GameCamera cam;
    const int r = game_camera_last(&cam);
    if (r <= 0) return r;
    memset(out, 0, sizeof *out);
    memcpy(out->eye, cam.eye, sizeof cam.eye);
    memcpy(out->target, cam.target, sizeof cam.target);
    out->fov = cam.fov;
    const float wide = hos_wide_ratio;
    out->aspect = wide > 0.0f ? (double)wide : 16.0 / 9.0;
    /* (the matrix is recorded where the eye is, in the same view build: one older than the eye by more than a frame or two
       is from before a load, and the eye's is used) */
    if (cam.matrix_ns && cam.at_ns - cam.matrix_ns < 100000000LL && cam.matrix_ns - cam.at_ns < 100000000LL) {
        out->has_matrix = 1;
        for (int i = 0; i < 12; i++) out->rows[i / 4][i % 4] = cam.matrix[i];
        /* (the eye the matrix holds, -R^T t, against the one recorded beside it: a run's check of the layout, said once) */
        double e[3];
        for (int k = 0; k < 3; k++)
            e[k] = -(out->rows[0][k] * out->rows[0][3] + out->rows[1][k] * out->rows[1][3] + out->rows[2][k] * out->rows[2][3]);
        const double dx = e[0] - cam.eye[0], dy = e[1] - cam.eye[1], dz = e[2] - cam.eye[2];
        static int told;
        if (dx * dx + dy * dy + dz * dz > 0.25 && told < 3)
            told++, hos_log_at(MODRT_LOG_WARN, "mods: camera: the view matrix's eye (%.2f %.2f %.2f) is not the recorded eye (%.2f %.2f %.2f)",
                            e[0], e[1], e[2], cam.eye[0], cam.eye[1], cam.eye[2]);
    }
    return 1;
}

void modrt_game_camera_override(int on, const double eye[3], const double target[3], double fov) {
    game_camera_set(on, eye, target, fov > 0 ? fov * (3.14159265358979323846 / 180.0) : 0);
}

int modrt_game_pause(int on) { return game_pause_hold(on); }

int modrt_game_hud_hidable(void) {
    return (game_state_features() & GAME_STATE_MODE) && (game_pause_features() & GAME_PAUSE_HUD);
}

int modrt_game_hud(int on) { return game_hud_hide(on); }

int modrt_game_hud_shown(void) {
    GameState s;
    if (game_state_read(&s) && (s.have & GAME_STATE_MODE) && s.mode == GAME_MODE_MOVIE) return 0;   /* (a cutscene's) */
    return game_hud_shown() != 0;   /* (-1, not read: shown, as with no game to ask) */
}

void modrt_game_hud_frame(void) { game_hud_frame(); }
