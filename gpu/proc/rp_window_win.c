/* The renderer process split, the window on Windows (the render-process plan, section 7; phase 6): longshot_render.dll
   makes the game's window itself, with the window module the game used in one process (host/display.c, included whole
   below with LONGSHOT_RENDER_PROCESS; host/fullscreen_monitor.c and host/text_queue.c beside it in the library), as
   gpu/proc/rp_window.c does with display_sdl.c on Linux. The window, the swapchain and what hooks them (the Steam
   overlay, RTSS, OBS) are then in the renderer's process; the game's process makes no window (host/display_split_win.h).

   What the game read of the window it reads in the control arena's input pages (gpu/proc/rp_input.h): the keys held
   (GetAsyncKeyState here, while this process's window is in front), the focus, the screen, fullscreen, the captured
   mouse's motion (display.c's mouse_dx, mouse_dy and mouse_captured are those pages' fields here), the monitors; and, in
   order on a ring, what the window's procedure called in the game in one process: the focus changed, a key pressed, Restart
   now, the close. A publisher thread writes the state every 2 ms; the window's timer takes the game's requests.

   gpu/vk on Windows reads the keyboard and the focus with Win32's own calls (GetAsyncKeyState, GetForegroundWindow,
   PostMessageA to the window): in this process they are this window's, so no MkwVkWindowLink is needed.

   Linked to the stub (gpu/proc/rp_custom.c, rp_stub.c) by the functions it finds weak: rp_window_open, rp_window_host,
   rp_window_hwnd, rp_window_started. Nothing is exported. */
#ifndef LONGSHOT_RENDER_PROCESS
#define LONGSHOT_RENDER_PROCESS 1
#endif
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "rp_input.h"
#include "rp_role.h"

/* ---- the input pages: display.c's captured mouse is theirs ---- */
static rp_input *rpw_in;
static rp_state *rpw_state;
_Static_assert(offsetof(rp_input, mouse_dy) == offsetof(rp_input, mouse_dx) + 4 &&
                   offsetof(rp_input, mouse_captured) == offsetof(rp_input, mouse_dx) + 8,
               "display.c's mouse fields are three 32-bit words in a row in the input pages");
static volatile LONG rpw_mouse_local[3];
static volatile LONG *rpw_mouse = rpw_mouse_local;
#define mouse_dx (rpw_mouse[0])
#define mouse_dy (rpw_mouse[1])
#define mouse_captured (rpw_mouse[2])

static void rp_window_tick(void);
static volatile int rp_window_made;
static DWORD rp_window_display_loop(HWND w);

#include "../../host/display.c"

#undef mouse_dx
#undef mouse_dy
#undef mouse_captured

int host_take_text(int focus, uint32_t *out, int max);
int host_text_compose(char *out, int max, int *caret);
void host_text_area(const float r[4], uint32_t width, uint32_t height);
void host_clipboard_put(const char *utf8, size_t len);

static const MkwVkHost *rpw_host;
static const MkwVkRenderer *rpw_vk;
static volatile LONG rpw_start_asked;

static void rpw_event(uint32_t kind, int32_t a, int32_t b) {
    if (rpw_in && rp_in_post(&rpw_in->events, kind, a, b, 0, 0)) __atomic_fetch_add(&rpw_in->wake, 1, __ATOMIC_RELEASE);
}

/* ---- what display.c calls in the host, answered in this process ---- */
void hos_log(const char *fmt, ...) {
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fprintf(stderr, "render: %s\n", line);
}
void hos_log_flush(void) { fflush(stderr); }
int64_t hos_now_ns(void) {   /* (QueryPerformanceCounter, as the game's: hos_player_input_ns is the game's) */
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (int64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}
const LsSettings *game_settings(void) { return rpw_host && rpw_host->game_settings ? rpw_host->game_settings() : NULL; }
const LsSettings *game_settings_at_start(void) {
    return rpw_host && rpw_host->game_settings_at_start ? rpw_host->game_settings_at_start() : NULL;
}
float hos_aspect_ratio;
float hos_screen_ratio;

int hos_keyboard_counts(int key) { return rpw_in ? rp_in_keyboard_counts(rpw_in, key) : 1; }
int64_t hos_player_input_ns(void) { return rpw_in ? __atomic_load_n(&rpw_in->player_input_ns, __ATOMIC_RELAXED) : 0; }
void hos_keyboard_note_dropped(void) { rpw_event(RP_EV_KB_DROPPED, 0, 0); }
void hos_input_clear_toggles(void) { rpw_event(RP_EV_TOGGLES, 0, 0); }
static int rpw_front(void) {
    HWND w = __atomic_load_n(&hwnd, __ATOMIC_ACQUIRE);
    return w && GetForegroundWindow() == w && !IsIconic(w);
}
void hos_background_focus_changed(void) { rpw_event(RP_EV_FOCUS, rpw_front(), 0); }
static volatile LONG rpw_restart_said, rpw_close_said;
void hos_restart_ask(void) {
    if (!InterlockedExchange(&rpw_restart_said, 1)) rpw_event(RP_EV_RESTART, 0, 0);
}
void rx_close_asked(void) {}
void hos_window_closed_exit(void) {
    if (!InterlockedExchange(&rpw_close_said, 1)) {
        hos_log("display: the window closed: the game ends");
        rpw_event(RP_EV_CLOSE, 0, 0);
    }
}
void rx_resize(int width, int height) {
    const MkwVkRenderer *vk = __atomic_load_n(&rpw_vk, __ATOMIC_ACQUIRE);
    if (vk && vk->resize) vk->resize(width, height);
}
static void rpw_key(unsigned key, int bits) {
    if (key == 0 || key >= 256) return;
    if (rpw_state) __atomic_fetch_or(&rpw_state->key_press[key], (uint8_t)bits, __ATOMIC_RELEASE);
    rpw_event(RP_EV_KEY, (int32_t)key, bits);
}
void hos_vk_note_key_press(unsigned key) { rpw_key(key, MKW_VK_KEY_PRESS_OWN); }
/* (the cursor's clip by the builder: the renderer has no builder channel; it runs outside the game's AppContainer, so
   its own ClipCursor is what holds the cursor: -1, none) */
int game_builder_clip_cursor(int on) { return (void)on, -1; }

/* ---- the input pages filled ---- */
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
static void rpw_publish_state(void) {
    static uint8_t keys[256];
    static int win[5];   /* ([4] 0: a pop-out window is this process's, so front covers it) */
    const int front = rpw_front();
    for (int k = 1; k < 256; k++) keys[k] = front && (GetAsyncKeyState(k) & 0x8000) ? 1 : 0;
    win[0] = front;
    win[1] = GetSystemMetrics(SM_CXSCREEN);
    win[2] = GetSystemMetrics(SM_CYSCREEN);
    win[3] = fullscreen;
    rp_in_publish_state(rpw_in, keys, win, 0);
}
/* what is in front, for the game's readers (hos.h hos_foreground_ours): this process's window, another's, an overlay */
static void rpw_publish_front(void) {
    HWND w = GetForegroundWindow();
    if (!w) {
        rp_in_publish_front(rpw_in, -1, 0);
        return;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    const int ours = pid == GetCurrentProcessId();
    const int overlay = !ours && (GetWindowLongPtrA(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0;
    rp_in_publish_front(rpw_in, ours, overlay);
}
/* the game's requests: its first frame, its menus' mouse (Windows has no control bridge keys or pointer). Taken on the
   publisher's thread, every 2 ms: display.c's calls here are thread-safe as they are for the game's thread in one process */
static void rpw_requests(void) {
    rp_in_event e;
    while (rp_in_take(&rpw_in->requests, &e)) {
        switch (e.kind) {
        case RP_RQ_FIRST_FRAME: hos_display_first_frame(); break;
        case RP_RQ_GAME_MENU: hos_mouse_game_menu(); break;
        case RP_RQ_GAME_MENU_GONE: hos_mouse_game_menu_gone(); break;
        case RP_RQ_WHEEL_TAKE: {
            const int n = hos_mouse_wheel_take();
            if (n) __atomic_fetch_add(&rpw_in->gm_wheel, n, __ATOMIC_RELEASE);
            break;
        }
        case RP_RQ_GM_POINTER: {
            int x, y, w, h, wheel;
            uint32_t pressed;
            const int r = hos_mouse_game_pointer(&x, &y, &w, &h, &pressed, &wheel);
            const int32_t a[7] = {r, x, y, w, h, (int32_t)pressed, wheel};
            rp_in_publish_gm_pointer(rpw_in, a);
            break;
        }
        default: break;
        }
    }
    __atomic_store_n(&rpw_in->gm_mouse, (int32_t)game_menu_mouse, __ATOMIC_RELEASE);
}
static DWORD WINAPI rpw_publisher(void *p) {
    (void)p;
    for (;;) {
        rpw_publish_state();
        rpw_publish_front();
        rpw_requests();
        Sleep(2);
    }
    return 0;
}
/* the window's timer: the monitors every second */
static void rp_window_tick(void) {
    if (!rpw_in) return;
    if (GetTickCount() - rpw_monitors_at >= 1000) rpw_publish_monitors();
}

/* display.c's display_main from the window's making on: the start told, the timers, the window's messages */
static DWORD rp_window_display_loop(HWND w) {
    __atomic_store_n(&rp_window_made, 1, __ATOMIC_RELEASE);
    SetTimer(w, 1, 250, NULL);
    SetTimer(w, 2, 10, NULL);   /* (the game's requests: rp_window_tick) */
    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return 0;
}

/* the window made only once the game's start reaches it (rp_window_hwnd) */
static DWORD WINAPI rpw_display(void *p) {
    while (!InterlockedCompareExchange(&rpw_start_asked, 0, 0)) Sleep(1);
    return display_main(p);
}

/* ---- the stub's ends ---- */

int rp_window_open(const rp_render_ctx *ctx) {
    if (!ctx || !ctx->h || !ctx->h->control) return 0;
    rpw_in = rp_input_of(ctx->h->control, (size_t)ctx->h->control_size);
    if (!rpw_in) return 0;
    rpw_state = (rp_state *)((uint8_t *)ctx->h->control + RP_STATE_OFF);
    rpw_mouse = (volatile LONG *)&rpw_in->mouse_dx;
    __atomic_store_n(&rpw_in->size, (uint32_t)sizeof(rp_input), __ATOMIC_RELAXED);
    __atomic_store_n(&rpw_in->magic, RP_INPUT_MAGIC, __ATOMIC_RELEASE);
    const int up = !env_on("HOS_HEADLESS");
    if (up) {
        refresh_monitors();
        rpw_publish_monitors();
        CloseHandle(CreateThread(NULL, 0, rpw_publisher, NULL, 0, NULL));
        CloseHandle(CreateThread(NULL, 0, rpw_display, NULL, 0, NULL));
    }
    __atomic_store_n(&rpw_in->window, up ? RP_WINDOW_UP : RP_WINDOW_NONE, __ATOMIC_RELEASE);
    hos_log("display: %s", up ? "the window is this process's (made at the renderer's start)"
                              : "no window (HOS_HEADLESS): the renderer draws offscreen");
    return up;
}

static int rpw_screen_size(int *width, int *height) { return hos_monitor_screen_size(width, height); }
void rp_window_host(MkwVkHost *h) {
    __atomic_store_n(&rpw_host, h, __ATOMIC_RELEASE);
    if (!h || !rpw_in || rpw_in->window != RP_WINDOW_UP) return;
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

/* the renderer's start: the window made now, its HWND given in place of the game's NULL */
void *rp_window_hwnd(void) {
    if (!rpw_in || rpw_in->window != RP_WINDOW_UP) return NULL;
    hos_aspect_ratio = rp_in_aspect_ratio(rpw_in);
    InterlockedExchange(&rpw_start_asked, 1);
    for (int ms = 0; !__atomic_load_n(&rp_window_made, __ATOMIC_ACQUIRE); ms++) {
        if (ms > 60000) {
            hos_log("display: the window was not made in 60 s: the renderer does not start");
            return NULL;
        }
        Sleep(1);
    }
    return hwnd;
}
void rp_window_started(int ok, const MkwVkRenderer *vk) {
    if (!ok || !vk || !hwnd) return;
    __atomic_store_n(&rpw_vk, vk, __ATOMIC_RELEASE);
    renderer = 1;
    RECT r;
    if (GetClientRect(hwnd, &r) && r.right > 0 && r.bottom > 0) rx_resize(r.right, r.bottom);
}
