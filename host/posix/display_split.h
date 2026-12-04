/* (linux, longshot) The game's side of a window in the renderer's own process (the render-process plan, section 7.3;
   phase 4): included by host/posix/display_sdl.c in the game's build alone. When the builder made the split for this
   run (host/rp_game.c: RP_ENV_CONTROL in the environment) the game's process opens no display: the renderer's process
   makes the window (gpu/proc/rp_window.c, this folder's display_sdl.c built a second time) and publishes what was read
   of it here in the control arena's input pages (gpu/proc/rp_input.h). The game's main thread copies that, at each
   turn of its loop, into the arrays its readers already read (hos_posix_keys and hos_posix_window: win32_posix.c's
   GetAsyncKeyState, GetForegroundWindow and GetSystemMetrics, nn_hid.c, game_host.c, background_pause.c), runs its
   events in order (focus, single presses for the game's own latch, Restart now, the close), and publishes the
   keyboard's policy for that window's text and keys. The captured mouse's motion is taken there with an exchange.

   Everything read here was written by another process: bounded where it is used (rp_input.h), never trusted. */
#ifndef HOS_DISPLAY_SPLIT_H
#define HOS_DISPLAY_SPLIT_H

#include <sys/mman.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include "../../gpu/proc/rp_input.h"
#include "../../gpu/proc/rp_role.h"   /* (RP_ENV_CONTROL) */

int rp_game_env_fd(const char *name);   /* (host/rp_game.c) */
int rx_start(void *hwnd);
int rx_start_failure_claim(void);
void rx_close_asked(void);
void hos_restart_ask(void);
void hos_window_closed_exit(void);
void hos_input_clear_toggles(void);
void hos_keyboard_note_dropped(void);
int hos_keyboard_counts(int key);
int64_t hos_player_input_ns(void);
void hos_game_note_key_press(unsigned key);   /* (host/rx_backend.c: the game's own latch, not the menu's) */
void hos_monitor_publish(const MkwVkMonitor *list, int count, int window_ready);
void hos_monitor_load(void);
int hos_monitor_screen_size(int *width, int *height);
int hos_monitor_main_size(int *width, int *height);
extern float hos_screen_ratio, hos_aspect_ratio;
static HANDLE renderer_up;   /* (display_sdl.c's, set when the renderer's start answered: hos_renderer_wait) */

static rp_input *split_in;   /* the renderer's process has the window: its input pages (NULL: no split) */
static int split_window;     /* and it made one (RP_WINDOW_UP; else it runs without, as HOS_HEADLESS) */

/* a request to the renderer's window (gpu/proc/rp_input.h RP_RQ_*): 0 when its ring is full */
static int split_request(uint32_t kind, int32_t a, int32_t b, int32_t c, int32_t d) {
    if (!split_in || !rp_in_post(&split_in->requests, kind, a, b, c, d)) return 0;
    __atomic_fetch_add(&split_in->game_wake, 1, __ATOMIC_RELEASE);
    return 1;
}

/* The control arena the builder handed the game, mapped for its input pages: 1 when the run is split (whatever the
   window), 0 when it is not. The header is checked as the transport checks it (host/rp_game.c opens the transport on
   its own mapping of the same arena later, at the renderer's start) */
static int split_open(void) {
    const int fd = rp_game_env_fd(RP_ENV_CONTROL);
    if (fd < 0) return 0;
    void *arena = mmap(NULL, RP_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (arena == MAP_FAILED) {
        hos_log("display: the renderer's process has the window, but its input could not be mapped: none is read");
        return 0;
    }
    const rp_header *h = (const rp_header *)arena;
    if (__atomic_load_n(&h->magic, __ATOMIC_ACQUIRE) != RP_MAGIC || h->layout_hash != rp_layout_hash()) {
        hos_log("display: the renderer's control arena is not this build's: no window input is read");
        munmap(arena, RP_ARENA_SIZE);
        return 0;
    }
    split_in = rp_input_of(arena, RP_ARENA_SIZE);
    return split_in != NULL;
}

/* hos_display_init in the split: the renderer's process says whether it has a window (it opens its display when the
   builder tells it the game started), the screen's size and the monitors with it. 1: a window, 0: none (headless) */
static int split_display_init(void) {
    const DWORD t0 = GetTickCount();
    uint32_t state = RP_WINDOW_WAIT;
    for (;;) {   /* (up to 20 s: its SDL and display come up in well under one) */
        if (__atomic_load_n(&split_in->magic, __ATOMIC_ACQUIRE) == RP_INPUT_MAGIC) {
            if (split_in->size != sizeof(rp_input)) {
                hos_log("display: the renderer's process's input pages are not this build's: no window input is read");
                state = RP_WINDOW_NONE;
                break;
            }
            state = __atomic_load_n(&split_in->window, __ATOMIC_ACQUIRE);
            if (state != RP_WINDOW_WAIT) break;
        }
        if (GetTickCount() - t0 > 20000) {
            hos_log("display: the renderer's process said nothing of its window in 20 s: none is waited for");
            state = RP_WINDOW_NONE;
            break;
        }
        Sleep(2);
    }
    split_window = state == RP_WINDOW_UP;
    if (!split_window) {
        hos_log("display: the renderer's process has no window (HOS_HEADLESS, or its display did not open)");
        return 0;
    }
    /* (the monitors and the screen's shape as there, before the game's settings are first read: hos_main.c's) */
    static rp_in_monitor got[RP_IN_MONITORS];
    static MkwVkMonitor list[RP_IN_MONITORS];
    float ratio = 0.0f;
    int n;
    while ((n = rp_in_read_monitors(split_in, got, RP_IN_MONITORS, &ratio)) < 0) Sleep(1);
    for (int i = 0; i < n; i++) {
        memcpy(list[i].id, got[i].id, sizeof list[i].id);
        memcpy(list[i].name, got[i].name, sizeof list[i].name);
        list[i].width = got[i].width, list[i].height = got[i].height, list[i].flags = got[i].flags;
    }
    hos_monitor_publish(list, n, 0);
    rp_in_read_state(split_in, hos_posix_keys, hos_posix_window, &hos_posix_bridge_held);
    if (ratio > 0.0f) hos_screen_ratio = ratio;
    hos_monitor_load();
    int w, h;
    if (hos_monitor_screen_size(&w, &h)) hos_posix_window[1] = w, hos_posix_window[2] = h;
    hos_log("display: the window is the renderer's process's (%d monitor%s)", n, n == 1 ? "" : "s");
    return 1;
}

/* the renderer's start, as display_sdl.c's renderer_main asks it, on a thread of its own: the renderer's process makes
   the window when it reaches it (gpu/proc/rp_window.c rp_window_hwnd), so the game's thread goes on meanwhile */
static DWORD WINAPI split_renderer_main(void *p) {
    (void)p;
    if (!rx_start(NULL)) {
        if (!rx_start_failure_claim()) return 0;
        hos_log("display: the renderer did not start: the game ends, and the window after it says why");
        hos_log_flush();
        void hos_crash_clean_end(void);
        hos_crash_clean_end();
        ExitProcess(1);
    }
    SetEvent(renderer_up);
    return 0;
}
static void split_start(void) {
    /* (the picture's shape the window's first size takes: hos_aspect_ratio, read there when it is made) */
    rp_in_publish_policy(split_in, hos_keyboard_counts(0), hos_player_input_ns(), hos_aspect_ratio);
    renderer_up = CreateEventA(NULL, TRUE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, split_renderer_main, NULL, 0, NULL));
}

/* One turn of the game's main thread: the window's state copied, its events run in order, the policy published, then
   a wait of up to `ms` for the renderer's next */
static void split_tick(int ms) {
    rp_in_read_state(split_in, hos_posix_keys, hos_posix_window, &hos_posix_bridge_held);
    rp_in_event e;
    while (rp_in_take(&split_in->events, &e)) {
        switch (e.kind) {
        case RP_EV_FOCUS:   /* (display_sdl.c's focus cases, the game's half: a loss's toggles came before, TOGGLES) */
            __atomic_store_n(&hos_posix_window[0], e.a != 0, __ATOMIC_RELEASE);
            hos_background_focus_changed();
            break;
        case RP_EV_KEY:
            if (e.a > 0 && e.a < 256) hos_game_note_key_press((unsigned)e.a);
            break;
        case RP_EV_KB_DROPPED: hos_keyboard_note_dropped(); break;
        case RP_EV_TOGGLES: hos_input_clear_toggles(); break;
        case RP_EV_RESTART: hos_restart_ask(); break;
        case RP_EV_CLOSE:   /* (as the window's own close: the game ends; the builder then ends the renderer's process) */
            rx_close_asked();
            hos_window_closed_exit();
            break;
        default: break;   /* (not one: dropped) */
        }
    }
    rp_in_publish_policy(split_in, hos_keyboard_counts(0), hos_player_input_ns(), -1.0f);
    const uint32_t w = __atomic_load_n(&split_in->wake, __ATOMIC_ACQUIRE);
    const struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    syscall(SYS_futex, &split_in->wake, FUTEX_WAIT, w, &t, NULL, 0);   /* (shared: no FUTEX_PRIVATE_FLAG) */
}

#endif
