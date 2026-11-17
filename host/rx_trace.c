/* (longshot) HOS_RX_TRACE=<file> with HOS_RX_TRACE_AT=<present>: the recorder of one frame of the renderer's work, for
   longshot --play-trace (host/rx_trace_play.c) to play back with no game. The file's layout is host/rx_trace_format.h's.

   host/rx_backend.c calls in here beside each call it makes to the renderer (host/rx_trace.h). From the start the
   recorder only keeps what the game registered: the texture and sampler slots, the textures and the programs alive,
   which a player has to give a renderer that never saw the game make them, and the value of each event the game
   signalled. Once the HOS_RX_TRACE_AT-th present is made it writes the header and the snapshot (the images the GPU
   wrote, read back by the renderer: MkwVkRenderer.trace_images_capture; the pools, the virtual pools' page tables,
   every page of the pools that is not zero, the kept registrations), then every call up to and with the next
   present, and stops.

   Guest memory. The renderer reads guest memory at its calls, some of it through captures and the rest in place, and
   which is which depends on the graphics card and the commit. So the recorder does not log what the renderer asked
   for: before each call that can read memory it takes the write marks of every GPU-visible range itself (the scan the
   renderer's own collection makes, rx_trace_collect), writes those pages whole, and sets their marks again, so the
   renderer's capture and collection find them as if nobody had looked. The renderer's own collection leaves marks for
   its next capture the same way (gpu/vk/vk_memory.cpp memory_collect_written). The programs a recording binds and their
   control sections (the game's heap, outside the pools) are written before the submit that names them, once for each
   content. The textures a recording names are the host's own copies, in its heap: the submit's record carries them
   (note_pointer).

   The recorder's scan and the renderer's capture on another thread can meet: a page one of them cleared can be missed
   by the other until it is written again. That shows as a difference between the live frame and the played one, not as
   a broken trace.

   Everything here runs under one lock, on the game's threads, and writes the file from them: the snapshot stops the
   game for as long as writing 1.5 to 3 GB takes. A tool for developers: nothing in the menu or the options file
   reaches it, and longshot_env.txt cannot set it (a path: host/hos_main.c env_line_allowed). */
#include "hos.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "../gpu/vk/vk_api.h"
#include "rx_trace.h"
#include "rx_trace_format.h"

uint8_t *hos_guest_base(void);   /* hos_main.c */
uint64_t hos_guest_size(void);
const char *hos_version(void);
extern float hos_aspect_ratio;
extern volatile float hos_wide_margin;   /* hos_wide_ui.c: what MkwVkHost.wide_menus answers */
int hos_gpu_pools(uint64_t (*out)[2], int max);   /* nvdrv.c */
uint32_t hos_gpu_maps_generation(void);
uint32_t nvn_vmap_generation(void);   /* nvn_native.c */
uint64_t nvn_vmap_snapshot(uint64_t *out, uint64_t cap, uint32_t *count);
void nvn_vmap_layout(uint64_t *vbase, uint64_t *vpage);

int rx_trace_on;

enum {
    STAGE_PAGES = 256,          /* a MEM record holds at most this many pages (1 MiB) */
    MAX_RANGES = 4096,          /* host_collect's room for the GPU-visible ranges (pools less than 16 MB apart are one) */
    CONTROL_BYTES = 0x200,      /* of a shader's control section: the renderer reads 0xd8 bytes from its start and
                                   0xc0 from its +0x58 (gpu/vk/vk_shader.cpp read_code, vk_bank.cpp cs_layout) */
    REG_TEX_MAX = 1 << 20, REG_SAMP_MAX = 1 << 12,   /* the slots the renderer takes (gpu/vk/vk_bank.cpp) */
};

static SRWLOCK trace_lock = SRWLOCK_INIT;   /* everything below */
static FILE *trace_file;
static int64_t trace_at, trace_presents;
static int trace_frame;        /* between the snapshot and the next present: the calls are written */
static _Thread_local int trace_snapshot_due;   /* this thread holds trace_lock over the renderer's present: rx_trace_presented */
static uint64_t trace_images, trace_image_bytes, trace_images_unread;
static int trace_failed;       /* a write failed: the rest is left out, and the file has no FRAME_END */
static uint64_t trace_seq, trace_bytes;
static uint8_t *stage;         /* STAGE_PAGES pages: memory is copied here first, then written from here */
static uint64_t (*pools)[2], (*ranges)[2];   /* pools: as last written, in address order (host/nvdrv.c keeps them so) */
static int n_pools, cap_pools;
static uint64_t vbase, vpage;   /* (host/nvn_native.c: where the virtual pools' GPU addresses start) */
static uint32_t pools_generation, vmaps_generation;   /* as last written */

/* what the game registered and has not taken back, for the snapshot */
typedef struct { nvn_tex t; nvn_view v; uint8_t set, has_view; } RegTexture;
typedef struct { nvn_samp_par p; uint8_t set; } RegSampler;
static RegTexture *reg_tex;
static int n_reg_tex;
static RegSampler *reg_samp;
static nvn_tex *live_tex;
static size_t n_live_tex, cap_live_tex;
/* the events the game signalled (nvnEventSignal) and the value each has: the renderer keeps them, and a submit that
   waits for one is held until the game's next signal, not judged by guest memory */
/* the programs the game gave their shaders and has not let go: this build's renderer knows a program only from its
   nvn_program_created (gpu/vk/vk_programs.cpp, programs loaded at create), and a draw of one it was never told of is
   left out */
static nvn_prog *live_prog;
static size_t n_live_prog, cap_live_prog;
static RxTraceEvent *events;
static size_t n_events, cap_events;

/* the objects outside the pools already written, by guest address: written again only when their bytes changed */
typedef struct { uint64_t guest, bytes, hash; } Seen;
static Seen *seen;
static size_t n_seen, cap_seen;

static void put(uint32_t kind, const void *head, size_t nhead, const void *data, size_t ndata) {
    if (trace_failed) return;
    if (!rx_trace_write(trace_file, kind, (uint32_t)GetCurrentThreadId(), ++trace_seq, hos_ticks(), head, nhead, data, ndata)) {
        trace_failed = 1;
        hos_log("rx trace: writing HOS_RX_TRACE's file failed (is the disk full?): the trace is not whole and will not play");
        return;
    }
    trace_bytes += sizeof(RxTraceRecord) + rx_trace_padded((uint64_t)nhead + ndata);
}

/* n bytes of guest memory (STAGE_PAGES pages at most), copied before they are written: the copy is this thread's own
   read, which a page the game never touched answers with zeros (on Windows it is committed by that read, host/mkw_glue.c
   commit_on_touch), where a write straight from guest memory would fail in the kernel */
static void put_mem(uint64_t guest, uint64_t n) {
    RxTraceMem m = {guest};
    memcpy(stage, GP(guest), (size_t)n);
    put(RX_TRACE_MEM, &m, sizeof m, stage, (size_t)n);
}

static uint64_t hash_bytes(const uint8_t *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static Seen *seen_slot(Seen *table, size_t cap, uint64_t guest) {
    size_t i = (size_t)((guest * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1);
    while (table[i].guest && table[i].guest != guest) i = (i + 1) & (cap - 1);
    return &table[i];
}
/* guest memory outside the pools that a call reads (an object, a control section): written unless these bytes of it
   were written before */
static void put_range(uint64_t guest, uint64_t n) {
    if (guest < HOS_SYSTEM_BASE || n > (uint64_t)STAGE_PAGES << 12 || !hos_guest_range(guest, n)) return;
    if ((n_seen + 1) * 2 > cap_seen) {
        const size_t cap = cap_seen ? cap_seen * 2 : 1 << 14;
        Seen *bigger = (Seen *)hos_xcalloc(cap, sizeof *bigger, "HOS_RX_TRACE: the objects written");
        for (size_t i = 0; i < cap_seen; i++)
            if (seen[i].guest) *seen_slot(bigger, cap, seen[i].guest) = seen[i];
        free(seen);
        seen = bigger, cap_seen = cap;
    }
    const uint64_t hash = hash_bytes((const uint8_t *)GP(guest), n);
    Seen *s = seen_slot(seen, cap_seen, guest);
    if (s->guest && s->bytes == n && s->hash == hash) return;
    if (!s->guest) n_seen++;
    s->guest = guest, s->bytes = n, s->hash = hash;
    put_mem(guest, n);
}
/* the same for a pointer a command record or a call holds: a host pointer into the guest window, or nothing to write */
static void put_object(const void *p, uint64_t n) {
    const uintptr_t base = (uintptr_t)hos_guest_base();
    if (p && (uintptr_t)p >= base && (uintptr_t)p - base < hos_guest_size()) put_range((uint64_t)((uintptr_t)p - base), n);
}
/* whether [guest, guest + n) lies in one pool of the list last written (the snapshot's and the page records' memory) */
static int in_pools(uint64_t guest, uint64_t n) {
    int lo = 0, hi = n_pools - 1;
    while (lo <= hi) {   /* (the last pool that starts at or below it) */
        const int mid = (lo + hi) / 2;
        if (pools[mid][0] <= guest) lo = mid + 1;
        else hi = mid - 1;
    }
    return hi >= 0 && guest - pools[hi][0] < pools[hi][1] && n <= pools[hi][1] - (guest - pools[hi][0]);
}
/* What the renderer reads of a program's stages (gpu/vk/vk_shader.cpp read_code, at nvn_program_created and when a
   draw first uses it): each control section, guest memory outside the pools, and the code it describes, at a GPU
   address: in a pool as a rule, where the pages have it, and written here when it is in none */
static void put_stages(const nvn_prog *o) {
    for (uint32_t i = 0; i < o->nstage && i < 6; i++) {
        const uint64_t control = o->sd[i].control, code = o->sd[i].data;
        if (control < HOS_SYSTEM_BASE || !hos_guest_range(control, CONTROL_BYTES)) continue;
        put_range(control, CONTROL_BYTES);
        uint32_t magic, end;   /* (the control section's magic and its code's length, as read_code's control_end takes them) */
        memcpy(&magic, GP(control), 4), memcpy(&end, GP(control + 0x44), 4);
        if (magic != 0x98761234u || !end || end > (16u << 20) || code < HOS_SYSTEM_BASE || code >= vbase ||
            !hos_guest_range(code, end) || in_pools(code, end))
            continue;
        for (uint64_t at = 0; at < end; at += (uint64_t)STAGE_PAGES << 12)
            put_range(code + at, end - at < (uint64_t)STAGE_PAGES << 12 ? end - at : (uint64_t)STAGE_PAGES << 12);
    }
}
/* a program a recording binds: the game's object in the guest window, and its stages */
static void put_program(const nvn_prog *p) {
    const uintptr_t base = (uintptr_t)hos_guest_base();
    if (!p || (uintptr_t)p < base || (uintptr_t)p - base >= hos_guest_size() ||
        !hos_guest_range((uint64_t)((uintptr_t)p - base), sizeof *p))
        return;
    nvn_prog o;
    memcpy(&o, p, sizeof o);
    put_object(p, sizeof *p);
    put_stages(&o);
}

/* The pools and the virtual pools' page tables, written when they changed since they were last written (all: at the
   snapshot). Before every call written, so the player answers gpu_pools and gpu_guest as the host did at that call */
static int put_state(int all) {
    const uint32_t pg = hos_gpu_maps_generation(), vg = nvn_vmap_generation();
    if (all || pg != pools_generation) {
        /* (all of them: hos_gpu_pools fills what it is given room for, lowest address first, so a list that came back
           full is asked for again with twice the room. The renderer asks with room for 8192) */
        while ((n_pools = hos_gpu_pools(pools, cap_pools)) == cap_pools) {
            cap_pools *= 2;
            pools = (uint64_t (*)[2])hos_xrealloc(pools, sizeof *pools * (size_t)cap_pools, "HOS_RX_TRACE: the pools");
        }
        RxTracePools h = {pg, (uint32_t)n_pools};
        put(RX_TRACE_POOLS, &h, sizeof h, pools, (size_t)n_pools * sizeof *pools);
        pools_generation = pg;
    }
    if (all || vg != vmaps_generation) {
        uint32_t count = 0;
        uint64_t cap = 0, need, *words = NULL;
        while ((need = nvn_vmap_snapshot(words, cap, &count)) > cap) {   /* (a pool made meanwhile: asked again with room) */
            free(words);
            cap = need + 4096;
            words = (uint64_t *)hos_xmalloc((size_t)cap * 8, "HOS_RX_TRACE: the virtual pools' page tables");
        }
        RxTraceVmaps h = {vg, count};
        put(RX_TRACE_VMAPS, &h, sizeof h, words, (size_t)need * 8);
        free(words);
        vmaps_generation = vg;
    }
    return n_pools;
}

/* Before a call that can read guest memory: the pages written since the last one. The marks are set again first, so
   the time in which the renderer's capture on another thread could miss a page is as short as it can be; a write that
   comes after the copy below sets its mark as ever, and the next call here writes the page again. */
static void memory_point(void) {
    uint32_t *pages = NULL;
    const int64_t n = rx_trace_collect(ranges, MAX_RANGES, &pages);
    for (int64_t i = 0; i < n; i++) HOS_WRITTEN(GP((uint64_t)pages[i] << 12), 1);
    for (int64_t i = 0; i < n;) {
        int64_t run = 1;
        while (i + run < n && run < STAGE_PAGES && pages[i + run] == pages[i] + (uint32_t)run) run++;
        put_mem((uint64_t)pages[i] << 12, (uint64_t)run << 12);
        i += run;
    }
    free(pages);
    put_state(0);
}

static int page_is_zero(const uint8_t *p) {
    uint64_t w[512], any = 0;
    memcpy(w, p, sizeof w);
    for (int i = 0; i < 512; i++) any |= w[i];
    return !any;
}
/* The header and the state a player starts from. The pools' pages are written whole whatever their marks say: a mark
   only says a page changed since the renderer last looked, and the player's renderer has seen nothing. */
static int take_image(void *ctx, const MkwVkTraceImage *image, const void *texels) {
    (void)ctx;
    put(RX_TRACE_IMAGE, image, sizeof *image, texels, texels ? (size_t)image->bytes : 0);
    trace_images++, trace_image_bytes += texels ? image->bytes : 0, trace_images_unread += !texels;
    return !trace_failed;
}
/* 0: no snapshot, and so no trace (said) */
static int snapshot(void) {
    RxTraceHeader h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, RX_TRACE_MAGIC, sizeof h.magic);
    h.format = RX_TRACE_VERSION, h.api = MKWVK_API_VERSION, h.structs = rx_trace_struct_check();
    h.guest_base = (uint64_t)(uintptr_t)hos_guest_base(), h.guest_size = hos_guest_size();
    h.vbase = vbase, h.vpage = vpage;
    h.present = (uint64_t)trace_at;
    h.aspect_ratio = hos_aspect_ratio, h.wide_margin = hos_wide_margin;
    h.depth_minus_w = (uint32_t)nvn_depth_minus_w();
    snprintf(h.build, sizeof h.build, "%s", hos_version());
    if (!rx_trace_write_header(trace_file, &h)) trace_failed = 1;
    trace_bytes = sizeof h;
    const int64_t t0 = hos_now_ns();
    /* The images first: the renderer lets its replay catch up for them and reads each back, and what that writes into
       guest memory (its write-backs) is then in the pages taken below. Without them a played frame is drawn over empty
       images where the live one had the frames before it: no trace is better than one that plays another picture */
    if (rx_trace_images(take_image, NULL) < 0) {
        hos_log("rx trace: the renderer could not hand over the images the GPU wrote (its line above says why): no trace. "
                "Record with RX_VK_ASYNC=0");
        return 0;
    }
    put_state(1);
    uint64_t pages = 0, zero = 0;
    for (int i = 0; i < n_pools; i++) {
        const uint64_t lo = pools[i][0] & ~0xFFFull;
        uint64_t hi = (pools[i][0] + pools[i][1] + 0xFFF) & ~0xFFFull;
        if (hi > hos_guest_size()) hi = hos_guest_size();
        for (uint64_t at = lo; at < hi;) {
            if (page_is_zero((const uint8_t *)GP(at))) {
                at += 0x1000, zero++;
                continue;
            }
            uint64_t run = 1;   /* (pages up to the next zero one, a record's worth at most) */
            while (run < STAGE_PAGES && at + (run << 12) < hi && !page_is_zero((const uint8_t *)GP(at + (run << 12)))) run++;
            put_mem(at, run << 12);
            at += run << 12, pages += run;
        }
    }
    /* (the live programs' stages, after the pools' pages: put_stages leaves out code that lies in a pool) */
    for (size_t i = 0; i < n_live_prog; i++) put_stages(&live_prog[i]);
    for (int i = 0; i < n_pools; i++) {
        RxTraceSpan s = {pools[i][0], pools[i][1]};
        put(RX_TRACE_POOL_CREATED, &s, sizeof s, NULL, 0);
    }
    int samplers = 0, slots = 0;
    for (int i = 0; i < REG_SAMP_MAX; i++)
        if (reg_samp[i].set) {
            RxTraceRegSampler s;
            memset(&s, 0, sizeof s);
            s.slot = i, s.par = reg_samp[i].p;
            put(RX_TRACE_REG_SAMPLER, &s, sizeof s, NULL, 0);
            samplers++;
        }
    for (size_t i = 0; i < n_live_tex; i++) put(RX_TRACE_TEX_CREATED, &live_tex[i], sizeof live_tex[i], NULL, 0);
    for (int i = 0; i < n_reg_tex; i++)
        if (reg_tex[i].set) {
            RxTraceRegTexture s;
            memset(&s, 0, sizeof s);
            s.slot = i, s.has_view = reg_tex[i].has_view, s.view = reg_tex[i].v, s.tex = reg_tex[i].t;
            put(RX_TRACE_REG_TEXTURE, &s, sizeof s, NULL, 0);
            slots++;
        }
    for (size_t i = 0; i < n_events; i++) put(RX_TRACE_EVENT_SIGNAL, &events[i], sizeof events[i], NULL, 0);
    /* (last: the renderer reads each program's stages at this call and starts loading it, as when the game made it) */
    for (size_t i = 0; i < n_live_prog; i++) put(RX_TRACE_PROG_CREATED, &live_prog[i], sizeof live_prog[i], NULL, 0);
    put(RX_TRACE_FRAME_BEGIN, NULL, 0, NULL, 0);
    /* (the tables are in the file now, and the frame's calls are written as they come: nothing more to keep) */
    const size_t signalled = n_events, programs = n_live_prog;
    free(reg_tex), free(reg_samp), free(live_tex), free(events), free(live_prog);
    reg_tex = NULL, reg_samp = NULL, live_tex = NULL, events = NULL, live_prog = NULL, n_reg_tex = 0;
    n_live_tex = cap_live_tex = 0, n_events = cap_events = 0, n_live_prog = cap_live_prog = 0;
    hos_log("rx trace: snapshot at present %lld: %d pools, %llu pages (%llu MB; %llu zero pages left out), %llu images the GPU "
            "wrote (%llu MB; %llu not read back), %d sampler and %d texture slots, %zu programs, %zu events, %.1f s; recording "
            "the frame",
            (long long)trace_at, n_pools, (unsigned long long)pages, (unsigned long long)(pages >> 8),
            (unsigned long long)zero, (unsigned long long)trace_images, (unsigned long long)(trace_image_bytes >> 20),
            (unsigned long long)trace_images_unread, samplers, slots, programs, signalled, (double)(hos_now_ns() - t0) / 1e9);
    return 1;
}

/* The textures a submit's recordings name: host/nvn_native.c's own copies (tex_copy), one a distinct texture, in this
   process's heap and never freed. Their addresses mean nothing to a player, so the submit's record carries the objects
   and its recordings name them by their place here (host/rx_trace_format.h RX_TRACE_TEX_TAG). */
typedef struct { const nvn_tex **from; nvn_tex *tex; uint32_t n, cap; } SubmitTextures;
/* rx_trace_walk's caller, over the record's copy of a recording */
static int note_pointer(void *ctx, uint8_t *field, int is_program) {
    SubmitTextures *st = (SubmitTextures *)ctx;
    const uintptr_t base = (uintptr_t)hos_guest_base();
    uint64_t v;
    memcpy(&v, field, sizeof v);
    if (!v) return 1;
    const int in_window = (uintptr_t)v >= base && (uintptr_t)v - base < hos_guest_size();
    if (is_program) {   /* (the game's own object, in the window: it and its control sections written before the submit) */
        if (in_window) {
            put_program((const nvn_prog *)(uintptr_t)v);
        } else {
            static int told;
            if (!told++) hos_log("rx trace: a recording binds a program outside the guest window: bound as none in the trace");
            memset(field, 0, sizeof v);
        }
        return 1;
    }
    if (in_window) {   /* (a texture object left in guest memory: written as memory, the pointer as it is) */
        put_object((const void *)(uintptr_t)v, sizeof(nvn_tex));
        return 1;
    }
    uint32_t i = 0;
    while (i < st->n && st->from[i] != (const nvn_tex *)(uintptr_t)v) i++;
    if (i == st->n) {
        if (st->n == st->cap) {
            st->cap = st->cap ? st->cap * 2 : 64;
            st->from = (const nvn_tex **)hos_xrealloc(st->from, st->cap * sizeof *st->from, "HOS_RX_TRACE: a submit's textures");
            st->tex = (nvn_tex *)hos_xrealloc(st->tex, st->cap * sizeof *st->tex, "HOS_RX_TRACE: a submit's textures");
        }
        st->from[i] = (const nvn_tex *)(uintptr_t)v;
        st->tex[i] = *st->from[i];
        st->n++;
    }
    v = RX_TRACE_TEX_TAG | i;
    memcpy(field, &v, sizeof v);
    return 1;
}

void rx_trace_submit(const uint64_t *handles, int n, uint64_t queue, int with_queue) {
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame && n >= 0) {
        memory_point();
        uint64_t total = 0;
        uint64_t *sizes = (uint64_t *)hos_xmalloc(((size_t)n + 1) * 8, "HOS_RX_TRACE: a submit");
        int ok = 1;
        for (int i = 0; i < n; i++) {
            sizes[i] = rx_trace_walk((uint8_t *)(uintptr_t)handles[i], 0, NULL, NULL);
            ok &= sizes[i] != 0;
            total += sizes[i];
        }
        if (ok) {
            SubmitTextures st = {0};
            uint8_t *body = (uint8_t *)hos_xmalloc((size_t)n * 8 + (size_t)total + 8, "HOS_RX_TRACE: a submit");
            uint8_t *at = body + (size_t)n * 8;
            memcpy(body, sizes, (size_t)n * 8);
            for (int i = 0; i < n; i++) {   /* (the copy is what is walked: its texture pointers become places in st) */
                memcpy(at, (const void *)(uintptr_t)handles[i], (size_t)sizes[i]);
                rx_trace_walk(at, sizes[i], note_pointer, &st);
                at += sizes[i];
            }
            const size_t n_body = (size_t)(at - body), n_tex = (size_t)st.n * sizeof *st.tex;
            body = (uint8_t *)hos_xrealloc(body, n_body + n_tex + 8, "HOS_RX_TRACE: a submit");
            if (n_tex) memcpy(body + n_body, st.tex, n_tex);
            RxTraceSubmit s = {queue, (uint32_t)n, (uint32_t)with_queue, st.n, 0};
            put(RX_TRACE_SUBMIT, &s, sizeof s, body, n_body + n_tex);
            free(body), free(st.from), free(st.tex);
        } else {
            hos_log("rx trace: a submit's recording does not end in NOP_END: the submit is not in the trace");
        }
        free(sizes);
    }
    ReleaseSRWLockExclusive(&trace_lock);
}

void rx_trace_present(const nvn_tex *t, const int crop[4]) {
    AcquireSRWLockExclusive(&trace_lock);
    const int64_t n = ++trace_presents;
    if (trace_frame) {   /* the present that ends the frame: the last call written */
        memory_point();
        RxTracePresent p;
        memset(&p, 0, sizeof p);
        if (t) p.tex = *t, p.has_tex = 1;
        if (crop) memcpy(p.crop, crop, sizeof p.crop), p.has_crop = 1;
        put(RX_TRACE_PRESENT, &p, sizeof p, NULL, 0);
        put(RX_TRACE_FRAME_END, NULL, 0, NULL, 0);
        const int whole = !trace_failed && fclose(trace_file) == 0;
        if (trace_failed) fclose(trace_file);
        trace_file = NULL, trace_frame = 0;
        free(seen), free(stage), free(pools), free(ranges);
        seen = NULL, stage = NULL, pools = NULL, ranges = NULL;
        __atomic_store_n(&rx_trace_on, 0, __ATOMIC_RELAXED);
        if (whole)
            hos_log("rx trace: the frame after present %lld is written: %llu records, %llu MB. Game data: it stays on this PC",
                    (long long)trace_at, (unsigned long long)trace_seq, (unsigned long long)(trace_bytes >> 20));
        else
            hos_log("rx trace: the trace could not be written whole: it will not play");
    } else if (rx_trace_on && n == trace_at) {
        /* The snapshot waits for this present to be made: the renderer lets the submits of the frame before go on at
           the present at the latest (those stopped at an event wait), so only then is that frame whole, in the images
           and in guest memory. The lock is kept over the renderer's call, so no other thread's call reaches the
           renderer in between: each waits here, in its own rx_trace_ call, and is the frame's once the snapshot is taken */
        trace_snapshot_due = 1;
        return;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_presented(void) {
    if (!trace_snapshot_due) return;
    trace_snapshot_due = 0;   /* (trace_lock is this thread's, from rx_trace_present) */
    if (snapshot()) {
        trace_frame = 1;
    } else {
        fclose(trace_file);
        trace_file = NULL;
        free(seen), free(stage), free(pools), free(ranges), free(reg_tex), free(reg_samp), free(live_tex), free(events), free(live_prog);
        seen = NULL, stage = NULL, pools = NULL, ranges = NULL, reg_tex = NULL, reg_samp = NULL, live_tex = NULL, events = NULL;
        live_prog = NULL, n_reg_tex = 0, n_live_tex = cap_live_tex = 0, n_events = cap_events = 0, n_live_prog = cap_live_prog = 0;
        __atomic_store_n(&rx_trace_on, 0, __ATOMIC_RELAXED);
    }
    ReleaseSRWLockExclusive(&trace_lock);
}

/* a call that takes a GPU range, or none; memory: it can read guest memory */
static void put_call(uint32_t kind, int memory, const void *head, size_t nhead) {
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        if (memory) memory_point();
        else put_state(0);
        put(kind, head, nhead, NULL, 0);
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_finish(void) { put_call(RX_TRACE_FINISH, 1, NULL, 0); }
/* (the host wrote the value into guest memory just before: the frame's record of it follows that page) */
void rx_trace_event_signal(uint64_t gpu, uint32_t value) {
    RxTraceEvent e = {gpu, value, 0};
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        memory_point();
        put(RX_TRACE_EVENT_SIGNAL, &e, sizeof e, NULL, 0);
    } else if (rx_trace_on) {
        size_t i = 0;
        while (i < n_events && events[i].gpu != gpu) i++;
        if (i == n_events) {
            if (n_events == cap_events) {
                cap_events = cap_events ? cap_events * 2 : 64;
                events = (RxTraceEvent *)hos_xrealloc(events, cap_events * sizeof *events, "HOS_RX_TRACE: the events signalled");
            }
            n_events++;
        }
        events[i] = e;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_invalidate(uint64_t gpu, uint64_t size) {
    RxTraceSpan s = {gpu, size};
    put_call(RX_TRACE_INVALIDATE, 1, &s, sizeof s);
}
void rx_trace_vmap_changing(uint64_t gpu, uint64_t size) {
    RxTraceSpan s = {gpu, size};
    put_call(RX_TRACE_VMAP_CHANGING, 1, &s, sizeof s);
}
void rx_trace_pool_created(uint64_t gpu, uint64_t size) {
    RxTraceSpan s = {gpu, size};
    put_call(RX_TRACE_POOL_CREATED, 0, &s, sizeof s);
}
/* (the host frees [lo, hi) after this: zeroed and marked written under an import (host/hos.h hos_guest_fill), discarded
   with no mark otherwise. The pages read as zero from here on) */
void rx_trace_guest_freed(uint64_t lo, uint64_t hi) {
    RxTraceSpan s = {lo, hi};
    put_call(RX_TRACE_ZERO, 0, &s, sizeof s);
}

void rx_trace_register_texture(int id, const nvn_tex *t, const nvn_view *v) {
    if (!t || id < 0 || id >= REG_TEX_MAX) return;   /* (as the renderer: gpu/vk/vk_bank.cpp register_texture) */
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        RxTraceRegTexture s;
        memset(&s, 0, sizeof s);
        s.slot = id, s.tex = *t;
        if (v) s.view = *v, s.has_view = 1;
        put_state(0);
        put(RX_TRACE_REG_TEXTURE, &s, sizeof s, NULL, 0);
    } else if (rx_trace_on) {
        if (id >= n_reg_tex) {
            const int n = id + 1024;
            reg_tex = (RegTexture *)hos_xrealloc(reg_tex, (size_t)n * sizeof *reg_tex, "HOS_RX_TRACE: the texture slots");
            memset(reg_tex + n_reg_tex, 0, (size_t)(n - n_reg_tex) * sizeof *reg_tex);
            n_reg_tex = n;
        }
        memset(&reg_tex[id], 0, sizeof reg_tex[id]);
        reg_tex[id].t = *t, reg_tex[id].set = 1;
        if (v) reg_tex[id].v = *v, reg_tex[id].has_view = 1;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_register_sampler(int id, const nvn_samp_par *p) {
    if (!p || id < 0 || id >= REG_SAMP_MAX) return;
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        RxTraceRegSampler s;
        memset(&s, 0, sizeof s);
        s.slot = id, s.par = *p;
        put_state(0);
        put(RX_TRACE_REG_SAMPLER, &s, sizeof s, NULL, 0);
    } else if (rx_trace_on) {
        reg_samp[id].p = *p, reg_samp[id].set = 1;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_texture_created(const nvn_tex *t) {
    if (!t) return;
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        put_state(0);
        put(RX_TRACE_TEX_CREATED, t, sizeof *t, NULL, 0);
    } else if (rx_trace_on) {
        if (n_live_tex == cap_live_tex) {
            cap_live_tex = cap_live_tex ? cap_live_tex * 2 : 4096;
            live_tex = (nvn_tex *)hos_xrealloc(live_tex, cap_live_tex * sizeof *live_tex, "HOS_RX_TRACE: the textures alive");
        }
        live_tex[n_live_tex++] = *t;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_texture_released(const nvn_tex *t) {
    if (!t) return;
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        put_state(0);
        put(RX_TRACE_TEX_RELEASED, t, sizeof *t, NULL, 0);
    } else if (rx_trace_on) {
        /* (by its serial, one per initialization, newest first: what the game releases is most often what it made last) */
        for (size_t i = n_live_tex; i-- > 0;)
            if (live_tex[i].serial == t->serial) {
                live_tex[i] = live_tex[--n_live_tex];
                break;
            }
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
/* (the renderer reads the stages' control sections and code at this call) */
void rx_trace_program_created(const nvn_prog *p) {
    if (!p) return;
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        memory_point();
        put_program(p);
        put(RX_TRACE_PROG_CREATED, p, sizeof *p, NULL, 0);
    } else if (rx_trace_on) {
        if (n_live_prog == cap_live_prog) {
            cap_live_prog = cap_live_prog ? cap_live_prog * 2 : 4096;
            live_prog = (nvn_prog *)hos_xrealloc(live_prog, cap_live_prog * sizeof *live_prog, "HOS_RX_TRACE: the programs alive");
        }
        live_prog[n_live_prog++] = *p;
    }
    ReleaseSRWLockExclusive(&trace_lock);
}
void rx_trace_program_released(const nvn_prog *p) {
    if (!p) return;
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        put_state(0);
        put(RX_TRACE_PROG_RELEASED, p, sizeof *p, NULL, 0);
    } else if (rx_trace_on && p->serial) {
        /* (by its serial, one each time a program is given shaders; 0: it never was, which is what the host's
           set_shaders releases before nearly every create. Kept in the order they were made, as the snapshot
           announces them) */
        for (size_t i = n_live_prog; i-- > 0;)
            if (live_prog[i].serial == p->serial) {
                memmove(&live_prog[i], &live_prog[i + 1], (--n_live_prog - i) * sizeof *live_prog);
                break;
            }
    }
    ReleaseSRWLockExclusive(&trace_lock);
}

static void texels_head(RxTraceTexels *x, const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r,
                        uint64_t row, uint64_t img) {
    memset(x, 0, sizeof *x);
    x->tex = *t, x->level = level, x->layer0 = layer0, x->r = *r, x->row = row, x->img = img;
}
void rx_trace_read_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *dst,
                          uint64_t row, uint64_t img) {
    if (!t || !r || !dst) return;
    RxTraceTexels x;
    texels_head(&x, t, level, layer0, r, row, img);
    const uintptr_t base = (uintptr_t)hos_guest_base();
    if ((uintptr_t)dst >= base && (uintptr_t)dst - base < hos_guest_size()) x.guest = (uint64_t)((uintptr_t)dst - base);
    put_call(RX_TRACE_READ_TEXELS, 1, &x, sizeof x);
}
void rx_trace_write_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src,
                           uint64_t row, uint64_t img) {
    if (!t || !r || !src) return;
    AcquireSRWLockExclusive(&trace_lock);
    if (trace_frame) {
        /* (the bytes the copy reads, counted as host/rx_backend.c counts them for a write kept from before the
           renderer's start: the last row of the last slice ends the data, whatever the pitches) */
        int bw = 1, bh = 1;
        const int bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
        if (bpb > 0 && bw > 0 && bh > 0 && r->width > 0 && r->height > 0) {
            const uint64_t wb = (uint64_t)((r->width + bw - 1) / bw) * (uint64_t)bpb, hb = (uint64_t)((r->height + bh - 1) / bh);
            const uint64_t depth = r->depth > 0 ? (uint64_t)r->depth : 1;
            RxTraceTexels x;
            texels_head(&x, t, level, layer0, r, row, img);
            x.bytes = (depth - 1) * img + (hb - 1) * row + wb;
            memory_point();
            put(RX_TRACE_WRITE_TEXELS, &x, sizeof x, src, (size_t)x.bytes);
        } else {
            hos_log("rx trace: a WriteTexels of a format with no known size (%#x): not in the trace", t->d.format);
        }
    }
    ReleaseSRWLockExclusive(&trace_lock);
}

/* rx_start, before the renderer is loaded: whether this run records */
void rx_trace_init(void) {
    static int looked;
    if (looked) return;
    looked = 1;
    const char *path = getenv("HOS_RX_TRACE"), *at = getenv("HOS_RX_TRACE_AT");
    if (!path || !*path) return;
#if !defined(A64_WRITE_TRACK) || defined(__EMSCRIPTEN__)
    hos_log("rx trace: HOS_RX_TRACE needs a build with the soft write watch (the write marks): no trace");
    return;
#else
    trace_at = at ? atoll(at) : 0;
    if (trace_at < 1) {
        hos_log("rx trace: HOS_RX_TRACE needs HOS_RX_TRACE_AT=<present>, 1 or more, the present to record the frame after: no trace");
        return;
    }
    trace_file = fopen(path, "wb");
    if (!trace_file) {
        hos_log("rx trace: HOS_RX_TRACE: %s cannot be written: no trace", path);
        return;
    }
    setvbuf(trace_file, NULL, _IOFBF, 4u << 20);
    stage = (uint8_t *)hos_xmalloc((size_t)STAGE_PAGES << 12, "HOS_RX_TRACE: a record's pages");
    cap_pools = 8192;
    pools = (uint64_t (*)[2])hos_xmalloc(sizeof *pools * (size_t)cap_pools, "HOS_RX_TRACE: the pools");
    ranges = (uint64_t (*)[2])hos_xmalloc(sizeof *ranges * MAX_RANGES, "HOS_RX_TRACE: the GPU-visible ranges");
    nvn_vmap_layout(&vbase, &vpage);
    reg_samp = (RegSampler *)hos_xcalloc(REG_SAMP_MAX, sizeof *reg_samp, "HOS_RX_TRACE: the sampler slots");
    hos_log("rx trace: HOS_RX_TRACE: the frame after present %lld goes to %s (made from the game: it stays on this PC)",
            (long long)trace_at, path);
    __atomic_store_n(&rx_trace_on, 1, __ATOMIC_RELAXED);
#endif
}
