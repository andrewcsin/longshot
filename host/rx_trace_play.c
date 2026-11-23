/* (longshot) longshot --play-trace <file> [--frames N]: the player of a trace HOS_RX_TRACE recorded (host/rx_trace.c; the
   file's layout is host/rx_trace_format.h's). No game code runs: host/hos_main.c reserves the guest window where it
   always is and calls rx_trace_play, which

     1. checks the header and refuses a trace of another build (the trace holds this build's structs and pointers into
        the guest window: rx_trace_refusal);
     2. puts the snapshot's memory into the window and starts the renderer with no window (MkwVkRenderer.start(NULL), as
        HOS_HEADLESS does), giving it play_host below in place of the game's host functions;
     3. makes the snapshot's calls (the pools, the registrations, the textures alive), then the frame's calls N times, in
        the order they were recorded, from one thread. Before a call it puts the call's memory records into the window
        and marks their pages written, as the game's own writes would have.

   So RX_VK_SHOTS writes the pictures and RX_VK_VALIDATION checks the frame, with nothing but the renderer running.

   What play_host answers: guest memory from the window; GPU addresses, the pools and their change counters from the
   trace's POOLS and VMAPS records as of the call being made; the write marks from a table of the player's own (there is
   no lifted code to set the host's); the guest tick recorded with the call, so the timestamps the renderer writes into
   guest memory are the same every time; texture layouts from host/nvn_layout.c as ever; and for everything that serves
   the Insert menu, the overlays and the reports, nothing (no keys, no pointer, no devices).

   The renderer is not threaded here unless RX_VK_ASYNC or RX_VK_RECORDER say so: a render thread reads guest memory
   while this thread already puts the next call's records there, which is the game's race, not a frame that plays the
   same every time.

   Every round starts from the snapshot (rx_trace_play has the rule): the images the GPU had written, which the trace
   holds and the renderer puts back (MkwVkRenderer.trace_image_restore); guest memory, where the frame's memory records
   wrote over it; the pools and page tables when the frame changed them; the events' values; and every other page of guest
   memory the renderer wrote since (its write-backs, the words the GPU fills in imported pools), compared with a copy of
   the snapshot's pages (rewind_all). With --carry only the first round starts so, and each later one from what the round
   before left. */
#include "hos.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../gpu/vk/vk_api.h"
#include "options_path.h"
#include "rx_trace_format.h"

uint8_t *hos_guest_base(void);   /* hos_main.c */
uint64_t hos_guest_size(void);
const char *hos_version(void);
extern const char *hos_romfs_dir;   /* nn_fs.c */
const MkwVkRenderer *rx_load_for_trace(const MkwVkHost *host);   /* rx_backend.c */

static RxTraceHeader head;
static const MkwVkRenderer *vk;
static volatile uint64_t now_tick;   /* the tick of the record being played */

/* a byte a 4 KiB page of the guest window. marks: written since the renderer last took the mark (what the host's
   a64_dirty is for the game). have: the trace gave the page, or it lies in a pool, or the renderer wrote it; a page
   without it is not committed yet (Windows), and a read of one is memory the recording missed */
static uint8_t *marks, *have;
static uint64_t n_pages;
static volatile LONG missed;

static SRWLOCK pools_lock = SRWLOCK_INIT;
static uint64_t (*pools)[2];
static uint32_t n_pools, pools_generation;

/* the virtual pools' page tables: a table is never changed once it is up, and never freed, so a lookup needs no lock
   (the renderer asks tens of thousands of times a frame, from its own threads too) */
typedef struct { uint64_t gpu, size; const uint64_t *page; uint32_t *run; } PlayVmap;
typedef struct { uint32_t generation, n; PlayVmap m[]; } PlayVmaps;
static PlayVmaps *vmaps;

static void say(const char *fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    hos_log("play: %s", b);
}

/* ---- guest memory and GPU addresses, as host/nvn_native.c answers them for the game ---- */
static const PlayVmap *vmap_find(uint64_t gpu) {
    const PlayVmaps *t = __atomic_load_n(&vmaps, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; t && i < t->n; i++)
        if (gpu >= t->m[i].gpu && gpu - t->m[i].gpu < t->m[i].size) return &t->m[i];
    return NULL;
}
static uint64_t play_gpu_guest(uint64_t gpu) {
    if (gpu < head.vbase) return gpu >= HOS_SYSTEM_BASE && gpu < HOS_SPACE_END ? gpu : 0;
    const PlayVmap *m = vmap_find(gpu);
    if (!m) return 0;
    const uint64_t p = m->page[(gpu - m->gpu) / head.vpage];
    return p ? p + (gpu - m->gpu) % head.vpage : 0;
}
static uint64_t play_contiguous(uint64_t gpu, uint64_t n) {
    if (gpu < head.vbase) {
        if (gpu < HOS_SYSTEM_BASE || gpu >= HOS_SPACE_END) return 0;
        return n < HOS_SPACE_END - gpu ? n : HOS_SPACE_END - gpu;
    }
    const PlayVmap *m = vmap_find(gpu);
    if (!m) return 0;
    const uint64_t i = (gpu - m->gpu) / head.vpage;
    if (!m->page[i]) return 0;
    const uint64_t in_run = (uint64_t)m->run[i] * head.vpage - (gpu - m->gpu) % head.vpage;
    return in_run < n ? in_run : n;
}
static uint8_t *play_gpu_ptr(uint64_t va, uint64_t *avail) {
    const uint64_t g = play_gpu_guest(va);
    if (!g || g >= hos_guest_size()) return NULL;
    *avail = va < hos_guest_size() ? hos_guest_size() - g : play_contiguous(va, 1ull << 30);
    return (uint8_t *)GP(g);
}
static void mark_pages(uint64_t guest, uint64_t n, int written) {
    if (!n || guest >= hos_guest_size()) return;
    const uint64_t last = guest + n - 1 < hos_guest_size() ? guest + n - 1 : hos_guest_size() - 1;
    for (uint64_t p = guest >> 12; p <= last >> 12 && p < n_pages; p++) {
        have[p] = 1;
        if (written) __atomic_store_n(&marks[p], 1, __ATOMIC_RELEASE);
    }
}
static int play_gpu_read(uint64_t gpu, void *dst, uint64_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n) {
        const uint64_t k = play_contiguous(gpu, n), g = k ? play_gpu_guest(gpu) : 0;
        if (!g || g >= hos_guest_size()) return 0;
        /* (a page nothing put there: the recording did not know the renderer reads it. Zeros, and said, a few times) */
        for (uint64_t p = g >> 12; p <= (g + k - 1) >> 12 && p < n_pages; p++)
            if (!have[p] && InterlockedIncrement(&missed) <= 8)
                say("the renderer reads guest memory at %#llx that the trace does not hold: zeros", (unsigned long long)(p << 12));
        memcpy(d, GP(g), (size_t)k);
        d += k, gpu += k, n -= k;
    }
    return 1;
}
static int play_gpu_write(uint64_t gpu, const void *src, uint64_t n) {
    const uint8_t *s = (const uint8_t *)src;
    while (n) {
        const uint64_t k = play_contiguous(gpu, n), g = k ? play_gpu_guest(gpu) : 0;
        if (!g || g >= hos_guest_size()) return 0;
        memcpy(GP(g), s, (size_t)k);
        mark_pages(g, k, 1);
        s += k, gpu += k, n -= k;
    }
    return 1;
}
static void play_mark_written(const void *p, uint64_t n) {
    const uintptr_t base = (uintptr_t)hos_guest_base();
    if ((uintptr_t)p >= base && (uintptr_t)p - base < hos_guest_size()) mark_pages((uint64_t)((uintptr_t)p - base), n, 1);
}

/* ---- the write marks: the walk of host/rx_backend.c collect_in over the player's table ---- */
static int64_t collect_ranges(const uint64_t (*ranges)[2], int n, uint32_t **pages) {
    size_t count = 0, cap = 4096;
    uint32_t *out = (uint32_t *)hos_xmalloc(cap * sizeof *out, "play: the pages written");
    for (int r = 0; r < n; r++) {
        const uint64_t hi = ranges[r][1] < hos_guest_size() ? ranges[r][1] : hos_guest_size();
        uint64_t p1 = (hi + 4095) >> 12;
        if (p1 > n_pages) p1 = n_pages;
        for (uint64_t p = ranges[r][0] >> 12; p < p1;) {
            if (!(p & 7) && p + 8 <= p1) {   /* (eight pages a load while none is marked) */
                uint64_t w;
                memcpy(&w, &marks[p], 8);
                if (!w) {
                    p += 8;
                    continue;
                }
            }
            if (__atomic_load_n(&marks[p], __ATOMIC_RELAXED) && __atomic_exchange_n(&marks[p], 0, __ATOMIC_ACQUIRE)) {
                if (count == cap) out = (uint32_t *)hos_xrealloc(out, (cap *= 2) * sizeof *out, "play: the pages written");
                out[count++] = (uint32_t)p;
            }
            p++;
        }
    }
    *pages = out;
    return (int64_t)count;
}
static int64_t play_collect_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) { return collect_ranges(ranges, n, pages); }
static int play_gpu_pools(uint64_t (*out)[2], int max) {
    AcquireSRWLockShared(&pools_lock);
    const int n = (int)n_pools < max ? (int)n_pools : max;
    if (n > 0) memcpy(out, pools, (size_t)n * sizeof *out);
    ReleaseSRWLockShared(&pools_lock);
    return n > 0 ? n : 0;
}
/* (every GPU-visible range: here the pools themselves, where the host merges those less than 16 MB apart) */
static int64_t play_collect(uint32_t **pages) {
    AcquireSRWLockShared(&pools_lock);
    const int n = (int)n_pools;
    uint64_t (*r)[2] = (uint64_t (*)[2])hos_xmalloc(((size_t)n + 1) * sizeof *r, "play: the pools' ranges");
    for (int i = 0; i < n; i++) r[i][0] = pools[i][0] & ~0xFFFull, r[i][1] = pools[i][0] + pools[i][1];
    ReleaseSRWLockShared(&pools_lock);
    const int64_t count = collect_ranges(r, n, pages);
    free(r);
    return count;
}
static void play_free_pages(uint32_t *pages) { free(pages); }
static uint32_t play_maps_generation(void) { return __atomic_load_n(&pools_generation, __ATOMIC_RELAXED); }
static uint32_t play_vmap_generation(void) {
    const PlayVmaps *t = __atomic_load_n(&vmaps, __ATOMIC_ACQUIRE);
    return t ? t->generation : 1;
}

/* ---- the rest of MkwVkHost: the recorded answer where the picture depends on it, nothing where a game would be ---- */
static void play_log(const char *line) { hos_log("%s", line); }
static uint64_t play_ticks(void) { return now_tick; }
static int play_depth_minus_w(void) { return (int)head.depth_minus_w; }
static uint64_t play_reserved_cpus(void) { return 0; }
static uint64_t play_guest_alloc(uint64_t size) { (void)size; return 0; }   /* (none left: the renderer asks for none today) */
static void play_watch_guest_writes(uint64_t guest, uint64_t size) { (void)guest, (void)size; }
static uint32_t play_pad_raw(void) { return 0; }
static int play_binding(int set, int button, int slot) { (void)button, (void)slot; return set == HOS_BIND_PAD ? -1 : 0; }
static void play_bind(int set, int button, int slot, int code) { (void)set, (void)button, (void)slot, (void)code; }
static float play_aspect_ratio(void) { return head.aspect_ratio; }
static int play_take_key_press(int key) { (void)key; return 0; }
static int play_pointer(MkwVkPointer *out) { (void)out; return 0; }
static int play_none(void) { return 0; }
static const char *play_mic_name(int index) { (void)index; return ""; }
static void play_mic_select(int mode, const char *name, int index) { (void)mode, (void)name, (void)index; }
static int play_prompt_face(void) { return -1; }
static const char *play_romfs_dir(void) { return hos_romfs_dir; }
static float play_wide_menus(uint32_t keep_mask) { (void)keep_mask; return head.wide_margin; }
static void play_slept_ns(int64_t out[2]) { out[0] = out[1] = 0; }
static void play_fps_timing(int on) { (void)on; }
static int play_screen_size(int *width, int *height) { (void)width, (void)height; return 0; }
static int play_take_text(int focus, uint32_t *out, int max) { (void)focus, (void)out, (void)max; return 0; }
static int play_audio_output_info(int index, char *id, int id_capacity, char *name, int name_capacity) {
    (void)index, (void)id, (void)id_capacity, (void)name, (void)name_capacity;
    return 0;
}
static void play_select(const char *id) { (void)id; }
static int play_mic_test(int enabled, int gain, int *levels) { (void)enabled, (void)gain, (void)levels; return 0; }
static const char *play_perf_info(char *map, int cap, int64_t movie[5], float pose[5], int *has_pose) {
    if (cap > 0) map[0] = 0;
    memset(movie, 0, 5 * sizeof *movie);
    (void)pose;
    if (has_pose) *has_pose = 0;   /* (no game: nowhere to stand) */
    return hos_version();
}
static int play_main_thread_times(int64_t out[3]) { (void)out; return 0; }
static void play_out_of_memory(const char *what) { hos_alloc_gave_up(0, what); }
static int play_monitor_info(int index, MkwVkMonitor *out) { (void)index, (void)out; return 0; }

static const MkwVkHost play_host = {
    .version = MKWVK_API_VERSION, .log = play_log, .guest_base = hos_guest_base, .guest_size = hos_guest_size,
    .gpu_ptr = play_gpu_ptr, .gpu_guest = play_gpu_guest, .gpu_read = play_gpu_read, .gpu_write = play_gpu_write,
    .collect_written = play_collect, .free_pages = play_free_pages, .mark_written = play_mark_written,
    .ticks = play_ticks, .now_ns = hos_now_ns, .tex_layout = nvn_tex_layout, .tex_level_offset = nvn_tex_level_offset,
    .fmt_bpb = nvn_fmt_bpb, .tex_level_tiles = nvn_tex_level_tiles, .tex_linear_stride = nvn_tex_linear_stride,
    .depth_minus_w = play_depth_minus_w, .gpu_pools = play_gpu_pools, .maps_generation = play_maps_generation,
    .vmap_generation = play_vmap_generation, .reserved_cpus = play_reserved_cpus, .collect_written_in = play_collect_in,
    .guest_alloc = play_guest_alloc, .watch_guest_writes = play_watch_guest_writes, .pad_raw = play_pad_raw,
    .binding = play_binding, .bind = play_bind, .aspect_ratio = play_aspect_ratio, .take_key_press = play_take_key_press,
    .pointer = play_pointer, .mic_count = play_none, .mic_name = play_mic_name, .mic_select = play_mic_select,
    .gyro_status = play_none, .log_flush = hos_log_flush, .prompt_face = play_prompt_face, .romfs_dir = play_romfs_dir,
    .wide_menus = play_wide_menus, .slept_ns = play_slept_ns, .fps_timing = play_fps_timing, .prompts_live = play_none,
    .screen_size = play_screen_size, .take_text = play_take_text, .options_path = hos_options_file,
    .audio_output_count = play_none, .audio_output_info = play_audio_output_info, .audio_output_select = play_select,
    .audio_output_state = play_none, .mic_test = play_mic_test, .perf_info = play_perf_info,
    .main_thread_times = play_main_thread_times, .out_of_memory = play_out_of_memory, .monitor_count = play_none,
    .monitor_info = play_monitor_info, .monitor_select = play_select,
};

/* ---- the records ---- */
/* What the frame's memory records wrote over, kept while the first round plays: each piece's bytes, then where they were
   and how many. Taken back last piece first before a later round, guest memory is what the frame began with */
static uint8_t *undo;
static uint64_t undo_len, undo_cap;
static int undo_keep;
static void undo_note(uint64_t guest, uint64_t n) {
    const uint64_t piece = rx_trace_padded(n) + 16;
    if (undo_len + piece > undo_cap) {
        undo_cap = (undo_len + piece) * 2 + (1u << 20);
        undo = (uint8_t *)hos_xrealloc(undo, (size_t)undo_cap, "play: the memory the frame writes over");
    }
    memcpy(undo + undo_len, GP(guest), (size_t)n);
    memcpy(undo + undo_len + rx_trace_padded(n), &guest, 8);
    memcpy(undo + undo_len + rx_trace_padded(n) + 8, &n, 8);
    undo_len += piece;
}
static void undo_all(void) {
    for (uint64_t at = undo_len; at >= 16;) {
        uint64_t guest, n;
        memcpy(&guest, undo + at - 16, 8), memcpy(&n, undo + at - 8, 8);
        at -= 16 + rx_trace_padded(n);
        memcpy(GP(guest), undo + at, (size_t)n);
        mark_pages(guest, n, 1);
    }
}

/* The guest memory the snapshot left, kept for the run: a copy of every page held when the snapshot was in place, so a
   round can start from it whatever the renderer wrote into guest memory meanwhile (its write-backs, the counters and
   events the GPU fills, a texel write-back). undo_all takes back what the frame's memory records wrote; this takes back
   everything else: each page held is compared with its copy and put back when it differs (a page first held after the
   snapshot, by a write of the renderer's, is compared with zeros: it was zero for the trace). Pages put back are marked
   written, as undo_all marks them, so the renderer's mirrors and captures find the old bytes. */
static uint8_t *rewind_copy;     /* the pages held at the snapshot, one after the other */
static uint32_t *rewind_at;      /* page -> its place in rewind_copy; UINT32_MAX: not held then */
static uint64_t rewind_n;
static void rewind_take(void) {
    rewind_at = (uint32_t *)hos_xmalloc((size_t)n_pages * sizeof *rewind_at, "play: the snapshot's pages");
    rewind_n = 0;
    for (uint64_t p = 0; p < n_pages; p++) rewind_at[p] = have[p] ? (uint32_t)rewind_n++ : UINT32_MAX;
    rewind_copy = (uint8_t *)hos_xmalloc((size_t)rewind_n * 0x1000 + 8, "play: a copy of the snapshot's pages");
    for (uint64_t p = 0; p < n_pages; p++)
        if (rewind_at[p] != UINT32_MAX) memcpy(rewind_copy + (size_t)rewind_at[p] * 0x1000, GP(p << 12), 0x1000);
}
static uint64_t rewind_all(void) {
    static const uint8_t zero[0x1000];
    uint64_t put_back = 0;
    for (uint64_t p = 0; p < n_pages; p++) {
        if (!have[p]) continue;
        const uint8_t *was = rewind_at[p] != UINT32_MAX ? rewind_copy + (size_t)rewind_at[p] * 0x1000 : zero;
        if (!memcmp(GP(p << 12), was, 0x1000)) continue;
        memcpy(GP(p << 12), was, 0x1000);
        mark_pages(p << 12, 0x1000, 1);
        put_back++;
    }
    return put_back;
}

/* where n bytes of a MEM record go: NULL outside the guest window, or when the pages cannot be had (said) */
static uint8_t *mem_place(uint64_t guest, uint64_t n) {
    if (!n || !hos_guest_range(guest, n) || guest + n > hos_guest_size()) {
        say("a memory record lies outside the guest window (%#llx, %#llx bytes): the trace is broken",
            (unsigned long long)guest, (unsigned long long)n);
        return NULL;
    }
    int all = 1;
    for (uint64_t p = guest >> 12; p <= (guest + n - 1) >> 12 && all; p++) all = have[p];
    if (!all && !hos_commit(guest, n)) return NULL;   /* (refused: hos_commit says why) */
    return (uint8_t *)GP(guest);
}
static void put_pools(const RxTracePools *h, const uint64_t (*list)[2]) {
    uint64_t (*copy)[2] = (uint64_t (*)[2])hos_xmalloc(((size_t)h->n + 1) * sizeof *copy, "play: the pools");
    memcpy(copy, list, (size_t)h->n * sizeof *copy);
    /* (a pool's memory is the game's own, committed and all there, before the renderer imports it: a page the trace
       left out was zero) */
    for (uint32_t i = 0; i < h->n; i++)
        if (copy[i][1] && hos_guest_range(copy[i][0], copy[i][1]) && hos_commit(copy[i][0], copy[i][1]))
            mark_pages(copy[i][0], copy[i][1], 0);
    AcquireSRWLockExclusive(&pools_lock);
    free(pools);
    pools = copy, n_pools = h->n;
    __atomic_store_n(&pools_generation, h->generation, __ATOMIC_RELAXED);
    ReleaseSRWLockExclusive(&pools_lock);
}
/* 0: the words are not page tables */
static int put_vmaps(const RxTraceVmaps *h, const uint64_t *words, uint64_t n_words) {
    PlayVmaps *t = (PlayVmaps *)hos_xcalloc(1, sizeof *t + (size_t)h->n * sizeof t->m[0], "play: the virtual pools");
    uint64_t *kept = (uint64_t *)hos_xmalloc(((size_t)n_words + 1) * 8, "play: the virtual pools' pages");
    memcpy(kept, words, (size_t)n_words * 8);
    t->generation = h->generation, t->n = h->n;
    uint64_t at = 0;
    for (uint32_t i = 0; i < h->n; i++) {
        if (n_words - at < 2) return 0;
        PlayVmap *m = &t->m[i];
        m->gpu = kept[at], m->size = kept[at + 1], m->page = kept + at + 2;
        const uint64_t n = m->size / head.vpage;
        if (m->size % head.vpage || n > n_words - at - 2) return 0;
        at += 2 + n;
        /* (run[i]: how many pages from i on are one piece of guest memory, as host/nvn_native.c vmap_runs) */
        m->run = (uint32_t *)hos_xcalloc((size_t)n + 1, sizeof *m->run, "play: the virtual pools' runs");
        for (uint64_t k = n; k-- > 0;)
            m->run[k] = !m->page[k] ? 0
                      : k + 1 < n && m->page[k + 1] && m->page[k + 1] == m->page[k] + head.vpage ? m->run[k + 1] + 1 : 1;
    }
    __atomic_store_n(&vmaps, t, __ATOMIC_RELEASE);   /* (the table before it stays: a lookup may still hold it) */
    return 1;
}
static void put_zero(uint64_t lo, uint64_t hi) {
    if (hi > hos_guest_size()) hi = hos_guest_size();
    for (uint64_t at = lo & ~0xFFFull; at < hi; at += 0x1000)   /* (a page the player never had is zero already) */
        if (have[at >> 12]) {
            const uint64_t a = at > lo ? at : lo, b = at + 0x1000 < hi ? at + 0x1000 : hi;
            memset(GP(a), 0, (size_t)(b - a));
            /* (marked written, as the game's free marks the pages it zeroes under an import, host/hos.h hos_guest_fill:
               the renderer's mirror, captures and write-back shadow of them are the old bytes until it is told) */
            mark_pages(a, b - a, 1);
        }
}

/* A recording's pointers before the renderer follows them (rx_trace_walk): a texture is one of its SUBMIT record's, by
   its place there; a program is the game's object in the guest window, which the memory records filled. Anything else
   is an address of the recording process: refused, where following it would crash */
typedef struct { const nvn_tex *tex; uint32_t n; } PlaceTextures;
static int place_pointer(void *ctx, uint8_t *field, int is_program) {
    const PlaceTextures *pt = (const PlaceTextures *)ctx;
    const uint64_t base = (uint64_t)(uintptr_t)hos_guest_base();
    uint64_t v;
    memcpy(&v, field, sizeof v);
    if (!v) return 1;
    if (!is_program && (v & RX_TRACE_TEX_MASK) == RX_TRACE_TEX_TAG && (uint32_t)v < pt->n) {
        v = (uint64_t)(uintptr_t)&pt->tex[(uint32_t)v];
        memcpy(field, &v, sizeof v);
        return 1;
    }
    if (v >= base && v - base < hos_guest_size() && hos_guest_size() - (v - base) >= sizeof(nvn_tex)) return 1;
    say("a recording points outside the guest window (%#llx, a %s): the trace is broken", (unsigned long long)v,
        is_program ? "program" : "texture");
    return 0;
}

/* One record played: its memory put in place, or its call made. 0: the record is not what its kind says (said) */
static int play_record(const RxTraceRecord *r, const uint8_t *p) {
#define NEED(n) do { if (r->size < (uint64_t)(n)) { say("record %llu (kind %u) is too short: the trace is broken", \
                                                        (unsigned long long)r->seq, r->kind); return 0; } } while (0)
    __atomic_store_n(&now_tick, r->tick, __ATOMIC_RELAXED);
    switch (r->kind) {
    case RX_TRACE_POOLS: {
        NEED(sizeof(RxTracePools));
        const RxTracePools *h = (const RxTracePools *)p;
        NEED(sizeof *h + (uint64_t)h->n * 16);
        put_pools(h, (const uint64_t (*)[2])(h + 1));
        break;
    }
    case RX_TRACE_VMAPS: {
        NEED(sizeof(RxTraceVmaps));
        const RxTraceVmaps *h = (const RxTraceVmaps *)p;
        if (!put_vmaps(h, (const uint64_t *)(h + 1), (r->size - sizeof *h) / 8)) NEED(UINT64_MAX);
        break;
    }
    case RX_TRACE_MEM: {
        NEED(sizeof(RxTraceMem) + 1);
        const RxTraceMem *m = (const RxTraceMem *)p;
        const uint64_t n = r->size - sizeof *m;
        uint8_t *to = mem_place(m->guest, n);
        if (!to) return 0;
        if (undo_keep) undo_note(m->guest, n);
        memcpy(to, m + 1, (size_t)n);
        mark_pages(m->guest, n, 1);
        break;
    }
    case RX_TRACE_ZERO: {
        NEED(sizeof(RxTraceSpan));
        const RxTraceSpan *s = (const RxTraceSpan *)p;
        put_zero(s->a, s->b);
        break;
    }
    case RX_TRACE_SUBMIT: {
        NEED(sizeof(RxTraceSubmit));
        RxTraceSubmit *s = (RxTraceSubmit *)(uintptr_t)p;   /* (the player's own copy of the record: placed, below) */
        NEED(sizeof *s + (uint64_t)s->n * 8);
        const uint64_t *sizes = (const uint64_t *)(s + 1);
        uint8_t *at = (uint8_t *)(uintptr_t)(sizes + s->n);
        uint64_t left = r->size - sizeof *s - (uint64_t)s->n * 8;
        uint64_t *handles = (uint64_t *)hos_xmalloc(((size_t)s->n + 1) * 8, "play: a submit");
        int ok = 1;
        for (uint32_t i = 0; i < s->n && ok; i++) {
            ok = sizes[i] >= 16 && !(sizes[i] & 7) && sizes[i] <= left;
            handles[i] = (uint64_t)(uintptr_t)at;
            if (ok) at += sizes[i], left -= sizes[i];
        }
        ok = ok && left / sizeof(nvn_tex) >= s->n_tex;
        if (ok && !s->placed) {   /* (once: the recordings' texture pointers made the addresses of the record's textures) */
            PlaceTextures pt = {(const nvn_tex *)at, s->n_tex};
            for (uint32_t i = 0; i < s->n && ok; i++)
                ok = rx_trace_walk((uint8_t *)(uintptr_t)handles[i], sizes[i], place_pointer, &pt) == sizes[i];
            s->placed = 1;
        }
        if (!ok) {
            free(handles);
            NEED(UINT64_MAX);
        }
        if (s->with_queue && vk->nvn_submit_q) vk->nvn_submit_q(handles, (int)s->n, s->queue);
        else vk->nvn_submit(handles, (int)s->n);
        free(handles);
        break;
    }
    case RX_TRACE_PRESENT: {
        NEED(sizeof(RxTracePresent));
        const RxTracePresent *x = (const RxTracePresent *)p;
        vk->nvn_present(x->has_tex ? &x->tex : NULL, x->has_crop ? x->crop : NULL);
        break;
    }
    case RX_TRACE_EVENT_SIGNAL: {
        NEED(sizeof(RxTraceEvent));
        const RxTraceEvent *e = (const RxTraceEvent *)p;
        if (vk->nvn_event_signal) vk->nvn_event_signal(e->gpu, e->value);
        break;
    }
    case RX_TRACE_REG_TEXTURE: {
        NEED(sizeof(RxTraceRegTexture));
        const RxTraceRegTexture *x = (const RxTraceRegTexture *)p;
        vk->nvn_register_texture(x->slot, &x->tex, x->has_view ? &x->view : NULL);
        break;
    }
    case RX_TRACE_REG_SAMPLER: {
        NEED(sizeof(RxTraceRegSampler));
        const RxTraceRegSampler *x = (const RxTraceRegSampler *)p;
        vk->nvn_register_sampler(x->slot, &x->par);
        break;
    }
    case RX_TRACE_TEX_CREATED:
        NEED(sizeof(nvn_tex));
        if (vk->nvn_texture_created) vk->nvn_texture_created((const nvn_tex *)p);
        break;
    case RX_TRACE_TEX_RELEASED:
        NEED(sizeof(nvn_tex));
        vk->nvn_texture_released((const nvn_tex *)p);
        break;
    case RX_TRACE_PROG_CREATED:
        NEED(sizeof(nvn_prog));
        if (vk->nvn_program_created) vk->nvn_program_created((const nvn_prog *)p);
        break;
    case RX_TRACE_PROG_RELEASED:
        NEED(sizeof(nvn_prog));
        vk->nvn_program_released((const nvn_prog *)p);
        break;
    case RX_TRACE_POOL_CREATED: case RX_TRACE_VMAP_CHANGING: case RX_TRACE_INVALIDATE: {
        NEED(sizeof(RxTraceSpan));
        const RxTraceSpan *s = (const RxTraceSpan *)p;
        if (r->kind == RX_TRACE_POOL_CREATED) {
            if (vk->nvn_pool_created) vk->nvn_pool_created(s->a, s->b);
        } else if (r->kind == RX_TRACE_VMAP_CHANGING) {
            if (vk->nvn_vmap_changing) vk->nvn_vmap_changing(s->a, s->b);
        } else {
            vk->nvn_invalidate(s->a, s->b);
        }
        break;
    }
    case RX_TRACE_FINISH: vk->nvn_finish(); break;
    case RX_TRACE_WRITE_TEXELS: {
        NEED(sizeof(RxTraceTexels));
        const RxTraceTexels *x = (const RxTraceTexels *)p;
        NEED(sizeof *x + x->bytes);
        vk->nvn_write_texels(&x->tex, x->level, x->layer0, &x->r, (const uint8_t *)(x + 1), x->row, x->img);
        break;
    }
    case RX_TRACE_READ_TEXELS: {
        NEED(sizeof(RxTraceTexels));
        const RxTraceTexels *x = (const RxTraceTexels *)p;
        /* (into the guest memory the game gave: nothing reads it here, but the call waits for the GPU as it did) */
        if (x->guest && x->guest < hos_guest_size())
            vk->nvn_read_texels(&x->tex, x->level, x->layer0, &x->r, (uint8_t *)GP(x->guest), x->row, x->img);
        break;
    }
    default: break;   /* (FRAME_BEGIN and FRAME_END: the caller's) */
    }
    return 1;
#undef NEED
}
static int is_call(uint32_t kind) { return kind >= RX_TRACE_SUBMIT && kind != RX_TRACE_IMAGE; }

static int start_renderer(void) {
    /* (no render thread and no recorder thread unless asked for: see the top of this file. Each of the two switches
       stands over the Insert menu's Threaded rendering row for its half (gpu/vk/threaded_rendering.h): RX_VK_ASYNC for
       the replay's thread, RX_VK_RECORDER for the thread that makes the Vulkan calls. The renderer's line "vk: Threaded
       rendering: ..." still says what the row alone would choose) */
    /* RX_VK_UPLOAD_BUDGET_MS=0: the renderer leaves new ASTC textures for a later frame once a frame's uploads have taken 12 ms
       (a game that must hold its frame time), so the first rounds of a play drew without the ones deferred (99, then 65 more
       in the next round, 0 from the third: the log's "new ASTC textures left for a later frame") and a round's picture
       differed from the later ones by 0.03 to 0.04. A play has no frame time to hold: it uploads them all at once */
    static const char *const serial[][2] = {{"RX_VK_ASYNC", "0"}, {"RX_VK_RECORDER", "off"}, {"RX_VK_UPLOAD_BUDGET_MS", "0"}};
    for (size_t i = 0; i < sizeof serial / sizeof *serial; i++) {
        if (getenv(serial[i][0])) continue;
#ifdef _WIN32
        char set[64];
        snprintf(set, sizeof set, "%s=%s", serial[i][0], serial[i][1]);
        _putenv(set);
#else
        setenv(serial[i][0], serial[i][1], 1);
#endif
        say("%s=%s for this run (set it yourself for another choice)", serial[i][0], serial[i][1]);
    }
    vk = rx_load_for_trace(&play_host);
    if (!vk || !vk->start(NULL)) {
        say("no usable Vulkan here: nothing to play the trace on");
        vk = NULL;
        return 0;
    }
    say("the renderer is up (%s)", vk->describe());
    return 1;
}

/* longshot --play-trace: the exit code. The guest window is reserved; nothing of the game is loaded */
int rx_trace_play(const char *path, int frames, int carry) {
    int ok = 0;
    /* (the images the GPU wrote, from the snapshot: each record whole, an MkwVkTraceImage and its texels, kept for the run:
       the renderer is given pointers) */
    uint8_t **images = NULL;
    size_t n_images = 0;
    uint64_t image_bytes = 0;
    uint8_t *frame = NULL, *scratch = NULL, *snap_pools = NULL, *snap_vmaps = NULL;
    uint64_t frame_len = 0, frame_cap = 0, snap_pools_n = 0, snap_vmaps_n = 0;
    RxTraceEvent *snap_events = NULL;   /* (the events' values at the snapshot: put back before each later round) */
    size_t n_snap_events = 0;
    FILE *f = fopen(path, "rb");
    if (!f) {
        say("%s cannot be opened", path);
        goto out;
    }
    if (!rx_trace_read_header(f, &head)) {
        say("the trace %s is too short to be one", path);
        goto out;
    }
    char reason[400];
    const char *why = rx_trace_refusal(&head, MKWVK_API_VERSION, rx_trace_struct_check(), (uint64_t)(uintptr_t)hos_guest_base(),
                                       hos_guest_size(), reason, sizeof reason);
    if (why) {
        head.build[sizeof head.build - 1] = 0;
        say("the trace %s %s: not played", path, why);
        if (!memcmp(head.magic, RX_TRACE_MAGIC, sizeof head.magic))
            say("it was recorded by longshot %s, format %u; this is longshot %s, format %u", head.build, head.format,
                hos_version(), RX_TRACE_VERSION);
        goto out;
    }
    n_pages = hos_guest_size() >> 12;
    marks = (uint8_t *)hos_xcalloc((size_t)n_pages, 1, "play: the write marks");
    have = (uint8_t *)hos_xcalloc((size_t)n_pages, 1, "play: the pages held");
    say("%s: the frame after present %llu of longshot %s, %d time%s", path, (unsigned long long)head.present, head.build,
        frames, frames == 1 ? "" : "s");
    head.build[sizeof head.build - 1] = 0;
    if (strcmp(head.build, hos_version()))   /* (a build string is no reason to refuse: the layouts and the interface match) */
        say("recorded by longshot %s, played by %s: the layouts and the renderer's interface match, so it plays", head.build, hos_version());

    /* the state: memory straight from the file into the window; the renderer started before the first call */
    RxTraceRecord r;
    uint64_t mem_bytes = 0, calls = 0;
    for (;;) {
        const int got = rx_trace_read(f, &r);
        if (got <= 0) {
            say("the trace ends before its frame begins (the recording did not finish): not played");
            goto out;
        }
        if (r.kind == RX_TRACE_FRAME_BEGIN) {
            if (!rx_trace_read_fill(f, &r)) goto cut;
            break;
        }
        if (r.kind == RX_TRACE_MEM && r.size > sizeof(RxTraceMem)) {
            RxTraceMem m;
            const uint64_t n = r.size - sizeof m;
            if (!rx_trace_read_bytes(f, &m, sizeof m)) goto cut;
            uint8_t *to = mem_place(m.guest, n);
            if (!to) goto out;
            if (!rx_trace_read_bytes(f, to, n) || !rx_trace_read_fill(f, &r)) goto cut;
            mark_pages(m.guest, n, 1);
            mem_bytes += n;
            continue;
        }
        if (r.kind == RX_TRACE_IMAGE) {
            if (r.size < sizeof(MkwVkTraceImage) || r.size > (1ull << 36)) goto cut;
            uint8_t *whole = (uint8_t *)hos_xmalloc((size_t)rx_trace_padded(r.size) + 8, "play: an image the GPU wrote");
            if (!rx_trace_read_bytes(f, whole, rx_trace_padded(r.size))) goto cut;
            const MkwVkTraceImage *image = (const MkwVkTraceImage *)whole;
            if (!(image->flags & MKWVK_TRACE_IMAGE_NOT_READ) && image->bytes != r.size - sizeof *image) goto cut;
            images = (uint8_t **)hos_xrealloc(images, (n_images + 1) * sizeof *images, "play: the images");
            images[n_images++] = whole, image_bytes += r.size - sizeof *image;
            continue;
        }
        if (r.size > (1ull << 31)) goto cut;   /* (no other record is that large) */
        scratch = (uint8_t *)hos_xrealloc(scratch, (size_t)rx_trace_padded(r.size) + 8, "play: a record");
        if (!rx_trace_read_bytes(f, scratch, rx_trace_padded(r.size))) goto cut;
        if (is_call(r.kind)) {
            if (!vk && !start_renderer()) goto out;
            calls++;
            if (r.kind == RX_TRACE_EVENT_SIGNAL && r.size >= sizeof(RxTraceEvent)) {
                snap_events = (RxTraceEvent *)hos_xrealloc(snap_events, (n_snap_events + 1) * sizeof *snap_events, "play: the events");
                memcpy(&snap_events[n_snap_events++], scratch, sizeof *snap_events);
            }
        } else if (r.kind == RX_TRACE_POOLS || r.kind == RX_TRACE_VMAPS) {   /* (kept: put back before each later round) */
            uint8_t **keep = r.kind == RX_TRACE_POOLS ? &snap_pools : &snap_vmaps;
            free(*keep);
            *keep = (uint8_t *)hos_xmalloc((size_t)r.size + 8, "play: the snapshot's tables");
            memcpy(*keep, scratch, (size_t)r.size);
            *(r.kind == RX_TRACE_POOLS ? &snap_pools_n : &snap_vmaps_n) = r.size;
        }
        if (!play_record(&r, scratch)) goto out;
    }
    if (!vk && !start_renderer()) goto out;
    rewind_take();
    say("the snapshot is in place: %llu MB of guest memory, %llu calls made, %zu images the GPU wrote (%llu MB) to put back "
        "before %s", (unsigned long long)(mem_bytes >> 20), (unsigned long long)calls, n_images,
        (unsigned long long)(image_bytes >> 20), carry ? "the first round (--carry)" : "each round");

    /* the frame, whole in memory: its recordings are the handles the submits are given, and stay for the run */
    int frame_tables = 0;
    uint64_t frame_calls = 0, of_kind[RX_TRACE_KINDS_] = {0};
    for (;;) {
        const int got = rx_trace_read(f, &r);
        if (got <= 0 || r.size > (1ull << 32)) goto cut;
        const uint64_t n = sizeof r + rx_trace_padded(r.size);
        if (frame_len + n > frame_cap) {
            frame_cap = (frame_len + n) * 2 + (1u << 20);
            frame = (uint8_t *)hos_xrealloc(frame, (size_t)frame_cap, "play: the frame's records");
        }
        memcpy(frame + frame_len, &r, sizeof r);
        if (!rx_trace_read_bytes(f, frame + frame_len + sizeof r, rx_trace_padded(r.size))) goto cut;
        if (r.kind == RX_TRACE_FRAME_END) break;
        frame_len += n;
        frame_calls += is_call(r.kind), of_kind[r.kind]++;
        frame_tables |= r.kind == RX_TRACE_POOLS || r.kind == RX_TRACE_VMAPS;
    }
    fclose(f);
    f = NULL;
    say("the frame: %llu calls, %llu MB of records (%llu submits, %llu event signals, %llu invalidates, %llu finishes, %llu "
        "texture and %llu program calls, %llu memory records)", (unsigned long long)frame_calls,
        (unsigned long long)(frame_len >> 20), (unsigned long long)of_kind[RX_TRACE_SUBMIT],
        (unsigned long long)of_kind[RX_TRACE_EVENT_SIGNAL], (unsigned long long)of_kind[RX_TRACE_INVALIDATE],
        (unsigned long long)of_kind[RX_TRACE_FINISH],
        (unsigned long long)(of_kind[RX_TRACE_TEX_CREATED] + of_kind[RX_TRACE_TEX_RELEASED] + of_kind[RX_TRACE_REG_TEXTURE]),
        (unsigned long long)(of_kind[RX_TRACE_PROG_CREATED] + of_kind[RX_TRACE_PROG_RELEASED]),
        (unsigned long long)of_kind[RX_TRACE_MEM]);

    const int64_t t0 = hos_now_ns();
    MkwVkTraceReport first = {0}, last = {0};
    if (frames > 1 && !carry)
        say("round 1 is the warm-up: its picture can differ from the later rounds' (0.005 to 0.04 in Kokiri Forest, whatever the "
            "draw counts say); rounds 2 to %d came out equal to within 0.00001 in nearly every play (one first play on a cold "
            "runtime had a few that differed by 0.027). Compare pictures from round 2, on a second play if a first one looks odd", frames);
    for (int round = 0; round < frames; round++) {
        /* What a round starts from. By default every round starts as the recorded frame did: guest memory as the
           snapshot left it (what the frame's records wrote over is taken back) and the snapshot's images put back, so
           each round draws the recorded frame and two builds' rounds can be compared. --carry: only the first round
           does; a later one starts from what the round before left, in memory and in the images, as frame N + 1 starts
           from frame N: what accumulates over frames (a temporal effect of the game's) then does, over a still camera.
           The renderer puts an image back at the round's first submit, before anything of it is drawn */
        undo_keep = !carry && round == 0;
        if (round && !carry) {
            undo_all();
            const uint64_t back = rewind_all();
            if (round < 4 || round == frames - 1) say("round %d: %llu pages the renderer wrote into guest memory put back", round + 1,
                                                      (unsigned long long)back);
        }
        if (round == 0 || !carry) {
            if (vk->trace_images_report) vk->trace_images_report(&last);   /* (counted from here: this round's alone) */
            for (size_t i = 0; i < n_images && vk->trace_image_restore; i++) {
                const MkwVkTraceImage *image = (const MkwVkTraceImage *)images[i];
                vk->trace_image_restore(image, image->flags & MKWVK_TRACE_IMAGE_NOT_READ ? NULL : (const void *)(image + 1));
            }
        }
        if (round && frame_tables) {
            RxTraceRecord back = {RX_TRACE_POOLS, 0, snap_pools_n, 0, now_tick};
            if (snap_pools && !play_record(&back, snap_pools)) goto out;
            back.kind = RX_TRACE_VMAPS, back.size = snap_vmaps_n;
            if (snap_vmaps && !play_record(&back, snap_vmaps)) goto out;
        }
        /* (the frame's waits are for the values the events had when it began: a wait for a count to equal the frame's is
           never met once the round before has counted past it, and the submit would only go at the present) */
        for (size_t i = 0; round && i < n_snap_events; i++) {
            play_gpu_write(snap_events[i].gpu, &snap_events[i].value, 4);
            if (vk->nvn_event_signal) vk->nvn_event_signal(snap_events[i].gpu, snap_events[i].value);
        }
        const uint8_t *payload;
        uint64_t at = 0;
        int got;
        while ((got = rx_trace_next(frame, frame_len, &at, &r, &payload)) > 0)
            if (!play_record(&r, payload)) goto out;
        if (got < 0) goto cut;
        vk->nvn_finish();   /* (the round's work done before the next round's memory goes in) */
        {   /* (what each round drew: the renderer's counts since the round before, so a round that differs says why) */
            static int64_t was_drawn, was_skipped, was_pipelines;
            int64_t drawn = 0, skipped = 0, pipelines = 0;
            vk->stats(&drawn, &skipped, &pipelines);
            say("round %d: %lld draws, %lld left out, %lld pipelines made", round + 1, (long long)(drawn - was_drawn),
                (long long)(skipped - was_skipped), (long long)(pipelines - was_pipelines));
            was_drawn = drawn, was_skipped = skipped, was_pipelines = pipelines;
        }
        if (vk->trace_images_report && (round == 0 || round == frames - 1)) {
            vk->trace_images_report(&last);
            if (round == 0) first = last;
        }
    }
    {   /* (to tell what a difference from the live frame can come from: an image not put back is one) */
        const MkwVkTraceReport *of[2] = {&first, &last};
        for (int i = 0; i < (frames > 1 ? 2 : 1); i++)
            say("%s round: %llu images the GPU wrote put back (%llu MB), %llu not (this run's image is of another make), %llu "
                "not in the trace (not read back when it was recorded), %llu of those used by the frame%s",
                i ? "the last" : "the first", (unsigned long long)of[i]->restored, (unsigned long long)(of[i]->restored_bytes >> 20),
                (unsigned long long)of[i]->refused, (unsigned long long)of[i]->not_read, (unsigned long long)of[i]->not_read_used,
                of[i]->refused || of[i]->not_read_used ? ": the picture can differ from the live frame there"
                : i && carry ? " (--carry: only the first round's are put back)" : "");
    }
    {
        int64_t presents = 0, draws = 0, drawn = 0, skipped = 0, pipelines = 0;
        int width = 0, height = 0;
        if (vk->frame_info) vk->frame_info(&presents, &draws, &width, &height);
        /* (the draws the renderer left out, whatever for: its interface counts them together. A frame that lost its
           draws for want of programs shows here; the renderer's "vk: skips a frame by vk_draw.cpp line" says which) */
        vk->stats(&drawn, &skipped, &pipelines);
        if (skipped)
            say("%lld draws were left out, %.1f a round (%lld drawn): the renderer's \"vk: skips a frame by vk_draw.cpp line\" "
                "lines say why", (long long)skipped, (double)skipped / (frames > 0 ? frames : 1), (long long)drawn);
        say("played %d time%s in %.1f ms each: %lld presents, %lld draws, %dx%d%s", frames, frames == 1 ? "" : "s",
            (double)(hos_now_ns() - t0) / 1e6 / (frames > 0 ? frames : 1), (long long)presents, (long long)draws, width, height,
            missed ? "; the renderer read memory the trace does not hold (above)" : "");
    }
    /* (RX_VK_SHOTS reads a picture back at a later present and writes it on a thread of the renderer's own, which
       nothing in its interface waits for: the last pictures get a moment before the process ends) */
    Sleep(1000);
    ok = 1;
    goto out;
cut:
    say("the trace %s is cut short or broken: not played to its end", path);
out:
    if (f) fclose(f);
    free(scratch);
    hos_log_flush();
    return ok ? 0 : 1;
}
