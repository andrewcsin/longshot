/* The renderer process split, the renderer's side (phase 3: headless, Linux; Windows: phase 6's groundwork, headless): rp_render_serve, which longshot_render's
   rp_main.c calls once the builder said the game started (gpu/proc/rp_role.h). It loads longshot_vk from the game's folder
   with its normal mkwvk_init, handing it the proxy MkwVkHost (gpu/proc/rp_calls_gen.c: each callback crosses to the
   game, or is answered here: rp_custom.c), and serves the game's calls on the control arena until the game is gone.
   mkwvk_init itself runs when the game asks (RP_OP_INIT), on the twin of the game's thread that asked, as it ran on that
   thread in one process.

   One translation unit: the transport's and the marshalling's code is included whole. longshot_render compiles this
   file alone of gpu/proc/ (with -I gpu/proc). */
#define RP_GEN_RENDER
#include "rp_transport.c"
#include "rp_marshal.c"
#include "rp_calls_gen.c"
#include "rp_custom.c"
#include "rp_role.h"

#ifdef __linux__
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>

/* (phase 4: the window, gpu/proc/rp_window.c; weak, for a stub built without it) */
int rp_window_open(const rp_render_ctx *ctx);   /* (rp_window_win.c, or rp_main.c's stand-in: RP_NO_WINDOW) */
void rp_window_loop(void) __attribute__((weak));
const MkwVkWindowLink *rp_window_link(void) __attribute__((weak));

typedef struct serve_args {
    void *arena;
    size_t size;
    intptr_t game;
    rp_render_start st;
} serve_args;
/* the game's calls served on a thread of their own while the window's loop has the main thread; the process ends when
   serving does (rp_render_run ends it itself when the game is gone) */
static void *serve_thread(void *p) {
    serve_args *a = (serve_args *)p;
    const int code = rp_render_run(a->arena, a->size, a->game, &a->st);
    fflush(stderr);
    _exit(code);
    return NULL;
}

/* longshot_vk.so: in the game's folder (the start message's game_dir), else beside this library */
static void *load_vk(const rp_render_ctx *ctx, char *path, size_t cap) {
    const char *dir = ctx->start && ctx->start->game_dir && ctx->start->game_dir[0] ? ctx->start->game_dir : NULL;
    char here[PATH_MAX];
    if (!dir) {
        Dl_info info;
        if (dladdr((void *)load_vk, &info) && info.dli_fname && strlen(info.dli_fname) < sizeof here) {
            strcpy(here, info.dli_fname);
            char *slash = strrchr(here, '/');
            if (slash) *slash = 0, dir = here;
        }
    }
    if (!dir || (size_t)snprintf(path, cap, "%s/longshot_vk.so", dir) >= cap) return NULL;
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}

int rp_render_serve(const rp_render_ctx *ctx) {
    if (!ctx || !ctx->h || ctx->h->size < sizeof(rp_role_handles) || !ctx->h->control || !ctx->h->guest) return 3;
    /* (the window module first: the game's display_init waits for what it says of its window) */
    const int window = rp_window_open && rp_window_loop && rp_window_open(ctx);
    char path[PATH_MAX];
    void *m = load_vk(ctx, path, sizeof path);
    if (!m) {
        const char *why = dlerror();
        fprintf(stderr, "render: %s did not load (%s): nothing to serve\n", path, why ? why : "no folder");
        if (ctx->fatal) ctx->fatal("the renderer library did not load", 3);
        return 3;
    }
    rp_render_start st;
    memset(&st, 0, sizeof st);
    st.guest = ctx->h->guest;
    st.guest_size = ctx->h->guest_size;
    st.guest_fd = (int)ctx->h->guest_fd;
    st.init = (mkwvk_init_fn)dlsym(m, "mkwvk_init");
    st.close_asked = (void (*)(void))dlsym(m, "mkwvk_close_asked");
    st.texture_decode = (mkwvk_texture_decode_fn)dlsym(m, "mkwvk_texture_decode");
    st.should_end = ctx->builder_said_end;
    st.exit_when_gone = 1;
    st.trust_copies = (void (*)(const void *, size_t))dlsym(m, "mkwvk_trust_copies");
    st.marks_mirror = (int (*)(void *, void *, void *, uint64_t))dlsym(m, "mkwvk_marks_mirror");
    st.inval_share = (int (*)(void *, uint64_t))dlsym(m, "mkwvk_inval_share");
    st.inval_tick = (void (*)(void))dlsym(m, "mkwvk_inval_tick");
    st.fonts = ctx->start ? ctx->start->fonts : NULL;   /* (the builder's, never the game's) */
    st.fonts_size = ctx->start ? ctx->start->fonts_size : 0;
    /* (its shots: in its own cache folder, which its sandbox lets it write; the game writes them where asked) */
    st.spool_dir = ctx->start && ctx->start->cache_dir && *ctx->start->cache_dir ? ctx->start->cache_dir
                   : ctx->start && ctx->start->log_dir ? ctx->start->log_dir : NULL;
    if (!st.init) {
        fprintf(stderr, "render: %s has no mkwvk_init\n", path);
        if (ctx->fatal) ctx->fatal("the renderer library has no mkwvk_init", 3);
        return 3;
    }
    {   /* (its copy of win32_posix.c reads this process's window: vk_api.h MkwVkWindowLink, never a symbol by name) */
        mkwvk_window_link_fn link = (mkwvk_window_link_fn)dlsym(m, "mkwvk_window_link");
        if (link && rp_window_link) link(rp_window_link());
    }
    if (window) {   /* (serving on a thread; the window's loop on this one, the process's main thread, as SDL wants) */
        static serve_args a;
        a.arena = ctx->h->control, a.size = (size_t)ctx->h->control_size, a.game = ctx->game, a.st = st;
        pthread_t t;
        if (pthread_create(&t, NULL, serve_thread, &a) == 0) {
            rp_window_loop();   /* (does not return) */
        }
        fprintf(stderr, "render: no thread to serve the game on: the window's loop does not run\n");
    }
    return rp_render_run(ctx->h->control, (size_t)ctx->h->control_size, ctx->game, &st);
}

#else /* Windows (phase 6): the window module (rp_window_win.c; RP_NO_WINDOW: rp_main.c's stand-ins, headless); the
         wake-up events and the game's process handle the role's */
#include <windows.h>
int rp_window_open(const rp_render_ctx *ctx) __attribute__((weak));

static HMODULE load_vk(const rp_render_ctx *ctx, wchar_t *path, size_t cap) {
    wchar_t dir[MAX_PATH] = L"";
    if (ctx->start && ctx->start->game_dir && ctx->start->game_dir[0]) {
        if (!MultiByteToWideChar(CP_UTF8, 0, ctx->start->game_dir, -1, dir, MAX_PATH)) return NULL;
    } else {
        HMODULE self = NULL;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCWSTR)(void *)load_vk, &self) ||
            !GetModuleFileNameW(self, dir, MAX_PATH))
            return NULL;
        wchar_t *slash = wcsrchr(dir, L'\\');
        if (slash) *slash = 0;
    }
    if (_snwprintf(path, cap, L"%ls\\longshot_vk.dll", dir) < 0) return NULL;
    path[cap - 1] = 0;
    /* (its own folder searched for what it loads: DLSS's, the shader translator's) */
    return LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
}

int rp_render_serve(const rp_render_ctx *ctx) {
    if (!ctx || !ctx->h || ctx->h->size < sizeof(rp_role_handles) || !ctx->h->control || !ctx->h->guest) return 3;
    static rp_wake wake;
    rp_wake_from(ctx->h->wake, &wake);
    wchar_t path[MAX_PATH + 32];
    HMODULE m = load_vk(ctx, path, sizeof path / sizeof path[0]);
    if (!m) {
        fprintf(stderr, "render: longshot_vk.dll did not load (error %lu): nothing to serve\n", GetLastError());
        if (ctx->fatal) ctx->fatal("the renderer library did not load", 3);
        return 3;
    }
    rp_render_start st;
    memset(&st, 0, sizeof st);
    st.guest = ctx->h->guest;
    st.guest_size = ctx->h->guest_size;
    st.guest_fd = -1;   /* (no memfd: host pointers on Windows) */
    st.init = (mkwvk_init_fn)(void *)GetProcAddress(m, "mkwvk_init");
    st.close_asked = (void (*)(void))(void *)GetProcAddress(m, "mkwvk_close_asked");
    st.texture_decode = (mkwvk_texture_decode_fn)(void *)GetProcAddress(m, "mkwvk_texture_decode");
    st.should_end = ctx->builder_said_end;
    st.exit_when_gone = 1;
    st.trust_copies = (void (*)(const void *, size_t))(void *)GetProcAddress(m, "mkwvk_trust_copies");
    st.marks_mirror = (int (*)(void *, void *, void *, uint64_t))(void *)GetProcAddress(m, "mkwvk_marks_mirror");
    st.inval_share = (int (*)(void *, uint64_t))(void *)GetProcAddress(m, "mkwvk_inval_share");
    st.inval_tick = (void (*)(void))(void *)GetProcAddress(m, "mkwvk_inval_tick");
    st.spool_dir = ctx->start && ctx->start->cache_dir && *ctx->start->cache_dir ? ctx->start->cache_dir
                   : ctx->start && ctx->start->log_dir ? ctx->start->log_dir : NULL;
    st.wake = &wake;
    /* (the window module: its own threads run the window; the game's calls are served on this one) */
    rp_window_open(ctx);
    if (!st.init) {
        fprintf(stderr, "render: longshot_vk.dll has no mkwvk_init\n");
        if (ctx->fatal) ctx->fatal("the renderer library has no mkwvk_init", 3);
        return 3;
    }
    return rp_render_run(ctx->h->control, (size_t)ctx->h->control_size, ctx->game, &st);
}

#endif
