/* The gameplay camera, for mods: host/game/camera.h.

   Two records, each under a sequence count: the view as the hooks last saw it (the game's job workers write it, the main
   thread reads it) and the override (the main thread writes it, the hooks read it). A writer takes its record's count from
   even to odd with a compare-and-swap, writes, and stores it even again; a reader copies the record between two equal even
   counts, and throws a torn copy away. The records' bytes are atomics, 8-byte words loaded and stored relaxed, so a copy
   made while a writer writes is a torn copy, never a data race. A hook skips a record another thread is writing (the next
   build records it again); the main thread's writes wait for it, as they must land: the override, and a new watch's reset
   of the matrix. Watching carries a generation, counted once more by each new watch inside the record's count: a hook
   writes only for the watch it looked at, so one in flight across a new watch never writes over its reset
   (tests/test_game_camera_race.py). */
#include "camera.h"

#include <string.h>

int64_t hos_now_ns(void);

typedef struct {
    int on, pad;
    double eye[3], target[3], fov;
} Override;

enum { LAST_WORDS = sizeof(GameCamera) / 8, SET_WORDS = sizeof(Override) / 8, MOST_WORDS = 16 };
_Static_assert(sizeof(GameCamera) % 8 == 0 && sizeof(Override) % 8 == 0, "the records are copied in 8-byte words");
_Static_assert(LAST_WORDS <= MOST_WORDS && SET_WORDS <= MOST_WORDS, "a record's copy fits its buffer");

static int active, set_on;
static unsigned watch;   /* (the watch's generation times 2, plus 1 while watching) */
static unsigned last_seq, set_seq;
static uint64_t last_w[LAST_WORDS], set_w[SET_WORDS];

static void words_out(const uint64_t *w, void *to, int n) {
    uint64_t v[MOST_WORDS];
    for (int i = 0; i < n; i++) v[i] = __atomic_load_n(&w[i], __ATOMIC_RELAXED);
    memcpy(to, v, (size_t)n * 8);
}
static void words_in(uint64_t *w, const void *from, int n) {
    uint64_t v[MOST_WORDS];
    memcpy(v, from, (size_t)n * 8);
    for (int i = 0; i < n; i++) __atomic_store_n(&w[i], v[i], __ATOMIC_RELAXED);
}

/* A record's count taken odd: 1, the even count it had in *s; 0 while another thread has it (wait: until it gives it) */
static int take(unsigned *seq, unsigned *s, int wait) {
    for (;;) {
        unsigned v = __atomic_load_n(seq, __ATOMIC_RELAXED);
        if (!(v & 1u) && __atomic_compare_exchange_n(seq, &v, v + 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            __atomic_thread_fence(__ATOMIC_RELEASE);   /* (the odd count before any of the words written after it) */
            *s = v;
            return 1;
        }
        if (!wait) return 0;
    }
}
static void give(unsigned *seq, unsigned s) { __atomic_store_n(seq, s + 2u, __ATOMIC_RELEASE); }

/* A whole copy of a record between two equal even counts: 1, or 0 when every try was torn */
static int copy_of(const unsigned *seq, const uint64_t *w, void *to, int n) {
    for (int tries = 0; tries < 64; tries++) {
        const unsigned a = __atomic_load_n(seq, __ATOMIC_ACQUIRE);
        if (a & 1u) continue;
        words_out(w, to, n);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (__atomic_load_n(seq, __ATOMIC_RELAXED) == a) return 1;
    }
    return 0;
}

static void update_active(void) {
    __atomic_store_n(&active, (__atomic_load_n(&watch, __ATOMIC_RELAXED) & 1u) || __atomic_load_n(&set_on, __ATOMIC_RELAXED),
                     __ATOMIC_RELEASE);
}

int game_camera_active(void) { return __atomic_load_n(&active, __ATOMIC_ACQUIRE); }

void game_camera_watch(int on) {
    const unsigned w = __atomic_load_n(&watch, __ATOMIC_RELAXED);
    if (on && !(w & 1u)) {   /* (a new watch: the matrix from before is no record, and a hook of the old one writes nothing) */
        unsigned s = 0;
        take(&last_seq, &s, 1);
        GameCamera c;
        words_out(last_w, &c, LAST_WORDS);
        c.matrix_ns = 0;
        words_in(last_w, &c, LAST_WORDS);
        __atomic_store_n(&watch, (w | 1u) + 2u, __ATOMIC_RELAXED);
        give(&last_seq, s);
    } else if (!on && (w & 1u)) {
        __atomic_store_n(&watch, w & ~1u, __ATOMIC_RELAXED);
    }
    update_active();
}

int game_camera_last(GameCamera *out) {
    GameCamera copy;
    if (!copy_of(&last_seq, last_w, &copy, LAST_WORDS)) return -1;
    if (!copy.at_ns || hos_now_ns() - copy.at_ns > GAME_CAMERA_LIVE_NS) return 0;
    *out = copy;
    return 1;
}

void game_camera_set(int on, const double eye[3], const double target[3], double fov) {
    unsigned s = 0;
    take(&set_seq, &s, 1);
    Override v;
    words_out(set_w, &v, SET_WORDS);
    v.on = on != 0;
    if (on) {
        memcpy(v.eye, eye, sizeof v.eye);
        memcpy(v.target, target, sizeof v.target);
        v.fov = fov;
    }
    words_in(set_w, &v, SET_WORDS);
    give(&set_seq, s);
    __atomic_store_n(&set_on, on != 0, __ATOMIC_RELAXED);
    update_active();
}

/* The override as set: 1 when on */
static int get_set(double eye[3], double target[3], double *fov) {
    Override v;
    if (!copy_of(&set_seq, set_w, &v, SET_WORDS)) return 0;
    if (eye) memcpy(eye, v.eye, sizeof v.eye);
    if (target) memcpy(target, v.target, sizeof v.target);
    if (fov) *fov = v.fov;
    return v.on;
}

/* The watch now (its word in *w): 1 while watching */
static int watched(unsigned *w) {
    *w = __atomic_load_n(&watch, __ATOMIC_ACQUIRE);
    return (*w & 1u) != 0;
}

/* A hook's write of the record: taken when no other thread has it and the watch is still the one the hook looked at (w),
   the record in *c to change; 0 when not (the next build records it again) */
static int record_begin(unsigned w, unsigned *s, GameCamera *c) {
    if (!take(&last_seq, s, 0)) return 0;
    if (__atomic_load_n(&watch, __ATOMIC_RELAXED) != w) {   /* (watching ended, or a new watch began, since the hook looked) */
        give(&last_seq, *s);
        return 0;
    }
    words_out(last_w, c, LAST_WORDS);
    return 1;
}
static void record_end(unsigned s, const GameCamera *c) {
    words_in(last_w, c, LAST_WORDS);
    give(&last_seq, s);
}

static void record(unsigned w, const double eye[3], const double target[3], const float *angle) {
    unsigned s = 0;
    GameCamera c;
    if (!record_begin(w, &s, &c)) return;
    if (eye) {
        memcpy(c.eye, eye, sizeof c.eye);
        memcpy(c.target, target, sizeof c.target);
        c.at_ns = hos_now_ns();
    }
    if (angle) c.fov = *angle;
    record_end(s, &c);
}

int game_camera_view_hook(const double eye[3], const double target[3], double out_eye[3], double out_target[3]) {
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) return 0;
    const int on = get_set(out_eye, out_target, NULL);
    unsigned w = 0;
    /* (with an override on, what the camera is now is the override's: game.camera.state() says so) */
    if (watched(&w)) record(w, on ? out_eye : eye, on ? out_target : target, NULL);
    return on;
}

void game_camera_matrix_hook(const float m[12]) {
    unsigned w = 0, s = 0;
    if (!watched(&w)) return;
    for (int i = 0; i < 12; i++)
        if (!(m[i] == m[i]) || m[i] > 1e7f || m[i] < -1e7f) return;   /* (no matrix: a NaN or a stray value) */
    GameCamera c;
    if (!record_begin(w, &s, &c)) return;
    memcpy(c.matrix, m, sizeof c.matrix);
    c.matrix_ns = hos_now_ns();
    record_end(s, &c);
}

int game_camera_fov_hook(float *angle) {
    if (!__atomic_load_n(&active, __ATOMIC_ACQUIRE)) return 0;
    double fov = 0;
    const int on = get_set(NULL, NULL, &fov) && fov > 0;
    if (on) *angle = (float)fov;
    unsigned w = 0;
    if (watched(&w)) record(w, NULL, NULL, angle);
    return on;
}
