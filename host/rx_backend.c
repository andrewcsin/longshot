/* Where the rx_* calls go (gpu/vk/vk_api.h): the Vulkan back end in longshot_vk.dll (longshot_vk.so) beside the
   executable, the only renderer. Loaded at rx_start, before any other rx_* call; a DLL that is missing or finds no usable
   Vulkan device leaves the wgr_* stand-ins in place (host/rx_nowgpu.c, host/posix/linux_stubs.c: once the WebGPU
   renderer's functions, gpu/render, which is built no more), and nothing is drawn (logged). */
#include "hos.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../gpu/vk/vk_api.h"
#include "../gpu/vk/dlss_math.h"
#include "../gpu/vk/compat/longshot_env.h"   /* (env_on: HOS_DEV_DLL_SWAP) */
#include "control.h"
#include "audio_output_devices.h"

/* the stand-ins when there is no Vulkan back end (host/rx_nowgpu.c, host/posix/linux_stubs.c) */
int wgr_start(void *hwnd);
void wgr_resize(int width, int height);
const char *wgr_describe(void);
void wgr_stats(int64_t *draws, int64_t *skipped, int64_t *pipelines);
void wgr_nvn_submit(const uint64_t *handles, int n);
uint64_t wgr_nvn_fence(void);
uint64_t wgr_nvn_pushed(void);
uint64_t wgr_nvn_replayed(void);
int wgr_nvn_wait(uint64_t fence, uint64_t timeout_ns);
void wgr_wait_writebacks_reading(const void *p, uint64_t n);
void wgr_nvn_finish(void);
void wgr_nvn_present(const nvn_tex *t, const int crop[4]);
void wgr_nvn_register_texture(int id, const nvn_tex *t, const nvn_view *v);
void wgr_nvn_register_sampler(int id, const nvn_samp_par *p);
void wgr_nvn_set_texture_pool_size(int n);
void wgr_nvn_texture_released(const nvn_tex *t);
void wgr_nvn_program_released(const nvn_prog *p);
void wgr_nvn_read_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst,
                         uint64_t row, uint64_t img);
void wgr_nvn_write_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r,
                          const uint8_t *src, uint64_t row, uint64_t img);
void wgr_nvn_invalidate(uint64_t gpu, uint64_t size);

/* what the Vulkan back end is given */
uint8_t *hos_guest_base(void);
uint64_t hos_guest_size(void);
uint8_t *hos_gpu_ptr(uint64_t va, uint64_t *avail);
uint64_t nvn_gpu_guest(uint64_t gpu);
int nvn_gpu_read(uint64_t gpu, void *dst, uint64_t n);
int nvn_gpu_write(uint64_t gpu, const void *src, uint64_t n);
uint32_t *rx_collect_written(int64_t *count);   /* gpu/render/rx_core.cpp: the soft write watch's pages */
void nvn_tex_layout(const nvn_texdesc *d, nvn_texlayout *o);
uint64_t nvn_tex_level_offset(const nvn_texdesc *d, unsigned level);
int nvn_fmt_bpb(int format, int *bw, int *bh);
int nvn_depth_minus_w(void);
int hos_gpu_pools(uint64_t (*out)[2], int max);
uint32_t hos_gpu_maps_generation(void);
uint32_t nvn_vmap_generation(void);
uint64_t hos_reserved_cpus(void);   /* hos_thread.c */
extern float hos_aspect_ratio;      /* hos_main.c: the guest camera aspect applied at startup, or 0 */
uint32_t hos_pad_raw(void);         /* nn_hid.c: the gamepads and the controls, for the Insert menu */
int hos_binding(int set, int button, int slot);
int hos_mic_count(void);            /* nn_audio_in.c: the microphones, for the Insert menu */
const char *hos_mic_name(int index);
void hos_mic_select(int mode, const char *name, int index);
void hos_bind(int set, int button, int slot, int code);
int hos_prompts_face(void);         /* prompts.c */
int hos_prompts_live_parts(void);   /* prompts.c */
#if defined(A64_WRITE_TRACK) && !defined(__EMSCRIPTEN__)
void hos_mark_written(const void *p, size_t n);
#endif

static void host_log(const char *line) { hos_log("%s", line); }
#if defined(A64_WRITE_TRACK) && !defined(__EMSCRIPTEN__)
int hos_gpu_guest_ranges(uint64_t (*out)[2], int max);
/* The soft write watch's marks (rt/a64.h A64_MARK, hos_mark_written) over the GPU-visible ranges, read and cleared:
   the Vulkan back end's own collection (gpu/render's rx_collect_written works only with the WebGPU renderer started).
   One consumer: with Vulkan the WebGPU renderer never runs. */
/* (256 marks, none set? Read as 32 words in one pass the compiler makes four AVX2 loads of: most of the ranges hold no
   mark at a submit, and at 32 marks a step the walk itself, not the memory, was what a scan cost) */
static inline int marks_clear_256(const uint8_t *m) {
    uint64_t w[32], any = 0;
    memcpy(w, m, sizeof w);
    for (int i = 0; i < 32; i++) any |= w[i];
    return !any;
}
static int64_t collect_in(const uint64_t (*ranges)[2], int nranges, uint32_t **pages) {
    /* (HOS_COLLECT_WIDE=0: 32 marks a step at most, as before; the pages found are the same either way) */
    static int wide = -1;
    if (wide < 0) {
        const char *e = getenv("HOS_COLLECT_WIDE");
        wide = !(e && e[0] == '0');
    }
    size_t n = 0, cap = 4096;
    uint32_t *out = malloc(cap * sizeof *out);
    for (int r = 0; r < nranges; r++) {
        const uint64_t lo = ranges[r][0], hi = ranges[r][1] < hos_guest_size() ? ranges[r][1] : hos_guest_size();
        uint64_t p1 = (hi + 4095) >> 12;
        if (p1 > A64_DIRTY_PAGES) p1 = A64_DIRTY_PAGES;
        for (uint64_t p = lo >> 12; p < p1;) {
            if (wide && !(p & 255) && p + 256 <= p1 && marks_clear_256(&a64_dirty[p])) {   /* (256 pages at a time while none is marked) */
                p += 256;
                continue;
            }
            if (!(p & 31) && p + 32 <= p1) {   /* (32 pages at a time while none is marked) */
                uint64_t w[4];
                memcpy(w, &a64_dirty[p], 32);
                if (!(w[0] | w[1] | w[2] | w[3])) {
                    p += 32;
                    continue;
                }
            }
            if (!(p & 7) && p + 8 <= p1) {   /* (eight pages a load while none is marked) */
                uint64_t w;
                memcpy(&w, &a64_dirty[p], 8);
                if (!w) {
                    p += 8;
                    continue;
                }
            }
            if (__atomic_load_n(&a64_dirty[p], __ATOMIC_RELAXED) && __atomic_exchange_n(&a64_dirty[p], 0, __ATOMIC_ACQUIRE)) {
                if (n == cap) out = realloc(out, (cap *= 2) * sizeof *out);
                out[n++] = (uint32_t)p;
            }
            p++;
        }
    }
    *pages = out;
    return (int64_t)n;
}
static int64_t host_collect(uint32_t **pages) {
    static uint64_t (*ranges)[2];
    if (!ranges) ranges = malloc(sizeof *ranges * 4096);
    return collect_in(ranges, hos_gpu_guest_ranges(ranges, 4096), pages);
}
/* (only within the given guest ranges: the submit-time capture of the mirrored pools, a small part of the 20 ms the
   whole collection takes) */
static int64_t host_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) { return collect_in(ranges, n, pages); }
#else
static int64_t host_collect(uint32_t **pages) {
    int64_t n = -1;
    *pages = rx_collect_written(&n);
    return n;
}
static int64_t host_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) { (void)ranges, (void)n; *pages = 0; return 0; }
#endif
static void host_free_pages(uint32_t *pages) { free(pages); }
static void host_mark_written(const void *p, uint64_t n) {
#if defined(A64_WRITE_TRACK) && !defined(__EMSCRIPTEN__)
    hos_mark_written(p, (size_t)n);
#else
    (void)p, (void)n;
#endif
}

/* (the renderer's own guest memory: the address space above the heap, as the game's own regions, committed and
   zeroed; the region allocator never hands it to the game) */
static uint64_t host_guest_alloc(uint64_t size) {
    const uint64_t a = hos_region_alloc(size, 0x10000);
    if (a) memset(hos_guest_base() + a, 0, size);
    return a;
}

void hos_watch_guest_writes(const uint8_t *data, uint64_t size);   /* nvn_native.c */
static void host_watch_guest_writes(uint64_t guest, uint64_t size) { hos_watch_guest_writes(hos_guest_base() + guest, size); }
static float host_aspect_ratio(void) { return hos_aspect_ratio; }
#ifndef _WIN32
int hos_sdl_desktop_size(int *width, int *height);   /* hos_sdl.c */
#endif
/* (longshot) the main screen's size, as host/hos_main.c takes its shape (MkwVkHost.screen_size) */
static int host_screen_size(int *width, int *height) {
#ifdef _WIN32
    const int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return 0;
    *width = w, *height = h;
    return 1;
#else
    return hos_sdl_desktop_size(width, height);
#endif
}
static float host_wide_menus(uint32_t keep_mask) {   /* (MkwVkHost.wide_menus) */
    extern volatile uint32_t hos_wide_keep_mask;
    extern volatile float hos_wide_margin;
    static const char *forced;
    static int looked;
    if (!looked) looked = 1, forced = getenv("HOS_WIDE_KEEP");
    hos_wide_keep_mask = forced ? (uint32_t)strtoul(forced, NULL, 16) : keep_mask;
    extern volatile float hos_wide_ratio;   /* (narrower than 16:9: the menus fit its width whatever the Ultrawide menus row says,
                                               never stretched up and down; the row is about wider screens) */
    if (!forced && hos_wide_ratio > 0.0f && hos_wide_ratio < 16.0f / 9.0f * 0.999f) hos_wide_keep_mask &= ~2u;
    void hos_wide_ui_tick(void);   /* (hos_wide_ui.c: the HUD's layout for the picture's shape, each present) */
    hos_wide_ui_tick();
    return hos_wide_margin;
}
int hos_mouse_pointer(MkwVkPointer *out);   /* display.c, posix/display_sdl.c */
int hos_sdl_gyro_status(void);   /* pad_sdl.c */
extern const char *hos_romfs_dir;   /* nn_fs.c, set by hos_main.c */
static const char *host_romfs_dir(void) { return hos_romfs_dir; }
const char *hos_options_file(void);   /* options_path.c */

#ifdef _WIN32
static unsigned char menu_key_press[256];
void hos_vk_note_key_press(unsigned key) {
    if (key < sizeof menu_key_press) __atomic_store_n(&menu_key_press[key], 1, __ATOMIC_RELAXED);
}
int hos_vk_take_key_press(int key) {
    return (unsigned)key < sizeof menu_key_press &&
           __atomic_exchange_n(&menu_key_press[key], 0, __ATOMIC_RELAXED);
}
#define host_take_key_press hos_vk_take_key_press
#else
#define host_take_key_press NULL
#endif

/* (longshot) the FPS counter's Breakdown: this thread's sleeps so far (host/hos_thread.c) */
extern _Thread_local int64_t hos_slept_ns[2];
extern volatile int64_t hos_poll_slept_ns, hos_acquire_slept_ns;
extern volatile int hos_fps_timing;
static void host_fps_timing(int on) { __atomic_store_n(&hos_fps_timing, on != 0, __ATOMIC_RELAXED); }
static void host_slept_ns(int64_t out[2]) {
    out[0] = __atomic_load_n(&hos_poll_slept_ns, __ATOMIC_RELAXED);
    out[1] = hos_slept_ns[1] + __atomic_load_n(&hos_acquire_slept_ns, __ATOMIC_RELAXED);
}

/* (longshot) typed text for the Insert menu's text fields (MkwVkHost.take_text): the window's thread puts each character and
   editing key in (host/display.c WM_CHAR and WM_KEYDOWN, host/posix/display_sdl.c SDL's text input and key events), the menu
   takes them out at its frames, in order. Nothing is kept while no field has the keyboard, and the window then takes no text
   (SDL's text input stopped: no input method's window over the game) */
void hos_display_paste(void);   /* display.c, posix/display_sdl.c: the clipboard's first line put in, on the window's thread */
enum { TEXT_QUEUE = 256 };
static SRWLOCK text_lock = SRWLOCK_INIT;
static uint32_t text_queue[TEXT_QUEUE];
static unsigned text_first, text_n;
static volatile LONG text_focus;
/* whether a field has the keyboard (the window's thread: whether to take text and editing keys) */
int hos_text_focus(void) { return InterlockedCompareExchange(&text_focus, 0, 0); }
/* a character typed (a Unicode code point) or HOS_TEXT_KEY | an editing key; dropped while no field has the keyboard, or when
   the menu has not taken the last TEXT_QUEUE (it takes them at every frame) */
void hos_text_put(uint32_t c) {
    if (!hos_text_focus()) return;
    AcquireSRWLockExclusive(&text_lock);
    if (text_n < TEXT_QUEUE) text_queue[(text_first + text_n++) % TEXT_QUEUE] = c;
    ReleaseSRWLockExclusive(&text_lock);
}
/* UTF-8 typed (SDL's text input) or pasted (first_line: up to its first line break), a character at a time; a broken
   sequence is left out */
void hos_text_put_utf8(const char *s, int first_line) {
    while (s && *s) {
        const unsigned char b = (unsigned char)*s++;
        const int more = b < 0x80 ? 0 : (b & 0xe0) == 0xc0 ? 1 : (b & 0xf0) == 0xe0 ? 2 : (b & 0xf8) == 0xf0 ? 3 : -1;
        uint32_t c = more == 0 ? b : more == 1 ? b & 0x1fu : more == 2 ? b & 0x0fu : b & 0x07u;
        int got = 0;   /* (continuation bytes taken; the byte that broke a sequence is read again as a character's first) */
        while (more > 0 && got < more && ((unsigned char)*s & 0xc0) == 0x80) c = c << 6 | ((unsigned char)*s++ & 0x3fu), got++;
        if (more < 0 || got < more) continue;
        if (first_line && (c == '\n' || c == '\r')) break;
        hos_text_put(c);
    }
}
static int host_take_text(int focus, uint32_t *out, int max) {
    InterlockedExchange(&text_focus, focus != HOS_TEXT_OFF);
    if (focus == HOS_TEXT_PASTE) hos_display_paste();
    int n = 0;
    AcquireSRWLockExclusive(&text_lock);
    if (focus == HOS_TEXT_OFF) text_n = 0;
    for (; n < max && text_n; n++, text_n--, text_first = (text_first + 1) % TEXT_QUEUE) out[n] = text_queue[text_first];
    ReleaseSRWLockExclusive(&text_lock);
    return n;
}

static const MkwVkHost vk_host = {
    MKWVK_API_VERSION, host_log, hos_guest_base, hos_guest_size, hos_gpu_ptr, nvn_gpu_guest, nvn_gpu_read,
    nvn_gpu_write, host_collect, host_free_pages, host_mark_written, hos_ticks, hos_now_ns, nvn_tex_layout,
    nvn_tex_level_offset, nvn_fmt_bpb, nvn_tex_level_tiles, nvn_tex_linear_stride, nvn_depth_minus_w, hos_gpu_pools,
    hos_gpu_maps_generation, nvn_vmap_generation, hos_reserved_cpus, host_collect_in, host_guest_alloc,
    host_watch_guest_writes, hos_pad_raw, hos_binding, hos_bind, host_aspect_ratio, host_take_key_press,
    hos_mouse_pointer, hos_mic_count, hos_mic_name, hos_mic_select, hos_sdl_gyro_status, hos_log_flush, hos_prompts_face,
    host_romfs_dir, host_wide_menus, host_slept_ns, host_fps_timing, hos_prompts_live_parts, host_screen_size,
    host_take_text, hos_options_file,
    hos_audio_output_count, hos_audio_output_info, hos_audio_output_select, hos_audio_output_state,
};

static const MkwVkRenderer *vk;   /* the Vulkan back end, when it was chosen and started */
static HMODULE vk_module;   /* (the last back end loaded: rx_close_asked) */

/* The game registers its first textures and samplers before the window's thread starts the renderer (NVN is up
   first): those calls are kept here and given to the renderer rx_start chose, in order. Without that the Vulkan back
   end never knew the first ~0x60 texture slots, and lit geometry sampled them as its black dummy.
   The texels the game writes then (WriteTexels) are kept too, with a copy of their data: without a renderer they went
   nowhere (no WebGPU renderer to take them), and a texture filled so at boot kept zeros in its storage. OoT's
   4x4 white placeholder is one: bound in place of the ground fog's depth, it read 0 and hid the ground fog at some camera
   angles. That happened when the window's thread started the renderer after the game had begun (windowed, not headless). */
typedef struct {
    int kind;   /* 0 texture registration, 1 sampler registration, 2 texture pool size, 3 texture finalized, 4 texture
                   made, 5 texels written */
    int id;
    nvn_tex t;
    nvn_view v;
    int has_view;
    nvn_samp_par p;
    /* (5: WriteTexels) */
    unsigned level, layer0;
    NVNcopyRegion r;
    uint64_t row, img;
    uint8_t *data;
} early_call;
static early_call *early;
static size_t n_early, cap_early;
static volatile LONG started;   /* rx_start chose (the calls go straight to the renderer from then on) */
static SRWLOCK early_lock = SRWLOCK_INIT;

static void forward(const early_call *c);
/* Keeps a call made before rx_start; 0 when the renderer is chosen already (the caller forwards it) */
static int keep_early(const early_call *c) {
    if (started) return 0;
    AcquireSRWLockExclusive(&early_lock);
    if (started) {
        ReleaseSRWLockExclusive(&early_lock);
        return 0;
    }
    if (n_early == cap_early) {
        cap_early = cap_early ? cap_early * 2 : 1024;
        early = (early_call *)realloc(early, cap_early * sizeof *early);
    }
    early[n_early++] = *c;
    ReleaseSRWLockExclusive(&early_lock);
    return 1;
}
/* rx_start: the kept calls given to the renderer chosen, then the gate opened */
static void flush_early(void) {
    AcquireSRWLockExclusive(&early_lock);
    size_t texels = 0;
    for (size_t i = 0; i < n_early; i++) {
        forward(&early[i]);
        if (early[i].kind == 5) texels++, free(early[i].data);
    }
    if (n_early)
        hos_log("rx: %zu texture and sampler calls made before the renderer started (%zu texel writes), given to it", n_early,
                texels);
    free(early);
    early = NULL, n_early = cap_early = 0;
    InterlockedExchange(&started, 1);
    ReleaseSRWLockExclusive(&early_lock);
}

/* (longshot) the vk interface version this executable was built for, exported by name (and on Linux by
   nx2/build.py's --export-dynamic-symbol), so scripts/stage_renderer.py can read it from the file, as it reads the
   renderer's mkwvk_api_version (gpu/vk/vk_main.cpp) */
#ifdef _WIN32
__declspec(dllexport)
#else
__attribute__((visibility("default"), used))
#endif
const unsigned mkwvk_host_api_version = MKWVK_API_VERSION;

/* (longshot) a file's exported 4-byte constant by name, read from the file without loading it: a PE file's export
   table (a DLL or an EXE) or an ELF64 file's dynamic symbols, whichever the file is. -1 when it has none of that name
   (a renderer from before mkwvk_api_version) or can't be read. scripts/stage_renderer.py exported_u32 reads the same */
static int file_at(FILE *f, uint64_t off, void *out, size_t n) {
    return off < 0x7fffffffull && !fseek(f, (long)off, SEEK_SET) && fread(out, 1, n, f) == n;   /* (fseek's long: 2 GB) */
}
static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const unsigned char *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static long long pe_export_u32(FILE *f, const unsigned char *dos, const char *name) {
    unsigned char h[24 + 240], s[40], d[40], b[64];
    const uint32_t pe = le32(dos + 0x3c);
    if (!file_at(f, pe, h, sizeof h) || memcmp(h, "PE\0\0", 4)) return -1;
    const unsigned nsec = h[6] | h[7] << 8, opt = h[20] | h[21] << 8, magic = h[24] | h[25] << 8;
    const unsigned dd = magic == 0x20b ? 24 + 112 : magic == 0x10b ? 24 + 96 : 0;
    if (!dd || dd + 8 > sizeof h || nsec > 96) return -1;
    const uint32_t exp_rva = le32(h + dd);
    uint64_t sections = (uint64_t)pe + 24 + opt;
    /* (an address in the image as a place in the file: the section that holds it. Its own index is sec_, so an rva the
       caller writes with its i is the caller's i) */
#define RVA_OFF(rva, out) do { (out) = 0; for (unsigned sec_ = 0; sec_ < nsec; sec_++) { \
        if (!file_at(f, sections + 40ull * sec_, s, 40)) return -1; \
        const uint32_t va = le32(s + 12), size = le32(s + 8) > le32(s + 16) ? le32(s + 8) : le32(s + 16); \
        if ((rva) >= va && (rva) - va < size) { (out) = (uint64_t)(rva) - va + le32(s + 20); break; } } \
        if (!(out)) return -1; } while (0)
    uint64_t off;
    if (!exp_rva) return -1;
    RVA_OFF(exp_rva, off);
    if (!file_at(f, off, d, 40)) return -1;
    const uint32_t nnames = le32(d + 24), funcs = le32(d + 28), names = le32(d + 32), ords = le32(d + 36);
    for (uint32_t i = 0; i < nnames && i < 65536; i++) {
        uint64_t at;
        RVA_OFF(names + 4 * i, at);
        if (!file_at(f, at, b, 4)) return -1;
        RVA_OFF(le32(b), at);
        memset(b, 0, sizeof b);
        if (!fseek(f, (long)at, SEEK_SET)) (void)!fread(b, 1, sizeof b - 1, f);
        if (strcmp((const char *)b, name)) continue;
        RVA_OFF(ords + 2 * i, at);
        if (!file_at(f, at, b, 2)) return -1;
        RVA_OFF(funcs + 4 * (b[0] | b[1] << 8), at);
        if (!file_at(f, at, b, 4)) return -1;
        RVA_OFF(le32(b), at);
        return file_at(f, at, b, 4) ? (long long)le32(b) : -1;
    }
#undef RVA_OFF
    return -1;
}
static long long elf_export_u32(FILE *f, const unsigned char *e, const char *name) {
    const uint64_t shoff = le64(e + 0x28);
    const unsigned shentsize = e[0x3a] | e[0x3b] << 8, shnum = e[0x3c] | e[0x3d] << 8;
    unsigned char s[64], sym[24], b[64];
    if (shentsize != 64 || shnum > 4096) return -1;
    for (unsigned i = 0; i < shnum; i++) {
        if (!file_at(f, shoff + 64ull * i, s, 64) || le32(s + 4) != 11) continue;   /* (SHT_DYNSYM) */
        const uint64_t symoff = le64(s + 0x18), count = le64(s + 0x20) / 24;
        unsigned char str[64];
        if (!file_at(f, shoff + 64ull * le32(s + 0x28), str, 64)) return -1;
        const uint64_t stroff = le64(str + 0x18);
        for (uint64_t k = 0; k < count && k < (1u << 20); k++) {
            if (!file_at(f, symoff + 24 * k, sym, 24)) return -1;
            memset(b, 0, sizeof b);
            if (!fseek(f, (long)(stroff + le32(sym)), SEEK_SET)) (void)!fread(b, 1, sizeof b - 1, f);
            const unsigned shndx = sym[6] | sym[7] << 8;
            if (strcmp((const char *)b, name) || !shndx || shndx >= shnum) continue;
            unsigned char sec[64];
            if (!file_at(f, shoff + 64ull * shndx, sec, 64) || le32(sec + 4) == 8) return -1;   /* (SHT_NOBITS: no bytes) */
            const uint64_t value = le64(sym + 8), addr = le64(sec + 0x10);
            if (value < addr) return -1;
            return file_at(f, value - addr + le64(sec + 0x18), b, 4) ? (long long)le32(b) : -1;
        }
        return -1;
    }
    return -1;
}
static long long exported_u32(const char *path, const char *name) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    unsigned char h[64];
    long long v = -1;
    if (fread(h, 1, sizeof h, f) == sizeof h) {
        if (h[0] == 'M' && h[1] == 'Z') v = pe_export_u32(f, h, name);
        else if (!memcmp(h, "\x7f" "ELF", 4) && h[4] == 2 && h[5] == 1) v = elf_export_u32(f, h, name);   /* (64-bit, LE) */
    }
    fclose(f);
    return v;
}

/* (longshot) HOS_DEV_DLL_SWAP=1, for development: a renderer staged beside the game as <its name>.new
   (scripts/stage_renderer.py: longshot_vk.dll.new, longshot_vk.so.new on Linux) takes the old one's place before it is
   loaded, so the game started again (scripts/longshot_ctl.py relaunch) runs the renderer built since, without a whole
   build of the game. The old process has ended by then (a restart waits for it: HOS_RESTART_OF), so nothing holds the
   old file. Only a renderer built for this executable's vk interface (its exported mkwvk_api_version, read from the
   file before anything is moved) is taken: another one is left where it is, and the old renderer loads. The old one
   is kept as <its name>.old, so a bad .new is undone by moving it back (stage_renderer.py --undo). Off, nothing is
   looked for: a release never swaps */
static void dev_dll_swap(const char *path) {
    if (!env_on("HOS_DEV_DLL_SWAP")) return;
    char real[MAX_PATH + 8], staged[MAX_PATH + 16], old[MAX_PATH + 16];
    snprintf(real, sizeof real, "%s", path);
#ifndef _WIN32
    const size_t n = strlen(real);   /* (the file LoadLibraryA's shim opens: host/posix/win32_posix.c) */
    if (n > 4 && !_stricmp(real + n - 4, ".dll")) memcpy(real + n - 4, ".so", 4);
#endif
    snprintf(staged, sizeof staged, "%s.new", real);
    snprintf(old, sizeof old, "%s.old", real);
    if (GetFileAttributesA(staged) == INVALID_FILE_ATTRIBUTES) return;
    const long long version = exported_u32(staged, "mkwvk_api_version");
    if (version != MKWVK_API_VERSION) {
        if (version < 0)
            hos_log("rx: HOS_DEV_DLL_SWAP: %s has no mkwvk_api_version (a renderer from before it, or not one): left as it is, "
                    "the old renderer loads", staged);
        else
            hos_log("rx: HOS_DEV_DLL_SWAP: %s is built for vk interface %lld, this game for %u: left as it is, the old "
                    "renderer loads", staged, version, MKWVK_API_VERSION);
        return;
    }
    if (GetFileAttributesA(real) != INVALID_FILE_ATTRIBUTES && !MoveFileExA(real, old, MOVEFILE_REPLACE_EXISTING)) {
        hos_log("rx: HOS_DEV_DLL_SWAP: %s could not be kept as %s (%lu): nothing swapped, the old renderer loads", real, old,
                GetLastError());
        return;
    }
    if (MoveFileExA(staged, real, MOVEFILE_REPLACE_EXISTING)) {
        hos_log("rx: HOS_DEV_DLL_SWAP: %s took the old renderer's place (kept as %s)", staged, old);
    } else {
        const unsigned long error = GetLastError();
        MoveFileExA(old, real, MOVEFILE_REPLACE_EXISTING);   /* (the old one back where it was) */
        hos_log("rx: HOS_DEV_DLL_SWAP: %s could not replace %s (%lu): the old renderer loads", staged, real, error);
    }
}

/* dll: longshot_vk.dll (longshot_vk.so on Linux), the Vulkan back end: one export */
static const MkwVkRenderer *load_vulkan(const char *dll) {
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    char *slash = n ? (strrchr(path, '\\') ? strrchr(path, '\\') : strrchr(path, '/')) : NULL;   /* (linux: '/') */
    if (!slash || (size_t)(slash + 1 - path) + strlen(dll) >= sizeof path) return NULL;   /* (a path near MAX_PATH) */
    memcpy(slash + 1, dll, strlen(dll) + 1);
    dev_dll_swap(path);
    HMODULE m = LoadLibraryA(path);
    if (!m) {
#ifdef _WIN32
        hos_log("rx: %s did not load (%lu): nothing is drawn", path, GetLastError());
#else   /* (why, as dlerror() said: a missing file, a glibc too old, a wrong ELF class. The line names the file
           LoadLibraryA opened, longshot_vk.so, and drops dlerror()'s leading "<that file>: ", so the path, home folder
           included, is in it once. wgr_start draws nothing) */
        char *ext = strrchr(path, '.');
        if (ext && !strcmp(ext, ".dll")) strcpy(ext, ".so");
        const char *why = hos_load_error();
        const size_t n_path = strlen(path);
        if (!strncmp(why, path, n_path) && !strncmp(why + n_path, ": ", 2)) why += n_path + 2;
        hos_log("rx: %s did not load (%s): nothing is drawn", path, why);
#endif
        return NULL;
    }
    vk_module = m;
    mkwvk_init_fn init = (mkwvk_init_fn)(void *)GetProcAddress(m, "mkwvk_init");
    if (!init) {
        hos_log("rx: %s has no mkwvk_init: nothing is drawn", path);
        return NULL;
    }
    const MkwVkRenderer *r = init(&vk_host);
    if (!r) {
        hos_log("rx: mkwvk_init returned NULL: nothing is drawn");
        return NULL;
    }
    if (r->version != MKWVK_API_VERSION) {
        hos_log("rx: mkwvk_init version mismatch (%u vs %u): nothing is drawn", r->version, MKWVK_API_VERSION);
        return NULL;
    }
    return r;
}

int rx_start(void *hwnd) {
    /* (longshot: Vulkan, the only renderer; RX_BACKEND, which once picked the WebGPU one, is not read) */
    const char *dll = "longshot_vk.dll";
    const MkwVkRenderer *r = load_vulkan(dll);
    if (r && r->start(hwnd)) {
        vk = r;
        hos_log("rx: renderer: Vulkan (%s)", dll);
        flush_early();
        return 1;
    }
    if (r) hos_log("rx: the Vulkan back end could not start on the window: nothing is drawn");
    const int ok = wgr_start(hwnd);
    flush_early();
    return ok;
}
/* (longshot) longshot --prepare-shaders: the Vulkan back end started with no window and no game, which prepares
   every shader in its start (gpu/vk/vk_main.cpp started_up) and is then let go. 0 when there is no usable Vulkan */
int rx_prepare_shaders(void) {
    const MkwVkRenderer *r = load_vulkan("longshot_vk.dll");
    return r && r->start(NULL);
}
/* (longshot) the window is being closed: a back end still preparing its shaders stops and keeps what it made first (a few
   seconds at most). One without the export (an older one) has nothing to keep */
void rx_close_asked(void) {
    /* (first, before anything that takes time: the player asked to quit, so however the process ends from here (a second
       close of a window that stopped answering) the crash window says nothing; a crash still counts: host/hos_crash_dialog.h) */
    void hos_crash_quit_asked(void);
    hos_crash_quit_asked();
    if (!vk_module) return;
    void (*close_asked)(void) = (void (*)(void))(void *)GetProcAddress(vk_module, "mkwvk_close_asked");
    if (close_asked) close_asked();
}
void rx_resize(int width, int height) { vk ? vk->resize(width, height) : wgr_resize(width, height); }
const char *rx_describe(void) { return vk ? vk->describe() : wgr_describe(); }
void rx_stats(int64_t *draws, int64_t *skipped, int64_t *pipelines) {
    vk ? vk->stats(draws, skipped, pipelines) : wgr_stats(draws, skipped, pipelines);
}
void rx_nvn_submit(const uint64_t *handles, int n) { vk ? vk->nvn_submit(handles, n) : wgr_nvn_submit(handles, n); }
void rx_nvn_submit_q(const uint64_t *handles, int n, uint64_t queue) {
    if (vk && vk->nvn_submit_q) vk->nvn_submit_q(handles, n, queue);
    else rx_nvn_submit(handles, n);
}
uint64_t rx_nvn_fence(void) { return vk ? vk->nvn_fence() : wgr_nvn_fence(); }
uint64_t rx_nvn_fence_q(uint64_t queue) { return vk && vk->nvn_fence_q ? vk->nvn_fence_q(queue) : rx_nvn_fence(); }
uint64_t rx_nvn_pushed(void) { return vk ? vk->nvn_pushed() : wgr_nvn_pushed(); }
uint64_t rx_nvn_replayed(void) { return vk ? vk->nvn_replayed() : wgr_nvn_replayed(); }
int rx_nvn_wait(uint64_t fence, uint64_t timeout_ns) {
    return vk ? vk->nvn_wait(fence, timeout_ns) : wgr_nvn_wait(fence, timeout_ns);
}
void rx_wait_writebacks_reading(const void *p, uint64_t n) {
    vk ? vk->wait_writebacks_reading(p, n) : wgr_wait_writebacks_reading(p, n);
}
void rx_nvn_finish(void) { vk ? vk->nvn_finish() : wgr_nvn_finish(); }
static volatile LONG presents;   /* (the frames shown, for the camera jitter below) */
void rx_nvn_present(const nvn_tex *t, const int crop[4]) {
    InterlockedIncrement(&presents);
    vk ? vk->nvn_present(t, crop) : wgr_nvn_present(t, crop);
}
/* (longshot, nx2/oot_jitter.py) the temporal upscaler's camera jitter (NVIDIA DLSS, AMD FSR 4: gpu/vk/vk_temporal.cpp): this frame's sub-pixel offset of the scene's projection, in clip
   space (what P[0][2] and P[1][2] get), into out, for the projection matrix at guest address projection (row major, as the
   game fills its views' uniform buffers from it); 0 when there is none: DLSS and FSR off (or a renderer without them: rx_option
   HOS_OPT_DLSS_JITTER_W and _H, the scene's size in pixels, are 0), or a projection that is not one of the picture's
   (gpu/vk/dlss_math.h dlss_jitter_clip: a shadow map's, the HUD's). The renderer reads the offset back from
   the camera's uniform buffer (gpu/vk/vk_temporal.cpp), so this only has to pick sub-pixel offsets that cover a pixel evenly:
   the Halton (2, 3) sequence, over as many frames as the upscaler's scale wants (HOS_OPT_DLSS_JITTER_PHASES: gpu/vk/dlss_math.h
   dlss_jitter_phases, 8 for DLAA up to 64). */
int hos_dlss_jitter_clip(uint64_t projection, float out[2]) {
    static SRWLOCK lock = SRWLOCK_INIT;
    static LONG at = -1;
    static MkwVkJitter jitter;
    MkwVkJitter sample;
    AcquireSRWLockExclusive(&lock);
    const LONG frame = presents;
    if (frame != at) {   /* (asked once a frame: the renderer's lock is not taken for every view) */
        at = frame;
        jitter = (MkwVkJitter){0};
        if (vk && vk->jitter_sample) vk->jitter_sample(&jitter);
    }
    sample = jitter;
    ReleaseSRWLockExclusive(&lock);
    float p[16];
    memcpy(p, GP(projection), sizeof p);
    extern volatile float hos_wide_ratio;
    return dlss_jitter_clip(p, hos_wide_ratio, (unsigned)frame, (int)sample.phases, (float)sample.width, (float)sample.height, out);
}
static void forward(const early_call *c) {
    switch (c->kind) {
    case 0: {
        const nvn_view *v = c->has_view ? &c->v : NULL;
        vk ? vk->nvn_register_texture(c->id, &c->t, v) : wgr_nvn_register_texture(c->id, &c->t, v);
        break;
    }
    case 1: vk ? vk->nvn_register_sampler(c->id, &c->p) : wgr_nvn_register_sampler(c->id, &c->p); break;
    case 2: vk ? vk->nvn_set_texture_pool_size(c->id) : wgr_nvn_set_texture_pool_size(c->id); break;
    case 3: vk ? vk->nvn_texture_released(&c->t) : wgr_nvn_texture_released(&c->t); break;
    case 4: if (vk && vk->nvn_texture_created) vk->nvn_texture_created(&c->t); break;
    case 5:
        vk ? vk->nvn_write_texels(&c->t, c->level, c->layer0, &c->r, c->data, c->row, c->img)
           : wgr_nvn_write_texels(&c->t, c->level, c->layer0, &c->r, c->data, c->row, c->img);
        break;
    }
}
void rx_nvn_register_texture(int id, const nvn_tex *t, const nvn_view *v) {
    if (!started && t) {
        early_call c = {0, id};
        c.t = *t;
        if (v) c.v = *v, c.has_view = 1;
        if (keep_early(&c)) return;
    }
    vk ? vk->nvn_register_texture(id, t, v) : wgr_nvn_register_texture(id, t, v);
}
void rx_nvn_register_sampler(int id, const nvn_samp_par *p) {
    if (!started && p) {
        early_call c = {1, id};
        c.p = *p;
        if (keep_early(&c)) return;
    }
    vk ? vk->nvn_register_sampler(id, p) : wgr_nvn_register_sampler(id, p);
}
void rx_nvn_set_texture_pool_size(int n) {
    if (!started) {
        early_call c = {2, n};
        if (keep_early(&c)) return;
    }
    vk ? vk->nvn_set_texture_pool_size(n) : wgr_nvn_set_texture_pool_size(n);
}
void rx_nvn_texture_released(const nvn_tex *t) {
    if (!started && t) {
        early_call c = {3, 0};
        c.t = *t;
        if (keep_early(&c)) return;
    }
    vk ? vk->nvn_texture_released(t) : wgr_nvn_texture_released(t);
}
void rx_nvn_texture_created(const nvn_tex *t) {
    if (!started && t) {
        early_call c = {4, 0};
        c.t = *t;
        if (keep_early(&c)) return;
    }
    if (vk && vk->nvn_texture_created) vk->nvn_texture_created(t);
}
void rx_nvn_program_released(const nvn_prog *p) { vk ? vk->nvn_program_released(p) : wgr_nvn_program_released(p); }
void rx_nvn_program_created(const nvn_prog *p) {
    if (vk && vk->nvn_program_created) vk->nvn_program_created(p);
}
void rx_nvn_read_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst,
                        size_t row, size_t img) {
    vk ? vk->nvn_read_texels(t, level, layer0, r, dst, row, img) : wgr_nvn_read_texels(t, level, layer0, r, dst, row, img);
}
void rx_nvn_write_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src,
                         size_t row, size_t img) {
    if (!started && t && r && src) {   /* (kept with a copy of the data: the caller's buffer is its own again on return) */
        int bw = 1, bh = 1;
        const int bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
        if (bpb > 0 && bw > 0 && bh > 0 && r->width > 0 && r->height > 0) {
            const uint64_t wb = (uint64_t)((r->width + bw - 1) / bw) * (uint64_t)bpb, hb = (uint64_t)((r->height + bh - 1) / bh);
            const uint64_t depth = r->depth > 0 ? (uint64_t)r->depth : 1;
            /* (the bytes the copy reads: the last row of the last slice ends the data, whatever the strides) */
            const uint64_t n = (depth - 1) * img + (hb - 1) * row + wb;
            early_call c = {5, 0};
            c.t = *t, c.level = level, c.layer0 = layer0, c.r = *r, c.row = row, c.img = img;
            c.data = (uint8_t *)malloc(n);
            if (c.data) {
                memcpy(c.data, src, n);
                if (keep_early(&c)) return;
                free(c.data);
            }
        }
    }
    vk ? vk->nvn_write_texels(t, level, layer0, r, src, row, img)
       : wgr_nvn_write_texels(t, level, layer0, r, src, row, img);
}
void rx_nvn_invalidate(uint64_t gpu, uint64_t size) {
    /* The callback can wait for replay or GPU write-back: let another guest thread use this core meanwhile. */
    const int away = hos_vcore_away();
    vk ? vk->nvn_invalidate(gpu, size) : wgr_nvn_invalidate(gpu, size);
    if (away) hos_vcore_back();
}
int rx_guest_imported(uint64_t lo, uint64_t hi) {
    /* (mkw-recomp 16bc3bc: it takes the back end's pool lock, which the replay holds at times: no virtual core held) */
    const int away = hos_vcore_away();
    const int r = vk && vk->guest_imported ? vk->guest_imported(lo, hi) : 0;
    if (away) hos_vcore_back();
    return r;
}
/* (nvn_native.c: the CPU set an event's value) in order with the submits, for the GPU's waits on it */
int rx_option(int id, int otherwise) { return vk && vk->option ? vk->option(id) : otherwise; }
void rx_option_set(int id, int value) { if (vk && vk->option_set) vk->option_set(id, value); }
/* (longshot) the control bridge (host/control.c): the Vulkan back end's, none without it (0) */
int rx_control_frame_info(int64_t *presents, int64_t *draws, int *width, int *height) {
    if (!vk || !vk->frame_info) return 0;
    vk->frame_info(presents, draws, width, height);
    return 1;
}
int rx_control_shot(const char *path, int64_t after, void (*done)(void *ctx, int64_t present, int ok), void *ctx) {
    return vk && vk->shot ? vk->shot(path, after, done, ctx) : 0;
}
#define CTL_SAME(f) (sizeof ((HosControlSetting *)0)->f == sizeof ((MkwVkSetting *)0)->f)
_Static_assert(CTL_SAME(key) && CTL_SAME(name) && CTL_SAME(text) && CTL_SAME(tab), "control.h and vk_api.h: one setting");
static void control_setting_copy(HosControlSetting *to, const MkwVkSetting *from) {   /* (the same fields, field by field) */
    memcpy(to->key, from->key, sizeof to->key), memcpy(to->name, from->name, sizeof to->name);
    memcpy(to->text, from->text, sizeof to->text), memcpy(to->tab, from->tab, sizeof to->tab);
    to->value = from->value, to->lo = from->lo, to->hi = from->hi, to->step = from->step;
    to->restart = from->restart, to->fixed = from->fixed;
}
int rx_control_setting(int index, HosControlSetting *out) {
    MkwVkSetting s;
    if (!vk || !vk->setting || !vk->setting(index, &s)) return 0;
    control_setting_copy(out, &s);
    return 1;
}
int rx_control_setting_set(const char *key, int value, HosControlSetting *out) {
    MkwVkSetting s;
    memset(&s, 0, sizeof s);
    const int r = vk && vk->setting_set ? vk->setting_set(key, value, &s) : 0;
    if (r) control_setting_copy(out, &s);
    return r;
}
void rx_nvn_event_signal(uint64_t gpu, uint32_t value) {
    if (vk && vk->nvn_event_signal) vk->nvn_event_signal(gpu, value);
}
/* (nvn_native.c: virtual pages about to be unmapped or remapped) the Vulkan back end writes what the GPU drew there into
   their memory first */
void rx_nvn_vmap_changing(uint64_t gpu, uint64_t size) {
    /* (mkw-recomp 16bc3bc: it may wait for the replay and the GPU's texels: no virtual core held meanwhile) */
    const int away = hos_vcore_away();
    if (vk && vk->nvn_vmap_changing) vk->nvn_vmap_changing(gpu, size);
    if (away) hos_vcore_back();
}
void rx_nvn_pool_created(uint64_t gpu, uint64_t size) {
    if (vk && vk->nvn_pool_created) vk->nvn_pool_created(gpu, size);
}
