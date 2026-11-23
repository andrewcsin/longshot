/* host/game/pad.c and host/game/camera.c, compiled alone with a clock of the test's (tests/test_game_pad.py): what the
   game's hooks do with what script mods set, and that they do nothing with nothing set. */
#include "game/camera.h"
#include "game/pad.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t now_ns = 1000000000LL;
int64_t hos_now_ns(void) { return __atomic_load_n(&now_ns, __ATOMIC_RELAXED); }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* (threads: the game reads on its job workers while the acquire phase reads the record and sets the replacement) */
static volatile int stop_threads;
static long torn_records, torn_reads;

static void *reader_writer(void *arg) {   /* the game's reads: each a whole record (every stick the button word) */
    (void)arg;
    for (uint32_t k = 1; !stop_threads; k = k % 60000 + 1) {
        uint64_t b = k;
        int32_t s[4] = {(int32_t)k, (int32_t)k, (int32_t)k, (int32_t)k};
        game_pad_hook(1, &b, s);
        /* what it reads replaced is one whole replacement: every stick its button word */
        if (b != 0x100 && b != 0x200 && b != k) torn_reads++;
        else if (b != k && (s[0] != (int32_t)b || s[3] != (int32_t)b)) torn_reads++;
    }
    return NULL;
}

static void threads_check(void) {
    game_pad_set(0, NULL, 0);
    game_pad_watch(1);
    pthread_t t[3];
    for (int i = 0; i < 3; i++) CHECK(!pthread_create(&t[i], NULL, reader_writer, NULL));
    GamePad p;
    for (int i = 0; i < 200000; i++) {
        if (game_pad_last(&p) == 1)
            for (int k = 0; k < 4; k++)
                if (p.stick[k] != (int32_t)p.buttons && (uint32_t)p.stick[k] < 65536) torn_records++;
        if (i % 1000 == 0) {   /* (the acquire phase sets one replacement, then another: never a mix of the two) */
            const GamePad a = {1, 0x100, {0x100, 0x100, 0x100, 0x100}}, b = {1, 0x200, {0x200, 0x200, 0x200, 0x200}};
            game_pad_set(1, (i / 1000) % 2 ? &a : &b, 0);
        }
    }
    stop_threads = 1;
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    CHECK(torn_records == 0);
    CHECK(torn_reads == 0);
    game_pad_set(0, NULL, 0);
    game_pad_watch(0);
}

int main(void) {
    uint64_t b;
    int32_t s[4];
    GamePad p;

    /* nothing set: the read is the player's, nothing recorded */
    b = 0x41, s[0] = 100, s[1] = -5, s[2] = 0, s[3] = 7;
    game_pad_hook(1, &b, s);
    CHECK(b == 0x41 && s[0] == 100 && s[1] == -5 && s[3] == 7);
    CHECK(!game_pad_last(&p));

    /* watched: the last read recorded, not changed */
    game_pad_watch(1);
    game_pad_hook(1, &b, s);
    CHECK(b == 0x41 && game_pad_last(&p) && p.connected && p.buttons == 0x41 && p.stick[0] == 100 && p.stick[3] == 7);
    b = (1ull << 17) | 0x2;   /* (a stick pseudo-bit above the 16 buttons is never recorded) */
    game_pad_hook(1, &b, s);
    CHECK(game_pad_last(&p) && p.buttons == 0x2);

    /* replaced, then consumed: the buttons above 16 kept, the sticks the replacement's */
    GamePad r = {1, 0x100, {1, 2, 3, 4}};
    game_pad_set(1, &r, 0);
    b = 0x1 | (1ull << 20), s[0] = 9;
    game_pad_hook(1, &b, s);
    CHECK(b == (0x100 | (1ull << 20)) && s[0] == 1 && s[3] == 4);
    CHECK(game_pad_last(&p) && p.buttons == 0x1 && p.stick[0] == 9);   /* (the record is the player's, before) */
    game_pad_set(0, NULL, 0x3);
    b = 0x7, s[0] = 9;
    game_pad_hook(1, &b, s);
    CHECK(b == 0x4 && s[0] == 9);
    /* not connected: recorded, never changed */
    b = 0x7;
    game_pad_hook(0, &b, s);
    CHECK(b == 0x7 && game_pad_last(&p) && !p.connected);

    /* presses: held until their time, the later end kept */
    game_pad_set(0, NULL, 0);
    game_pad_press(0, now_ns + 100000000LL);
    game_pad_press(0, now_ns + 50000000LL);
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 1);
    now_ns += 99000000LL;
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 1);
    now_ns += 2000000LL;
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 0);
    game_pad_press(99, now_ns + 1);   /* (no such button: nothing) */

    /* the last press gone with nothing else set: the hook is one load again (gate 5 after a mod's presses) */
    game_pad_watch(0);
    game_pad_set(0, NULL, 0);
    CHECK(!game_pad_active());
    game_pad_press(3, now_ns + 10000000LL);
    CHECK(game_pad_active());
    now_ns += 20000000LL;
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 0 && !game_pad_active());
    /* a stopped mod's press taken back at once */
    game_pad_press(2, now_ns + 1000000000LL);
    game_pad_press_set(2, 0);
    CHECK(!game_pad_active());
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 0);

    /* what is set lapses when the acquire phase stops setting it */
    game_pad_set(0, NULL, 0x1);
    b = 0x1;
    game_pad_hook(1, &b, s);
    CHECK(b == 0);
    now_ns += GAME_PAD_SET_LIVE_NS + 1;
    b = 0x1;
    game_pad_hook(1, &b, s);
    CHECK(b == 0x1);
    game_pad_set(0, NULL, 0);
    CHECK(!game_pad_active());

    /* the mouse for a mod's capture */
    CHECK(!game_pointer_held());
    game_pointer_hold(1);
    CHECK(game_pointer_held());
    game_pointer_hold(0);

    /* Custom selection reserves both triggers, after injected presses too. Native
       equipment cannot inherit a held trigger across a selection or unload. */
    game_pad_watch(1);
    game_pad_item_use(1);
    b = 0x301;
    game_pad_hook(1, &b, s);
    CHECK(b == 1);
    GamePad raw;
    CHECK(game_pad_last(&raw) == 1 && raw.buttons == 0x301);
    game_pad_press(9, now_ns + 100);
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 0);
    game_pad_item_use(0);
    b = 0x100;
    game_pad_hook(1, &b, s);
    CHECK(b == 0);
    now_ns += 101;
    b = 0;
    game_pad_hook(1, &b, s);
    CHECK(b == 0);
    b = 0x300;
    game_pad_hook(1, &b, s);
    CHECK(b == 0x300);
    game_pad_watch(0);
    CHECK(!game_pad_active());

    threads_check();

    /* the keys' names */
    CHECK(game_pad_key_vk("A") == 'A' && game_pad_key_vk("7") == '7' && game_pad_key_vk("F6") == 0x75 &&
          game_pad_key_vk("F12") == 0x7B && game_pad_key_vk("F24") == 0x87 && game_pad_key_vk("Num3") == 0x63 &&
          game_pad_key_vk("Space") == 0x20 && game_pad_key_vk("LShift") == 0xA0);
    CHECK(!game_pad_key_vk("F25") && !game_pad_key_vk("F0") && !game_pad_key_vk("a") && !game_pad_key_vk("") &&
          !game_pad_key_vk("Insert") && !game_pad_key_vk(NULL));

    /* the camera: nothing watched or set, the hooks do nothing */
    const double eye[3] = {0, 2, 5}, target[3] = {0, 2, 0};
    double oe[3], ot[3];
    float angle = 1.0f;
    GameCamera c;
    CHECK(!game_camera_active() && !game_camera_view_hook(eye, target, oe, ot) && !game_camera_fov_hook(&angle));
    CHECK(!game_camera_last(&c));
    /* watched: the view and the angle recorded, live for 250 ms */
    game_camera_watch(1);
    CHECK(game_camera_active() && !game_camera_view_hook(eye, target, oe, ot) && !game_camera_fov_hook(&angle));
    CHECK(angle == 1.0f && game_camera_last(&c) && c.eye[2] == 5 && c.target[2] == 0 && c.fov == 1.0);
    now_ns += GAME_CAMERA_LIVE_NS + 1;
    CHECK(!game_camera_last(&c));
    /* overridden: the override's view written and recorded, its angle in place of the game's */
    const double me[3] = {1, 2, 3}, mt[3] = {1, 2, 0};
    game_camera_set(1, me, mt, 0.5);
    CHECK(game_camera_view_hook(eye, target, oe, ot) && oe[0] == 1 && ot[2] == 0);
    CHECK(game_camera_fov_hook(&angle) && angle == 0.5f);
    CHECK(game_camera_last(&c) && c.eye[0] == 1 && c.fov == 0.5);
    game_camera_set(1, me, mt, 0);   /* (no field of view: the game's) */
    angle = 1.0f;
    CHECK(!game_camera_fov_hook(&angle) && angle == 1.0f);
    game_camera_set(0, NULL, NULL, 0);
    game_camera_watch(0);
    CHECK(!game_camera_active() && !game_camera_view_hook(eye, target, oe, ot));
    puts("PASS: the pad's record, replacement, consume, presses and their lapse; key names; threads; the camera's record and "
         "override");
    return 0;
}
