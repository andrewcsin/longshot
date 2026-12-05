/* (Windows, longshot) The game's side of a window in the renderer's own process (the render-process plan, section 7.3;
   phase 6): included by host/display.c in the game's build alone, as host/posix/display_split.h is by display_sdl.c on
   Linux. When the builder made the split for this run (host/rp_game.c: RP_ENV_CONTROL, a section handle) the game makes
   no window: the renderer's process does (gpu/proc/rp_window_win.c, display.c built a second time) and publishes what
   was read of it in the control arena's input pages (gpu/proc/rp_input.h). A thread of the game's copies that, every
   4 ms or at the renderer's word, into split_keys and split_win, which the game's readers read through hos_key_async and
   hos_foreground_ours (in place of GetAsyncKeyState and GetForegroundWindow: nn_hid.c, game_host.c, background_pause.c,
   nn_audio.c), runs its events in order (focus, single presses for the game's own latch, Restart now, the close), and
   publishes the keyboard's policy. The captured mouse's motion is taken from the pages with an exchange.

   Everything read here was written by another process: bounded where it is used (rp_input.h), never trusted. */
#ifndef HOS_DISPLAY_SPLIT_WIN_H
#define HOS_DISPLAY_SPLIT_WIN_H

#include "../gpu/proc/rp_input.h"
#include "../gpu/proc/rp_role.h"   /* (RP_ENV_CONTROL) */

int rp_game_env_fd(const char *name);   /* (host/rp_game.c: the section's handle) */
int rx_start(void *hwnd);
void hos_restart_ask(void);
void hos_window_closed_exit(void);
void hos_input_clear_toggles(void);
void hos_keyboard_note_dropped(void);
int hos_keyboard_counts(int key);
int64_t hos_player_input_ns(void);
void hos_game_note_key_press(unsigned key);   /* (host/rx_backend.c: the game's own latch, not the menu's) */
void hos_monitor_publish(const MkwVkMonitor *list, int count, int window_ready);
void hos_monitor_load(void);
extern float hos_screen_ratio, hos_aspect_ratio;

static volatile LONG game_menu_mouse;   /* (display.c's: one of the game's menus has the mouse, the renderer's word here) */
static rp_input *split_in;   /* the renderer's process has the window: its input pages (NULL: no split) */
static int split_window;     /* and it made one (RP_WINDOW_UP) */
static volatile uint8_t split_keys[256];
static volatile int split_win[5];   /* focused, screen width, screen height, fullscreen, a pop-out focused */
static volatile int split_bridge;

static int split_request(uint32_t kind, int32_t a, int32_t b, int32_t c, int32_t d) {
    if (!split_in || !rp_in_post(&split_in->requests, kind, a, b, c, d)) return 0;
    __atomic_fetch_add(&split_in->game_wake, 1, __ATOMIC_RELEASE);
    return 1;
}

static int split_open(void) {
    const int h = rp_game_env_fd(RP_ENV_CONTROL);
    if (h < 0) return 0;
    void *arena = MapViewOfFile((HANDLE)(uintptr_t)(unsigned)h, FILE_MAP_WRITE, 0, 0, RP_ARENA_SIZE);
    if (!arena) {
        hos_log("display: the renderer's process has the window, but its input could not be mapped: none is read");
        return 0;
    }
    const rp_header *hd = (const rp_header *)arena;
    if (__atomic_load_n(&hd->magic, __ATOMIC_ACQUIRE) != RP_MAGIC || hd->layout_hash != rp_layout_hash()) {
        hos_log("display: the renderer's control arena is not this build's: no window input is read");
        UnmapViewOfFile(arena);
        return 0;
    }
    split_in = rp_input_of(arena, RP_ARENA_SIZE);
    return split_in != NULL;
}

/* the renderer's process says whether it has a window, the screen's shape and the monitors with it: 1 a window */
static int split_display_init(void) {
    const DWORD t0 = GetTickCount();
    uint32_t state = RP_WINDOW_WAIT;
    for (;;) {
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
        hos_log("display: the renderer's process has no window (HOS_HEADLESS)");
        return 0;
    }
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
    rp_in_read_state(split_in, split_keys, split_win, &split_bridge);
    if (ratio > 0.0f) hos_screen_ratio = ratio;
    hos_monitor_load();
    hos_log("display: the window is the renderer's process's (%d monitor%s)", n, n == 1 ? "" : "s");
    return 1;
}

static void split_tick(int ms) {
    rp_in_read_state(split_in, split_keys, split_win, &split_bridge);
    rp_in_event e;
    while (rp_in_take(&split_in->events, &e)) {
        switch (e.kind) {
        case RP_EV_FOCUS:
            __atomic_store_n(&split_win[0], e.a != 0, __ATOMIC_RELEASE);
            hos_background_focus_changed();
            break;
        case RP_EV_KEY:
            if (e.a > 0 && e.a < 256) hos_game_note_key_press((unsigned)e.a);
            break;
        case RP_EV_KB_DROPPED: hos_keyboard_note_dropped(); break;
        case RP_EV_TOGGLES: hos_input_clear_toggles(); break;
        case RP_EV_RESTART: hos_restart_ask(); break;
        case RP_EV_CLOSE:
            rx_close_asked();
            hos_window_closed_exit();
            break;
        default: break;
        }
    }
    game_menu_mouse = __atomic_load_n(&split_in->gm_mouse, __ATOMIC_ACQUIRE) != 0;
    rp_in_publish_policy(split_in, hos_keyboard_counts(0), hos_player_input_ns(), -1.0f);
    /* (no futex across processes on Windows: a short sleep; the renderer publishes every 2 ms) */
    Sleep((DWORD)ms);
}

static DWORD WINAPI split_renderer_main(void *p) {
    (void)p;
    if (!rx_start(NULL)) {
        hos_log("display: the renderer did not start: the game ends, and the window after it says why");
        hos_log_flush();
        void hos_crash_clean_end(void);
        hos_crash_clean_end();
        ExitProcess(1);
    }
    SetEvent(renderer_up);
    return 0;
}
static DWORD WINAPI split_loop(void *p) {
    (void)p;
    for (;;) split_tick(4);
    return 0;
}
static void split_start(void) {
    rp_in_publish_policy(split_in, hos_keyboard_counts(0), hos_player_input_ns(), hos_aspect_ratio);
    renderer_up = CreateEventA(NULL, TRUE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, split_loop, NULL, 0, NULL));
    CloseHandle(CreateThread(NULL, 0, split_renderer_main, NULL, 0, NULL));
}

/* hos_display_start in the split: 1 when the renderer's process has the window (or runs without one), 0 not split */
static int split_display_start(void) {
    if (!split_open()) return 0;
    if (split_display_init()) split_start();
    else {
        rx_start(NULL);
        CloseHandle(CreateThread(NULL, 0, split_loop, NULL, 0, NULL));   /* (its Restart now and Quit, as events) */
    }
    return 1;
}

/* the game's readers of the window (hos.h): the pages when split, Windows' own state when not */
int hos_key_async(int vk) {
    if (split_in) return vk > 0 && vk < 256 && split_keys[vk] != 0;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}
int hos_foreground_ours(int *overlay) {
    if (overlay) *overlay = 0;
    if (split_in) return rp_in_front(split_in, overlay);   /* (the renderer's window's, as it sees what is in front) */
    HWND w = GetForegroundWindow();
    if (!w) return -1;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    const int ours = pid == GetCurrentProcessId();
    if (overlay) *overlay = !ours && (GetWindowLongPtrA(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0;
    return ours;
}

#endif
