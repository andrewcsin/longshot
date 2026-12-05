/* The renderer process split's window input (gpu/proc/rp_input.h; tests/test_rp_input.py runs this), game-free: a
   fake window in one process publishes what the game's side reads, a fake game in another runs the real game side
   (host/posix/display_split.h's split_display_init and split_tick, with stand-ins for the host it calls), and the real
   text queue (host/text_queue.c) runs by the fake window with the game's keyboard policy read from the input pages.

   `all`: the in-process checks (the rings, hostile entries, bounds), then the two processes:
   - the window's state reaches the game's arrays (keys, focus, screen, fullscreen, the bridge's held key), monitors with
     their strings ended and sizes bounded;
   - events reach the game in the window's order: single presses for the game's latch, focus lost (toggles let go, Pause
     in background woken with the focus already 0), regained, the menu's toggles, a dropped key's note; an unknown kind
     and an out-of-range key dropped; then Restart now, and the close, which ends the game (its close and exit in order);
   - the menu's presses in the state page with their kind (own, the bridge's), never sent to the game's latch twice;
   - the captured mouse: every unit the window added is taken once by the game, while both run;
   - text: typed while the game's policy counts the keyboard, dropped once it says it does not, a paste kept;
   - the game's requests reach the window in order (the bridge's key and pointer, the first frame), an unknown one
     dropped. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <windows.h>   /* (host/posix's: DWORD, HANDLE, GetTickCount) */
#include "../gpu/proc/rp_input.h"

static int fails;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #x);                                                         \
            fflush(stdout);                                                                                            \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)
#define OK(name)                                                                                                       \
    do {                                                                                                               \
        if (!fails) printf("ok %s\n", name);                                                                           \
        fflush(stdout);                                                                                                \
    } while (0)

/* ---- the stand-ins the game's side (display_split.h) calls ---- */
typedef struct MkwVkMonitor {   /* (gpu/vk/vk_api.h's) */
    char id[512];
    char name[256];
    int width, height, flags;
} MkwVkMonitor;
enum { MKW_VK_KEY_PRESS_OWN = 1, MKW_VK_KEY_PRESS_BRIDGE = 2 };   /* (vk_api.h's) */
volatile uint8_t hos_posix_keys[256];
volatile int hos_posix_window[5], hos_posix_bridge_held;
static char game_log[8192];
static size_t game_log_n;
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(game_log + game_log_n, sizeof game_log - game_log_n, fmt, ap);
    va_end(ap);
    if (n > 0 && game_log_n + (size_t)n < sizeof game_log) game_log_n += (size_t)n;
}
void hos_log(const char *fmt, ...) { (void)fmt; }
void hos_log_flush(void) {}
void hos_crash_clean_end(void) {}
static int game_fd = -1;
int rp_game_env_fd(const char *name) { return name && !strcmp(name, "LONGSHOT_RP_CONTROL") ? game_fd : -1; }
int rx_start(void *hwnd) { return (void)hwnd, 1; }
int rx_start_failure_claim(void) { return 1; }
void rx_close_asked(void) { say("close\n"); }
void hos_restart_ask(void) { say("restart\n"); }
static int64_t mouse_x, mouse_y;
static int game_out = -1;
void hos_window_closed_exit(void) {   /* (the game ends: its log to the driver) */
    say("mouse %lld %lld\n", (long long)mouse_x, (long long)mouse_y);
    say("keys W=%d focus=%d screen=%dx%d full=%d held=%d\n", hos_posix_keys['W'], hos_posix_window[0],
        hos_posix_window[1], hos_posix_window[2], hos_posix_window[3], hos_posix_bridge_held);
    if (write(game_out, game_log, game_log_n) != (ssize_t)game_log_n) _exit(3);
    _exit(0);
}
void hos_input_clear_toggles(void) { say("toggles\n"); }
void hos_background_focus_changed(void) { say("focus %d\n", hos_posix_window[0]); }
static int kb_counts = 1;   /* (the Keyboard row: Auto with a pad says 0 once its note is said, here) */
void hos_keyboard_note_dropped(void) { say("dropped\n"), kb_counts = 0; }
static int am_window;   /* (one binary, two roles: the window process's policy is the game's word from the pages) */
static rp_input *win_in;
int hos_keyboard_counts(int key) { return am_window ? rp_in_keyboard_counts(win_in, key) : kb_counts; }
int64_t hos_player_input_ns(void) { return 123456789; }
void hos_game_note_key_press(unsigned key) { say("note %c\n", (int)key); }
static MkwVkMonitor game_monitors[64];
static int game_monitor_n = -1;
void hos_monitor_publish(const MkwVkMonitor *list, int count, int window_ready) {
    (void)window_ready;
    memcpy(game_monitors, list, (size_t)count * sizeof *list);
    game_monitor_n = count;
}
void hos_monitor_load(void) {}
int hos_monitor_screen_size(int *w, int *h) { return (void)w, (void)h, 0; }
int hos_monitor_main_size(int *w, int *h) { return (void)w, (void)h, 0; }
float hos_screen_ratio, hos_aspect_ratio = 1.5f;
/* (host/posix's windows.h names them; win32_posix.c is not linked here) */
void Sleep(DWORD ms) {
    const struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}
HANDLE CreateEventA(void *attr, BOOL manual, BOOL initial, LPCSTR name) {
    return (void)attr, (void)manual, (void)initial, (void)name, (HANDLE)1;
}
BOOL SetEvent(HANDLE e) { return (void)e, TRUE; }
BOOL CloseHandle(HANDLE h) { return (void)h, TRUE; }
HANDLE CreateThread(void *attr, SIZE_T stack, LPTHREAD_START_ROUTINE fn, void *arg, DWORD flags, DWORD *id) {
    (void)attr, (void)stack, (void)fn, (void)arg, (void)flags, (void)id;
    return (HANDLE)1;
}
void ExitProcess(UINT code) { _exit((int)code); }

#include "../host/posix/display_split.h"

/* ---- the renderer's side: what gpu/proc/rp_window.c does with the pages, and the real text queue ---- */
static rp_state *win_state;
int host_take_text(int focus, uint32_t *out, int max);   /* (host/text_queue.c) */
void hos_text_put(uint32_t c);
void hos_text_paste(uint32_t c);
/* (the text queue's window-side calls: nothing to place or write here) */
void hos_display_paste(void) {}
void hos_display_text_area(void) {}
void hos_display_clipboard(void) {}
static void win_event(uint32_t kind, int32_t a, int32_t b) { CHECK(rp_in_post(&win_in->events, kind, a, b, 0, 0)); }
static void win_key(unsigned key, int bits) {   /* (rp_window.c rpw_key) */
    __atomic_fetch_or(&win_state->key_press[key], (uint8_t)bits, __ATOMIC_RELEASE);
    win_event(RP_EV_KEY, (int32_t)key, bits);
}
static void wait_events_taken(void) {   /* the game has taken every event posted so far */
    for (int ms = 0; __atomic_load_n(&win_in->events.tail, __ATOMIC_ACQUIRE) !=
                     __atomic_load_n(&win_in->events.head, __ATOMIC_ACQUIRE);
         ms++) {
        if (ms > 20000) {
            printf("FAIL the game took no events in 20 s\n");
            _exit(2);
        }
        Sleep(1);
    }
}

static volatile uint8_t win_keys[256];
static volatile int win_win[5];
static void window_role(void *arena) {
    am_window = 1;
    win_in = rp_input_of(arena, RP_ARENA_SIZE);
    win_state = (rp_state *)((uint8_t *)arena + RP_STATE_OFF);
    rp_in_monitor mons[2];
    memset(mons, 'x', sizeof mons);   /* (hostile: no string ended in its field) */
    mons[0].width = 1920, mons[0].height = 1080, mons[0].flags = 1;
    mons[1].width = -5, mons[1].height = 1 << 30, mons[1].flags = 0;
    rp_in_publish_monitors(win_in, mons, 2, 16.0f / 9.0f);
    win_keys['W'] = 1, win_win[0] = 1, win_win[1] = 2560, win_win[2] = 1440, win_win[3] = 1;
    win_win[4] = 1;   /* (a pop-out window focused: the game reads its window in front, win32_posix.c GetForegroundWindow) */
    rp_in_publish_state(win_in, win_keys, win_win, 1);
    __atomic_store_n(&win_in->size, (uint32_t)sizeof(rp_input), __ATOMIC_RELAXED);
    __atomic_store_n(&win_in->magic, RP_INPUT_MAGIC, __ATOMIC_RELEASE);
    __atomic_store_n(&win_in->window, RP_WINDOW_UP, __ATOMIC_RELEASE);
    /* (the game's policy and its first requests, said once it runs its loop) */
    for (int ms = 0; !__atomic_load_n(&win_in->keyboard_counts, __ATOMIC_ACQUIRE); ms++) {
        if (ms > 20000) printf("FAIL the game said no policy in 20 s\n"), _exit(2);
        Sleep(1);
    }
    rp_in_event e;
    int got = 0;
    const int32_t want[4][5] = {{RP_RQ_KEY, 30, 0, 0, 0}, {RP_RQ_POINTER, 1, 10, 20, 1}, {RP_RQ_FIRST_FRAME, 0, 0, 0, 0},
                                {77, 0, 0, 0, 0}};
    for (int ms = 0; got < 4 && ms < 20000; ms++) {
        while (got < 4 && rp_in_take(&win_in->requests, &e)) {
            CHECK((int32_t)e.kind == want[got][0] && e.a == want[got][1] && e.b == want[got][2] &&
                  e.c == want[got][3] && e.d == want[got][4]);
            got++;
        }
        if (got < 4) Sleep(1);
    }
    CHECK(got == 4);
    /* text: typed while the game's policy counts the keyboard (a field has the keyboard: the menu's take says so) */
    uint32_t text[8];
    CHECK(host_take_text(1, text, 8) == 0);
    hos_text_put('x');
    /* single presses, focus lost and back, the menu's toggles, a dropped key's note: in this order at the game */
    win_key('A', MKW_VK_KEY_PRESS_OWN);
    win_key('B', MKW_VK_KEY_PRESS_BRIDGE);
    win_keys['W'] = 0, win_win[0] = 0;   /* (display_sdl.c's FOCUS_LOST: the focus 0 before its calls) */
    rp_in_publish_state(win_in, win_keys, win_win, 1);
    win_event(RP_EV_TOGGLES, 0, 0);
    win_event(RP_EV_FOCUS, 0, 0);
    win_key('C', MKW_VK_KEY_PRESS_OWN);
    win_win[0] = 1;
    rp_in_publish_state(win_in, win_keys, win_win, 0);
    win_event(RP_EV_FOCUS, 1, 0);
    win_event(RP_EV_TOGGLES, 0, 0);
    win_event(99, 1, 2);            /* (no such kind: dropped) */
    win_event(RP_EV_KEY, 300, 1);   /* (no such key: dropped) */
    win_event(RP_EV_KB_DROPPED, 0, 0);
    /* the menu's presses are here, in the state page, with their kind */
    CHECK(__atomic_exchange_n(&win_state->key_press['A'], 0, __ATOMIC_ACQ_REL) == MKW_VK_KEY_PRESS_OWN);
    CHECK(__atomic_exchange_n(&win_state->key_press['B'], 0, __ATOMIC_ACQ_REL) == MKW_VK_KEY_PRESS_BRIDGE);
    CHECK(__atomic_exchange_n(&win_state->key_press['A'], 0, __ATOMIC_ACQ_REL) == 0);   /* (taken once) */
    /* the captured mouse while the game takes it */
    for (int i = 0; i < 1000; i++) {
        rp_in_mouse_add(win_in, 1, 2);
        if (i % 50 == 0) Sleep(1);
    }
    wait_events_taken();
    /* text: the game said the keyboard does not count (its note), so typing is dropped; a paste is not */
    for (int ms = 0; rp_in_keyboard_counts(win_in, 'Y'); ms++) {
        if (ms > 20000) printf("FAIL the game's policy did not change in 20 s\n"), _exit(2);
        Sleep(1);
    }
    CHECK(rp_in_keyboard_counts(win_in, 1));   /* (a mouse button counts whatever the row says) */
    hos_text_put('y');
    hos_text_paste('z');
    const int n = host_take_text(1, text, 8);
    CHECK(n == 2 && text[0] == 'x' && text[1] == 'z');
    /* Restart now, then the close: the game ends */
    win_event(RP_EV_RESTART, 0, 0);
    win_event(RP_EV_CLOSE, 0, 0);
    wait_events_taken();
    _exit(fails ? 1 : 0);
}

static void game_role(void *arena) {
    (void)arena;
    CHECK(split_open() == 1);
    CHECK(split_display_init() == 1);
    CHECK(split_window == 1);
    CHECK(game_monitor_n == 2);
    CHECK(game_monitors[0].width == 1920 && game_monitors[0].height == 1080 && game_monitors[0].flags == 1);
    CHECK(strlen(game_monitors[0].id) == sizeof game_monitors[0].id - 1);   /* (ended inside its field) */
    CHECK(strlen(game_monitors[1].name) == sizeof game_monitors[1].name - 1);
    CHECK(game_monitors[1].width == 0 && game_monitors[1].height == 0);   /* (out of bounds: none) */
    CHECK(hos_screen_ratio > 1.77f && hos_screen_ratio < 1.78f);
    CHECK(hos_posix_keys['W'] == 1 && hos_posix_window[0] == 1 && hos_posix_window[1] == 2560 &&
          hos_posix_window[3] == 1 && hos_posix_window[4] == 1 && hos_posix_bridge_held == 1);
    CHECK(split_request(RP_RQ_KEY, 30, 0, 0, 0));
    CHECK(split_request(RP_RQ_POINTER, 1, 10, 20, 1));
    CHECK(split_request(RP_RQ_FIRST_FRAME, 0, 0, 0, 0));
    CHECK(split_request(77, 0, 0, 0, 0));
    if (fails) _exit(1);
    for (int ms = 0; ms < 30000; ms += 2) {   /* (the window ends it with its close: hos_window_closed_exit) */
        split_tick(2);
        int32_t dx, dy;
        rp_in_mouse_take(split_in, &dx, &dy);
        mouse_x += dx, mouse_y += dy;
    }
    printf("FAIL the game was never closed\n");
    _exit(2);
}

/* ---- in one process ---- */
#include <pthread.h>
static int head_moving;
static void *head_mover(void *arg) {   /* (a hostile process: the ring's head moved back and forth, its tail kept 0) */
    rp_in_ring *r = (rp_in_ring *)arg;
    for (uint32_t n = 0; __atomic_load_n(&head_moving, __ATOMIC_ACQUIRE); n++) __atomic_store_n(&r->head, n & 7, __ATOMIC_RELEASE);
    return NULL;
}
static void rings(void) {
    static rp_in_ring r;
    memset(&r, 0, sizeof r);
    rp_in_event e;
    CHECK(!rp_in_take(&r, &e));
    for (uint32_t i = 0; i < RP_IN_RING + 44; i++) rp_in_post(&r, 1, (int32_t)i, 0, 0, 0);
    CHECK(r.head == RP_IN_RING && r.dropped == 44);   /* (full: what came after dropped, none overwritten) */
    for (uint32_t i = 0; i < RP_IN_RING; i++) CHECK(rp_in_take(&r, &e) && e.a == (int32_t)i);
    CHECK(!rp_in_take(&r, &e));
    /* an entry of another turn (a hostile writer's, or one not written yet) is never taken as this one */
    r.ev[r.tail & (RP_IN_RING - 1)].seq = r.tail + 1 + RP_IN_RING;
    CHECK(!rp_in_take(&r, &e));
    r.ev[r.tail & (RP_IN_RING - 1)].seq = r.tail;
    CHECK(!rp_in_take(&r, &e));
    /* a writer that reserved and has not written yet holds the reader there, the others' entries waiting behind it */
    const uint32_t h = r.head;
    r.head++;
    CHECK(rp_in_post(&r, 2, 7, 0, 0, 0));
    CHECK(!rp_in_take(&r, &e));
    r.ev[h & (RP_IN_RING - 1)].kind = 3, __atomic_store_n(&r.ev[h & (RP_IN_RING - 1)].seq, h + 1, __ATOMIC_RELEASE);
    CHECK(rp_in_take(&r, &e) && e.kind == 3 && rp_in_take(&r, &e) && e.kind == 2 && e.a == 7);
    /* a head the other process keeps moving never takes a post: it gives up as on a full ring, never spins for good */
    {
        static rp_in_ring hr;
        memset(&hr, 0, sizeof hr);
        pthread_t t;
        __atomic_store_n(&head_moving, 1, __ATOMIC_RELEASE);
        pthread_create(&t, NULL, head_mover, (void *)&hr);
        int took = 0;
        for (int i = 0; i < 1000; i++) took += rp_in_post(&hr, 1, i, 0, 0, 0);
        __atomic_store_n(&head_moving, 0, __ATOMIC_RELEASE);
        pthread_join(t, NULL);
        CHECK(took + (int)hr.dropped == 1000);
    }
    OK("rings");
}
static void bounds(void) {
    static rp_input in;
    memset(&in, 0, sizeof in);
    in.win[0] = 7, in.win[1] = -1, in.win[2] = 1 << 20, in.win[3] = -9, in.win[4] = 42, in.bridge_held = 5;
    for (int i = 0; i < 256; i++) in.keys[i] = (uint8_t)i;
    volatile uint8_t keys[256];
    volatile int win[5], held;
    rp_in_read_state(&in, keys, win, &held);
    CHECK(win[0] == 1 && win[1] == 0 && win[2] == 0 && win[3] == 1 && win[4] == 1 && held == 1);
    CHECK(keys[0] == 0 && keys[1] == 1 && keys[255] == 1);
    rp_in_monitor out[RP_IN_MONITORS];
    in.mon_count = 1000;
    float r = 0;
    CHECK(rp_in_read_monitors(&in, out, RP_IN_MONITORS, &r) == RP_IN_MONITORS);   /* (a hostile count: bounded) */
    in.mon_count = -3;
    CHECK(rp_in_read_monitors(&in, out, RP_IN_MONITORS, &r) == 0);
    in.mon_seq = 3;   /* (written now: asked again) */
    CHECK(rp_in_read_monitors(&in, out, RP_IN_MONITORS, &r) == -1);
    in.mon_seq = 4, in.mon_count = 1;
    float bad = 1e30f;
    __atomic_store(&in.screen_ratio, &bad, __ATOMIC_RELAXED);
    CHECK(rp_in_read_monitors(&in, out, RP_IN_MONITORS, &r) == 1 && r == 0.0f);
    float a = 99.0f;
    __atomic_store(&in.aspect_ratio, &a, __ATOMIC_RELAXED);
    CHECK(rp_in_aspect_ratio(&in) == 0.0f);
    rp_in_publish_policy(&in, 1, 5, 4.0f / 3.0f);
    CHECK(rp_in_aspect_ratio(&in) > 1.33f && rp_in_keyboard_counts(&in, 'A'));
    rp_in_publish_policy(&in, 0, 5, -1.0f);
    CHECK(!rp_in_keyboard_counts(&in, 'A') && rp_in_keyboard_counts(&in, 2) && rp_in_aspect_ratio(&in) > 1.33f);
    in.keyboard_counts = 0;   /* (not said yet: the row's default, On) */
    CHECK(rp_in_keyboard_counts(&in, 'A'));
    CHECK(rp_input_of(&in, RP_INPUT_OFF) == NULL);   /* (an arena too small for the pages) */
    OK("bounds");
}

static void two_processes(void) {
    const int fd = memfd_create("rp-input-test", MFD_CLOEXEC);
    CHECK(fd >= 0 && ftruncate(fd, (off_t)RP_ARENA_SIZE) == 0);
    void *arena = mmap(NULL, RP_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(arena != MAP_FAILED);
    rp_header *h = (rp_header *)arena;
    h->layout_hash = rp_layout_hash(), h->size = RP_ARENA_SIZE, h->version = RP_VERSION;
    __atomic_store_n(&h->magic, RP_MAGIC, __ATOMIC_RELEASE);
    int out[2];
    CHECK(pipe(out) == 0);
    fflush(stdout);
    const pid_t win = fork();
    if (win == 0) window_role(arena);
    const pid_t game = fork();
    if (game == 0) {
        close(out[0]);
        game_out = out[1], game_fd = fd;
        game_role(arena);
    }
    close(out[1]);
    char log[8192];
    size_t n = 0;
    ssize_t k;
    while (n < sizeof log - 1 && (k = read(out[0], log + n, sizeof log - 1 - n)) > 0) n += (size_t)k;
    log[n] = 0;
    int ws = 0, gs = 0;
    waitpid(win, &ws, 0);
    waitpid(game, &gs, 0);
    CHECK(WIFEXITED(ws) && WEXITSTATUS(ws) == 0);
    CHECK(WIFEXITED(gs) && WEXITSTATUS(gs) == 0);
    const char *want = "note A\nnote B\ntoggles\nfocus 0\nnote C\nfocus 1\ntoggles\ndropped\nrestart\nclose\n"
                       "mouse 1000 2000\nkeys W=0 focus=1 screen=2560x1440 full=1 held=0\n";
    if (strcmp(log, want)) printf("FAIL the game's log:\n%s---- wanted:\n%s", log, want), fails++;
    OK("two processes: state, events in order, presses, mouse, text policy, requests, close");
}

/* (Windows' split) the game's menus' pointer and the window in front, as the renderer publishes them and the game reads:
   an answer's presses and wheel taken once, a torn or hostile answer bounded or refused; front -1/0/1 and the overlay */
static void game_menus_and_front(void) {
    static uint8_t pages[RP_INPUT_PAGES * RP_PAGE];
    memset(pages, 0, sizeof pages);
    rp_input *in = (rp_input *)pages;
    uint32_t seen = 0;
    int32_t got[7];
    CHECK(!rp_in_take_gm_pointer(in, &seen, got));   /* (nothing published yet) */
    const int32_t a1[7] = {1, 10, 20, 1280, 720, 1, 3};
    rp_in_publish_gm_pointer(in, a1);
    CHECK(rp_in_take_gm_pointer(in, &seen, got));
    CHECK(got[0] == 1 && got[1] == 10 && got[2] == 20 && got[3] == 1280 && got[4] == 720 && got[5] == 1 && got[6] == 3);
    CHECK(rp_in_take_gm_pointer(in, &seen, got));   /* (the same answer again: its presses and wheel spent) */
    CHECK(got[1] == 10 && got[5] == 0 && got[6] == 0);
    const int32_t a2[7] = {2, 11, 21, 1280, 720, 0, -2};
    rp_in_publish_gm_pointer(in, a2);
    CHECK(rp_in_take_gm_pointer(in, &seen, got) && got[0] == 2 && got[6] == -2);
    const int32_t bad[7] = {9, 0, 0, -5, 999999, 0, 0};
    rp_in_publish_gm_pointer(in, bad);
    CHECK(rp_in_take_gm_pointer(in, &seen, got) && got[0] == 0 && got[3] == 0 && got[4] == 0);
    in->gm_seq |= 1u;   /* (being written: no answer read) */
    CHECK(!rp_in_take_gm_pointer(in, &seen, got));
    /* the requests' kinds pass the ring in order */
    for (uint32_t k = RP_RQ_GAME_MENU; k <= RP_RQ_GM_POINTER; k++) CHECK(rp_in_post(&in->requests, k, 0, 0, 0, 0));
    rp_in_event e;
    for (uint32_t k = RP_RQ_GAME_MENU; k <= RP_RQ_GM_POINTER; k++) CHECK(rp_in_take(&in->requests, &e) && e.kind == k);
    /* the window in front */
    int overlay = 7;
    rp_in_publish_front(in, -1, 1);
    CHECK(rp_in_front(in, &overlay) == -1 && overlay == 0);
    rp_in_publish_front(in, 1, 1);
    CHECK(rp_in_front(in, &overlay) == 1 && overlay == 0);   /* (ours is never an overlay over the game) */
    rp_in_publish_front(in, 0, 1);
    CHECK(rp_in_front(in, &overlay) == 0 && overlay == 1);
    in->front = 12345;   /* (hostile: any other value reads as ours, never out of range) */
    CHECK(rp_in_front(in, NULL) == 1);
    in->front = -9;
    CHECK(rp_in_front(in, NULL) == -1);
}

int main(int argc, char **argv) {
    const char *what = argc > 1 ? argv[1] : "all";
    (void)split_start;   /* (the game's start: not this test's) */
    if (!strcmp(what, "all") || !strcmp(what, "local")) rings(), bounds(), game_menus_and_front();
    if (!strcmp(what, "all") || !strcmp(what, "procs")) two_processes();
    printf("checks %s\n", fails ? "failed" : "passed");
    return fails ? 1 : 0;
}
