/* (longshot) Pause in background: the Insert menu's Audio tab (game/menu/rows.c, HOS_OPT_PAUSE_BACKGROUND, off by default).
   While another window has the focus, or the game's window is minimised, the game holds at the start of its next frame and
   stays held until its window is in front again: no game logic, no frames rendered or presented, no sound, and the CPU and
   the GPU all but idle.

   Where it holds: hos_vi_native_acquire (host/nn_vi.c), the first host code of every game frame (play, menus, loads and
   movies alike), on the game's main thread, outside the game's locks, its virtual core already given up: where the console
   blocks for a free window texture. The thread waits on an event there, which the window's focus changes set
   (host/display.c, host/posix/display_sdl.c), with a timeout of PAUSE_LOOK_MS to look again for an overlay gone: nothing
   spins. The game's workers wait for the main thread; the renderer, its presenter and frame generation's display thread get
   no new frame and wait for one; the GPU finishes the last frame and idles. Nothing of the presents is changed: the last one
   stays on the screen, and the swapchain is never touched (the Alt+Tab holds of #1482 and #2083 are the presenter's own).
   The audio renderer (host/nn_audio.c) fades its last frame out, then mixes nothing and signals the game's sound thread no
   more until the game goes on; its voices go on from the sample they stopped at, without a burst.

   When it goes on: the frame after the hold starts as after a load. The real-time step drops a frame over 0.25 s and the
   pacing paces from now (nn_vi.c realtime_step, hos_vi_native_presented), so the game does not catch up; the renderer
   leaves the frame that spans the hold out of its frame times and the performance summary (rx_option_set
   HOS_OPT_BACKGROUND_PAUSED: gpu/vk/vk_fps.cpp); the GPU hang watch counts only work sent and not finished, so a hold
   is no hang to it. Controllers held through it read as they are when it ends.

   Which windows count as the game's: the game's own; another normal one does not; an overlay (a tool or no-activate window:
   Steam's, Discord's, a toast) counts as the game's only while the last normal window in front was the game's, as
   host/nn_hid.c game_in_front and host/nn_audio.c's Mute in background decide it. Not in front for PAUSE_SETTLE_NS before
   the game holds: Windows' foreground is nobody's for a moment while it hands it over.
   With Controller in background on (the player plays from behind another window, streaming), only a minimised window holds
   the game. Never in a run without a window to come back to: HOS_HEADLESS, HOS_WINDOW_NOACTIVATE (a test run opened behind
   the window in front), an input recording played back (HOS_INPUT_PLAY). tests/test_pause_background.py */
#include "hos.h"
#include "background_pause.h"
#include "../gpu/vk/vk_api.h"   /* (HOS_OPT_PAUSE_BACKGROUND, game/options.h; HOS_OPT_BACKGROUND_PAUSED) */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif

int rx_option(int id, int otherwise);
void rx_option_set(int id, int value);

enum { PAUSE_LOOK_MS = 250 };
static const int64_t PAUSE_SETTLE_NS = 200000000LL;

/* ---- the decisions (plain functions: tests/test_pause_background.py compiles them) ------------------------------- */
/* Whether the game's window counts as in front: ours, or an overlay over it while the last normal window in front was
   ours (*last_normal_was_us keeps that between calls) */
static int pause_front_decide(int ours, int overlay, int *last_normal_was_us) {
    if (ours) return *last_normal_was_us = 1;
    if (overlay && *last_normal_was_us) return 1;
    *last_normal_was_us = 0;
    return 0;
}
/* Whether the controllers play the game from behind another window: HOS_INPUT_BACKGROUND when it is set, otherwise the
   Controls tab's Controller in background (host/nn_hid.c pads_in_background) */
static int pause_pads_behind(const char *env, int menu) { return env ? !env_value_off(env) : menu != 0; }
/* Whether the game is to be held: the row on, its window in front once already (a start never holds: the launcher's
   window is hidden until the first frame, and Windows may not give a new window the focus), and its window minimised, or
   not in front with the controllers not playing it from behind */
static int pause_wanted(int option, int was_front, int front, int minimized, int pads_behind) {
    if (!option || !was_front) return 0;
    if (minimized) return 1;
    return !front && !pads_behind;
}
/* Whether to hold now: wanted for PAUSE_SETTLE_NS on end (*since: when it was first wanted, 0 while it is not) */
static int pause_due(int wanted, int64_t now, int64_t *since) {
    if (!wanted) return *since = 0, 0;
    if (!*since) *since = now;
    return now - *since >= PAUSE_SETTLE_NS;
}

/* ---- the state --------------------------------------------------------------------------------------------------- */
static HANDLE pause_wake;      /* (auto-reset: the window's focus changed) */
static HANDLE pause_resumed;   /* (manual-reset: set while the game runs) */
static volatile LONG pause_held;

static int game_window_in_front(void) {   /* (the main thread's only: its own state, not game_in_front's) */
    static int last_normal_was_us = 1;
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    if (!w) return 0;   /* (nobody's for a moment: not in front, the overlay rule's state kept) */
    GetWindowThreadProcessId(w, &pid);
    const int ours = pid == GetCurrentProcessId();
    const int overlay = !ours && (GetWindowLongPtrA(w, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0;
    return pause_front_decide(ours, overlay, &last_normal_was_us);
}

static int pause_now_wanted(int *minimized) {
    static int read, was_front;
    static const char *pads_env;
    if (!read) read = 1, pads_env = getenv("HOS_INPUT_BACKGROUND");
    *minimized = hos_window_minimized();
    const int front = game_window_in_front() && !*minimized;
    const int wanted = pause_wanted(rx_option(HOS_OPT_PAUSE_BACKGROUND, 0), was_front, front, *minimized,
                                    pause_pads_behind(pads_env, rx_option(4, 0)));
    was_front |= front;
    return wanted;
}

int hos_background_paused(void) { return __atomic_load_n(&pause_held, __ATOMIC_ACQUIRE) != 0; }

int hos_background_pause_wait(unsigned ms) {
    if (!hos_background_paused()) return 1;
    HANDLE e = __atomic_load_n(&pause_resumed, __ATOMIC_ACQUIRE);
    if (e) WaitForSingleObject(e, ms);
    else Sleep(ms);
    return !hos_background_paused();
}

void hos_background_focus_changed(void) {
    HANDLE e = __atomic_load_n(&pause_wake, __ATOMIC_ACQUIRE);
    if (e) SetEvent(e);
}

void hos_background_pause_point(void) {
    static int never = -1;
    static int64_t since;
    if (never < 0) {
        const char *play = getenv("HOS_INPUT_PLAY");
        never = env_on("HOS_HEADLESS") || env_on("HOS_WINDOW_NOACTIVATE") || (play && *play);
        if (!never) {
            HANDLE resumed = CreateEventA(NULL, TRUE, TRUE, NULL), wake = CreateEventA(NULL, FALSE, FALSE, NULL);
            if (!resumed || !wake) never = 1;
            __atomic_store_n(&pause_resumed, resumed, __ATOMIC_RELEASE);
            __atomic_store_n(&pause_wake, wake, __ATOMIC_RELEASE);
        }
        if (never && rx_option(HOS_OPT_PAUSE_BACKGROUND, 0))
            hos_log("pause: Pause in background is on, but not in this run (no window to come back to: HOS_HEADLESS, "
                    "HOS_WINDOW_NOACTIVATE or HOS_INPUT_PLAY)");
    }
    if (never || !rx_option(HOS_OPT_PAUSE_BACKGROUND, 0)) {   /* (the row off: one call a frame, nothing else) */
        since = 0;
        return;
    }
    int minimized = 0;
    if (!pause_due(pause_now_wanted(&minimized), hos_now_ns(), &since)) return;
    since = 0;
    const int64_t from = hos_now_ns();
    hos_log("pause: the game is held: its window is %s (Pause in background)",
            minimized ? "minimised" : "behind another window");
    hos_log_flush();
    ResetEvent(pause_resumed);
    __atomic_store_n(&pause_held, 1, __ATOMIC_RELEASE);
    while (pause_now_wanted(&minimized)) WaitForSingleObject(pause_wake, PAUSE_LOOK_MS);
    rx_option_set(HOS_OPT_BACKGROUND_PAUSED, 1);   /* (before this frame's present: the frame across the hold is no frame) */
    __atomic_store_n(&pause_held, 0, __ATOMIC_RELEASE);
    SetEvent(pause_resumed);
    hos_log("pause: the game goes on after %.1f s held", (double)(hos_now_ns() - from) / 1e9);
}
