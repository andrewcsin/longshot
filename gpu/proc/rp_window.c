/* The renderer process split, the window (the render-process plan, section 7; phase 4, Linux): longshot_render makes
   the game's window itself, with the window module the game used in one process (host/posix/display_sdl.c, included
   whole below with LONGSHOT_RENDER_PROCESS; host/hos_sdl.c, host/fullscreen_monitor.c, host/text_queue.c and its own
   copy of host/posix/win32_posix.c beside it in the library). The window, the swapchain and the overlays (MangoHud,
   Steam's, OBS's) are then in one process, the renderer's, as a Wayland surface and the overlays' hooks want; the game's
   process opens no display at all, and its sandbox drops the GPU and the display (build_core::sandbox_linux,
   Profile::GameSplit).

   What the game read of the window it reads in the control arena's input pages (gpu/proc/rp_input.h), which this file
   fills at each turn of the window's loop (rp_window_tick): the keys held, the focus, the screen, fullscreen, the
   captured mouse's motion (display_sdl.c's mouse_dx, mouse_dy and mouse_captured are those pages' fields here), the
   monitors; and, in order on a ring, what the window's loop called in the game in one process: the focus changed
   (hos_background_focus_changed, hos_input_clear_toggles), a key pressed (the game's own latch: the menu's single presses
   are noted here, in the state page that MkwVkHost.take_key_press reads), Restart now, the close. The game's requests
   come the other way: the control bridge's keys and pointer, its first frame (host/posix/display_split.h).

   Text, the input method, the clipboard, the cursor, the pointer for the menu and the monitors are answered here: both
   their ends (the window's thread and gpu/vk's UI) are in this process, so the MkwVkHost members for them are this
   file's, not calls to the game (rp_window_host). What the window still asks the game (its settings: the Mouse camera
   row, the saved fullscreen monitor) crosses as the renderer's other callbacks do.

   Linked to the stub (gpu/proc/rp_custom.c, rp_stub.c) by four functions the stub finds weak: rp_window_open,
   rp_window_loop, rp_window_host, rp_window_hwnd and rp_window_started, and rp_window_link for longshot_vk's own copy
   of win32_posix.c (vk_api.h MkwVkWindowLink): nothing is exported. */
#ifndef LONGSHOT_RENDER_PROCESS
#define LONGSHOT_RENDER_PROCESS 1
#endif
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <limits.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <unistd.h>

#include "rp_input.h"
#include "rp_role.h"

/* ---- the input pages: display_sdl.c's captured mouse is theirs ---- */
static rp_input *rpw_in;
static rp_state *rpw_state;   /* (the shared state's key presses: MkwVkHost.take_key_press reads them, rp_custom.c) */
_Static_assert(offsetof(rp_input, mouse_dy) == offsetof(rp_input, mouse_dx) + 4 &&
                   offsetof(rp_input, mouse_captured) == offsetof(rp_input, mouse_dx) + 8,
               "display_sdl.c's mouse fields are three int32_t in a row in the input pages");
static volatile int32_t rpw_mouse_local[3];   /* (until the pages are mapped) */
static volatile int32_t *rpw_mouse = rpw_mouse_local;
#define mouse_dx (rpw_mouse[0])
#define mouse_dy (rpw_mouse[1])
#define mouse_captured (rpw_mouse[2])

static void rp_window_tick(void);
static volatile int rp_window_made;   /* display_sdl.c: the window is made, the start may use it */

#include "../../host/posix/display_sdl.c"

#undef mouse_dx
#undef mouse_dy
#undef mouse_captured

/* (host/text_queue.c, built into this library too) */
int host_take_text(int focus, uint32_t *out, int max);
int host_text_compose(char *out, int max, int *caret);
void host_text_area(const float r[4], uint32_t width, uint32_t height);
void host_clipboard_put(const char *utf8, size_t len);

/* ---- what display_sdl.c and its files call in the host, answered in this process ---- */
static const MkwVkHost *rpw_host;        /* the stub's MkwVkHost (rp_custom.c): the game's settings through it */
static const MkwVkRenderer *rpw_vk;      /* the renderer, once started on the window */
static int rpw_up;                       /* the window module runs (SDL up): RP_WINDOW_UP */

static void rpw_wake(void) {
    if (!rpw_in) return;
    __atomic_fetch_add(&rpw_in->wake, 1, __ATOMIC_RELEASE);
    syscall(SYS_futex, &rpw_in->wake, FUTEX_WAKE, INT_MAX, NULL, NULL, 0);
}
static void rpw_event(uint32_t kind, int32_t a, int32_t b) {
    if (rpw_in && rp_in_post(&rpw_in->events, kind, a, b, 0, 0)) rpw_wake();
}

/* (stderr: the builder tees it into the run's log, as the stub's own lines) */
void hos_log(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "render: %s\n", line);
}
void hos_log_flush(void) { fflush(stderr); }
int64_t hos_now_ns(void) {   /* (CLOCK_MONOTONIC, as the game's: hos_player_input_ns is the game's and compared here) */
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}
const LsSettings *game_settings(void) { return rpw_host && rpw_host->game_settings ? rpw_host->game_settings() : NULL; }
const LsSettings *game_settings_at_start(void) {
    return rpw_host && rpw_host->game_settings_at_start ? rpw_host->game_settings_at_start() : NULL;
}
float hos_aspect_ratio;   /* (the game's, rp_input.aspect_ratio: the window's first size) */
float hos_screen_ratio;
void hos_audio_output_preference(char *id, int capacity, unsigned *generation) {   /* (no sound here) */
    if (id && capacity > 0) id[0] = 0;
    if (generation) *generation = 0;
}
void hos_sdl_pads_pump(void) {}   /* (the pads are the game's, or the builder's: never this process's) */

/* the game's policy: whether the keyboard counts, the pads' or keys' last use */
int hos_keyboard_counts(int key) { return rpw_in ? rp_in_keyboard_counts(rpw_in, key) : 1; }
int64_t hos_player_input_ns(void) { return rpw_in ? __atomic_load_n(&rpw_in->player_input_ns, __ATOMIC_RELAXED) : 0; }
void hos_keyboard_note_dropped(void) { rpw_event(RP_EV_KB_DROPPED, 0, 0); }

/* the window's calls into the game in one process: events, in order */
void hos_input_clear_toggles(void) { rpw_event(RP_EV_TOGGLES, 0, 0); }
void hos_background_focus_changed(void) {
    rpw_event(RP_EV_FOCUS, __atomic_load_n(&hos_posix_window[0], __ATOMIC_ACQUIRE) != 0, 0);
}
static volatile int rpw_restart_said, rpw_close_said;
void hos_restart_ask(void) {
    if (!__atomic_exchange_n(&rpw_restart_said, 1, __ATOMIC_ACQ_REL)) rpw_event(RP_EV_RESTART, 0, 0);
}
/* (the game's close comes back here as MkwVkRenderer's close_asked, in its order: nothing to do here first) */
void rx_close_asked(void) {}
void hos_window_closed_exit(void) {   /* (the game ends; the builder then ends this process. The loop goes on meanwhile) */
    if (!__atomic_exchange_n(&rpw_close_said, 1, __ATOMIC_ACQ_REL)) {
        hos_log("display: the window closed: the game ends");
        rpw_event(RP_EV_CLOSE, 0, 0);
    }
}
void rx_resize(int width, int height) {
    const MkwVkRenderer *vk = __atomic_load_n(&rpw_vk, __ATOMIC_ACQUIRE);
    if (vk && vk->resize) vk->resize(width, height);
}

/* single presses: the menu's here (the state page, MkwVkHost.take_key_press), the game's latch there (an event) */
static void rpw_key(unsigned key, int bits) {
    if (key == 0 || key >= 256) return;
    if (rpw_state) __atomic_fetch_or(&rpw_state->key_press[key], (uint8_t)bits, __ATOMIC_RELEASE);
    rpw_event(RP_EV_KEY, (int32_t)key, bits);
}
void hos_vk_note_key_press(unsigned key) { rpw_key(key, MKW_VK_KEY_PRESS_OWN); }
void hos_vk_note_bridge_key_press(unsigned key) { rpw_key(key, MKW_VK_KEY_PRESS_BRIDGE); }

/* ---- the input pages filled, the game's requests taken: each turn of the window's loop ---- */
static DWORD rpw_monitors_at;
static void rpw_publish_monitors(void) {
    static rp_in_monitor list[RP_IN_MONITORS];
    int n = hos_monitor_count();
    if (n > RP_IN_MONITORS) n = RP_IN_MONITORS;
    for (int i = 0; i < n; i++) {
        MkwVkMonitor m;
        memset(&list[i], 0, sizeof list[i]);
        if (!hos_monitor_info(i, &m)) continue;
        memcpy(list[i].id, m.id, sizeof list[i].id);
        memcpy(list[i].name, m.name, sizeof list[i].name);
        list[i].width = m.width, list[i].height = m.height, list[i].flags = m.flags;
    }
    int mw = 0, mh = 0;
    const float ratio = hos_monitor_main_size(&mw, &mh) && mh > 0 ? (float)mw / (float)mh : 0.0f;
    rp_in_publish_monitors(rpw_in, list, n, ratio);
    rpw_monitors_at = GetTickCount();
}
static void rp_window_tick(void) {
    if (!rpw_in) return;
    rp_in_publish_state(rpw_in, hos_posix_keys, hos_posix_window, hos_posix_bridge_held);
    if (GetTickCount() - rpw_monitors_at >= 1000) rpw_publish_monitors();   /* (the loop asks SDL every second too) */
    rp_in_event e;
    /* (the game's: at most a ring's worth a tick, so a game that posts as fast as this takes, or rewrites the ring's
       ends, cannot hold the window's loop here) */
    for (int k = 0; k < RP_IN_RING && rp_in_take(&rpw_in->requests, &e); k++) {
        switch (e.kind) {
        case RP_RQ_KEY: hos_display_push_key(e.a); break;
        case RP_RQ_POINTER: hos_display_pointer(e.a, e.b, e.c, (uint32_t)e.d); break;
        case RP_RQ_FIRST_FRAME: hos_display_first_frame(); break;
        default: break;
        }
    }
    rpw_wake();
}

/* ---- the stub's ends (gpu/proc/rp_custom.c, rp_stub.c) ---- */

/* The window module up, before the stub serves the game: the input pages, SDL and the monitors (no window yet: it is
   made when the game's start reaches rp_window_hwnd). 1 when this process runs the window's loop (a window, or the
   headless one's Restart now and Quit); 0 when the control arena is not usable (the stub serves on this thread) */
int rp_window_open(const rp_render_ctx *ctx) {
    if (!ctx || !ctx->h || !ctx->h->control) return 0;
    rpw_in = rp_input_of(ctx->h->control, (size_t)ctx->h->control_size);
    if (!rpw_in) return 0;
    rpw_state = (rp_state *)((uint8_t *)ctx->h->control + RP_STATE_OFF);
    rpw_mouse = &rpw_in->mouse_dx;
    {   /* (the game's program in its folder: SDL beside it, its title and icon: win32_posix.c's exe_path here) */
        extern char rp_window_exe[PATH_MAX];
        const char *dir = ctx->start && ctx->start->game_dir ? ctx->start->game_dir : NULL;
        if (dir && *dir) snprintf(rp_window_exe, PATH_MAX, "%s/longshot-game", dir);
    }
    __atomic_store_n(&rpw_in->size, (uint32_t)sizeof(rp_input), __ATOMIC_RELAXED);
    __atomic_store_n(&rpw_in->magic, RP_INPUT_MAGIC, __ATOMIC_RELEASE);
    const int up = hos_display_init() == 1;   /* (HOS_HEADLESS: 0, no SDL) */
    rpw_up = up;
    if (up) rpw_publish_monitors();
    rp_in_publish_state(rpw_in, hos_posix_keys, hos_posix_window, hos_posix_bridge_held);
    __atomic_store_n(&rpw_in->window, up ? RP_WINDOW_UP : RP_WINDOW_NONE, __ATOMIC_RELEASE);
    rpw_wake();
    hos_log("display: %s", up ? "the window is this process's (SDL up; it is made at the renderer's start)"
                              : "no window (HOS_HEADLESS, or no display): the renderer draws offscreen");
    return 1;
}

/* The window's loop, on the process's main thread, until the process ends (the stub ends it when the game is gone) */
void rp_window_loop(void) {
    if (rpw_up) hos_display_loop();   /* (does not return) */
    for (;;) {   /* (no window: the Insert menu's Restart now and Quit, PostMessageA here, still end the run) */
        if (__atomic_load_n(&restart_asked, __ATOMIC_ACQUIRE)) hos_restart_ask();
        if (__atomic_load_n(&restart_asked, __ATOMIC_ACQUIRE) || __atomic_load_n(&close_asked, __ATOMIC_ACQUIRE))
            hos_window_closed_exit();
        rp_window_tick();
        Sleep(20);
    }
}

/* The MkwVkHost the renderer is given (rp_custom.c, before mkwvk_init): with a window, its input's members answered
   here (the window's ends of them are here); the rest stays the stub's */
static int rpw_screen_size(int *width, int *height) { return hos_monitor_screen_size(width, height); }
void rp_window_host(MkwVkHost *h) {
    __atomic_store_n(&rpw_host, h, __ATOMIC_RELEASE);
    if (!h || !rpw_up) return;
    h->take_text = host_take_text;
    h->text_compose = host_text_compose;
    h->text_area = host_text_area;
    h->clipboard_put = host_clipboard_put;
    h->pointer = hos_mouse_pointer;
    h->screen_size = rpw_screen_size;
    h->monitor_count = hos_monitor_count;
    h->monitor_info = hos_monitor_info;
    h->monitor_select = hos_monitor_select;
    h->cursor = hos_display_cursor;
    h->popouts_able = hos_display_popouts_able;   /* (the pop-out windows: the window module's, as in one process) */
    h->popouts = hos_display_popouts;
    h->popout_show = hos_display_popout_show;
    h->keyboard_counts = hos_keyboard_counts;
}

/* The renderer's start (the game's start call, on its twin): the window made now, its MkwVkWindow given in place of the
   game's NULL. NULL headless, or when the window could not be made (the start then fails, and the run ends) */
void *rp_window_hwnd(void) {
    if (!rpw_up) return NULL;
    if (rpw_in) hos_aspect_ratio = rp_in_aspect_ratio(rpw_in);
    __atomic_store_n(&start_asked, 1, __ATOMIC_RELEASE);
    for (int ms = 0; !__atomic_load_n(&rp_window_made, __ATOMIC_ACQUIRE); ms++) {
        if (ms > 60000) {
            hos_log("display: the window was not made in 60 s: the renderer does not start");
            return NULL;
        }
        Sleep(1);
    }
    return &vk_window;
}
/* the start's answer: the renderer presents into the window from now on (display_sdl.c's renderer_main, this half) */
void rp_window_started(int ok, const MkwVkRenderer *vk) {
    if (!rpw_up || !ok || !vk) return;
    __atomic_store_n(&rpw_vk, vk, __ATOMIC_RELEASE);
    renderer = 1;
    int w = 0, h = 0;   /* (a size change while it started) */
    hos_pointer_size(&pointer, &w, &h);
    if (w > 0 && h > 0) rx_resize(w, h);
}

/* longshot_vk's own copy of win32_posix.c: this window's state (vk_api.h MkwVkWindowLink). No guest page is given back
   from here: the game frees its own */
const MkwVkWindowLink *rp_window_link(void) {
    static const MkwVkWindowLink link = {sizeof link, hos_posix_keys, hos_posix_window, &hos_posix_bridge_held,
                                         hos_posix_post_message, NULL};
    return &link;
}
