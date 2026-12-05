/* The renderer process split's marshalling, game-free (tests/test_rp_marshal.py builds and runs it): a driver stands in
   for the builder (the guest window, the render arena at its real address with one virtual pool, the control arena),
   then a game process (the real generated proxy MkwVkRenderer over a fake host) and a renderer process (rp_render_run,
   the real generated proxy MkwVkHost, a fake renderer behind it). Each process prints "ok ..." per check and "FAIL ..."
   per failure; the driver prints PASS when both end well. The conformance suite (rp_conformance.inc) is written by the
   Python test from the generator's shapes. Linux. */
#define _GNU_SOURCE
#define RP_GEN_GAME
#define RP_GEN_RENDER
#include "rp_transport.c"
#include "rp_marshal.c"
#include "rp_calls_gen.c"
#include "rp_custom.c"

#include <signal.h>
#include <stdarg.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/wait.h>

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif

/* ---- the test's memory: the same addresses in every process ---- */
#define GUEST ((uint8_t *)(uintptr_t)0x200000000000ull)
#define GUEST_SIZE (64ull << 20)
#define ARENA_MAP (16ull << 20)   /* (of the render arena's 64 GB, what the test maps and hands out) */
#define MAGIC_FENCE 0xFE11CE00ull
#define MAGIC_REPLAYED 0x5E9A7ED0ull
#define CPUS 0x30ull
#define BIG_MARK 70000   /* (unused) */

static int failures;
static const char *who = "driver";
static void fail(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    printf("FAIL %s: ", who);
    vprintf(fmt, a);
    printf("\n");
    fflush(stdout);
    va_end(a);
    __atomic_add_fetch(&failures, 1, __ATOMIC_RELAXED);
}
static void ok(const char *what) {
    printf("ok %s: %s\n", who, what);
    fflush(stdout);

}
#define CHECK(x, ...) do { if (!(x)) fail(__VA_ARGS__); } while (0)

/* ---- conformance helpers ---- */
static void conf_fail(const char *member, const char *arg) { fail("%s: %s did not round-trip", member, arg); }
static _Thread_local int t_in_call;   /* (game) this thread is inside a call to the renderer */
static int nested_hits, twin_hits, seen_total;
static void conf_seen(const char *member) {
    (void)member;
    __atomic_add_fetch(&seen_total, 1, __ATOMIC_RELAXED);
    if (t_in_call) __atomic_add_fetch(&nested_hits, 1, __ATOMIC_RELAXED);
    else __atomic_add_fetch(&twin_hits, 1, __ATOMIC_RELAXED);
}
static int ran;
static void conf_ran(const char *member) { (void)member, ran++; }
static void conf_fill(void *p, size_t n, unsigned seed) {
    for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)(seed * 31 + i * 7 + (i >> 8));
}
static int conf_same(const void *p, size_t n, unsigned seed) {
    for (size_t i = 0; i < n; i++)
        if (((const uint8_t *)p)[i] != (uint8_t)(seed * 31 + i * 7 + (i >> 8))) return 0;
    return 1;
}
static uint64_t guest_next;   /* (each process its own part of the window) */
static void *guest_alloc(size_t n) {
    const uint64_t at = (guest_next + 63) & ~63ull;
    guest_next = at + n;
    return GUEST + at;
}
static void *conf_alloc(size_t n, int in_guest, int k) {
    (void)k;
    return in_guest ? guest_alloc(n) : calloc(1, n ? n : 1);
}
static int conf_in_guest(const void *p) { return (const uint8_t *)p >= GUEST && (const uint8_t *)p < GUEST + GUEST_SIZE; }

#include "rp_conformance.inc"

/* =================================================================================================================== */
/* the game's process: a fake host */

static MkwVkHost host;
static const MkwVkRenderer *vk;
/* the test's signals to the fake renderer: nvn_event_signal, then the one-way queue sent (rpw_nvn_event_signal may
   carry it on the next call: here it reaches the renderer before the test goes on) */
static void sig(uint64_t gpu, uint32_t value) {
    vk->nvn_event_signal(gpu, value);
    rp_game_flush();
}
static uint32_t maps_gen = 7;
static uint32_t marked[64];
static int n_marked;

static uint8_t *h_guest_base(void) { return GUEST; }
static uint64_t h_gpu_guest(uint64_t gpu) { return gpu >= (16u << 20) && gpu < GUEST_SIZE ? gpu : 0; }
static uint64_t h_guest_size(void) { return GUEST_SIZE; }
static uint64_t h_ticks(void) { return 1000000; }
static int64_t h_now_ns(void) { return rpr_now_ns(); }
static uint64_t h_reserved_cpus(void) { return CPUS; }
static uint32_t h_maps_generation(void) { return maps_gen; }
static int64_t marked_total;
static uint8_t marked_seen[16000];
static void h_mark_written(const uint32_t *pages, int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        if (n_marked < 64) marked[n_marked++] = pages[i];
        if (pages[i] >= 100 && pages[i] < 100 + 16000) marked_seen[pages[i] - 100] = 1;
    }
    marked_total += n;
}
static int screen_asks, binding_asks;
static int h_screen_size(int *w, int *h) { screen_asks++, *w = 2560, *h = 1440; return 1; }
static int h_binding(int set, int button, int slot) { binding_asks++; return set * 100 + button * 10 + slot; }
static uint32_t *pages_made;
static int64_t h_collect_written(uint32_t **pages) {
    const int64_t n = 100000;   /* (400 KB: past a slot) */
    *pages = pages_made = (uint32_t *)malloc(n * 4);
    for (int64_t i = 0; i < n; i++) pages_made[i] = (uint32_t)(i * 3 + 1);
    return n;
}
#define RACE_N 1500
static void *race_invalidates(void *a) {   /* (thread 0 the even bytes of the page, thread 1 the odd ones, rising) */
    const int w = *(const int *)a;
    for (int i = 0; i < RACE_N; i++) vk->nvn_invalidate(0x3900000 + (uint64_t)(2 * i + w), 1);
    return NULL;
}
static int nested_collect;
static int ends_mode;   /* (the shared marks' test: the renderer asks for the part of a range at the table's end) */
static int ends_asked;
static int64_t h_collect_written_in(const uint64_t (*ranges)[2], int n, uint32_t **pages) {
    if (ends_mode) {   /* (the window's last page, outside the shared marks: the game's own) */
        ends_asked++;
        if (n != 1 || ranges[0][0] != ((GUEST_SIZE >> 12) - 1) << 12) fail("collect_written_in: the end's range");
        *pages = (uint32_t *)malloc(4);
        (*pages)[0] = (uint32_t)((GUEST_SIZE >> 12) - 1);
        return 1;
    }
    if (t_in_call) nested_collect++;
    if (n != 2 || ranges[0][0] != 0x1000000 || ranges[1][1] != 0x3000000) fail("collect_written_in: the ranges");
    *pages = (uint32_t *)malloc(2 * 4);
    (*pages)[0] = 0x1000, (*pages)[1] = 0x1001;
    return 2;
}
static int freed_pages;
static void h_free_pages(uint32_t *pages) { freed_pages++, free(pages); }
static uint8_t *h_romfs_read(const char *rel, size_t *n, size_t limit) {
    if (strcmp(rel, "Font/Big.bfttf")) return NULL;
    *n = 300000;
    if (*n > limit) return NULL;
    uint8_t *p = (uint8_t *)malloc(*n);
    conf_fill(p, *n, 77);
    return p;
}
static void h_romfs_free(void *p) { free(p); }
static void *h_tex_image(uint32_t id, uint32_t max_side, uint32_t *w, uint32_t *h) {
    if (id != 4 || max_side != 512) return NULL;
    *w = 256, *h = 200;
    uint8_t *p = (uint8_t *)malloc(256 * 200 * 4);
    conf_fill(p, 256 * 200 * 4, 78);
    return p;
}
static void h_tex_free(void *p) { free(p); }
/* the ReShade presets: one pack of two files, two presets; given back by the game's side as it crosses */
static const uint8_t reshade_fx[] = "float4 main() : SV_Target { return 1; }";
static const GameReshadeFile reshade_files[2] = {{"Shaders/a.fx", reshade_fx, sizeof reshade_fx - 1}, {"b.ini", (const uint8_t *)"x=1", 3}};
static const GameReshadePack reshade_pack = {reshade_files, 2};
static const GameReshadePreset reshade_presets[2] = {{"Warm", "b.ini", "mod:b", 0}, {"Cold", "Shaders/a.fx", "mod:c", 0}};
static const GameReshadeList reshade_list = {&reshade_pack, reshade_presets, 1, 2};
static int reshade_given_back;
static const struct GameReshadeList *h_reshade_presets(void) { return &reshade_list; }
static void h_reshade_release(const struct GameReshadeList *list) { reshade_given_back += list == &reshade_list; }
static const char *h_engine_text(const char *lang, const char *english) {
    if (!strcmp(english, "Keep")) return english;
    return !strcmp(lang, "fr") ? "Bonjour" : english;
}
static int h_ab_value(const char *name, int normal) { return !strcmp(name, "RX_VK_X") ? normal + 1 : normal; }

/* the blobs the game side hands over */
static MkwUiQuad quads[3];
static uint8_t page_px[16 * 8];
static MkwUiPage pages[2];
static uint8_t image_px[5 * 3 * 4];
static MkwUiImage images[1];
static uint32_t ui_indices[6] = {0, 1, 2, 2, 1, 3};
static MkwUiRoot roots[1];
static struct MkwUiFrame frame;
static int ui_nested_ok;
static const struct MkwUiFrame *h_ui_present(const struct MkwUiInput *in, uint32_t width, uint32_t height,
                                             struct MkwUiOutput *out) {
    if (!in || in->nkeys != 2 || in->keys[1] != 0x41 || in->ntext != 3 || memcmp(in->text, "abc", 3) || width != 640 ||
        height != 360 || in->host_mod)
        fail("ui_present: the input did not round-trip");
    /* (three deep: the renderer's present called this, this calls the renderer back, on this same thread) */
    if (t_in_call) {   /* (startup_view: asked, nested, until the renderer has published it) */
        LsStartupView v;
        memset(&v, 0, sizeof v);
        ui_nested_ok = vk->startup_view(&v) == 1 && v.on == 1 && !strcmp(v.title, "Preparing");
    }
    static const char copy[] = "copied";
    memset(out, 0, sizeof *out);
    out->flags = MKW_UI_OUT_COPY | MKW_UI_OUT_TEXT;
    out->copy = (const uint8_t *)copy, out->ncopy = 6;
    out->label = (const uint8_t *)"Lbl", out->nlabel = 3;
    out->cursor = 2;
    conf_fill(quads, sizeof quads, 5);
    conf_fill(page_px, sizeof page_px, 6);
    conf_fill(image_px, sizeof image_px, 7);
    pages[0] = (MkwUiPage){.id = 1, .format = MKW_UI_FORMAT_R8, .width = 64, .height = 64, .dirty = {0, 0, 16, 8},
                           .pixels = page_px, .fresh = 1};
    pages[1] = (MkwUiPage){.id = 2, .format = MKW_UI_FORMAT_RGBA8, .width = 64, .height = 64};
    images[0] = (MkwUiImage){.id = 9, .width = 5, .height = 3, .fresh = 1, .rgba = image_px};
    roots[0] = (MkwUiRoot){.first = 0, .count = 1, .key = 0x1234};
    memset(&frame, 0, sizeof frame);
    frame.version = MKW_UI_VERSION, frame.width = width, frame.height = height, frame.serial = 55;
    frame.quads = quads, frame.nquads = 3;
    frame.indices = ui_indices, frame.nindices = 6;
    frame.pages = pages, frame.npages = 2;
    frame.images = images, frame.nimages = 1;
    frame.roots = roots, frame.nroots = 1;
    return &frame;
}
static const char *const choices[] = {"Off", "On", "Auto"};
static GameSettingRow rows[2];
static const struct GameSettingRow *h_setting_row(int i) {
    if (i < 0 || i > 1) return NULL;
    rows[i] = (GameSettingRow){.key = i ? "system/b" : "system/a", .label = "A row", .help = NULL, .tab = "Graphics",
                               .choices = choices, .nchoices = 3, .kind = 2, .hi = 2, .mod_id = "mod"};
    return &rows[i];
}
static float verts[3 * 8];
static uint32_t mesh_idx[3] = {0, 1, 2};
static GameModelPart parts[1];
static uint8_t tex_px[2 * 2 * 4];
static GameModelTexture mtex[1];
static GameModelMesh mesh;
static GameWorldModel models[2];
static GameWorldModelList model_list;
static const GameWorldModelList *h_world_models(void) {
    for (int i = 0; i < 24; i++) verts[i] = (float)i * 0.5f;
    parts[0] = (GameModelPart){.first = 0, .count = 3, .texture = 0};
    conf_fill(tex_px, sizeof tex_px, 8);
    mtex[0] = (GameModelTexture){2, 2, tex_px};
    mesh = (GameModelMesh){.id = 3, .vertex_count = 3, .index_count = 3, .part_count = 1, .texture_count = 1,
                           .vertices = verts, .indices = mesh_idx, .parts = parts, .textures = mtex};
    models[0] = (GameWorldModel){.id = 10, .mesh = &mesh};
    models[1] = (GameWorldModel){.id = 11, .mesh = &mesh};   /* (one mesh twice: crosses as two copies) */
    model_list = (GameWorldModelList){.generation = 4, .count = 2, .models = models};
    return &model_list;
}
static uint32_t spirv[5] = {0x07230203, 1, 2, 3, 4};
static GameOutStep step;
static GamePass passes[1];
static GamePassList pass_list;
static const GamePassList *h_post_passes(void) {
    step = (GameOutStep){.size = 2, .scale = 0.5f, .ninputs = 1};
    passes[0] = (GamePass){.id = 21, .code = "void main(){}", .code_len = 13, .spirv = spirv, .spirv_words = 5,
                           .owner = "mod.fx", .out = &step};
    pass_list = (GamePassList){.generation = 2, .count = 1, .passes = passes};
    return &pass_list;
}
static const GamePassList *h_post_passes_none(void) { return NULL; }
static uint32_t h_pad_raw(void) { return 0x55; }
static float h_aspect_ratio(void) { return 1.5f; }
static int h_take_text(int focus, uint32_t *out, int max) {
    if (focus != HOS_TEXT_OFF && max > 0) return out[0] = 'x', 1;
    return 0;
}
static int h_mic_test(int enabled, int gain, int *levels) {
    if (levels) levels[0] = levels[1] = enabled ? 7 : 0;
    return enabled ? 3 : 2 + (gain == 100 ? 0 : 8);
}
static float curve[4] = {1, 2, 3, 4};
static uint32_t ops[2] = {9, 8};
static GameProgramHook hooks[1];
static GameProgramHookList hook_list;
static const GameProgramHookList *h_program_hooks(void) {
    hooks[0] = (GameProgramHook){.id = 1, .curve_find = curve, .curve_find_count = 4, .curve_ops = ops, .curve_op_count = 2,
                                 .owner = "mod.h"};
    hook_list = (GameProgramHookList){.generation = 9, .count = 1, .hooks = hooks};
    return &hook_list;
}
static GameWorldDraw draws[2];
static uint8_t draw_px[3 * 2 * 4];
static GameWorldList draw_list;
static const GameWorldList *h_world_draws(void) {
    conf_fill(draw_px, sizeof draw_px, 9);
    draws[0] = (GameWorldDraw){.id = 1, .text = "Hello"};
    draws[1] = (GameWorldDraw){.id = 2, .image = draw_px, .image_w = 3, .image_h = 2, .image_id = 5};
    draw_list = (GameWorldList){.generation = 3, .count = 2, .draws = draws};
    return &draw_list;
}
static int h_texture_replacement(int i, struct GameTextureReplacement *out) {
    if (i != 1) return 0;
    *out = (GameTextureReplacement){.hash = 0xAB, .size = 4096, .name = "grass.png", .mod_id = "pack"};
    return 1;
}

static int shot_done_called;
static char spool_dir[300];   /* (the driver's: the renderer's own folder, and asked/ the game's) */
static void shot_done(void *ctx, int64_t present, int okk) {
    if (ctx != (void *)&shot_done || present != 42 || okk != 1) fail("shot: done's arguments");
    __atomic_store_n(&shot_done_called, 1, __ATOMIC_RELEASE);
}
static int applied;
static uint64_t applied_gen;
static void trial_apply(void *state, uint64_t generation) {
    if (state != &applied || !t_in_call) fail("output_trial_publish: apply off its thread or state");
    applied++, applied_gen = generation;
}
static uint64_t texels_size(const nvn_tex *t, const NVNcopyRegion *r, uint64_t row, uint64_t img) {
    (void)t, (void)img;
    return (uint64_t)(r->height - 1) * row + (uint64_t)r->width * 4;
}

/* raw calls with a payload of one's own: what a hijacked game could send */
static int raw(uint32_t op, const rp_wr *w, uint64_t arg0, uint64_t arg1) {
    rp_msg m, rep;
    memset(&m, 0, sizeof m);
    memset(&rep, 0, sizeof rep);
    static uint8_t buf[RP_SLOT_PAYLOAD];
    m.op = op, m.arg[0] = arg0, m.arg[1] = arg1;
    m.data = w ? w->p : NULL, m.len = w ? (uint32_t)w->len : 0;
    rep.data = buf, rep.cap = sizeof buf;
    const int r = rp_call(rp_g_ep, &m, &rep);
    return r ? r : rep.status;
}

static void *describe_thread(void *out) {
    const char *d = vk->describe();
    snprintf((char *)out, 32, "%s", d ? d : "(none)");
    return NULL;
}

static uint8_t *test_arena;
/* (the GPU-mapped ranges the game publishes for the shared marks: two, one past the guest window's end) */
static int h_ranges(uint64_t (*out)[2], int max) {
    if (max < 2) return 0;
    out[0][0] = 0x2000000, out[0][1] = 0x2100000;
    out[1][0] = GUEST_SIZE - 0x1000, out[1][1] = GUEST_SIZE + 0x100000;
    return 2;
}
/* (the race: a guest thread writes each of the range's 256 pages in rounds, the round's number at the page's start, then
   marks it, as a guest store does: the data, then a release store of the mark. The renderer collects all the while,
   reads each page it takes and marks some again, as a capture does. In the end each page's last round must have been
   read by a collection after it was written: a mark lost would leave a page at an older round) */
#define RACE_ROUNDS 400u
#define RACE_PAGES 256u
#define RACE_DONE_AT (0x2100000u + 8u)   /* (a guest word: the writer's end) */
static void *dirty_writer(void *a) {
    (void)a;
    uint8_t *m = test_arena + RP_DIRTY_OFF;
    for (uint32_t r = 1; r <= RACE_ROUNDS; r++)
        for (uint32_t i = 0; i < RACE_PAGES; i++) {
            __atomic_store_n((uint32_t *)(void *)(GUEST + ((0x2000ull + i) << 12)), r, __ATOMIC_RELAXED);
            __atomic_store_n(&m[0x2000 + i], 1, __ATOMIC_RELEASE);
        }
    __atomic_store_n((uint32_t *)(void *)(GUEST + RACE_DONE_AT), 1, __ATOMIC_RELEASE);
    return NULL;
}
static int game_main(void *arena) {
    test_arena = (uint8_t *)arena;
    who = "game";
    guest_next = 32ull << 20;
    memset(&host, 0, sizeof host);
    conf_fill_host(&host);
    host.guest_base = h_guest_base, host.guest_size = h_guest_size, host.ticks = h_ticks, host.now_ns = h_now_ns;
    host.reserved_cpus = h_reserved_cpus, host.maps_generation = h_maps_generation;
    host.mark_written = h_mark_written, host.collect_written = h_collect_written;
    host.screen_size = h_screen_size, host.binding = h_binding, host.gpu_guest = h_gpu_guest;
    host.collect_written_in = h_collect_written_in, host.free_pages = h_free_pages;
    host.romfs_read = h_romfs_read, host.romfs_free = h_romfs_free;
    host.game_texture_replacement_image = h_tex_image, host.game_texture_replacement_free = h_tex_free;
    host.engine_text = h_engine_text, host.ab_value = h_ab_value;
    host.ui_present = h_ui_present, host.game_setting_row = h_setting_row, host.game_world_models = h_world_models;
    host.take_text = h_take_text, host.mic_test = h_mic_test;
    host.pad_raw = h_pad_raw, host.aspect_ratio = h_aspect_ratio;
    host.game_post_passes = h_post_passes, host.game_program_hooks = h_program_hooks, host.game_world_draws = h_world_draws;
    host.game_texture_replacement = h_texture_replacement;
    host.game_reshade_presets = h_reshade_presets, host.game_reshade_release = h_reshade_release;
    rp_game_texels_size = texels_size;
    const rp_game_start st = {1, 31250000, NULL, -1};
    vk = rp_game_open(arena, RP_ARENA_SIZE, &host, &st);
    if (!vk) {
        fail("rp_game_open refused");
        return 1;
    }
    ok("the renderer's process started (INIT: mkwvk_init with the proxy host)");
    (void)h_post_passes_none;

    /* every generated call round-trips: the fakes in the renderer check what arrives, conf_* what comes back */
    ran = 0;
    const int ncalls = conf_calls(vk);
    CHECK(ran == ncalls, "calls: %d of %d ran", ran, ncalls);
    ok("every generated call round-trips its arguments, outputs and return");

    /* every generated callback, nested inside a call (back on this thread) and from a renderer thread of its own */
    nested_hits = twin_hits = 0;
    t_in_call = 1;
    vk->nvn_finish();   /* (the fake runs the callbacks' suite inside it) */
    t_in_call = 0;
    const int ncbs = __atomic_load_n(&nested_hits, __ATOMIC_RELAXED);
    CHECK(ncbs > 50 && twin_hits == 0, "callbacks nested: %d on this thread, %d elsewhere", nested_hits, twin_hits);
    nested_hits = twin_hits = 0;
    t_in_call = 1;
    CHECK(vk->start(NULL) == 1, "start");   /* (the fake runs the suite on a thread of its own, the R checks, and joins) */
    t_in_call = 0;
    CHECK(twin_hits == ncbs && nested_hits == 0, "callbacks from a renderer thread: %d on a twin, %d here (of %d)",
          twin_hits, nested_hits, ncbs);
    ok("every generated callback round-trips, nested on the calling thread and from a renderer thread");
    CHECK(n_marked >= 2 && marked[0] == (20u << 20) / 4096 + 15 && marked[1] == (20u << 20) / 4096 + 16,
          "gpu_write's marks: %d pages (%#x %#x)", n_marked, marked[0], marked[1]);
    ok("gpu_write through a virtual pool sends its pages' marks to the game");
    {
        int all = 1;
        for (int i = 0; i < 16000; i++) all &= marked_seen[i];
        CHECK(all && marked_total == 16002, "16000 marks past the ring's room: %lld marked", (long long)marked_total);
    }
    CHECK(screen_asks == 1, "screen_size asked %d times in 50 ms", screen_asks);
    CHECK(binding_asks == 2, "binding asked %d times (two keys, each kept)", binding_asks);
    ok("marks through the state page's ring (and by call past its room); values kept 50 ms");
    CHECK(freed_pages >= 1, "collect_written's pages freed by the host");
    CHECK(reshade_given_back == 1, "the game's ReShade list given back once, as it crossed (%d)", reshade_given_back);

    /* nesting: collect_written_in inside nvn_submit_q, on this thread */
    uint64_t magic = 0xC011EC7ull;
    t_in_call = 1;
    vk->nvn_submit_q(&magic, 1, 99);
    t_in_call = 0;
    {   /* rule 0: a recording crosses as its arena offset and arrives as the renderer's own copy; a handle outside the
           arena arrives as none. The copy's prefix is the one read, whatever the arena holds after */
        uint8_t *rec = (uint8_t *)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD + (8u << 20));
        const uint64_t pre[3] = {RP_REC_MAGIC, RP_REC_PREFIX + 16, 5};
        const nvn_op_hdr ops[2] = {{NOP_JUMP + 1, 8}, {NOP_END, 8}};
        memcpy(rec, pre, sizeof pre), memcpy(rec + sizeof pre, ops, sizeof ops);
        const uint64_t hs[3] = {(uint64_t)(uintptr_t)(rec + sizeof pre), 0xC011EC7ull, 0};
        vk->nvn_submit_q(hs, 3, 98);
        rec[14] = 0xFF;   /* (a length past any arena: refused) */
        vk->nvn_submit_q(hs, 1, 97);
        memcpy(rec, pre, sizeof pre);
    }
    ok("a submit's recordings cross as arena offsets and arrive as the renderer's own checked copies");
    CHECK(nested_collect == 1, "collect_written_in ran %d times on the submitting thread", nested_collect);
    ok("collect_written_in runs on the submitting thread, inside nvn_submit_q");
    /* the ranges published: the next submit's capture takes the pages the game scanned and sent with it */
    vk->nvn_submit_q(&magic, 1, 99);
    vk->nvn_submit_q(&magic, 1, 96);
    ok("a submit's capture takes the pages the game sent with it, asking nothing; a capture of fewer ranges too");
    /* every op and callback has its name at its own index (the calls-made lines name them) */
    for (int i = 0; i < RP_OPS; i++) CHECK(rp_op_names[i] != NULL, "op %d has no name", i);
    for (int i = 0; i < RP_CBS; i++) CHECK(rp_cb_names[i] != NULL, "callback %d has no name", i);
    CHECK(!strcmp(rp_op_names[RP_OP_PAGES], "pages") && !strcmp(rp_op_names[RP_OP_NVN_INVALIDATE], "nvn_invalidate") &&
          !strcmp(rp_cb_names[RP_CB_COLLECT_WRITTEN_IN], "collect_written_in"), "the names at their ops");
    ok("each op's and callback's name at its own index");

    /* three deep: nvn_present -> ui_present (here) -> startup_view (there) */
    t_in_call = 1;
    vk->nvn_present(NULL, NULL);
    t_in_call = 0;
    CHECK(ui_nested_ok, "startup_view inside ui_present inside nvn_present");
    ok("three deep: nvn_present -> ui_present -> startup_view");

    /* S: fence after the call that moved it; replayed from the publisher; nvn_wait answered from them */
    sig(MAGIC_FENCE, 500);
    CHECK(vk->nvn_fence() == 500 && vk->nvn_pushed() == 500, "fence %llu after the call", (unsigned long long)vk->nvn_fence());
    sig(MAGIC_REPLAYED, 480);
    for (int i = 0; i < 500 && vk->nvn_replayed() != 480; i++) usleep(1000);
    CHECK(vk->nvn_replayed() == 480, "replayed %llu", (unsigned long long)vk->nvn_replayed());
    CHECK(vk->nvn_wait(470, 0) == 1, "a wait for a fence replayed");
    CHECK(vk->nvn_wait(490, 0) == 0, "a wait for a fence not replayed");
    CHECK(vk->nvn_wait(1, 5) == 1, "an old fence");
    sig(MAGIC_FENCE + 1, 0);   /* (the fake says how many waits reached it: one) */
    ok("the S counters: fence after a call, replayed published, nvn_wait asked only when it must");

    /* maps_generation is published before each call */
    maps_gen = 9;
    sig(MAGIC_FENCE + 2, 9);
    ok("maps_generation published before a call");

    /* function pointers as tickets */
    shot_done_called = 0;
    char want[400], got[16] = "";
    snprintf(want, sizeof want, "%s/asked/x.png", spool_dir);
    CHECK(vk->shot(want, 3, shot_done, (void *)&shot_done) == 1, "shot");
    for (int i = 0; i < 1000 && !__atomic_load_n(&shot_done_called, __ATOMIC_ACQUIRE); i++) usleep(1000);
    CHECK(shot_done_called, "shot's done never came");
    FILE *sf = fopen(want, "rb");
    CHECK(sf && fread(got, 1, 9, sf) == 9 && !memcmp(got, "PNG-BYTES", 9), "the shot's picture written where asked");
    if (sf) fclose(sf);
    t_in_call = 1;
    CHECK(vk->output_trial_publish(5, trial_apply, &applied) == 5, "output_trial_publish");
    t_in_call = 0;
    CHECK(applied == 1 && applied_gen == 77, "apply: %d, generation %llu", applied, (unsigned long long)applied_gen);
    ok("shot's done and the trial's apply cross as tickets, apply nested on the caller");

    /* texels: by address in the guest window, by copy from elsewhere */
    nvn_tex *tex = (nvn_tex *)guest_alloc(sizeof(nvn_tex));
    memset(tex, 0, sizeof *tex);
    NVNcopyRegion *reg = (NVNcopyRegion *)guest_alloc(sizeof *reg);
    *reg = (NVNcopyRegion){0, 0, 0, 4, 2, 1};
    uint8_t *gsrc = (uint8_t *)guest_alloc(64);
    conf_fill(gsrc, 32, 11);
    vk->nvn_write_texels(tex, 0, 0, reg, gsrc, 16, 0);
    uint8_t *hsrc = (uint8_t *)malloc(32);
    conf_fill(hsrc, 32, 11);
    vk->nvn_write_texels(tex, 1, 0, reg, hsrc, 16, 0);
    free(hsrc);
    uint8_t *gdst = (uint8_t *)guest_alloc(64);
    memset(gdst, 0, 64);
    vk->nvn_read_texels(tex, 0, 0, reg, gdst, 16, 0);
    CHECK(conf_same(gdst, 32, 12), "read_texels wrote the guest buffer");
    ok("texels by address (read and write) and by copy");

    /* blob in: a renderer action with its key */
    LsRendererAction act = {.size = sizeof act, .kind = 3, .value = -4, .key = "dlss"};
    CHECK(vk->renderer_action(&act) == 1, "renderer_action");
    ok("renderer_action's key rebuilt");

    /* the CPU texture decoder, in the renderer's process: 300 KB in, 256 KB out */
    uint8_t *tdata = (uint8_t *)malloc(300000), *rgba = (uint8_t *)malloc(256 * 256 * 4);
    conf_fill(tdata, 300000, 13);
    CHECK(rp_game_texture_decode(0x0b01, 256, 256, 4, tdata, 300000, rgba) == 1 && conf_same(rgba, 256 * 256 * 4, 14),
          "texture_decode's picture");
    CHECK(rp_game_texture_decode(0x0b01, 16, 16, 4, tdata, 3, rgba) == -1, "texture_decode's refusal");
    CHECK(rp_game_texture_decode(0x0b01, 20000, 16, 4, tdata, 3, rgba) == -1, "a side past 16384");
    free(tdata), free(rgba);
    ok("mkwvk_texture_decode by a call, its pixels back");

    /* ---- the window's close, a one-way call queued before it: the close crosses with it and is honoured after it ---- */
    vk->nvn_event_signal(MAGIC_FENCE + 43, 1);   /* (no flush: it rides on the close) */
    const uint64_t closes0 = rpx_counts[RP_OP_CLOSE_ASKED];
    rp_game_close_asked();
    CHECK(rpx_counts[RP_OP_CLOSE_ASKED] == closes0 + 1, "close_asked never called");
    sig(MAGIC_FENCE + 44, 1);
    ok("mkwvk_close_asked crosses with the one-way calls queued before it");

    /* ---- a call refused before its batch ran: the batch dropped, its number passed, the next call waits for nothing ---- */
    for (int how = 0; how < 2; how++) {   /* (refused by the transport: GET has no room; by the call's own check) */
        vk->nvn_event_signal(MAGIC_FENCE + 45, 1);   /* (queued, not flushed) */
        rp_wr b;
        rp_wr_init(&b);
        uint64_t newest = 0;
        const uint64_t seq = rpx_take_batch(rp_g_ep, &b, &newest);
        CHECK(seq != 0 && b.len > 0, "no batch queued (%d)", how);
        rp_msg m, rep;
        memset(&m, 0, sizeof m), memset(&rep, 0, sizeof rep);
        static uint8_t rbuf[RP_SLOT_PAYLOAD];
        m.op = how ? RP_OP_NVN_INVALIDATE_QUICK : RP_OP_GET;
        m.arg[0] = RP_REQ_INLINE, m.arg[6] = b.len, m.arg[7] = seq;
        rp_wr_alloc(&b, 0, 64);
        if (how) rp_wr_u64(&b, 1);   /* (too short for its arguments) */
        m.data = b.p, m.len = (uint32_t)b.len;
        rep.data = rbuf, rep.cap = sizeof rbuf;
        const int r = rp_call(rp_g_ep, &m, &rep);
        CHECK(!r && rep.status == RP_E_CHECK, "the carrying call not refused (%d): %d %d", how, r, (int)rep.status);
        rp_wr_free(&b);
        const int64_t t0 = rpr_now_ns();
        sig(MAGIC_FENCE + 46, (uint32_t)how);   /* (rides on the next batch, which waits for the dropped one's number) */
        const int64_t took = rpr_now_ns() - t0;
        CHECK(took < 1000000000ll, "the call after a refused batch waited %lld ms (%d)", (long long)(took / 1000000), how);
    }
    ok("a refused call's one-way calls are dropped, and the calls after it go on at once");

    /* ---- hostile payloads: refused before any renderer code runs ---- */
    rp_wr w;
    rp_wr_init(&w);
    rp_wr_u64(&w, 1), rp_wr_u64(&w, 0x1000);   /* (an address in no shared memory) */
    rp_wr_u64(&w, 0);
    CHECK(raw(RP_OP_NVN_PRESENT, &w, 0, 0) == RP_E_CHECK, "an address outside");
    rp_wr_free(&w), rp_wr_init(&w);
    rp_wr_u64(&w, 1), rp_wr_u64(&w, (uint64_t)(uintptr_t)(GUEST + GUEST_SIZE - 8));   /* (its end past the window) */
    rp_wr_u64(&w, 0);
    CHECK(raw(RP_OP_NVN_PRESENT, &w, 0, 0) == RP_E_CHECK, "an address running past the window");
    rp_wr_free(&w), rp_wr_init(&w);
    rp_wr_u64(&w, 1), rp_wr_bytes(&w, "abc", 3), rp_wr_bytes(&w, calloc(1, sizeof(LsEffectStatus)), sizeof(LsEffectStatus));
    CHECK(raw(RP_OP_RENDERER_EFFECTS, &w, 0, 0) == RP_E_CHECK, "a string without its NUL");
    rp_wr_free(&w), rp_wr_init(&w);
    rp_wr_u64(&w, 5), rp_wr_u64(&w, 1), rp_wr_u64(&w, 0), rp_wr_u64(&w, 0), rp_wr_u64(&w, 0);   /* (5 recordings, 3 offsets) */
    CHECK(raw(RP_OP_NVN_SUBMIT_Q, &w, 0, 0) == RP_E_CHECK, "a count larger than its array");
    rp_wr_free(&w), rp_wr_init(&w);
    rp_wr_u64(&w, 1ull << 40), rp_wr_u64(&w, 1), rp_wr_u64(&w, 0);   /* (a count no allocation can hold: refused, not tried) */
    CHECK(raw(RP_OP_NVN_SUBMIT_Q, &w, 0, 0) == RP_E_CHECK, "a submit of 2^40 recordings");
    rp_wr_free(&w), rp_wr_init(&w);
    rp_wr_u64(&w, 1), rp_wr_u64(&w, 2), rp_wr_u64(&w, 3);
    CHECK(raw(RP_OP_NVN_INVALIDATE_QUICK, &w, 0, 0) == RP_E_CHECK, "trailing bytes");
    rp_wr_free(&w), rp_wr_init(&w);
    rpb_write_LsRendererAction(&w, &act);
    {   /* (the key's region moved onto the struct itself) */
        uint64_t v = 1;
        memcpy(w.p + 16 + offsetof(LsRendererAction, key), &v, 8);
    }
    CHECK(raw(RP_OP_RENDERER_ACTION, &w, 0, 0) == RP_E_CHECK, "a blob whose region overlaps its struct");
    rp_wr_free(&w), rp_wr_init(&w);
    {
        rp_wr b;
        rp_wr_init(&b);
        rpb_write_LsRendererAction(&b, &act);
        rp_wr_bytes(&w, b.p + 16, b.len - 16 - 2);   /* (cut: the key's NUL gone) */
        rp_wr_free(&b);
    }
    CHECK(raw(RP_OP_RENDERER_ACTION, &w, 0, 0) == RP_E_CHECK, "a blob cut short");
    rp_wr_free(&w), rp_wr_init(&w);
    for (int i = 0; i < INIT_WORDS; i++) rp_wr_u64(&w, i == INIT_VERSION ? MKWVK_API_VERSION : i == INIT_GUEST ? (uint64_t)(uintptr_t)GUEST : 4096);
    CHECK(raw(RP_OP_INIT, &w, 0, 0) == RP_E_CHECK, "a second start");
    CHECK(raw(9999, NULL, 0, 0) == RP_E_OP, "an unknown op");
    CHECK(raw(RP_OP_DESCRIBE, NULL, RP_REQ_STAGED, 100) == RP_E_CHECK, "a staged request never put");
    CHECK(raw(RP_OP_DESCRIBE, NULL, 7, 0) == RP_E_CHECK, "a request of no kind");
    rp_wr_free(&w);
    CHECK(vk->describe() && !strcmp(vk->describe(), "r1002"), "a call after the refusals");
    ok("hostile payloads refused, the renderer still serving");

    /* one-way calls: queued, sent before the next call from any thread, in order */
    vk->option_set(77777, 5);   /* (posted: the renderer sees it before the next call) */
    pthread_t other;
    static char seen[32];
    pthread_create(&other, NULL, describe_thread, seen);
    pthread_join(other, NULL);
    CHECK(!strcmp(seen, "seen 5"), "a call from another thread came before the one-way call it follows: %s", seen);
    /* a batch with one bad entry runs none of it */
    rp_wr_init(&w);
    {
        rp_wr e;
        rp_wr_init(&e);
        rp_wr_u64(&e, (uint64_t)99999), rp_wr_u64(&e, 1);   /* (option_set's words: id, value) */
        rp_wr_u64(&w, RP_OP_OPTION_SET), rp_wr_bytes(&w, e.p, e.len);
        rp_wr_u64(&w, RP_OP_NVN_TEXTURE_CREATED), rp_wr_bytes(&w, "\x07", 1);   /* (no shared struct there) */
        rp_wr_free(&e);
    }
    CHECK(raw(RP_OP_BATCH, &w, 0, 0) == RP_E_CHECK, "a batch with a bad entry");
    rp_wr_free(&w), rp_wr_init(&w);
    rp_wr_u64(&w, RP_OP_DESCRIBE), rp_wr_bytes(&w, "", 0);   /* (a call that is no one-way call) */
    CHECK(raw(RP_OP_BATCH, &w, 0, 0) == RP_E_CHECK, "a batch with a two-way call");
    rp_wr_free(&w);
    CHECK(vk->describe() && strcmp(vk->describe(), "ran 99999") != 0, "the refused batch's first entry ran");
    ok("one-way calls: in order before the next call from any thread; a batch refused whole");

    /* take_key_press: from the state page */
    rp_game_note_key(0x41, MKW_VK_KEY_PRESS_BRIDGE);
    rp_game_note_key(0x42, MKW_VK_KEY_PRESS_OWN);
    sig(MAGIC_FENCE + 3, 0);   /* (the fake takes them and checks) */
    ok("key presses through the state page");

    /* renderer_status and capabilities: the first asks cross, then they are read where the renderer publishes them */
    {
        LsRendererStatus st;
        LsCapabilities caps;
        CHECK(vk->renderer_status(&st) == 1 && st.memory_tier == 4, "renderer_status asked");
        CHECK(vk->capabilities(&caps) == 1 && caps.vram_mb == 24576, "capabilities asked");
        const struct timespec t = {0, 30000000};
        nanosleep(&t, NULL);   /* (the publisher's: every 1 and 10 ms) */
        const uint64_t a0 = rpx_counts[RP_OP_RENDERER_STATUS], b0 = rpx_counts[RP_OP_CAPABILITIES];
        for (int i = 0; i < 100; i++) {
            memset(&st, 0, sizeof st), memset(&caps, 0, sizeof caps);
            CHECK(vk->renderer_status(&st) == 1 && st.memory_tier == 4, "renderer_status published");
            CHECK(vk->capabilities(&caps) == 1 && caps.vram_mb == 24576 && caps.generation == 77, "capabilities published");
        }
        CHECK(rpx_counts[RP_OP_RENDERER_STATUS] == a0 && rpx_counts[RP_OP_CAPABILITIES] == b0,
              "published values still crossed: %llu, %llu", (unsigned long long)(rpx_counts[RP_OP_RENDERER_STATUS] - a0),
              (unsigned long long)(rpx_counts[RP_OP_CAPABILITIES] - b0));
    }
    ok("renderer_status and capabilities read in place once published");

    /* startup_view and jitter_sample: the same, once asked */
    {
        LsStartupView v;
        MkwVkJitter j;
        memset(&j, 0, sizeof j);
        vk->jitter_sample(&j);
        CHECK(j.width == 1920 && j.phases == 16, "jitter_sample asked");
        CHECK(vk->startup_view(&v) == 1 && v.on == 1, "startup_view asked");
        const struct timespec t = {0, 30000000};
        nanosleep(&t, NULL);
        const uint64_t j0 = rpx_counts[RP_OP_JITTER_SAMPLE], v0 = rpx_counts[RP_OP_STARTUP_VIEW];
        for (int i = 0; i < 100; i++) {
            memset(&j, 0, sizeof j), memset(&v, 0, sizeof v);
            vk->jitter_sample(&j);
            CHECK(j.width == 1920 && j.height == 1080 && j.phases == 16, "jitter_sample published");
            CHECK(vk->startup_view(&v) == 1 && v.on == 1 && !strcmp(v.title, "Preparing"), "startup_view published");
        }
        CHECK(rpx_counts[RP_OP_JITTER_SAMPLE] == j0 && rpx_counts[RP_OP_STARTUP_VIEW] == v0,
              "published values still crossed: %llu, %llu", (unsigned long long)(rpx_counts[RP_OP_JITTER_SAMPLE] - j0),
              (unsigned long long)(rpx_counts[RP_OP_STARTUP_VIEW] - v0));
    }
    ok("startup_view and jitter_sample read in place once published");

    /* invalidate_quick answered here: from the game's own textures' storage and the renderer's marks' copies */
    {
        const uint64_t a = 0x2000000, b = 0x3000000, c = 0x3800000, d = 0x3c00000;   /* (guest = GPU below 512 GB) */
        int asked = 0;
        CHECK(vk->nvn_invalidate_quick(a, 64) == 1 && vk->nvn_invalidate_quick(a, 0) == 1, "nothing there: here");
        nvn_tex *tx = (nvn_tex *)guest_alloc(sizeof *tx);
        memset(tx, 0, sizeof *tx);
        tx->gpu = a, tx->L.size = 0x3000;
        vk->nvn_texture_created(tx);
        CHECK(vk->nvn_invalidate_quick(a + 0x2000, 16) == 0, "a live texture's storage: the slow way, said here");
        CHECK(vk->nvn_invalidate_quick(a + 0x3000, 16) == 1, "past the texture's storage: here");
        vk->nvn_texture_released(tx);
        CHECK(vk->nvn_invalidate_quick(a + 0x2000, 16) == 1, "the texture released: here again");
        sig(MAGIC_FENCE + 10, (uint32_t)(b >> 12));   /* (a texture the GPU wrote listed) */
        sig(MAGIC_FENCE + 11, (uint32_t)(c >> 12));   /* (a page written back) */
        sig(MAGIC_FENCE + 12, (uint32_t)(d >> 12));   /* (a followed binding) */
        CHECK(vk->nvn_invalidate_quick(b + 8, 8) == 0, "a GPU-written texture's page: the slow way, said here");
        CHECK(vk->nvn_invalidate_quick(c - 4, 8) == 0, "a range reaching a written-back page: the slow way, said here");
        CHECK(vk->nvn_invalidate_quick(d + 4095, 1) == 0, "a followed binding's page: the slow way, said here");
        CHECK(vk->nvn_invalidate_quick(c + 4096, 8) == 1, "the page after: here");
        CHECK(vk->nvn_invalidate_quick(1ull << 40, 8) == 0, "past 512 GB: the slow way, said here");
        sig(MAGIC_FENCE + 13, 0);   /* (the renderer withdraws it: RX_VK_INVALIDATE_QUICK=0, logs) */
        CHECK(vk->nvn_invalidate_quick(a, 64) == 0, "not allowed: asked"); asked++;
        sig(MAGIC_FENCE + 13, 1);
        sig(MAGIC_FENCE + 14, (uint32_t)asked);
        ok("invalidate_quick answered in the game, both ways; asked only with the marks withdrawn");
    }
    /* the slow invalidate answered here where the renderer would do nothing but note it (rp_inval.h) */
    {
        const uint64_t e = 0x3900000, f = 0x3a00000, tx = 0x2400000, b = 0x3000000;
        sig(MAGIC_FENCE + 11, (uint32_t)(e >> 12));   /* (e and f written back, e followed) */
        sig(MAGIC_FENCE + 11, (uint32_t)(f >> 12));
        sig(MAGIC_FENCE + 12, (uint32_t)(e >> 12));
        sig(MAGIC_FENCE + 22, (uint32_t)(e >> 12));   /* (e's newest write-back 100; f not in the table) */
        sig(MAGIC_FENCE + 20, 200);
        sig(MAGIC_FENCE + 21, 0);
        int asked = 0;
        vk->nvn_invalidate(e + 8, 64);   /* (done, nothing stopped: here, its two notes) */
        vk->nvn_invalidate(f, 16), asked++;   /* (a page the table does not hold) */
        sig(MAGIC_FENCE + 20, 50);
        vk->nvn_invalidate(e, 16), asked++;   /* (its write-back not done) */
        sig(MAGIC_FENCE + 20, 200);
        sig(MAGIC_FENCE + 21, 1);
        vk->nvn_invalidate(e, 16), asked++;   /* (a queue stopped: the catch-up is the renderer's) */
        nvn_tex *t = (nvn_tex *)guest_alloc(sizeof *t);
        memset(t, 0, sizeof *t);
        t->gpu = tx, t->L.size = 0x2000;
        vk->nvn_texture_created(t);
        vk->nvn_invalidate(tx, 16), asked++;   /* (a texture's storage, a queue stopped) */
        sig(MAGIC_FENCE + 21, 0);
        vk->nvn_invalidate(tx, 16);   /* (none stopped: here, no note: nothing written back, nothing followed) */
        vk->nvn_texture_released(t);
        vk->nvn_invalidate(b + 8, 8), asked++;   /* (a texture the GPU wrote) */
        sig(MAGIC_FENCE + 24, 0);
        /* the render thread's replay: behind is a job handed over and not done too; a page written back is answered
           whatever is behind (it forces nothing there), a texture's storage only once the replay is not behind */
        sig(MAGIC_FENCE + 29, RP_INV_OK | RP_INV_ASYNC);
        sig(MAGIC_FENCE + 30, 5);
        sig(MAGIC_FENCE + 31, 4);
        vk->nvn_invalidate(e + 8, 64);   /* (done: here, though a job is behind) */
        sig(MAGIC_FENCE + 21, 1);
        vk->nvn_invalidate(e + 8, 64);   /* (and with a queue stopped too: the render thread settles nothing for it) */
        sig(MAGIC_FENCE + 21, 0);
        vk->nvn_texture_created(t);
        vk->nvn_invalidate(tx, 16), asked++;   /* (a texture's storage, a job not done: the renderer waits for it) */
        sig(MAGIC_FENCE + 31, 5);
        vk->nvn_invalidate(tx, 16);   /* (caught up: here) */
        vk->nvn_texture_released(t);
        sig(MAGIC_FENCE + 20, 50);
        vk->nvn_invalidate(e + 8, 64), asked++;   /* (its write-back not done: waited for) */
        sig(MAGIC_FENCE + 20, 200);
        sig(MAGIC_FENCE + 29, RP_INV_OK);
        sig(MAGIC_FENCE + 32, 2);   /* (the render thread's two answers' notes, then none) */
        sig(MAGIC_FENCE + 25, (uint32_t)asked);
        ok("the slow invalidate answered in the game where nothing is to be done, its notes left; asked otherwise");
        /* two threads invalidating while the renderer takes the notes: every note, each thread's in its order */
        sig(MAGIC_FENCE + 26, 0);
        const uint64_t asked0 = inv_asked_n;
        pthread_t th[2];
        static const int which[2] = {0, 1};
        for (int i = 0; i < 2; i++) pthread_create(&th[i], NULL, race_invalidates, (void *)&which[i]);
        for (int i = 0; i < 2; i++) pthread_join(th[i], NULL);
        sig(MAGIC_FENCE + 27, (uint32_t)(2 * RACE_N - (inv_asked_n - asked0)));
        sig(MAGIC_FENCE + 28, 0);
        ok("the notes of two threads all taken, in each thread's order, a hostile head refused");
        /* nvn_fence_q read where the renderer stores it; nvn_event_signal one-way with nothing stopped */
        sig(MAGIC_FENCE + 33, 0);   /* (renderer: fence_mode 2, fence_now 40, queue 7 at 33) */
        const uint64_t f0 = rpx_counts[RP_OP_NVN_FENCE_Q];
        CHECK(vk->nvn_fence_q(7) == 33 && vk->nvn_fence_q(8) == 40 && vk->nvn_fence_q(0) == 40, "fence_q in place");
        CHECK(rpx_counts[RP_OP_NVN_FENCE_Q] == f0, "fence_q crossed %llu times", (unsigned long long)(rpx_counts[RP_OP_NVN_FENCE_Q] - f0));
        sig(MAGIC_FENCE + 34, 0);   /* (renderer: fence_mode 0) */
        vk->nvn_fence_q(7);
        CHECK(rpx_counts[RP_OP_NVN_FENCE_Q] == f0 + 1, "fence_q with mode 0 asks");
        const uint64_t e0 = rpx_counts[RP_OP_NVN_EVENT_SIGNAL];
        vk->nvn_event_signal(MAGIC_FENCE + 35, 1);   /* (nothing stopped: one-way, not yet there) */
        CHECK(rpx_counts[RP_OP_NVN_EVENT_SIGNAL] == e0, "an event signal with nothing stopped crossed");
        (void)vk->nvn_wait(1ull << 40, 0);   /* (any call carries it, before itself) */
        sig(MAGIC_FENCE + 36, 1);   /* (renderer: it arrived, before this) */
        sig(MAGIC_FENCE + 21, 1);   /* (a queue stopped) */
        const uint64_t e1 = rpx_counts[RP_OP_NVN_EVENT_SIGNAL];
        vk->nvn_event_signal(MAGIC_FENCE + 37, 1);
        CHECK(rpx_counts[RP_OP_NVN_EVENT_SIGNAL] == e1 + 1, "an event signal with a queue stopped did not cross");
        sig(MAGIC_FENCE + 21, 0);
        ok("fence_q in place; an event signal one-way with nothing stopped, delivered before the next call");
        /* the write marks shared: the renderer collects, captures and marks again in place, asking the game nothing */
        rp_game_ranges_fn = h_ranges;
        g_ranges_gen = 0;
        ends_mode = 1;
        /* (the shared marks: pages 0x1000 up to the window's last, which is a partial page's, the game's own) */
        __atomic_store_n(&g_state->dirty_delta, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->dirty_lo, 0x1000, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->dirty_hi, (GUEST_SIZE >> 12) - 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_state->dirty_shared, 1, __ATOMIC_RELEASE);
        uint8_t *m = test_arena + RP_DIRTY_OFF;
        __atomic_store_n(&m[0x2005], 1, __ATOMIC_RELEASE);   /* (in the first range) */
        __atomic_store_n(&m[0x20ff], 1, __ATOMIC_RELEASE);
        __atomic_store_n(&m[0x2200], 1, __ATOMIC_RELEASE);   /* (outside every range: left) */
        __atomic_store_n(&m[GUEST_SIZE >> 12], 1, __ATOMIC_RELEASE);   /* (past the window: left) */
        sig(MAGIC_FENCE + 40, 0);   /* (the renderer: collect, mark one again, capture it) */
        CHECK(!m[0x2005] && !m[0x20ff] && m[0x2200] && m[GUEST_SIZE >> 12], "the shared marks after the renderer's collection");
        m[0x2200] = 0, m[GUEST_SIZE >> 12] = 0;
        pthread_t wr;
        pthread_create(&wr, NULL, dirty_writer, NULL);
        sig(MAGIC_FENCE + 41, 0);   /* (the renderer collects and marks again while the thread writes and marks) */
        pthread_join(wr, NULL);
        CHECK(ends_asked >= 2, "the end page's range asked %d times", ends_asked);
        __atomic_store_n(&g_state->dirty_shared, 0, __ATOMIC_RELEASE);
        rp_game_ranges_fn = NULL;
        ends_mode = 0;
        ok("the write marks shared: collected, marked again and captured by the renderer in place, nothing asked");
    }
    return failures ? 1 : 0;
}

/* =================================================================================================================== */
/* the renderer's process: a fake renderer */

static const MkwVkHost *rhost;
static MkwVkRenderer rvk;
static uint64_t r_fence, r_replayed, r_waits;

static int r_fake_started;   /* (the renderer's counters are asked only once its start said yes: NVIDIA's faulted before) */
static uint64_t f_fence(void) {
    if (!r_fake_started) fail("nvn_fence asked before the renderer's start");
    return r_fence;
}
static uint64_t f_replayed(void) {
    if (!r_fake_started) fail("nvn_replayed asked before the renderer's start");
    return r_replayed;
}
static int f_wait(uint64_t fence, uint64_t timeout) {
    (void)timeout;
    r_waits++;
    return fence <= r_replayed;
}
static int option_77777 = -1, option_99999;
static void f_option_set(int id, int value) {
    if (id == 77777) option_77777 = value;
    else if (id == 99999) option_99999 = 1;
    else fake_option_set(id, value);
}
static const char *f_describe(void) {
    static char s[32];
    if (option_99999) return "ran 99999";
    if (option_77777 >= 0) return snprintf(s, sizeof s, "seen %d", option_77777), s;
    return fake_describe();
}
/* invalidate_quick's marks' copies, as longshot_vk's mkwvk_marks_mirror takes them; set by the game's asking (magic events) */
static uint64_t *mirror_wb, *mirror_followed, *mirror_vw;
/* (the slow invalidate: rp_inval.h) */
static rp_inval *r_inv;
static int inval_asked;
static int f_inval_share(void *region, uint64_t bytes) {
    if (bytes < sizeof(rp_inval)) return 0;
    r_inv = (rp_inval *)region;
    __atomic_store_n(&r_inv->ok, 1, __ATOMIC_RELEASE);
    return 1;
}
static void f_invalidate(uint64_t gpu, uint64_t size) { (void)gpu, (void)size; inval_asked++; }
typedef struct { uint64_t g[8192]; uint32_t z[8192], k[8192]; int n; } took_notes;
static void note_took(void *ctx, uint64_t guest, uint32_t size, uint32_t kind) {
    took_notes *t = (took_notes *)ctx;
    if (t->n < 8192) t->g[t->n] = guest, t->z[t->n] = size, t->k[t->n] = kind, t->n++;
}
static took_notes race_took;
static volatile int race_stop;
static void *race_drain(void *a) {   /* (the renderer's taker, as memory_inv_drain, while the game's threads note) */
    (void)a;
    while (!__atomic_load_n(&race_stop, __ATOMIC_ACQUIRE) || r_inv->note_tail != r_inv->note_head)
        rp_inv_note_take(r_inv, note_took, &race_took);
    return NULL;
}
static pthread_t race_thread;
static int quick_asked;
static int f_quick(uint64_t gpu, uint64_t size) { (void)gpu, (void)size; quick_asked++; return 0; }
static int close_signalled, closes, close_after_signal, dropped_ran;
static void f_close_asked(void) { closes++, close_after_signal += close_signalled; }
static void f_event_signal(uint64_t gpu, uint32_t value) {
    if (gpu == MAGIC_FENCE + 43) { close_signalled = (int)value; return; }
    if (gpu == MAGIC_FENCE + 45) { dropped_ran++; return; }
    if (gpu == MAGIC_FENCE + 46) { CHECK(dropped_ran == 0, "a refused call's one-way calls ran (%d)", dropped_ran); return; }
    if (gpu == MAGIC_FENCE + 44) {
        CHECK(closes == 1 && close_after_signal == 1, "the close reached the renderer %d times (%d after the one-way call)",
              closes, close_after_signal);
        return;
    }
    /* (the marks' copies set as the renderer's own marks set them: a page's bit; and the renderer's quick_local) */
    if (gpu == MAGIC_FENCE + 10) { __atomic_fetch_or(&mirror_vw[value / 64], 1ull << (value % 64), __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 11) { __atomic_fetch_or(&mirror_wb[value / 64], 1ull << (value % 64), __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 12) { __atomic_fetch_or(&mirror_followed[value / 64], 1ull << (value % 64), __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 13) { __atomic_store_n(&r_state->quick_local, (uint64_t)value, __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 20) { __atomic_store_n(&r_inv->completed, value, __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 21) { __atomic_store_n(&r_inv->blocked, value, __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 22) { rp_inv_wb_set(r_inv, value, 100); return; }
    if (gpu == MAGIC_FENCE + 40) {
        const uint64_t c0 = rpx_counts[RP_CB_COLLECT_WRITTEN] + rpx_counts[RP_CB_COLLECT_WRITTEN_IN] + rpx_counts[RP_CB_MARK_WRITTEN];
        uint32_t *pg = NULL;
        const int64_t n = rhost->collect_written(&pg);
        /* (the two in place; the window's last page, a partial page's mark, asked of the game: one call) */
        CHECK(n == 3 && pg[0] == 0x2005 && pg[1] == 0x20ff && pg[2] == (GUEST_SIZE >> 12) - 1, "the shared collection: %lld",
              (long long)n);
        const uint64_t c1 = rpx_counts[RP_CB_COLLECT_WRITTEN] + rpx_counts[RP_CB_COLLECT_WRITTEN_IN] + rpx_counts[RP_CB_MARK_WRITTEN];
        CHECK(c1 == c0 + 1, "the shared collection crossed %llu times, not once (for the end page)", (unsigned long long)(c1 - c0));
        rhost->free_pages(pg);
        const uint32_t again = 0x2005;
        rhost->mark_written(&again, 1);   /* (written after its capture: the next capture takes it) */
        rhost->mark_written(NULL, 0);
        const uint64_t r1[1][2] = {{0x2000000, 0x2010000}};
        pg = NULL;
        CHECK(rhost->collect_written_in(r1, 1, &pg) == 1 && pg[0] == 0x2005, "the shared capture takes the page marked again");
        rhost->free_pages(pg);
        CHECK(rpx_counts[RP_CB_COLLECT_WRITTEN] + rpx_counts[RP_CB_COLLECT_WRITTEN_IN] + rpx_counts[RP_CB_MARK_WRITTEN] == c1,
              "the shared marks: the game was asked for a range inside them");
        /* (a capture's range touching the end page: the end asked, the rest in place) */
        const uint64_t r2[1][2] = {{GUEST_SIZE - 0x3000, GUEST_SIZE}};
        pg = NULL;
        const uint64_t in0 = rpx_counts[RP_CB_COLLECT_WRITTEN_IN];
        CHECK(rhost->collect_written_in(r2, 1, &pg) == 1 && pg[0] == (GUEST_SIZE >> 12) - 1 &&
                  rpx_counts[RP_CB_COLLECT_WRITTEN_IN] == in0 + 1,
              "a capture touching the end page: its end asked once, the rest in place");
        rhost->free_pages(pg);
        return;
    }
    if (gpu == MAGIC_FENCE + 41) {   /* (the race above: no mark lost) */
        static uint32_t last[RACE_PAGES];
        memset(last, 0, sizeof last);
        uint64_t takes = 0, again = 0;
        int done = 0;
        for (int rounds = 0; rounds < 2000000; rounds++) {
            if (!done) done = __atomic_load_n((const uint32_t *)(const void *)(GUEST + RACE_DONE_AT), __ATOMIC_ACQUIRE) != 0;
            uint32_t *pg = NULL;
            const int64_t n = rhost->collect_written(&pg);
            for (int64_t i = 0; i < n; i++) {
                const uint32_t k = pg[i] - 0x2000;
                if (k >= RACE_PAGES) continue;
                const uint32_t e = __atomic_load_n((const uint32_t *)(const void *)(GUEST + ((uint64_t)pg[i] << 12)), __ATOMIC_RELAXED);
                if (e > last[k]) last[k] = e;
                takes++;
                if ((takes % 7) == 0) rhost->mark_written(&pg[i], 1), again++;   /* (written after its capture) */
            }
            rhost->mark_written(NULL, 0);
            rhost->free_pages(pg);
            if (done && n == 0) break;   /* (the writer ended before this pass began, and nothing was left) */
        }
        uint32_t lost = 0, first = 0;
        for (uint32_t k = 0; k < RACE_PAGES; k++)
            if (last[k] != RACE_ROUNDS) lost += 1, first = first ? first : k + 1;
        CHECK(done && !lost, "the shared marks' race: %u of %u pages never read at their last round (first page %#x at round %u); "
              "%llu taken, %llu marked again", lost, RACE_PAGES, first ? 0x2000 + first - 1 : 0, first ? last[first - 1] : 0,
              (unsigned long long)takes, (unsigned long long)again);
        return;
    }
    if (gpu == MAGIC_FENCE + 33) {
        __atomic_store_n(&r_inv->fence_now, 40, __ATOMIC_RELEASE);
        rp_inv_fq_set(r_inv, 7, 33);
        __atomic_store_n(&r_inv->fence_mode, 2, __ATOMIC_RELEASE);
        return;
    }
    if (gpu == MAGIC_FENCE + 34) { __atomic_store_n(&r_inv->fence_mode, 0, __ATOMIC_RELEASE); return; }
    static int ev35;
    if (gpu == MAGIC_FENCE + 35) { ev35 = 1; return; }
    if (gpu == MAGIC_FENCE + 36) { CHECK(ev35, "the one-way event signal had not arrived before the next call"); return; }
    if (gpu == MAGIC_FENCE + 37) return;
    if (gpu == MAGIC_FENCE + 29) { __atomic_store_n(&r_inv->ok, value, __ATOMIC_RELEASE); return; }   /* (RP_INV_*) */
    if (gpu == MAGIC_FENCE + 30) { __atomic_store_n(&r_inv->q_handed, value, __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 31) { __atomic_store_n(&r_inv->q_done, value, __ATOMIC_RELEASE); return; }
    if (gpu == MAGIC_FENCE + 24) {   /* (the notes the game left: one, the local invalidate's, read and readback) */
        static took_notes t;
        t.n = 0;
        rp_inv_note_take(r_inv, note_took, &t);
        CHECK(t.n == 1 && t.g[0] == 0x3900008 && t.z[0] == 64 && t.k[0] == (RP_INV_NOTE_READ | RP_INV_NOTE_READBACK),
              "the game's notes: %d, the first %#llx +%u kind %u", t.n, (unsigned long long)t.g[0], t.z[0], t.k[0]);
        return;
    }
    if (gpu == MAGIC_FENCE + 32) {   /* (as +24, `value` notes, each the read and readback of e + 8) */
        static took_notes t;
        t.n = 0;
        rp_inv_note_take(r_inv, note_took, &t);
        int same = t.n == (int)value;
        for (int i = 0; i < t.n; i++) same &= t.g[i] == 0x3900008 && t.k[i] == (RP_INV_NOTE_READ | RP_INV_NOTE_READBACK);
        CHECK(same, "the render thread's notes: %d of %u", t.n, value);
        return;
    }
    if (gpu == MAGIC_FENCE + 25) { CHECK((int)value == inval_asked, "invalidate reached the renderer %d times, not %u", inval_asked, value); return; }
    if (gpu == MAGIC_FENCE + 26) { race_took.n = 0, race_stop = 0; pthread_create(&race_thread, NULL, race_drain, NULL); return; }
    if (gpu == MAGIC_FENCE + 27) {   /* (all the notes, each thread's in its order) */
        __atomic_store_n(&race_stop, 1, __ATOMIC_RELEASE);
        pthread_join(race_thread, NULL);
        uint64_t last[2] = {0, 0};
        int order = 1;
        for (int i = 0; i < race_took.n; i++) {
            const int th = (int)(race_took.g[i] & 1);
            if (race_took.g[i] < 0x3900000 || race_took.g[i] <= last[th]) order = 0;
            last[th] = race_took.g[i];
        }
        CHECK(race_took.n == (int)value && order, "the notes under two threads: %d taken of %u, in order %d", race_took.n, value, order);
        return;
    }
    if (gpu == MAGIC_FENCE + 28) {   /* (a head the game moved past the ring: nothing taken, nothing read past it) */
        const uint64_t h = r_inv->note_head;
        __atomic_store_n(&r_inv->note_head, r_inv->note_tail + 100000, __ATOMIC_RELEASE);
        static took_notes t;
        t.n = 0;
        CHECK(rp_inv_note_take(r_inv, note_took, &t) == 0 && t.n == 0, "a hostile head: %d taken", t.n);
        __atomic_store_n(&r_inv->note_head, h, __ATOMIC_RELEASE);
        return;
    }
    if (gpu == MAGIC_FENCE + 14) { CHECK((int)value == quick_asked, "invalidate_quick reached the renderer %d times, not %u", quick_asked, value); return; }
    if (gpu == MAGIC_FENCE + 3) {
        CHECK(rhost->take_key_press(0x41) == MKW_VK_KEY_PRESS_BRIDGE && rhost->take_key_press(0x42) == MKW_VK_KEY_PRESS_OWN &&
              rhost->take_key_press(0x41) == 0 && rhost->take_key_press(0x43) == 0, "take_key_press from the state page");
        return;
    }
    if (gpu == MAGIC_FENCE) r_fence = value;
    else if (gpu == MAGIC_REPLAYED) r_replayed = value;
    else if (gpu == MAGIC_FENCE + 1) CHECK(r_waits == 1, "nvn_wait reached the renderer %llu times", (unsigned long long)r_waits);
    else if (gpu == MAGIC_FENCE + 2) CHECK(rhost->maps_generation() == value, "maps_generation %u", rhost->maps_generation());
}
static uint64_t f_fence_q(uint64_t queue) { return queue; }
static void f_finish(void) { conf_callbacks(rhost); }

static void r_checks(void) {
    /* R and I: answered in this process */
    CHECK(rhost->guest_base() == GUEST && rhost->guest_size() == GUEST_SIZE, "guest_base, guest_size");
    CHECK(rhost->reserved_cpus() == CPUS, "reserved_cpus");
    const int64_t t0 = rhost->now_ns();
    const uint64_t k0 = rhost->ticks();
    CHECK(k0 >= 1000000 && k0 < 1000000 + 31250000ull * 60, "ticks %llu", (unsigned long long)k0);
    CHECK(t0 > 0, "now_ns");
    CHECK(rhost->gpu_guest(0x1800000) == 0x1800000 && rhost->gpu_guest(0x100) == 0, "gpu_guest under the virtual base");
    CHECK(rhost->gpu_guest(RA_VBASE + 0x10) == (20u << 20) + 0x10, "gpu_guest through the table");
    CHECK(rhost->gpu_guest(RA_VBASE + 2 * RA_VPAGE) == 0, "an unmapped virtual page");
    uint8_t buf[3 * 65536];
    CHECK(rhost->gpu_read(RA_VBASE + 0x100, buf, 2 * 65536 - 0x100) &&
          !memcmp(buf, GUEST + (20u << 20) + 0x100, 2 * 65536 - 0x100), "gpu_read across two contiguous pages");
    CHECK(!rhost->gpu_read(RA_VBASE + 0x100, buf, 3 * 65536), "gpu_read into an unmapped page");
    uint64_t avail = 0;
    CHECK(rhost->gpu_ptr(RA_VBASE, &avail) == GUEST + (20u << 20) && avail == 2 * 65536, "gpu_ptr: %llu",
          (unsigned long long)avail);
    const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(rhost->gpu_write(RA_VBASE + 0x10000 - 4, data, 8), "gpu_write");
    CHECK(!memcmp(GUEST + (20u << 20) + 0x10000 - 4, data, 8), "gpu_write's bytes");
    const uint32_t g = rhost->vmap_generation();
    __atomic_add_fetch(&RENDER_ARENA->gen, 2, __ATOMIC_RELEASE);
    CHECK(rhost->vmap_generation() != g, "vmap_generation follows the table");
    __atomic_sub_fetch(&RENDER_ARENA->gen, 2, __ATOMIC_RELEASE);
    /* marks: 16000 pages, past the ring's room (RP_MARKS), then a collect takes them all */
    {
        static uint32_t pages[16000];
        for (uint32_t i = 0; i < 16000; i++) pages[i] = 100 + i;
        rhost->mark_written(pages, 16000);
        uint32_t *pg = NULL;
        rhost->collect_written(&pg);
        rhost->mark_written(NULL, 0);   /* (vk_memory.cpp: the collection's marks set again) */
        rhost->free_pages(pg);
    }
    /* kept values: asked once in 50 ms (the bindings are the game's: a rebind there is seen once a value ages) */
    int sw = 0, sh = 0;
    CHECK(rhost->screen_size(&sw, &sh) == 1 && sw == 2560 && sh == 1440 && rhost->screen_size(&sw, &sh) == 1,
          "screen_size");
    CHECK(rhost->binding(1, 2, 3) == 123 && rhost->binding(1, 2, 3) == 123 && rhost->binding(1, 2, 4) == 124, "binding");
    /* the lists, files and pictures past a slot */
    uint32_t *pg = NULL;
    const int64_t n = rhost->collect_written(&pg);
    CHECK(n == 100000 && pg && pg[0] == 1 && pg[99999] == 99999 * 3 + 1, "collect_written: %lld", (long long)n);
    rhost->mark_written(NULL, 0);
    rhost->free_pages(pg);
    size_t fn = 0;
    /* (the plan's section 9, fonts: the renderer's process parses no file the game hands it. romfs_read answers from the
       builder's fonts' pack (rp_font_pack.h), within its limit, and never asks the game) */
    const uint64_t asked = rpx_counts[RP_CB_ROMFS_READ];
    uint8_t *font = rhost->romfs_read("Font/Big.bfttf", &fn, 1 << 20);
    CHECK(font && fn == 300000 && conf_same(font, fn, 77), "romfs_read of 300 KB from the builder's pack");
    rhost->romfs_free(font);
    fn = 1;
    CHECK(!rhost->romfs_read("Font/Big.bfttf", &fn, 1000) && fn == 0, "romfs_read over its limit");
    CHECK(!rhost->romfs_read("Font/Other.bfttf", &fn, 1 << 20) && fn == 0, "romfs_read of a file not in the pack");
    CHECK(rpx_counts[RP_CB_ROMFS_READ] == asked, "romfs_read asks the game nothing");
    uint32_t iw, ih;
    void *px = rhost->game_texture_replacement_image(4, 512, &iw, &ih);
    CHECK(px && iw == 256 && ih == 200 && conf_same(px, 256 * 200 * 4, 78), "a pack picture of 200 KB");
    rhost->game_texture_replacement_free(px);
    {
        const GameReshadeList *rl = rhost->game_reshade_presets();
        CHECK(rl && rl != &reshade_list && rl->pack_count == 1 && rl->preset_count == 2 && rl->packs[0].count == 2 &&
                  !strcmp(rl->packs[0].files[0].path, "Shaders/a.fx") && rl->packs[0].files[0].size == sizeof reshade_fx - 1 &&
                  !memcmp(rl->packs[0].files[0].data, reshade_fx, sizeof reshade_fx - 1) &&
                  !strcmp(rl->presets[1].name, "Cold") && !strcmp(rl->presets[1].id, "mod:c"),
              "the ReShade presets cross whole");
        rhost->game_reshade_release(rl);   /* (the proxy's copy: the game's was given back as it crossed, checked there) */
        MkwVkPopout got[1];
        CHECK(!rhost->popouts_able() && !rhost->popouts(NULL, 0, got, 1), "no pop-out windows without the window's module");
    }
    const char *keep = "Keep";
    CHECK(rhost->engine_text("fr", keep) == keep, "engine_text: its argument by identity");
    CHECK(!strcmp(rhost->engine_text("fr", "Hello"), "Bonjour"), "engine_text: a translation");
    CHECK(rhost->ab_value("RX_VK_X", 4) == 5 && rhost->ab_value("RX_VK_Y", 4) == 4, "ab_value under a planned A/B");
    /* the blobs */
    const GameWorldModelList *ml = rhost->game_world_models();
    CHECK(ml && ml->count == 2 && ml->models[1].mesh && ml->models[1].mesh->vertex_count == 3 &&
          ml->models[1].mesh->vertices[23] == 11.5f && ml->models[0].mesh->textures[0].width == 2 &&
          conf_same(ml->models[0].mesh->textures[0].rgba, 16, 8) && ml->models[0].mesh->indices[2] == 2,
          "game_world_models");
    CHECK(rhost->game_world_models() == ml, "the same list: the same pointer");
    const struct GameSettingRow *r0 = rhost->game_setting_row(0), *r1 = rhost->game_setting_row(1);
    CHECK(r0 && r1 && !strcmp(r0->key, "system/a") && !strcmp(r1->key, "system/b") && r0->nchoices == 3 &&
          !strcmp(r0->choices[2], "Auto") && !r0->help && !strcmp(r0->tab, "Graphics") && !strcmp(r1->mod_id, "mod"),
          "game_setting_row");
    CHECK(rhost->game_setting_row(5) == NULL, "a row that is none");
    const GamePassList *pl = rhost->game_post_passes();
    CHECK(pl && pl->count == 1 && pl->passes[0].spirv_words == 5 && pl->passes[0].spirv[4] == 4 &&
          !memcmp(pl->passes[0].code, "void main(){}", 13) && pl->passes[0].out && pl->passes[0].out->scale == 0.5f &&
          !strcmp(pl->passes[0].owner, "mod.fx"), "game_post_passes");
    const GameProgramHookList *hl = rhost->game_program_hooks();
    CHECK(hl && hl->count == 1 && hl->hooks[0].curve_find[3] == 4 && hl->hooks[0].curve_ops[1] == 8, "game_program_hooks");
    const GameWorldList *dl = rhost->game_world_draws();
    CHECK(dl && dl->count == 2 && !strcmp(dl->draws[0].text, "Hello") && conf_same(dl->draws[1].image, 24, 9),
          "game_world_draws");
    GameTextureReplacement tr;
    CHECK(rhost->game_texture_replacement(1, &tr) == 1 && tr.hash == 0xAB && !strcmp(tr.name, "grass.png") &&
          !strcmp(tr.mod_id, "pack"), "game_texture_replacement");
}
static void *r_thread(void *a) {
    (void)a;
    conf_callbacks(rhost);
    r_checks();
    rp_thread_end(rp_r_ep);
    return NULL;
}
static int f_start(void *hwnd) {
    if (hwnd) fail("start: a window");
    pthread_t t;
    pthread_create(&t, NULL, r_thread, NULL);
    pthread_join(t, NULL);
    r_fake_started = 1;
    return 1;
}
static int q99_submits;
static void f_submit_q(const uint64_t *handles, int n, uint64_t queue) {
    if (n == 1 && queue == 99) {   /* (0xC011EC7: no recording, so none here) */
        const uint64_t ranges[2][2] = {{0x1000000, 0x2000000}, {0x2800000, 0x3000000}};
        uint32_t *pages = NULL;
        const uint64_t c0 = rpx_counts[RP_CB_COLLECT_WRITTEN_IN];
        CHECK(rhost->collect_written_in(ranges, 2, &pages) == 2 && pages && pages[0] == 0x1000 && pages[1] == 0x1001,
              "collect_written_in");
        /* (the first asks, and publishes the ranges; the next submit's pages come with it, scanned by the game first) */
        const uint64_t crossed = rpx_counts[RP_CB_COLLECT_WRITTEN_IN] - c0;
        CHECK(crossed == (q99_submits++ ? 0u : 1u), "a submit's capture asked the game %llu times (submit %d)",
              (unsigned long long)crossed, q99_submits);
        rhost->free_pages(pages);
        return;
    }
    if (n == 1 && queue == 96) {   /* (a capture of one of the ranges the game scanned: its pages, none asked) */
        const uint64_t ranges[1][2] = {{0x1000000, 0x2000000}};
        uint32_t *pages = NULL;
        const uint64_t c0 = rpx_counts[RP_CB_COLLECT_WRITTEN_IN];
        CHECK(rhost->collect_written_in(ranges, 1, &pages) == 2 && pages && pages[0] == 0x1000 && pages[1] == 0x1001,
              "collect_written_in of a range inside those scanned");
        CHECK(rpx_counts[RP_CB_COLLECT_WRITTEN_IN] == c0, "a capture inside the scanned ranges asked the game");
        rhost->free_pages(pages);
        return;
    }
    if (queue == 98 && n == 3) {
        const uint8_t *rec = (const uint8_t *)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD + (8u << 20)) + RP_REC_PREFIX;
        const uint8_t *c = (const uint8_t *)(uintptr_t)handles[0];
        CHECK(c && c != rec && !render_arena_holds(c, 1) && !memcmp(c - RP_REC_PREFIX, rec - RP_REC_PREFIX, RP_REC_PREFIX + 16),
              "the recording's copy (%p)", (const void *)c);
        CHECK(!handles[1] && !handles[2], "a handle outside the arena arrives as none");
        return;
    }
    if (queue == 97 && n == 1) {
        CHECK(!handles[0], "a recording whose length runs past the arena refused");
        return;
    }
    fail("nvn_submit_q: an unexpected submit (%d, %llu)", n, (unsigned long long)queue);
}
static void f_present(const nvn_tex *t, const int crop[4]) {
    if (t || crop) return;
    {   /* the game's lists by their generations, published before the present: one crossing at most, then kept */
        const uint64_t c0 = rpx_counts[RP_CB_GAME_POST_PASSES], s0 = rpx_counts[RP_CB_SLEPT_NS];
        const GamePassList *a = rhost->game_post_passes(), *b = rhost->game_post_passes();
        int64_t sl[2] = {-1, -1};
        rhost->slept_ns(sl);
        CHECK(a && a == b && a->generation == 2 && a->count == 1 && a->passes[0].id == 21, "the post passes kept");
        CHECK(rpx_counts[RP_CB_GAME_POST_PASSES] - c0 <= 1, "the post passes crossed %llu times",
              (unsigned long long)(rpx_counts[RP_CB_GAME_POST_PASSES] - c0));
        CHECK(rpx_counts[RP_CB_SLEPT_NS] == s0 && sl[0] == 0 && sl[1] == 0, "slept_ns read in place");
        const uint64_t p0 = rpx_counts[RP_CB_PAD_RAW] + rpx_counts[RP_CB_ASPECT_RATIO];
        CHECK(rhost->pad_raw() == 0x55 && rhost->aspect_ratio() == 1.5f, "pad_raw and aspect_ratio as published");
        CHECK(rpx_counts[RP_CB_PAD_RAW] + rpx_counts[RP_CB_ASPECT_RATIO] == p0, "pad_raw and aspect_ratio read in place");
        const uint64_t m0 = rpx_counts[RP_CB_MODS_STATE], k0 = rpx_counts[RP_CB_KEYBOARD_COUNTS];
        uint32_t prompt = 9;
        uint64_t changed = 9;
        rhost->mods_state(&prompt, &changed);
        CHECK(rhost->keyboard_counts(0x01) == 1, "a mouse button counts");
        rhost->keyboard_counts(0x41), rhost->keyboard_counts(0x42), rhost->keyboard_counts(0x43);
        CHECK(rpx_counts[RP_CB_MODS_STATE] == m0, "mods_state read in place");
        CHECK(rpx_counts[RP_CB_KEYBOARD_COUNTS] - k0 <= 1, "keyboard_counts asked %llu times for three keys",
              (unsigned long long)(rpx_counts[RP_CB_KEYBOARD_COUNTS] - k0));
        /* take_text: a repeated no-field ask skipped until a character or composition reached the game */
        uint32_t txt[4];
        const uint64_t t0 = rpx_counts[RP_CB_TAKE_TEXT];
        CHECK(rhost->take_text(HOS_TEXT_OFF, txt, 4) == 0 && rhost->take_text(HOS_TEXT_OFF, txt, 4) == 0, "take_text off");
        CHECK(rpx_counts[RP_CB_TAKE_TEXT] - t0 == 1, "take_text off crossed %llu times, not once",
              (unsigned long long)(rpx_counts[RP_CB_TAKE_TEXT] - t0));
        __atomic_add_fetch(&r_state->text_seq, 1, __ATOMIC_RELEASE);   /* (as the game's hos_text_note does) */
        rhost->take_text(HOS_TEXT_OFF, txt, 4);
        CHECK(rpx_counts[RP_CB_TAKE_TEXT] - t0 == 2, "take_text off not asked again after text came");
        CHECK(rhost->take_text(HOS_TEXT_ON, txt, 4) == 1 && txt[0] == 'x' && rpx_counts[RP_CB_TAKE_TEXT] - t0 == 3,
              "take_text with a field focused always asks");
        CHECK(rhost->take_text(HOS_TEXT_OFF, txt, 4) == 0 && rpx_counts[RP_CB_TAKE_TEXT] - t0 == 4,
              "take_text off after a focused field asks (the game clears its queue)");
        /* mic_test: kept while no test runs and the gain stays; a running test always asks and forgets it */
        int lv[2] = {9, 9};
        const uint64_t m1 = rpx_counts[RP_CB_MIC_TEST];
        CHECK(rhost->mic_test(0, 100, lv) == 2 && rhost->mic_test(0, 100, lv) == 2 && lv[0] == 0 && lv[1] == 0, "mic_test off");
        CHECK(rpx_counts[RP_CB_MIC_TEST] - m1 == 1, "mic_test off crossed %llu times, not once",
              (unsigned long long)(rpx_counts[RP_CB_MIC_TEST] - m1));
        CHECK(rhost->mic_test(0, 50, lv) == 10 && rpx_counts[RP_CB_MIC_TEST] - m1 == 2, "mic_test: another gain asks");
        CHECK(rhost->mic_test(1, 50, lv) == 3 && lv[0] == 7 && rpx_counts[RP_CB_MIC_TEST] - m1 == 3, "mic_test on asks");
        CHECK(rhost->mic_test(0, 50, lv) == 10 && rpx_counts[RP_CB_MIC_TEST] - m1 == 4, "mic_test off after a test asks");
        ok("renderer: the present's lists kept by generation, slept_ns read in place");
    }
    uint16_t keys[2] = {0x20, 0x41};
    struct MkwUiInput in = {.version = MKW_UI_VERSION, .keys = keys, .nkeys = 2, .text = (const uint8_t *)"abc", .ntext = 3};
    struct MkwUiOutput out;
    memset(&out, 0xEE, sizeof out);
    const struct MkwUiFrame *f = rhost->ui_present(&in, 640, 360, &out);
    CHECK(f && f->serial == 55 && f->nquads == 3 && conf_same(f->quads, sizeof(MkwUiQuad) * 3, 5) && f->npages == 2 &&
          f->pages[0].pixels && conf_same(f->pages[0].pixels, 16 * 8, 6) && !f->pages[1].pixels && f->nimages == 1 &&
          conf_same(f->images[0].rgba, 60, 7) && f->indices[5] == 3 && f->roots[0].key == 0x1234 && !f->clips,
          "ui_present's frame");
    CHECK(out.flags == (MKW_UI_OUT_COPY | MKW_UI_OUT_TEXT) && out.ncopy == 6 && !memcmp(out.copy, "copied", 6) &&
          out.nlabel == 3 && !memcmp(out.label, "Lbl", 3) && !out.help && out.cursor == 2, "ui_present's output");
}
static int f_shot(const char *path, int64_t after, void (*done)(void *, int64_t, int), void *ctx) {
    if (strncmp(path, spool_dir, strlen(spool_dir)) || after != 3 || !done) return 0;   /* (the renderer's own folder) */
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite("PNG-BYTES", 1, 9, f);
    fclose(f);
    done(ctx, 42, 1);   /* (from this thread, the twin: back to the game's host twin, not nested) */
    return 1;
}
static int f_trial_publish(uint64_t serial, void (*apply)(void *, uint64_t), void *state) {
    if (serial != 5 || !apply) return 0;
    apply(state, 77);
    return 5;
}
static void f_write_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src,
                           uint64_t row, uint64_t img) {
    (void)layer0, (void)img;
    CHECK(r && r->width == 4 && row == 16 && conf_same(src, 32, 11), "write_texels' data");
    /* rule 0: the texture and the region are the renderer's own copies, not the game's memory read again (a region grown
       between the reach and the copy wrote past the padded buffer) */
    CHECK(t && !conf_in_guest(t) && !conf_in_guest(r) && !render_arena_holds(t, 1) && !render_arena_holds(r, 1),
          "write_texels: the texture and the region copied");
    CHECK(level == 0 ? conf_in_guest(src) : !conf_in_guest(src), "write_texels: guest data by address, the rest copied");
}
static void f_read_texels(const nvn_tex *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, uint8_t *dst,
                          uint64_t row, uint64_t img) {
    (void)t, (void)level, (void)layer0, (void)r, (void)row, (void)img;
    CHECK(conf_in_guest(dst), "read_texels into the guest buffer itself");
    conf_fill(dst, 32, 12);
}
static int f_status_calls, f_caps_calls;
static int f_status(LsRendererStatus *o) {
    __atomic_add_fetch(&f_status_calls, 1, __ATOMIC_RELAXED);
    memset(o, 0, sizeof *o);
    o->size = sizeof *o, o->layout = LS_CAPS_LAYOUT, o->memory_tier = 4;
    return 1;
}
static int f_caps(LsCapabilities *o) {
    __atomic_add_fetch(&f_caps_calls, 1, __ATOMIC_RELAXED);
    memset(o, 0, sizeof *o);
    o->size = sizeof *o, o->layout = LS_CAPS_LAYOUT, o->generation = 77, o->vram_mb = 24576;
    return 1;
}
static int f_view(LsStartupView *o) {
    memset(o, 0, sizeof *o);
    o->size = sizeof *o, o->layout = LS_CAPS_LAYOUT, o->on = 1;
    strcpy(o->title, "Preparing");
    return 1;
}
static void f_jitter(MkwVkJitter *o) { o->width = 1920, o->height = 1080, o->phases = 16; }
static int f_action(const LsRendererAction *a) {
    return a && a->kind == 3 && a->value == -4 && a->key && !strcmp(a->key, "dlss");
}
static const MkwVkRenderer *f_init(const MkwVkHost *h) {
    rhost = h;
    memset(&rvk, 0, sizeof rvk);
    conf_fill_renderer(&rvk);
    rvk.version = MKWVK_API_VERSION;
    rvk.start = f_start, rvk.nvn_finish = f_finish;
    rvk.nvn_fence = f_fence, rvk.nvn_pushed = f_fence, rvk.nvn_replayed = f_replayed, rvk.nvn_wait = f_wait;
    rvk.nvn_event_signal = f_event_signal, rvk.nvn_submit_q = f_submit_q, rvk.nvn_present = f_present;
    rvk.shot = f_shot, rvk.output_trial_publish = f_trial_publish;
    rvk.nvn_write_texels = f_write_texels, rvk.nvn_read_texels = f_read_texels, rvk.renderer_action = f_action;
    rvk.option_set = f_option_set, rvk.describe = f_describe, rvk.nvn_invalidate_quick = f_quick;
    rvk.nvn_invalidate = f_invalidate, rvk.nvn_fence_q = f_fence_q;
    rvk.renderer_status = f_status, rvk.capabilities = f_caps, rvk.startup_view = f_view;
    rvk.jitter_sample = f_jitter;
    /* (the settings mkwvk_init reads first) */
    const LsSettings *s = h->game_settings();
    CHECK(s && conf_same(s, sizeof *s, 2000 + (RP_CB_GAME_SETTINGS - RP_CB_LOG) + 200), "game_settings inside mkwvk_init");
    return &rvk;
}

static int f_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t bhl2, const void *data, uint64_t size,
                    uint8_t *rgba) {
    if (format != 0x0b01 || bhl2 != 4) return 0;
    if (size < 300000 || !conf_same(data, 300000, 13)) return -1;
    conf_fill(rgba, (size_t)width * height * 4, 14);
    return 1;
}
static int f_mirror(void *wb, void *followed, void *vw, uint64_t bytes) {
    if (bytes < RP_QMARK_BYTES) return 0;
    mirror_wb = (uint64_t *)wb, mirror_followed = (uint64_t *)followed, mirror_vw = (uint64_t *)vw;
    return 1;
}
static int trusted_calls, trust_open;
static void f_trust(const void *lo, size_t n) {   /* (a batch's copies trusted while it runs, then no more) */
    if (lo && n) trusted_calls++, trust_open = 1;
    else trust_open = 0;
}
static int render_main(void *arena, int game_pidfd) {
    who = "renderer";
    guest_next = 48ull << 20;
    /* (the builder's fonts' pack, as render_proc.rs font_pack writes one: one file of 300 KB) */
    static uint8_t pack[16 + 16 + 16 + 300000];
    memcpy(pack, "LSFONTS1", 8);
    const uint64_t pw[3] = {1, 14, 300000};
    memcpy(pack + 8, pw, 24);
    memcpy(pack + 32, "Font/Big.bfttf\0\0", 16);
    conf_fill(pack + 48, 300000, 77);
    rp_render_start st = {GUEST, GUEST_SIZE, -1, f_init, f_close_asked, f_decode, spool_dir, NULL, 0, f_trust, f_mirror, NULL, pack, sizeof pack,
                          f_inval_share, NULL};
    const int r = rp_render_run(arena, RP_ARENA_SIZE, game_pidfd, &st);
    CHECK(r == 0, "rp_render_run: %d", r);
    if (seen_total < CONF_NCALLS) fail("only %d calls reached the fake renderer, of %d", seen_total, CONF_NCALLS);
    else ok("the fake renderer was called by every generated call");
    CHECK(trusted_calls > 0 && !trust_open, "a batch's copies trusted while it ran (%d), and not after", trusted_calls);
    return failures ? 1 : 0;
}

/* =================================================================================================================== */

static void *map_at(void *at, size_t n) {
    void *p = mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != at) {
        printf("FAIL driver: %p not mapped\n", at);
        exit(1);
    }
    return p;
}

int main(void) {
    alarm(240);
    setvbuf(stdout, NULL, _IOLBF, 0);
    map_at(GUEST, GUEST_SIZE);
    snprintf(spool_dir, sizeof spool_dir, "%s/rp-marshal-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(spool_dir)) return 1;
    char asked[340];
    snprintf(asked, sizeof asked, "%s/asked", spool_dir);
    mkdir(asked, 0700);
    /* the render arena, its head and one virtual pool of four pages: two contiguous, one unmapped, one apart */
    map_at((void *)(uintptr_t)RENDER_ARENA_BASE, ARENA_MAP);
    RENDER_ARENA->magic = RENDER_ARENA_MAGIC;
    uint64_t *page = (uint64_t *)(uintptr_t)(RENDER_ARENA_BASE + RENDER_ARENA_HEAD);
    uint32_t *run = (uint32_t *)(page + 4);
    page[0] = 20u << 20, page[1] = (20u << 20) + RA_VPAGE, page[2] = 0, page[3] = 30u << 20;
    run[0] = 2, run[1] = 1, run[2] = 0, run[3] = 1;
    RENDER_ARENA->vmap[0] = (render_arena_vmap){RA_VBASE, 4 * RA_VPAGE, RENDER_ARENA_HEAD, RENDER_ARENA_HEAD + 32, 1};
    RENDER_ARENA->count = 1;
    RENDER_ARENA->gen = 2;
    __atomic_store_n(&RENDER_ARENA->top, ARENA_MAP, __ATOMIC_RELEASE);
    for (uint32_t i = 0; i < 2 * RA_VPAGE; i++) GUEST[(20u << 20) + i] = (uint8_t)(i * 13 + 1);
    void *arena = mmap(NULL, RP_ARENA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (arena == MAP_FAILED || rp_arena_init(arena, RP_ARENA_SIZE)) {
        printf("FAIL driver: the control arena\n");
        return 1;
    }
    const pid_t game = fork();
    if (!game) _exit(game_main(arena));
    const int game_fd = (int)syscall(SYS_pidfd_open, game, 0);
    const pid_t render = fork();
    if (!render) _exit(render_main(arena, game_fd));
    int st_game = 0, st_render = 0, left = 2;
    while (left) {
        int st;
        const pid_t p = wait(&st);
        if (p < 0) break;
        left--;
        if (p == game) {
            st_game = st;
            rp_arena_mark_gone(arena, RP_SIDE_GAME, NULL);
        } else if (p == render) {
            st_render = st;
            rp_arena_mark_gone(arena, RP_SIDE_RENDER, NULL);
        }
    }
    if (!WIFEXITED(st_game) || WEXITSTATUS(st_game) || !WIFEXITED(st_render) || WEXITSTATUS(st_render)) {
        printf("FAIL driver: the game ended %#x, the renderer %#x\n", st_game, st_render);
        return 1;
    }
    printf("PASS\n");
    return 0;
}
