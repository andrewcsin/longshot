/* (linux, longshot) MkwVkWindowLink: a header of its own, for host/posix/win32_posix.c's copy in the Vulkan back end,
   which includes nothing else of gpu/vk/vk_api.h's */
#ifndef VK_WINDOW_LINK_H
#define VK_WINDOW_LINK_H
#include <stddef.h>
#include <stdint.h>

/* (linux, longshot) the window's state as the renderer's own copy of host/posix/win32_posix.c reads it
   (GetAsyncKeyState, GetForegroundWindow, GetSystemMetrics, PostMessageA to the window, the guest's pages given back):
   handed to it by mkwvk_window_link, looked up by name as mkwvk_close_asked is, by whoever owns the window. In one process
   the executable's (host/rx_backend.c: host/posix/display_sdl.c's arrays); in the renderer's own process its window
   module's (gpu/proc/rp_window.c), with no guest_discard (the renderer gives back no guest page). Never found by a
   symbol's name in the executable: the renderer's process exports none. A member NULL: none (no key held, no focus) */
typedef struct MkwVkWindowLink {
    uint32_t size;                    /* sizeof(MkwVkWindowLink) */
    volatile uint8_t *keys;           /* [256], by virtual key: nonzero held */
    volatile int *window;             /* [5]: focused, screen width, screen height, fullscreen, a pop-out focused */
    volatile int *bridge_held;        /* a key the control bridge pushed is held */
    void (*post_message)(uint32_t msg, uintptr_t wp, intptr_t lp);   /* PostMessageA to the window */
    int (*guest_discard)(void *p, size_t n);   /* guest pages given back (MADV_REMOVE): 0 done */
} MkwVkWindowLink;
typedef void (*mkwvk_window_link_fn)(const MkwVkWindowLink *link);

#endif
