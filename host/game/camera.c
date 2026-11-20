/* The gameplay camera, for mods: host/game/camera.h. */
#include "camera.h"

#include <string.h>

int64_t hos_now_ns(void);

static int active, watching;
static unsigned last_seq, set_seq;
static GameCamera last;
static struct {
    int on;
    double eye[3], target[3], fov;
} set;

static void update_active(void) {
    __atomic_store_n(&active, __atomic_load_n(&watching, __ATOMIC_RELAXED) || set.on, __ATOMIC_RELEASE);
}

int game_camera_active(void) { return __atomic_load_n(&active, __ATOMIC_ACQUIRE); }

void game_camera_watch(int on) {
    if (on && !__atomic_load_n(&watching, __ATOMIC_RELAXED)) last.matrix_ns = 0;   /* (a matrix from before is no record) */
    __atomic_store_n(&watching, on != 0, __ATOMIC_RELAXED);
    update_active();
}

int game_camera_last(GameCamera *out) {
    for (int tries = 0; tries < 64; tries++) {
        const unsigned a = __atomic_load_n(&last_seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        GameCamera copy;
        memcpy(&copy, &last, sizeof copy);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&last_seq, __ATOMIC_RELAXED) != a) continue;
        if (!copy.at_ns || hos_now_ns() - copy.at_ns > GAME_CAMERA_LIVE_NS) return 0;
        *out = copy;
        return 1;
    }
    return -1;
}

void game_camera_set(int on, const double eye[3], const double target[3], double fov) {
    __atomic_add_fetch(&set_seq, 1u, __ATOMIC_ACQ_REL);
    set.on = on != 0;
    if (on) {
        memcpy(set.eye, eye, sizeof set.eye);
        memcpy(set.target, target, sizeof set.target);
        set.fov = fov;
    }
    __atomic_add_fetch(&set_seq, 1u, __ATOMIC_RELEASE);
    update_active();
}

/* The override as set: 1 when on */
static int get_set(double eye[3], double target[3], double *fov) {
    for (int tries = 0; tries < 64; tries++) {
        const unsigned a = __atomic_load_n(&set_seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        const int on = set.on;
        if (eye) memcpy(eye, set.eye, sizeof set.eye);
        if (target) memcpy(target, set.target, sizeof set.target);
        if (fov) *fov = set.fov;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(&set_seq, __ATOMIC_RELAXED) != a) continue;
        return on;
    }
    return 0;
}

/* The record written by one thread at a time (the others skip it: the next build records it again) */
static void record(const double eye[3], const double target[3], const float *angle) {
    unsigned s = __atomic_load_n(&last_seq, __ATOMIC_RELAXED);
    if ((s & 1u) || !__atomic_compare_exchange_n(&last_seq, &s, s + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    if (eye) {
        memcpy(last.eye, eye, sizeof last.eye);
        memcpy(last.target, target, sizeof last.target);
        last.at_ns = hos_now_ns();
    }
    if (angle) last.fov = *angle;
    __atomic_store_n(&last_seq, s + 2u, __ATOMIC_RELEASE);
}

int game_camera_view_hook(const double eye[3], const double target[3], double out_eye[3], double out_target[3]) {
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) return 0;
    const int on = get_set(out_eye, out_target, NULL);
    /* (with an override on, what the camera is now is the override's: game.camera.state() says so) */
    if (__atomic_load_n(&watching, __ATOMIC_RELAXED)) record(on ? out_eye : eye, on ? out_target : target, NULL);
    return on;
}

void game_camera_matrix_hook(const float m[12]) {
    if (!__atomic_load_n(&watching, __ATOMIC_ACQUIRE)) return;
    for (int i = 0; i < 12; i++)
        if (!(m[i] == m[i]) || m[i] > 1e7f || m[i] < -1e7f) return;   /* (no matrix: a NaN or a stray value) */
    unsigned s = __atomic_load_n(&last_seq, __ATOMIC_RELAXED);
    if ((s & 1u) || !__atomic_compare_exchange_n(&last_seq, &s, s + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    memcpy(last.matrix, m, sizeof last.matrix);
    last.matrix_ns = hos_now_ns();
    __atomic_store_n(&last_seq, s + 2u, __ATOMIC_RELEASE);
}

int game_camera_fov_hook(float *angle) {
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) return 0;
    double fov = 0;
    const int on = get_set(NULL, NULL, &fov) && fov > 0;
    if (on) *angle = (float)fov;
    if (__atomic_load_n(&watching, __ATOMIC_RELAXED)) record(NULL, NULL, angle);
    return on;
}
