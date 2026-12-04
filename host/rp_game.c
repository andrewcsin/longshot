/* (longshot) The renderer in its own process, the game's side (the render-process plan, phases 3 and 4, Linux;
   phase 6's groundwork on Windows: the builder's sections, events and the renderer's process handle, rp_role.h).
   When the builder started a renderer role for this run it hands the game the split's memory in the environment
   (gpu/proc/rp_role.h): the guest window's memfd (host/hos_main.c reserve_guest maps it), the render arena's
   (host/render_arena.c), and the control arena's. host/rx_backend.c then asks rp_game_renderer for the renderer: the
   transport opened on the control arena, mkwvk_init run in the renderer's process, and a proxy MkwVkRenderer
   (gpu/proc/rp_calls_gen.c) whose calls cross. Anything missing or refused leaves the run to the renderer in this process,
   as without the split.

   This file sees nothing of host/hos.h: the transport's and the marshalling's code is included whole (one translation
   unit, nothing exported but the functions below), and what it needs of the host is declared here. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stddef.h>
#include <stdint.h>

#include "../gpu/vk/vk_api.h"

int rp_game_env_fd(const char *name);
int rp_game_map_guest(void *at, uint64_t size);
int rp_game_map_arena(void *at, uint64_t size);
int rp_game_map_dirty(void *at, uint64_t size);
extern void (*hos_text_note)(void);   /* host/text_queue.c */
const MkwVkRenderer *rp_game_renderer(const MkwVkHost *host, void *hwnd);
void rp_game_close(void);
int rp_game_split(void);
void *rp_game_texture_decoder(void);

#if defined(__linux__) || defined(_WIN32)

#define RP_GEN_GAME
#include "../gpu/proc/rp_transport.c"
#include "../gpu/proc/rp_marshal.c"
#include "../gpu/proc/rp_calls_gen.c"
#include "../gpu/proc/rp_custom.c"
#include "../gpu/proc/rp_role.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

void hos_log(const char *fmt, ...);
void hos_fatal(void *c, const char *fmt, ...);
int nvn_native_on(void);
int nvn_fmt_bpb(int format, int *bw, int *bh);
int hos_ab_planned(void);

#define RP_TICK_HZ 31250000ull   /* host/hos.h HOS_TICK_HZ (MkwVkHost.ticks' rate) */

static int guest_shared, arena_shared, split_on;

static int dirty_shared;   /* (rp_game_map_dirty: the write marks are the control arena's) */
#ifdef _WIN32
/* ---- Windows: the builder's sections (rp_role.h), inherited handles in hexadecimal ---- */

/* a handle the builder put in the environment ("0x..."), as an int (handle values fit), or -1 */
int rp_game_env_fd(const char *name) {
    const char *v = getenv(name);
    if (!v || v[0] != '0' || (v[1] != 'x' && v[1] != 'X')) return -1;
    char *end;
    const unsigned long long h = strtoull(v + 2, &end, 16);
    return *end || !h || h > 0x7fffffffull ? -1 : (int)h;
}
static HANDLE env_handle(const char *name) {
    const int h = rp_game_env_fd(name);
    return h < 0 ? NULL : (HANDLE)(uintptr_t)(unsigned)h;
}

/* a view of the section `env` names at `at` (the whole of it), FILE_MAP_WRITE. A section made with SEC_RESERVE: its pages
   are reserved in the view and committed by VirtualAlloc(MEM_COMMIT) on it, as the game's own reservation was
   (hos_commit, the first-touch handler) */
static int map_shared(const char *env, void *at, uint64_t size, const char *what) {
    HANDLE h = env_handle(env);
    if (!h) return -1;
    void *p = MapViewOfFileEx(h, FILE_MAP_WRITE, 0, 0, (SIZE_T)size, at);
    if (p == at) {
        SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);   /* (no program the game starts inherits it) */
        hos_log("rp: %s is the renderer process's too (section %#llx)", what, (unsigned long long)(uintptr_t)h);
        return (int)(uintptr_t)h;
    }
    const DWORD err = GetLastError();
    if (p) UnmapViewOfFile(p);
    hos_log("rp: %s could not be mapped from the builder's section (error %lu): the renderer runs in this process", what,
            err);
    return -2;
}

int rp_game_map_guest(void *at, uint64_t size) {
    const int h = map_shared(RP_ENV_GUEST, at, size, "the guest window");
    guest_shared = h >= 0;
    return h;
}
int rp_game_map_arena(void *at, uint64_t size) {
    const int h = map_shared(RP_ENV_ARENA, at, size, "the render arena");
    arena_shared = h >= 0;
    if (h >= 0) CloseHandle((HANDLE)(uintptr_t)(unsigned)h);   /* (the view holds the section) */
    return h;
}

/* the control arena, anywhere */
static void *map_control(int h) {
    void *p = MapViewOfFile((HANDLE)(uintptr_t)(unsigned)h, FILE_MAP_WRITE, 0, 0, RP_ARENA_SIZE);
    return p;
}

static rp_wake g_wake;
static int wake_ready(void) {
    const char *t = getenv(RP_ENV_WAKE);
    if (!t || rp_wake_parse(t, &g_wake) != RP_OK) return 0;
    for (int s = 0; s < 2; s++) {   /* (not inherited further) */
        SetHandleInformation(g_wake.door_ev[s], HANDLE_FLAG_INHERIT, 0);
        for (uint32_t i = 0; i < RP_SLOTS; i++) SetHandleInformation(g_wake.slot_ev[s][i], HANDLE_FLAG_INHERIT, 0);
    }
    return 1;
}
/* (Windows: the write marks stay the game's; the renderer asks for the written pages by call) */
int rp_game_map_dirty(void *at, uint64_t size) { return (void)at, (void)size, -1; }
#else
/* a descriptor the builder put in the environment (decimal), or -1 */
int rp_game_env_fd(const char *name) {
    const char *v = getenv(name);
    if (!v || !*v) return -1;
    char *end;
    const long fd = strtol(v, &end, 10);
    return *end || fd < 0 || fd > 1 << 20 ? -1 : (int)fd;
}

static int map_shared(const char *env, void *at, uint64_t size, const char *what) {
    const int fd = rp_game_env_fd(env);
    if (fd < 0) return -1;
    void *p = mmap(at, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE | MAP_NORESERVE, fd, 0);
    if (p == at) {
        fcntl(fd, F_SETFD, FD_CLOEXEC);   /* (no program the game starts inherits it) */
        hos_log("rp: %s is the renderer process's too (descriptor %d)", what, fd);
        return fd;
    }
    const int err = errno;
    if (p != MAP_FAILED) munmap(p, size);
    hos_log("rp: %s could not be mapped from the builder's descriptor (errno %d): the renderer runs in this process", what, err);
    return -2;
}

/* host/hos_main.c reserve_guest: the guest window from the builder's memfd. The descriptor (>= 0) when mapped; -1 when the
   builder gave none; -2 when it could not be mapped (the caller makes the window as without the split) */
int rp_game_map_guest(void *at, uint64_t size) {
    const int fd = map_shared(RP_ENV_GUEST, at, size, "the guest window");
    guest_shared = fd >= 0;
    return fd;
}
/* host/render_arena.c: the same for the render arena */
int rp_game_map_arena(void *at, uint64_t size) {
    const int fd = map_shared(RP_ENV_ARENA, at, size, "the render arena");
    arena_shared = fd >= 0;
    if (fd >= 0) close(fd);   /* (the mapping holds it) */
    return fd;
}
/* host/game_module.c, at the module's load: its write marks' table (builder/rt a64_dirty) replaced in place by the control
   arena's (RP_DIRTY_OFF), before any guest code runs, so the renderer's process collects, captures and marks again
   there itself. 0 when it is; -1 no split, or the table not page-aligned (a module from before rt aligned it: the
   collection then crosses, as before) */
int rp_game_map_dirty(void *at, uint64_t size) {
    const int fd = rp_game_env_fd(RP_ENV_CONTROL);
    if (fd < 0 || !at || size != RP_DIRTY_BYTES) return -1;
    /* (the whole pages inside the module's table, from the arena: byte i at RP_DIRTY_OFF + delta + i. The partial pages
       at its ends stay the module's own: marks of guest pages below 16 MB at the start, where nothing of the GPU's is,
       and of the window's last 16 MB at the end, which the renderer asks for by call) */
    const uintptr_t a = (uintptr_t)at, delta = a & 4095, head = (a + 4095) & ~(uintptr_t)4095,
                    tail = (a + size) & ~(uintptr_t)4095;
    if (tail <= head) return -1;
    void *p = mmap((void *)head, tail - head, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED | MAP_NORESERVE, fd,
                   (off_t)(RP_DIRTY_OFF + (head - (a - delta))));
    if (p != (void *)head) {
        hos_fatal(NULL, "the renderer's own process: the write marks could not be shared (errno %d)", errno);
        return -1;
    }
    rp_game_dirty_delta = delta, rp_game_dirty_lo = head - a, rp_game_dirty_hi = tail - a;
    dirty_shared = 1;
    hos_log("rp: the write marks are the renderer process's too (the control arena's), but for the %llu and %llu at "
            "the table's ends", (unsigned long long)(head - a), (unsigned long long)(a + size - tail));
    return 0;
}

#endif

int rp_game_split(void) { return split_on; }

static void log_line(const char *line) { hos_log("%s", line); }

/* the bytes WriteTexels' copy reads (host/rx_backend.c rx_nvn_write_texels' rule): for a buffer outside the guest window */
static uint64_t texels_size(const nvn_tex *t, const NVNcopyRegion *r, uint64_t row, uint64_t img) {
    int bw = 1, bh = 1;
    const int bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    if (bpb <= 0 || bw <= 0 || bh <= 0 || r->width <= 0 || r->height <= 0) return 0;
    const uint64_t wb = (uint64_t)((r->width + bw - 1) / bw) * (uint64_t)bpb, hb = (uint64_t)((r->height + bh - 1) / bh);
    const uint64_t depth = r->depth > 0 ? (uint64_t)r->depth : 1;
    return (depth - 1) * img + (hb - 1) * row + wb;
}

/* The split's renderer, or NULL when the builder made no split for this run (the caller loads longshot_vk here). Once it
   has, the run is the split's: the builder supervises the renderer's process and ends the run when it dies, so nothing
   falls back to a renderer here; a split that cannot start ends the run, saying why (the crash window names the renderer
   when its process died). The fallback to one process is the builder's, before the game starts */
int hos_gpu_guest_ranges(uint64_t (*out)[2], int max);   /* host/nvdrv.c */
static void split_refused(const char *why) {
    hos_log("rp: %s: the run ends", why);
    hos_fatal(NULL, "the renderer's own process could not be used: %s", why);
}
const MkwVkRenderer *rp_game_renderer(const MkwVkHost *host, void *hwnd) {
    const int control = rp_game_env_fd(RP_ENV_CONTROL);
    if (control < 0) return NULL;   /* (no split this run) */
    rpx_log_fn = log_line;
    /* (phase 4: the window is the renderer's process's, made there when this start reaches it: the game's own display
       opened none, host/posix/display_split.h, so no window of the game's is handed over. Windows: the window module is
       not built into the renderer yet, so the builder never starts a Windows game split: a window here is refused as on
       Linux) */
    if (hwnd) {
        split_refused("the game's process made a window of its own");
        return NULL;
    }
    rp_game_ranges_fn = dirty_shared ? hos_gpu_guest_ranges : NULL;   /* (the renderer collects over the shared marks) */
    if (!guest_shared || !arena_shared) {
        split_refused("the guest window or the render arena is not shared with it");
        return NULL;
    }
    if (!nvn_native_on()) {
        split_refused("it needs the native NVN layer");
        return NULL;
    }
#ifdef _WIN32
    void *arena = map_control(control);
    if (!arena) {
        split_refused("the control arena could not be mapped");
        return NULL;
    }
    SetHandleInformation((HANDLE)(uintptr_t)(unsigned)control, HANDLE_FLAG_INHERIT, 0);
    if (!wake_ready()) {
        split_refused("the builder's wake-up events are missing");
        return NULL;
    }
    HANDLE peer = env_handle(RP_ENV_PEER);
    if (peer) SetHandleInformation(peer, HANDLE_FLAG_INHERIT, 0);
    rp_game_texels_size = texels_size;
    const rp_game_start st = {hos_ab_planned(), RP_TICK_HZ, &g_wake, (intptr_t)peer};
#else
    void *arena = mmap(NULL, RP_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, control, 0);
    if (arena == MAP_FAILED) {
        split_refused("the control arena could not be mapped");
        return NULL;
    }
    rp_game_texels_size = texels_size;
    const rp_game_start st = {hos_ab_planned(), RP_TICK_HZ, NULL, -1};
#endif
    const MkwVkRenderer *r = rp_game_open(arena, RP_ARENA_SIZE, host, &st);
    if (!r) {   /* (rp_game_open said why: the renderer's process gone, its mkwvk_init failed, a layout refused) */
        split_refused("it did not start the renderer");
        return NULL;
    }
    split_on = 1;
    hos_text_note = rp_game_note_text;   /* (host/text_queue.c: each character and composition, for take_text) */
    hos_log("rp: the renderer runs in its own process (calls %#llx)", (unsigned long long)RP_CALLS_HASH);
    return r;
}

void rp_game_close(void) {
    if (split_on) rp_game_close_asked();
}

/* hos_texture_decode's decoder in the split: mkwvk_texture_decode in the renderer's process */
void *rp_game_texture_decoder(void) { return split_on ? (void *)rp_game_texture_decode : NULL; }

#else /* neither Linux nor Windows: no split */

int rp_game_env_fd(const char *name) { return (void)name, -1; }
int rp_game_map_guest(void *at, uint64_t size) { return (void)at, (void)size, -1; }
int rp_game_map_arena(void *at, uint64_t size) { return (void)at, (void)size, -1; }
int rp_game_map_dirty(void *at, uint64_t size) { return (void)at, (void)size, -1; }
const MkwVkRenderer *rp_game_renderer(const MkwVkHost *host, void *hwnd) { return (void)host, (void)hwnd, NULL; }
void rp_game_close(void) {}
int rp_game_split(void) { return 0; }
void *rp_game_texture_decoder(void) { return NULL; }
void rp_game_note_key(unsigned key, int bits) { (void)key, (void)bits; }
void rp_game_note_text(void) {}

#endif
